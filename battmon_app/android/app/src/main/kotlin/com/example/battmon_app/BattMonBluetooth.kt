package com.example.battmon_app

import android.Manifest
import android.annotation.SuppressLint
import android.app.Activity
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.le.BluetoothLeScanner
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.location.LocationManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import android.os.SystemClock
import android.provider.Settings
import io.flutter.plugin.common.BinaryMessenger
import io.flutter.plugin.common.EventChannel
import io.flutter.plugin.common.MethodChannel
import java.util.UUID

/**
 * Bridges Flutter to one BattMon Bluetooth LE connection.
 *
 * The `battmon/bluetooth` method channel accepts `refreshPaired`, `scan`, `connect` with a
 * paired or discovered device's `address`, and `disconnect`. The method return acknowledges the
 * command. Scan and connection results arrive asynchronously on `battmon/bluetooth/events`.
 * `renameMonitor` verifies the saved UTF-8 name on the connected monitor before replying.
 * `readSettings` and `writeSettings` return the settings bytes read from the Feather.
 * A write takes a Uint8List and waits for a successful write response before reading back.
 *
 * Each event is a map with a `type` field. A `paired` event supplies the `devices`
 * address-to-name map, nullable `lastAddress` and `bluetoothOn` availability.
 * A `device` event supplies a nearby device's `address` and
 * `name`. A `status` event carries `idle`, `scanning`, `connecting`, `pairing`,
 * or `connected` in `value`. A `report` event carries the raw GATT report bytes in
 * `value`, and an `error` event carries a user-facing message in `value`.
 *
 * Bridge state and event delivery are confined to the Android main thread. Scan and
 * GATT callbacks post their work to [handler] and ignore work from replaced sessions.
 *
 * The application context owns receiver and GATT lifetimes. Only attach/detach hold UI references.
 */
@SuppressLint("MissingPermission")
internal class BattMonBluetooth(private val context: Context) :
    EventChannel.StreamHandler {
    private companion object {
        /** UUID of the Feather service used for scan filtering and GATT service discovery. */
        val SERVICE = UUID.fromString("6fc1c0a0-38de-4be4-bc17-c459c77d9960")

        /** UUID of the read-and-notify characteristic that carries a BattMon report. */
        val REPORT = UUID.fromString("6fc1c0a1-38de-4be4-bc17-c459c77d9960")

        /** UUID for authenticated battery settings reads and writes. */
        val SETTINGS = UUID.fromString("6fc1c0a2-38de-4be4-bc17-c459c77d9960")

        /** Per-bonded-phone pending warnings and acknowledgments. */
        val ALERTS = UUID.fromString("6fc1c0a3-38de-4be4-bc17-c459c77d9960")
        val NAME = UUID.fromString("6fc1c0a4-38de-4be4-bc17-c459c77d9960")
        val FIRMWARE = UUID.fromString("6fc1c0a6-38de-4be4-bc17-c459c77d9960")
        val PHONES = UUID.fromString("6fc1c0a5-38de-4be4-bc17-c459c77d9960")
        const val NOTIFICATION_REQUEST = 502

        /** Factory name used to identify bonded monitors before the app has read them. */
        val MONITOR_NAME = Regex("BattMon-[0-9A-Fa-f]{4}")

        /** Standard Client Characteristic Configuration Descriptor UUID for report subscriptions. */
        val CCCD = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

        /** Activity request code shared by discovery and connection permission prompts. */
        const val PERMISSION_REQUEST = 501

        /** User guidance when Bluetooth is unavailable or disabled before discovery starts. */
        const val BLUETOOTH_OFF = "Turn on Bluetooth to find BattMon."
    }

    private var activity: Activity? = null
    private var visible = false
    private var methods: MethodChannel? = null
    private var events: EventChannel? = null
    private var lastReport: ByteArray? = null
    private var lastReportAt = 0L
    /** Main thread queue for Bluetooth callbacks, retries and timeouts. */
    private val handler = Handler(Looper.getMainLooper())
    /** System provider of the phone's Bluetooth adapter, absent on unsupported devices. */
    private val manager = context.getSystemService(BluetoothManager::class.java)
    /** Private store of verified monitor addresses, the last bond list and the last selection. */
    private val monitors = context.getSharedPreferences("battmon_monitors", Context.MODE_PRIVATE)
    /** Nearby devices indexed by Bluetooth address for the most recent scan. */
    private val discovered = mutableMapOf<String, BluetoothDevice>()
    /** Current Flutter event subscriber, null between subscriptions. */
    private var sink: EventChannel.EventSink? = null
    /** Scanner that owns [activeScan], retained so the same scanner can stop it. */
    private var scanner: BluetoothLeScanner? = null
    /** Callback identifying the running scan, null once results should be ignored. */
    private var activeScan: ScanCallback? = null
    /** Active or connecting GATT client, null between connection attempts. */
    private var connection: BluetoothGatt? = null
    /** True after this GATT client has reached the monitor, even during discovery. */
    private var linkEstablished = false
    private var negotiatedMtu: Int? = null
    /** Only an already paired peer is eligible for automatic recovery. */
    private var bondedAttempt: ConnectionAttempt? = null
    /** Scheduled reconnect task, null unless waiting for the one-second retry delay. */
    private var pendingRetry: Runnable? = null
    /** Wait for the old link to drop before invalidating its service cache. */
    private var pendingRefresh: Runnable? = null
    /** Report characteristic discovered on this connection, null before discovery or after close. */
    private var report: BluetoothGattCharacteristic? = null
    /** True while Android must finish pairing before notifications can start. */
    private var waitingForBond = false
    /** Prevents overlapping runtime permission prompts. */
    private var permissionPending = false
    /** Address to connect after permission is granted, null for a scan or no pending request. */
    private var pendingAddress: String? = null
    /** Permanently ignores callbacks once this engine's bridge has been released. */
    private var closed = false

    /**
     * NOT_READY lasts through the initial report read. READY accepts one request.
     * READING fetches settings. WRITING waits for acknowledgment and VERIFYING reads back.
     * TIMED_OUT blocks settings until reconnect to keep late callbacks isolated.
     */
    private enum class SettingsState { NOT_READY, READY, READING, WRITING, VERIFYING, TIMED_OUT }
    /** Current settings operation or availability of this connection for new requests. */
    private var settingsState = SettingsState.NOT_READY
    /** Flutter reply retained through the whole settings transaction, null when idle. */
    private var settingsReply: MethodChannel.Result? = null
    /** Android allows one outstanding ATT operation. A settings transaction keeps its slot
     * until readback. An alert read and its matching ACK likewise run together. */
    private enum class SyncAction { IDLE, READ_NAME, READ_ALERTS, ACK_ALERTS }
    private var nameCharacteristic: BluetoothGattCharacteristic? = null
    private var serviceProbe: MonitorServices? = null
    private var nameDue = false
    private var nameReadable = false
    private var renameTarget: String? = null
    private var phoneList: PairedPhones? = null
    private var firmwareOp = false
    private var finishingFirmware = false
    private var restartExpected = false
    private var managingPhones = false
    private var removalTarget: String? = null
    private var alerts: BluetoothGattCharacteristic? = null
    private var syncAction = SyncAction.IDLE
    private var alertsDue = false
    private var inbox: AlertInbox? = null
    private var deferredSettings: (() -> Unit)? = null
    private val syncTimeout = Runnable {
        // A late callback must not acknowledge a different snapshot.
        fail("Monitor synchronization timed out. Reconnect to BattMon to retry.")
    }

    /** Fifteen-second deadline shared by the request and any confirmation read. */
    private val settingsTimeout = Runnable {
        // Android does not identify individual requests in callbacks. A late response must
        // never complete a newer request. Keep receiving reports until the user reconnects.
        // Detached reply for the expired request, if still pending.
        if (renameTarget != null) {
            fail("Monitor name update timed out. Reconnect to check the saved name.")
            return@Runnable
        }
        if (managingPhones) {
            finishSettings(SettingsState.TIMED_OUT)?.error(
                "settings_timeout", "Phone list timed out. Reconnect to check which phones are paired.", null
            )
            return@Runnable
        }
        val reply = finishSettings(SettingsState.TIMED_OUT)
        reply?.error("settings_timeout", "Settings timed out. Reconnect and check the saved values.", null)
    }

    /** Ends discovery after 15 seconds unless [stopScan] cancels the task. */
    private val scanTimeout = Runnable {
        stopScan()
        status("idle")
    }
    /** One deadline covers all retries through receipt of the initial report. */
    private val connectionTimeout = Runnable {
        fail("Connection timed out. Wake the Feather with a button and try again. " +
            "For first-time pairing, hold D2 for three seconds after waking it.")
    }

    /** Updates saved monitors independently of any active GATT session or scan. */
    private val bondReceiver = object : BroadcastReceiver() {
        /** Android delivers a bond or adapter change in [intent] via the receiver's [context]. */
        @Suppress("DEPRECATION")
        override fun onReceive(context: Context, intent: Intent) {
            if (closed) return
            refreshPaired()
            if (intent.action == BluetoothAdapter.ACTION_STATE_CHANGED) {
                when (intent.getIntExtra(BluetoothAdapter.EXTRA_STATE, BluetoothAdapter.ERROR)) {
                    BluetoothAdapter.STATE_TURNING_OFF, BluetoothAdapter.STATE_OFF -> {
                        discovered.clear()
                        if (activeScan != null || connection != null || pendingRetry != null) fail(BLUETOOTH_OFF)
                    }
                }
                return
            }
            // Only the current client can resume a subscription after pairing.
            val gatt = connection ?: return
            if (!waitingForBond || intent.action != BluetoothDevice.ACTION_BOND_STATE_CHANGED) return
            // Peer named by the broadcast, which may concern a different Bluetooth device.
            val device = intent.getParcelableExtra<BluetoothDevice>(BluetoothDevice.EXTRA_DEVICE)
            if (device != gatt.device) return
            when (intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.BOND_NONE)) {
                BluetoothDevice.BOND_BONDED -> withConnection(gatt) { subscribe(gatt) }
                BluetoothDevice.BOND_NONE -> fail("Pairing ended. Open pairing on the Feather and try again.")
            }
        }
    }

    init {
        // System broadcasts that can change which monitors appear in Settings.
        val filter = IntentFilter(BluetoothDevice.ACTION_BOND_STATE_CHANGED).apply {
            addAction(BluetoothAdapter.ACTION_STATE_CHANGED)
        }
        if (Build.VERSION.SDK_INT >= 33) {
            context.registerReceiver(bondReceiver, filter, Context.RECEIVER_EXPORTED)
        } else {
            context.registerReceiver(bondReceiver, filter)
        }
    }

    fun attach(host: Activity, messenger: BinaryMessenger) {
        activity?.let { releaseUi() }
        activity = host
        events = EventChannel(messenger, "battmon/bluetooth/events")
        methods = MethodChannel(messenger, "battmon/bluetooth")
        events?.setStreamHandler(this)
        // call holds Flutter's method and arguments. result completes that call exactly once.
        methods?.setMethodCallHandler { call, result ->
            when (call.method) {
                "firmwareBundle" -> {
                    val bundle = try {
                        context.assets.open("feather.bmu").use { it.readBytes() }
                    } catch (_: java.io.IOException) { null }
                    result.success(bundle)
                    return@setMethodCallHandler
                }
                "firmware" -> {
                    val address = call.argument<String>("address")
                    if (address == null || connection?.device?.address != address) {
                        result.error("disconnected", "Reconnect to the selected monitor.", null)
                    } else {
                        requestSettings(result, call.argument<ByteArray>("packet"), firmware = true)
                    }
                    return@setMethodCallHandler
                }
                "refreshPaired" -> refreshPaired()
                "notificationSettings" -> {
                    val intent = if (Build.VERSION.SDK_INT >= 26) {
                        Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS)
                            .putExtra(Settings.EXTRA_APP_PACKAGE, context.packageName)
                    } else {
                        Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS)
                            .setData(android.net.Uri.parse("package:${context.packageName}"))
                    }
                    host.startActivity(intent)
                }
                "scan" -> scan()
                "connect" -> connect(call.argument<String>("address"))
                "renameMonitor" -> {
                    val address = call.argument<String>("address")
                    val name = call.argument<String>("name")
                    val bytes = name?.let(MonitorNamePacket::encode)
                    when {
                        name == null || bytes == null -> result.error(
                            "invalid_name", "Use a name of up to 24 UTF-8 bytes, or clear it to reset.", null
                        )
                        address == null || address != connection?.device?.address ->
                            result.error("disconnected", "Reconnect to the selected BattMon first.", null)
                        else -> requestSettings(result, bytes, name)
                    }
                    return@setMethodCallHandler
                }
                "readSettings" -> return@setMethodCallHandler requestSettings(result, null)
                "listPhones", "removePhone" -> {
                    val address = call.argument<String>("address")
                    if (address == null || address != connection?.device?.address) {
                        result.error("disconnected", "Reconnect to the selected BattMon first.", null)
                    } else if (call.method == "listPhones") {
                        requestSettings(result, null, phones = true)
                    } else {
                        val code = call.argument<String>("id").orEmpty()
                        val revision = call.argument<Number>("revision")?.toLong()
                        val bytes = revision?.let { phoneList?.removal(code, it) }
                        if (bytes == null) {
                            result.error("phones_stale", "Refresh the list and check the phone code again.", null)
                        } else {
                            requestSettings(result, bytes, phones = true, remove = code)
                        }
                    }
                    return@setMethodCallHandler
                }
                "writeSettings" -> {
                    // Binary settings supplied as a Dart Uint8List, null for a different argument type.
                    val bytes = call.arguments as? ByteArray
                    if (bytes == null || !BatterySettingsPacket.valid(bytes)) {
                        result.error(
                            "invalid_settings",
                            "Invalid settings packet length or version.", null
                        )
                    } else {
                        requestSettings(result, bytes)
                    }
                    return@setMethodCallHandler
                }
                "disconnect" -> {
                    stopScan()
                    closeConnection()
                    status("idle")
                }
                else -> {
                    result.notImplemented()
                    return@setMethodCallHandler
                }
            }
            result.success(null)
        }
    }

    /**
     * Attaches the Flutter consumer for discovery, connection, and report events.
     *
     * @param arguments optional EventChannel subscription arguments
     * @param eventSink channel sink for the active subscriber
     */
    override fun onListen(arguments: Any?, eventSink: EventChannel.EventSink) {
        sink = eventSink
        // Replay the connection first so a new Flutter engine will not initiate a second link.
        val gatt = connection
        if (gatt != null && lastReport != null) {
            emit("status", "value" to "connected", "address" to gatt.device.address)
            emit("report", "value" to lastReport, "ageMs" to (SystemClock.elapsedRealtime() - lastReportAt))
            emit("alertSupport", "enabled" to (alerts != null))
            if (syncAction != SyncAction.READ_NAME || nameReadable) {
                emit("nameSupport", "enabled" to nameReadable)
            }
        }
        refreshPaired()
        notificationStatus()
        if (visible) {
            requestNotifications()
            requestAlerts()
        }
    }

    override fun onCancel(arguments: Any?) {
        sink = null
        stopScan()
    }

    private fun releaseUi() {
        visible = false
        onCancel(null)
        methods?.setMethodCallHandler(null)
        events?.setStreamHandler(null)
        methods = null
        events = null
        activity = null
        settingsReply = null
    }

    fun detach(host: Activity) {
        if (host !== activity) return
        releaseUi()
        if (MonitoringService.session !== this || lastReport == null) closeConnection()
    }

    /** Defer unacknowledged warnings until there is a UI or system notification destination. */
    fun visibilityChanged(host: Activity, resumed: Boolean) {
        if (host !== activity) return
        visible = resumed
        if (resumed) {
            notificationStatus()
            if (connection != null) startMonitoring()
            requestNotifications()
            requestAlerts()
        }
    }

    private fun notificationStatus() {
        emit("notifications", "enabled" to MonitoringService.alertsEnabled(context))
    }

    private fun requestNotifications() {
        if (!visible || sink == null || alerts == null || lastReport == null || Build.VERSION.SDK_INT < 33 ||
            granted(Manifest.permission.POST_NOTIFICATIONS) || monitors.getBoolean("notificationPrompt", false)) return
        val host = activity ?: return
        monitors.edit().putBoolean("notificationPrompt", true).apply()
        host.requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), NOTIFICATION_REQUEST)
    }

    private fun startMonitoring() {
        if (visible && !MonitoringService.start(context, this)) {
            emit("error", "value" to "Android could not start background monitoring.")
        }
    }

    fun serviceStopped() = fail("Android stopped background monitoring. Check Bluetooth permission and reconnect.")

    /** Returns the runtime permissions for foreground discovery on this Android version. */
    private fun requiredPermissions(): Array<String> = if (Build.VERSION.SDK_INT >= 31) {
        arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
    } else {
        arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)
    }

    /**
     * Resumes only the action that requested permission. Reconnecting needs no scan grant.
     *
     * @param requestCode code supplied by the activity's Android permission callback
     */
    fun permissionResult(requestCode: Int) {
        if (requestCode == NOTIFICATION_REQUEST) {
            notificationStatus()
            requestAlerts()
            return
        }
        if (closed || requestCode != PERMISSION_REQUEST || !permissionPending) return
        permissionPending = false
        // Capture the requested monitor before clearing the prompt state. Null resumes discovery.
        val address = pendingAddress
        pendingAddress = null
        refreshPaired()
        if (address != null) {
            if (canConnect()) connect(address) else fail("Bluetooth permission is required to connect.")
        } else if (requiredPermissions().all(::granted)) {
            scan()
        } else {
            fail("Bluetooth permission is required to find BattMon.")
        }
    }

    /** Whether Android currently grants the manifest [permission] to this app. */
    private fun granted(permission: String) =
        context.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED

    private fun canConnect() = Build.VERSION.SDK_INT < 31 || granted(Manifest.permission.BLUETOOTH_CONNECT)

    private fun nickname(address: String) = monitors.getString("nickname:$address", null)

    private fun rememberName(device: BluetoothDevice, name: String) {
        if (name == nickname(device.address).orEmpty()) return
        monitors.edit().putString("nickname:${device.address}", name.ifEmpty { null }).apply()
        refreshPaired(device)
    }

    /** Reconstruct the factory name from the final two octets of the Bluetooth [address]. */
    private fun monitorName(address: String) = "BattMon-${address.takeLast(5).replace(":", "")}"

    /**
     * Trust Android's bond list when it is available. With Bluetooth disabled or permission
     * revoked Android can return an empty list, so retain the last snapshot for display only.
     * Only a successful authenticated report read identifies a monitor independently of its name.
     *
     * @param authenticated monitor that just supplied the first report, null on a general refresh
     */
    private fun refreshPaired(authenticated: BluetoothDevice? = null): Map<String, BluetoothDevice> {
        // Addresses confirmed by reading the protected report, including the new peer (`it`).
        val verified = monitors.getStringSet("verified", null).orEmpty().toMutableSet()
        authenticated?.let { verified.add(it.address) }
        // Address-to-label map for the Flutter picker, including cached labels while offline.
        val names = mutableMapOf<String, String>()
        // Live monitor bonds indexed by address. Null means Android's list is unavailable.
        val devices = try {
            // The phone's radio can disappear or be switched off during this query.
            val adapter = manager?.adapter
            if (canConnect() && adapter != null && adapter.isEnabled) {
                // Each device is an Android bond. Keep the index of accepted peers (`it`) while the radio is on.
                adapter.bondedDevices?.filter { device ->
                    // Trusted name format for recognizing a monitor after an app upgrade.
                    val name = device.name?.takeIf(MONITOR_NAME::matches)
                    if (name != null || device.address in verified) {
                        // The scan response may be a nickname, even one that looks like a factory ID.
                        names[device.address] = monitorName(device.address)
                        true
                    } else false
                }?.associateBy { it.address }?.takeIf { adapter.isEnabled }
            } else null
        } catch (_: SecurityException) {
            // Permission changed during the query. Keep the cached display list.
            null
        } catch (_: IllegalStateException) {
            // The adapter shut down during the query. Keep the cached display list.
            null
        }
        if (devices == null) {
            names.clear()
            // Each address is a monitor in the last available bond snapshot.
            for (address in monitors.getStringSet("paired", null).orEmpty()) {
                names[address] = monitorName(address)
            }
            // Include the just-authenticated peer (`it`) even if the adapter became unavailable.
            authenticated?.let { names[it.address] = monitorName(it.address) }
        }
        // Most recently authenticated address, possibly from a previous app run.
        val last = authenticated?.address ?: monitors.getString("lastAddress", null)
        // Retain the previous selection (`it`) only while that monitor still appears in the list.
        val remembered = last?.takeIf { it in names }
        if (devices != null || authenticated != null) {
            monitors.edit()
                .putStringSet("paired", names.keys.toSet())
                .putStringSet("verified", verified.intersect(names.keys))
                .putString("lastAddress", remembered)
                .apply()
        }
        emit(
            "paired", "devices" to names,
            "nicknames" to names.keys.mapNotNull { address ->
                nickname(address)?.let { name -> address to name }
            }.toMap(),
            "lastAddress" to (remembered ?: names.keys.singleOrNull()),
            "bluetoothOn" to (devices != null)
        )
        return devices.orEmpty()
    }

    /** Reports whether system Location allows BLE scan results on Android 11 and earlier. */
    @Suppress("DEPRECATION")
    private fun locationAvailableForScan(): Boolean = when {
        Build.VERSION.SDK_INT >= 31 -> true
        Build.VERSION.SDK_INT >= 28 ->
            context.getSystemService(LocationManager::class.java)?.isLocationEnabled == true
        else -> Settings.Secure.getInt(
            context.contentResolver, Settings.Secure.LOCATION_MODE, Settings.Secure.LOCATION_MODE_OFF
        ) != Settings.Secure.LOCATION_MODE_OFF
    }

    /**
     * Starts a 15-second scan filtered to the BattMon service.
     *
     * A runtime permission prompt can defer the scan until [permissionResult].
     */
    private fun scan() {
        if (closed || connection != null || pendingRetry != null || activeScan != null || permissionPending) return
        // Only request the discovery permissions Android has yet to grant.
        val missing = requiredPermissions().filterNot(::granted)
        if (missing.isNotEmpty()) {
            permissionPending = true
            activity?.requestPermissions(missing.toTypedArray(), PERMISSION_REQUEST)
            return
        }
        // Android exposes a BLE scanner while Bluetooth is available and enabled.
        val availableScanner = manager?.adapter?.bluetoothLeScanner
        if (availableScanner == null) {
            fail(BLUETOOTH_OFF)
            return
        }
        if (!locationAvailableForScan()) {
            fail("Turn on Location in Android Settings, then tap Find BattMon again.")
            return
        }
        discovered.clear()
        // Unique callback per scan lets the main thread discard delayed results from earlier scans.
        val callback = object : ScanCallback() {
            /** [result] carries the matching advertisement. [callbackType] identifies the scan event. */
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                handler.post {
                    if (activeScan !== this) return@post
                    // Peer to connect to if the user selects this scan result.
                    val device = result.device
                    // Use the advertised name or derive a label from the address.
                    val name = result.scanRecord?.deviceName ?: monitorName(device.address)
                    discovered[device.address] = device
                    emit("device", "address" to device.address, "name" to name)
                }
            }

            /** [errorCode] is Android's scanner failure reason for this attempt. */
            override fun onScanFailed(errorCode: Int) {
                handler.post {
                    if (activeScan === this) fail("Bluetooth scan failed (code $errorCode). Try again.")
                }
            }
        }
        activeScan = callback
        scanner = availableScanner
        status("scanning")
        // Limit nearby results to advertisements carrying the BattMon service UUID.
        val filters = listOf(ScanFilter.Builder().setServiceUuid(ParcelUuid(SERVICE)).build())
        try {
            // Prioritize fast discovery while the user is actively looking for a monitor.
            val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
            availableScanner.startScan(filters, settings, callback)
            handler.postDelayed(scanTimeout, 15000)
        } catch (_: SecurityException) {
            // Permission was lost between validation and scanner startup.
            fail("Bluetooth permission is required to find BattMon.")
        } catch (_: IllegalStateException) {
            // The adapter became unavailable before discovery started.
            fail(BLUETOOTH_OFF)
        }
    }

    /** Invalidates the scan before calling Android, so queued callbacks cannot publish results. */
    private fun stopScan() {
        handler.removeCallbacks(scanTimeout)
        // Scanner that started this discovery session.
        val currentScanner = scanner
        // Android needs the original callback instance to stop this scan.
        val callback = activeScan
        scanner = null
        activeScan = null
        if (currentScanner != null && callback != null) {
            try {
                currentScanner.stopScan(callback)
            } catch (_: SecurityException) {
                // Permission may have been revoked while scanning.
            } catch (_: IllegalStateException) {
                // Bluetooth may have been turned off while scanning.
            }
        }
    }

    /**
     * Stops discovery and opens one direct GATT connection to a paired or discovered monitor.
     *
     * @param address address received in a `paired` or `device` event
     */
    private fun connect(address: String?) {
        if (closed || connection != null || pendingRetry != null || permissionPending) return
        if (address == null) return fail("Select a BattMon first.")
        stopScan()
        if (Build.VERSION.SDK_INT >= 31 && !canConnect()) {
            permissionPending = true
            pendingAddress = address
            activity?.requestPermissions(arrayOf(Manifest.permission.BLUETOOTH_CONNECT), PERMISSION_REQUEST)
            return
        }
        // Currently bonded BattMon peers, indexed by address for direct reconnection.
        val paired = refreshPaired()
        if (manager?.adapter?.isEnabled != true) return fail(BLUETOOTH_OFF)
        // Selected peer from the live bond list or the most recent nearby scan.
        val device = paired[address] ?: discovered[address] ?: return fail("Scan for BattMon first.")
        openConnection(device, ConnectionAttempt())
    }

    private fun openConnection(device: BluetoothDevice, attempt: ConnectionAttempt) {
        try {
            // Current bond status, rechecked in case the user forgot the device during the delay.
            val bonded = device.bondState == BluetoothDevice.BOND_BONDED
            if (!attempt.initial && !bonded) return fail("BattMon is no longer paired. Scan to pair again.")
            bondedAttempt = attempt.takeIf { bonded }
            status("connecting")
            connection = device.connectGatt(context, false, gattCallbacks, BluetoothDevice.TRANSPORT_LE)
            if (connection == null) return fail("Could not start the Bluetooth connection.")
            if (attempt.initial) handler.postDelayed(connectionTimeout, ConnectionAttempt.timeoutMs(bonded))
            startMonitoring()
        } catch (_: SecurityException) {
            // Android denied access to the device or connection.
            fail("Bluetooth permission is required to connect.")
        } catch (_: IllegalStateException) {
            // The adapter shut down during connection setup.
            fail(BLUETOOTH_OFF)
        }
    }

    /** Only a failed direct connection can mean the Feather is still asleep. */
    private fun retryInitialConnection(gatt: BluetoothGatt, result: Int, disconnected: Boolean = false): Boolean {
        if (report != null) return false
        val attempt = bondedAttempt ?: return false
        val next = when {
            disconnected && !linkEstablished -> attempt.afterLinkFailure(result)
            result == ConnectionAttempt.GATT_ERROR -> attempt.afterGattError()
            else -> null
        } ?: return false
        reconnect(gatt, next)
        return true
    }

    private fun reconnect(gatt: BluetoothGatt, next: ConnectionAttempt) {
        // Preserve the peer while discarding its failed GATT session.
        val device = gatt.device
        // Keep the original deadline and the monitoring service across the retry gap.
        releaseGatt()
        // Cancellable reconnect task scheduled one second after closing the first client.
        val retry = Runnable {
            pendingRetry = null
            if (!closed && connection == null) openConnection(device, next)
        }
        pendingRetry = retry
        handler.postDelayed(retry, 1000)
    }

    private fun disconnectForRefresh(gatt: BluetoothGatt): Boolean {
        val next = bondedAttempt?.afterRefresh() ?: return false
        // Android has no public per-device cache reset. Keep this link if
        // the optional method is unavailable.
        val refresh = try {
            BluetoothGatt::class.java.getMethod("refresh")
        } catch (_: NoSuchMethodException) {
            return false
        } catch (_: SecurityException) {
            return false
        }
        // Closing a live client can race the next connect and terminate it
        // with status 22. Refresh the disconnected client before closing it.
        val task = Runnable {
            try {
                refresh.invoke(gatt)
            } catch (_: ReflectiveOperationException) {
                // Reconnect with the available services even if the reset failed.
            } catch (_: SecurityException) {
                // Android may restrict access to refresh().
            }
            reconnect(gatt, next)
        }
        pendingRefresh = task
        gatt.disconnect()
        handler.postDelayed(task, 5000) // Fallback for a missing disconnect callback.
        return true
    }

    /** End the entire connection request, including any delay between attempts. */
    private fun closeConnection() {
        handler.removeCallbacks(connectionTimeout)
        MonitoringService.stop(context, this)
        if (activity == null && !closed) {
            closed = true
            context.unregisterReceiver(bondReceiver)
        }
        releaseGatt()
    }

    private fun releaseGatt() {
        restartExpected = false
        // Remove the exact retry task (`it`) so a manual disconnect cannot reopen the link.
        pendingRetry?.let { handler.removeCallbacks(it) }
        pendingRetry = null
        pendingRefresh?.let { handler.removeCallbacks(it) }
        pendingRefresh = null
        bondedAttempt = null
        linkEstablished = false
        permissionPending = false
        pendingAddress = null
        waitingForBond = false
        report = null
        lastReport = null
        phoneList = null
        alerts = null
        nameCharacteristic = null
        serviceProbe = null
        nameDue = false
        nameReadable = false
        syncAction = SyncAction.IDLE
        inbox = null
        alertsDue = false
        deferredSettings = null
        handler.removeCallbacks(syncTimeout)
        // Save the old client for cleanup after invalidating its queued callbacks.
        val gatt = connection
        connection = null
        negotiatedMtu = null
        finishSettings(SettingsState.NOT_READY)?.error(
            "disconnected", "BattMon disconnected. Reconnect and check the saved settings.", null
        )
        try {
            gatt?.close()
        } catch (_: SecurityException) {
            // Permission may have been revoked while connected.
        }
    }

    /**
     * Discovers the service after connecting, establishes a bond if needed, then enables
     * notifications and requests the current report.
     */
    private val gattCallbacks = object : BluetoothGattCallback() {
        /** [gatt] reports the Android connection [state] and GATT status code [result]. */
        override fun onConnectionStateChange(gatt: BluetoothGatt, result: Int, state: Int) {
            withConnection(gatt) {
                if (state == BluetoothProfile.STATE_DISCONNECTED) {
                    if (restartExpected) {
                        reconnect(gatt, ConnectionAttempt())
                        return@withConnection
                    }
                    pendingRefresh?.let {
                        // On the Galaxy S9+ this callback precedes the actual
                        // link teardown by about a second. Let it settle first.
                        handler.removeCallbacks(it)
                        handler.postDelayed(it, 2000)
                        return@withConnection
                    }
                }
                if (retryInitialConnection(gatt, result, state == BluetoothProfile.STATE_DISCONNECTED)) {
                    return@withConnection
                }
                when {
                    result != BluetoothGatt.GATT_SUCCESS -> fail("Bluetooth connection ended (code $result).")
                    state == BluetoothProfile.STATE_DISCONNECTED -> {
                        closeConnection()
                        status("idle")
                    }
                    state == BluetoothProfile.STATE_CONNECTED -> {
                        linkEstablished = true
                        if (!gatt.requestMtu(247) && !gatt.discoverServices()) {
                            fail("Could not discover the BattMon service.")
                        }
                    }
                    else -> Unit
                }
            }
        }

        // The Feather accepts only a single acknowledged write for a settings change.
        override fun onMtuChanged(gatt: BluetoothGatt, mtu: Int, status: Int) {
            withConnection(gatt) {
                if (status == BluetoothGatt.GATT_SUCCESS) negotiatedMtu = mtu
                if (report == null && !gatt.discoverServices()) fail("Could not discover the BattMon service.")
            }
        }

        /** [result] is the discovery status for the services now available on [gatt]. */
        override fun onServicesDiscovered(gatt: BluetoothGatt, result: Int) {
            withConnection(gatt) {
                if (retryInitialConnection(gatt, result)) return@withConnection
                val service = gatt.getService(SERVICE)
                report = service?.getCharacteristic(REPORT)
                nameCharacteristic = service?.getCharacteristic(NAME)
                alerts = service?.getCharacteristic(ALERTS)
                serviceProbe = MonitorServices(
                    nameCharacteristic != null, alerts != null, service?.getCharacteristic(PHONES) != null
                ).takeIf { it.needsProbe(bondedAttempt) && service?.getCharacteristic(SETTINGS) != null }
                if (alerts != null) {
                    val address = gatt.device.address
                    fun key(warning: Warning) = "received:$address:${warning.kind}"
                    // The ACK can be sent only after receipt survives a process restart.
                    inbox = AlertInbox(
                        { warning -> monitors.getLong(key(warning), 0L) },
                        { warning, id -> monitors.edit().putLong(key(warning), id).commit() }
                    )
                }
                emit("alertSupport", "enabled" to (alerts != null))
                if (result != BluetoothGatt.GATT_SUCCESS || report == null) {
                    fail("BattMon’s readings service was not found.")
                } else if (gatt.device.bondState == BluetoothDevice.BOND_BONDED) {
                    subscribe(gatt)
                } else {
                    waitingForBond = true
                    status("pairing")
                    if (gatt.device.bondState != BluetoothDevice.BOND_BONDING && !gatt.device.createBond()) {
                        fail("Could not start pairing. Open pairing on the Feather and try again.")
                    }
                }
            }
        }

        /** [result] is the write status of [descriptor] on [gatt]. Only the report CCCD starts a read. */
        override fun onDescriptorWrite(gatt: BluetoothGatt, descriptor: BluetoothGattDescriptor, result: Int) {
            withConnection(gatt) {
                // Initial reading source once the Feather has accepted the subscription.
                val characteristic = report ?: return@withConnection
                if (descriptor.uuid != CCCD || descriptor.characteristic.uuid != REPORT) return@withConnection
                if (result != BluetoothGatt.GATT_SUCCESS) {
                    fail("Could not subscribe to BattMon readings (code $result).")
                    return@withConnection
                }
                // The Feather authorizes settings reads only after subscription.
                // Keep the UI in connection setup until this optional read finishes.
                val settings = gatt.getService(SERVICE)?.getCharacteristic(SETTINGS)
                if (serviceProbe != null && settings != null && gatt.readCharacteristic(settings)) {
                    return@withConnection
                }
                serviceProbe = null
                if (!gatt.readCharacteristic(characteristic)) fail("Could not read BattMon.")
            }
        }

        /** Android 13+ supplies the [value] bytes and [result] code for [characteristic] on [gatt]. */
        override fun onCharacteristicRead(
            gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray, result: Int
        ) = receiveRead(gatt, characteristic, value, result)

        /** Older Android versions put the bytes on [characteristic] alongside [gatt]'s [result] code. */
        @Suppress("DEPRECATION", "OVERRIDE_DEPRECATION")
        override fun onCharacteristicRead(
            gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, result: Int
        ) = receiveRead(gatt, characteristic, characteristic.value, result)

        /** A successful [result] for the settings [characteristic] starts readback on [gatt]. */
        override fun onCharacteristicWrite(
            gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, result: Int
        ) {
            withConnection(gatt) {
                if (characteristic.uuid == ALERTS) {
                    // A failed ACK leaves the IDs pending. The next report fetches them again.
                    if (syncAction == SyncAction.ACK_ALERTS) finishSync()
                    return@withConnection
                }
                if (characteristic.uuid == FIRMWARE) {
                    if (!firmwareOp || settingsState != SettingsState.WRITING) return@withConnection
                    restartExpected = finishingFirmware && result == BluetoothGatt.GATT_SUCCESS
                    val reply = finishSettings() ?: return@withConnection
                    if (result == BluetoothGatt.GATT_SUCCESS) reply.success(null)
                    else reply.error("firmware_write", "Update refused (code $result). Check pairing mode and other transfers.", null)
                    return@withConnection
                }
                val naming = renameTarget != null
                val expected = if (managingPhones) PHONES else if (naming) NAME else SETTINGS
                if (characteristic.uuid != expected ||
                    settingsState != SettingsState.WRITING) {
                    return@withConnection
                }
                if (result != BluetoothGatt.GATT_SUCCESS) {
                    val reply = finishSettings() ?: return@withConnection
                    when {
                        expected == PHONES -> {
                            phoneList = null
                            val message = when (result) {
                                0x9f -> "The paired phones changed. Refresh before removing a phone."
                                0x84 -> "BattMon is busy. Wait for pairing or removal to finish, then refresh."
                                else -> "Could not verify removal. Refresh the phone list (code $result)."
                            }
                            reply.error(if (result == 0x9f) "phones_stale" else "phones_write", message, null)
                        }
                        expected == SETTINGS && result == 0x9c -> reply.error(
                            "settings_stale",
                            "Battery settings changed on BattMon. Reload the latest settings before saving.", null
                        )
                        !naming && result == 0x9d -> reply.error(
                            "initialization_rejected",
                            "Could not use rested voltage. Check that current is idle and the " +
                                "voltage is within the selected battery’s range.", null
                        )
                        !naming && result == 0x9e -> reply.error(
                            "initialization_rejected",
                            "Enable automatic full-charge detection or choose another starting charge.", null
                        )
                        else -> {
                            val field = if (naming) "Monitor name" else "Settings"
                            reply.error("settings_write", "$field write failed (code $result).", null)
                        }
                    }
                } else {
                    settingsState = SettingsState.VERIFYING
                    startSettingsOperation(gatt, characteristic, null)
                }
            }
        }

        /** Android 13+ delivers the new [value] for the notifying [characteristic] on [gatt]. */
        override fun onCharacteristicChanged(
            gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray
        ) = receiveUpdate(gatt, characteristic, value)

        /** Older Android versions update [characteristic] with the notification bytes from [gatt]. */
        @Suppress("DEPRECATION", "OVERRIDE_DEPRECATION")
        override fun onCharacteristicChanged(gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic) =
            receiveUpdate(gatt, characteristic, characteristic.value)
    }

    /**
     * Runs a GATT callback on the main thread if it still belongs to the active connection.
     *
     * @param gatt client that produced the callback
     * @param action operation to perform for that client
     */
    private fun withConnection(gatt: BluetoothGatt, action: () -> Unit) {
        handler.post {
            if (gatt !== connection) return@post
            try {
                action()
            } catch (_: SecurityException) {
                // Android revoked Bluetooth access while this callback was queued.
                fail("Bluetooth permission is required to read BattMon.")
            }
        }
    }

    @Suppress("DEPRECATION")
    private fun write(
        gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, bytes: ByteArray
    ): Boolean {
        val type = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
        return if (Build.VERSION.SDK_INT >= 33) {
            gatt.writeCharacteristic(characteristic, bytes, type) == BluetoothStatusCodes.SUCCESS
        } else {
            characteristic.writeType = type
            characteristic.value = bytes
            gatt.writeCharacteristic(characteristic)
        }
    }

    private fun showReport(reading: ByteArray) {
        lastReport = reading
        lastReportAt = SystemClock.elapsedRealtime()
        emit("report", "value" to reading)
        // Refresh the shared name before delivering any warnings for this report.
        nameDue = nameCharacteristic != null
        alertsDue = alerts != null
        drainSync()
    }

    /** A report notification is also a hint to read this phone's pending alerts. */
    private fun requestAlerts() {
        if (alerts == null || lastReport == null) return
        alertsDue = true
        drainSync()
    }

    private fun drainSync() {
        if (syncAction != SyncAction.IDLE ||
            (settingsState != SettingsState.READY && settingsState != SettingsState.TIMED_OUT)) return
        val gatt = connection ?: return
        while (nameDue || alertsDue) {
            val naming = nameDue
            val characteristic = if (naming) nameCharacteristic else alerts
            if (naming) nameDue = false else alertsDue = false
            val started = try {
                characteristic != null && gatt.readCharacteristic(characteristic)
            } catch (_: SecurityException) {
                false
            }
            if (started) {
                syncAction = if (naming) SyncAction.READ_NAME else SyncAction.READ_ALERTS
                handler.postDelayed(syncTimeout, 10000)
                return
            }
            if (naming && !nameReadable) emit("nameSupport", "enabled" to false)
        }
    }

    private fun receiveName(gatt: BluetoothGatt, bytes: ByteArray?, result: Int) {
        val sync = syncAction == SyncAction.READ_NAME
        val requested = renameTarget
        if (!sync && (requested == null || settingsState != SettingsState.VERIFYING)) return
        val actual = if (result == BluetoothGatt.GATT_SUCCESS) MonitorNamePacket.decode(bytes) else null
        if (actual != null) {
            rememberName(gatt.device, actual)
            if (!nameReadable) {
                nameReadable = true
                emit("nameSupport", "enabled" to true)
            }
        } else if (!nameReadable) {
            emit("nameSupport", "enabled" to false)
        }
        if (sync) {
            finishSync()
        } else {
            val reply = finishSettings() ?: return
            if (requested == actual) reply.success(null)
            else reply.error("name_readback", "Could not verify the saved name. Check the monitor and retry.", null)
        }
    }

    private fun receiveAlerts(gatt: BluetoothGatt, bytes: ByteArray?, result: Int) {
        val packet = AlertPacket.decode(bytes)
        val characteristic = alerts
        if (result != BluetoothGatt.GATT_SUCCESS || packet == null || characteristic == null) {
            finishSync()
            return
        }
        val address = gatt.device.address
        val ack = inbox?.receive(packet) { warning, id, active, missed ->
            val notified = MonitoringService.postWarning(
                context, address, nickname(address) ?: monitorName(address), warning, active, missed
            )
            if (!notified && (!visible || sink == null)) return@receive false
            emit("alert", "kind" to warning.kind, "address" to address, "id" to id,
                "active" to active, "missed" to missed)
            true
        }
        // withConnection handles permission revocation by closing this session. A refused
        // write is harmless here: the next report reads and acknowledges the same IDs.
        val started = try {
            ack != null && write(gatt, characteristic, ack)
        } catch (_: IllegalStateException) {
            false
        } catch (_: IllegalArgumentException) {
            false
        }
        if (started) syncAction = SyncAction.ACK_ALERTS else finishSync()
    }

    private fun finishSync() {
        handler.removeCallbacks(syncTimeout)
        syncAction = SyncAction.IDLE
        val settings = deferredSettings
        deferredSettings = null
        if (settings != null) settings() else drainSync()
    }

    /**
     * Serializes settings with connection setup and any pending write or readback.
     *
     * @param reply Flutter result to complete with the saved settings or a connection error
     * @param bytes versioned settings packet to write, null for a read
     * @param rename expected name for a write to the optional shared name characteristic
     */
    private fun requestSettings(
        reply: MethodChannel.Result, bytes: ByteArray?, rename: String? = null,
        phones: Boolean = false, remove: String? = null, firmware: Boolean = false
    ) {
        // Client that must finish both operations of a write and its readback.
        val gatt = connection
        if (gatt == null || settingsState == SettingsState.NOT_READY) {
            return reply.error("disconnected", "Connect to BattMon before opening settings.", null)
        }
        if (settingsState == SettingsState.TIMED_OUT) {
            return reply.error("settings_timeout", "Reconnect to BattMon before trying settings again.", null)
        }
        if (settingsState != SettingsState.READY) {
            return reply.error("settings_busy", "Another settings request is in progress.", null)
        }
        if (bytes != null && negotiatedMtu?.let { bytes.size + 3 > it } == true) {
            return reply.error("settings_mtu", "Bluetooth packet size is too small. Reconnect and try again.", null)
        }
        // Optional settings endpoint, absent on firmware that only publishes reports.
        val characteristic = if (firmware) {
            gatt.getService(SERVICE)?.getCharacteristic(FIRMWARE) ?: return reply.error(
                "firmware_unsupported", "No update service. Install OTA firmware by USB first. If already installed, refresh the Bluetooth pairing.", null
            )
        } else if (phones) {
            gatt.getService(SERVICE)?.getCharacteristic(PHONES) ?: return reply.error(
                "phones_unsupported", "Phone management is unavailable. Check the Feather firmware and reconnect.", null
            )
        } else if (rename != null) {
            nameCharacteristic?.takeIf { nameReadable } ?: return reply.error(
                "name_unsupported", "Reconnect to a monitor that supports shared names.", null
            )
        } else {
            gatt.getService(SERVICE)?.getCharacteristic(SETTINGS) ?: return reply.error(
                "settings_unsupported",
                "Battery settings are unavailable. Check that the Feather firmware supports settings. " +
                    "If you just updated it, forget this monitor in Bluetooth settings and pair it again.", null
            )
        }
        renameTarget = rename
        firmwareOp = firmware
        finishingFirmware = firmware && bytes?.size == 1 && bytes[0].toInt() == 3
        managingPhones = phones
        removalTarget = remove
        settingsReply = reply
        settingsState = if (bytes == null) SettingsState.READING else SettingsState.WRITING
        handler.postDelayed(settingsTimeout, 15000)
        if (syncAction == SyncAction.IDLE) startSettingsOperation(gatt, characteristic, bytes)
        else deferredSettings = { startSettingsOperation(gatt, characteristic, bytes) }
    }

    /**
     * Sends a write with response, or starts a read for either settings command.
     *
     * @param gatt client handling the pending Flutter request
     * @param characteristic settings endpoint on that client
     * @param bytes outgoing packet, null for an initial or confirmation read
     */
    private fun startSettingsOperation(
        gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, bytes: ByteArray?
    ) {
        // True once Android has accepted the operation and a GATT callback is expected.
        val started = try {
            if (bytes == null) gatt.readCharacteristic(characteristic)
            else write(gatt, characteristic, bytes)
        } catch (_: SecurityException) {
            // Permission was lost before Android accepted the operation.
            finishSettings()?.error("permission", "Bluetooth permission is required for settings.", null)
            return
        } catch (_: IllegalStateException) {
            // GATT was unavailable during startup.
            false
        } catch (_: IllegalArgumentException) {
            // Android rejected the characteristic or write arguments.
            false
        }
        if (!started) {
            // A failed confirmation read may follow a successful save on the Feather.
            val message = if (managingPhones) {
                "Could not verify paired phones. Refresh the list before retrying."
            } else if (renameTarget != null) {
                "Could not update the monitor name. Reconnect to check the saved name."
            } else when (settingsState) {
                SettingsState.VERIFYING -> "Could not confirm the saved settings. Read them again."
                SettingsState.WRITING -> "Could not start the settings write."
                else -> "Could not start the settings read."
            }
            finishSettings()?.error("settings_io", message, null)
        }
    }

    /** Enter [next] (normally READY) and detach the reply so each method completes at most once. */
    private fun finishSettings(next: SettingsState = SettingsState.READY): MethodChannel.Result? {
        handler.removeCallbacks(settingsTimeout)
        firmwareOp = false
        finishingFirmware = false
        settingsState = next
        renameTarget = null
        managingPhones = false
        removalTarget = null
        deferredSettings = null
        if (next != SettingsState.NOT_READY) drainSync()
        // Pending Flutter result, null if the request has already completed.
        val reply = settingsReply
        settingsReply = null
        return reply
    }

    /**
     * Routes settings responses to their method call and initial reports to the event stream.
     *
     * @param gatt client that completed the read
     * @param characteristic GATT characteristic that was read
     * @param value bytes returned by the platform
     * @param result Android GATT result code
     */
    private fun receiveRead(
        gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray?, result: Int
    ) {
        // Snapshot the settings or report bytes before Android can reuse the characteristic.
        val reading = value?.copyOf()
        withConnection(gatt) {
            if (characteristic.uuid == FIRMWARE) {
                if (!firmwareOp || settingsState != SettingsState.READING) return@withConnection
                val reply = finishSettings() ?: return@withConnection
                if (result == BluetoothGatt.GATT_SUCCESS && reading?.size == 9) {
                    reply.success(reading + byteArrayOf(minOf(244, (negotiatedMtu ?: 23) - 3).toByte()))
                } else reply.error("firmware_read", "Could not read installed firmware. Reconnect and retry.", null)
                return@withConnection
            }
            val probe = serviceProbe
            if (characteristic.uuid == SETTINGS && probe != null && settingsState == SettingsState.NOT_READY) {
                serviceProbe = null
                if (result == BluetoothGatt.GATT_SUCCESS && probe.missingFromCache(reading) &&
                    disconnectForRefresh(gatt)) return@withConnection
                if (report?.let { gatt.readCharacteristic(it) } != true) fail("Could not read BattMon.")
                return@withConnection
            }
            if (characteristic.uuid == ALERTS) {
                if (syncAction == SyncAction.READ_ALERTS) receiveAlerts(gatt, reading, result)
                return@withConnection
            }
            if (characteristic.uuid == NAME) {
                receiveName(gatt, reading, result)
                return@withConnection
            }
            if (characteristic.uuid == PHONES) {
                if (!managingPhones || (settingsState != SettingsState.READING &&
                    settingsState != SettingsState.VERIFYING)) return@withConnection
                val target = removalTarget
                val previous = phoneList
                val reply = finishSettings() ?: return@withConnection
                val list = if (result == BluetoothGatt.GATT_SUCCESS) PairedPhones.decode(reading) else null
                if (list == null || (target != null && (previous == null || !list.confirms(previous, target)))) {
                    phoneList = null
                    reply.error("phones_read", "Could not verify paired phones. Refresh the list.", null)
                } else {
                    phoneList = list
                    reply.success(list.result())
                }
                return@withConnection
            }
            if (characteristic.uuid == SETTINGS && !managingPhones && renameTarget == null) {
                // Distinguish a confirmation read from opening the settings form.
                val verifying = settingsState == SettingsState.VERIFYING
                if (!verifying && settingsState != SettingsState.READING) return@withConnection
                // Only the caller waiting on this read may receive its bytes.
                val reply = finishSettings() ?: return@withConnection
                if (result == BluetoothGatt.GATT_SUCCESS && reading != null) {
                    reply.success(reading)
                } else {
                    // Describe which stage failed without implying a previous write was lost.
                    val action = if (verifying) "confirm saved settings" else "read settings"
                    reply.error("settings_read", "Could not $action (code $result).", null)
                }
                return@withConnection
            }
            if (characteristic.uuid != REPORT) return@withConnection
            if (result != BluetoothGatt.GATT_SUCCESS || reading == null) {
                fail("Could not read BattMon (code $result).")
            } else {
                handler.removeCallbacks(connectionTimeout)
                if (settingsState == SettingsState.NOT_READY) settingsState = SettingsState.READY
                emit("status", "value" to "connected", "address" to gatt.device.address)
                if (nameCharacteristic == null) {
                    // A missing characteristic is not a confirmed reset of the shared name.
                    emit("nameSupport", "enabled" to false)
                }
                showReport(reading)
                refreshPaired(gatt.device)
                requestNotifications()
            }
        }
    }

    /**
     * Copies notification bytes before the asynchronous handoff to Flutter.
     *
     * @param gatt client that received the notification
     * @param characteristic GATT characteristic that changed
     * @param value bytes supplied with the notification
     */
    private fun receiveUpdate(gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray?) {
        // Stable report bytes for the main thread, null if no value accompanied the notification.
        val reading = value?.copyOf()
        withConnection(gatt) {
            if (characteristic.uuid == REPORT && reading != null && lastReport != null) showReport(reading)
        }
    }

    /**
     * Enables local report notifications and writes the server's CCCD.
     *
     * The descriptor callback starts the optional service check or the first report read.
     *
     * @param gatt active GATT client with the report characteristic discovered
     */
    @Suppress("DEPRECATION")
    private fun subscribe(gatt: BluetoothGatt) {
        waitingForBond = false
        // Discovered report characteristic for this connection.
        val characteristic = report ?: return
        // Remote descriptor that enables report notifications on the Feather.
        val descriptor = characteristic.getDescriptor(CCCD)
        if (descriptor == null || !gatt.setCharacteristicNotification(characteristic, true)) {
            return fail("BattMon notifications are unavailable.")
        }
        // Standard two-byte CCCD value requesting notifications.
        val enabled = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
        // True when Android queued the descriptor write. Its callback confirms subscription.
        val started = if (Build.VERSION.SDK_INT >= 33) {
            gatt.writeDescriptor(descriptor, enabled) == BluetoothStatusCodes.SUCCESS
        } else {
            descriptor.value = enabled
            gatt.writeDescriptor(descriptor)
        }
        if (!started) fail("Could not enable BattMon notifications.")
    }

    /** Send the current scan or connection state [value] to Flutter. */
    private fun status(value: String) = emit("status", "value" to value)

    /** Release discovery and connection resources, then display [message] in Flutter. */
    private fun fail(message: String) {
        stopScan()
        closeConnection()
        status("idle")
        emit("error", "value" to message)
    }

    /** Send event kind [type] with its named payload [fields] to the current Flutter subscriber. */
    private fun emit(type: String, vararg fields: Pair<String, Any?>) {
        sink?.success(mapOf("type" to type, *fields))
    }
}
