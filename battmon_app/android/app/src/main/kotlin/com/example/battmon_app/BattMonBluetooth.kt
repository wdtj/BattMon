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
 * @param activity activity that hosts the channels and handles runtime permission prompts
 * @param messenger Flutter engine messenger used to register the channels
 */
@SuppressLint("MissingPermission")
internal class BattMonBluetooth(private val activity: Activity, messenger: BinaryMessenger) :
    EventChannel.StreamHandler {
    private companion object {
        /** UUID of the Feather service used for scan filtering and GATT service discovery. */
        val SERVICE = UUID.fromString("6fc1c0a0-38de-4be4-bc17-c459c77d9960")

        /** UUID of the read-and-notify characteristic that carries a BattMon report. */
        val REPORT = UUID.fromString("6fc1c0a1-38de-4be4-bc17-c459c77d9960")

        val SETTINGS = UUID.fromString("6fc1c0a2-38de-4be4-bc17-c459c77d9960")
        const val SETTINGS_SIZE = 10

        val MONITOR_NAME = Regex("BattMon-[0-9A-Fa-f]{4}")
        const val GATT_ERROR = 133

        /** Standard Client Characteristic Configuration Descriptor UUID for report subscriptions. */
        val CCCD = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

        /** Activity request code used to match the discovery permission prompt with its result. */
        const val PERMISSION_REQUEST = 501

        /** User guidance when Bluetooth is unavailable or disabled before discovery starts. */
        const val BLUETOOTH_OFF = "Turn on Bluetooth to find BattMon."
    }

    private val methods = MethodChannel(messenger, "battmon/bluetooth")
    private val events = EventChannel(messenger, "battmon/bluetooth/events")
    private val handler = Handler(Looper.getMainLooper())
    private val manager = activity.getSystemService(BluetoothManager::class.java)
    private val monitors = activity.getSharedPreferences("battmon_monitors", Context.MODE_PRIVATE)
    private val discovered = mutableMapOf<String, BluetoothDevice>()
    private var sink: EventChannel.EventSink? = null
    private var scanner: BluetoothLeScanner? = null
    private var activeScan: ScanCallback? = null
    private var connection: BluetoothGatt? = null
    private var mayRetryConnection = false
    private var pendingRetry: Runnable? = null
    private var report: BluetoothGattCharacteristic? = null
    private var waitingForBond = false
    private var permissionPending = false
    private var pendingAddress: String? = null
    private var closed = false

    /** Only the initial report read makes the GATT client available for settings. */
    private enum class SettingsState { NOT_READY, READY, READING, WRITING, VERIFYING, TIMED_OUT }
    private var settingsState = SettingsState.NOT_READY
    private var settingsReply: MethodChannel.Result? = null
    private val settingsTimeout = Runnable {
        // Android does not identify individual requests in callbacks. A late response must
        // never complete a newer request. Keep receiving reports until the user reconnects.
        val reply = finishSettings(SettingsState.TIMED_OUT)
        reply?.error("settings_timeout", "Settings timed out. Reconnect and check the saved values.", null)
    }

    /** Stable callback instance so [stopScan] can remove a pending scan timeout. */
    private val scanTimeout = Runnable {
        stopScan()
        status("idle")
    }
    /** Bounds connection setup through the initial report and can be canceled by exact instance. */
    private val connectionTimeout = Runnable {
        fail("Connection timed out. Hold D2 on the Feather for three seconds to open pairing, then try again.")
    }

    /** Updates saved monitors independently of any active GATT session or scan. */
    private val bondReceiver = object : BroadcastReceiver() {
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
            val gatt = connection ?: return
            if (!waitingForBond || intent.action != BluetoothDevice.ACTION_BOND_STATE_CHANGED) return
            val device = intent.getParcelableExtra<BluetoothDevice>(BluetoothDevice.EXTRA_DEVICE)
            if (device != gatt.device) return
            when (intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.BOND_NONE)) {
                BluetoothDevice.BOND_BONDED -> withConnection(gatt) { subscribe(gatt) }
                BluetoothDevice.BOND_NONE -> fail("Pairing ended. Open pairing on the Feather and try again.")
            }
        }
    }

    init {
        val filter = IntentFilter(BluetoothDevice.ACTION_BOND_STATE_CHANGED).apply {
            addAction(BluetoothAdapter.ACTION_STATE_CHANGED)
        }
        if (Build.VERSION.SDK_INT >= 33) {
            activity.registerReceiver(bondReceiver, filter, Context.RECEIVER_EXPORTED)
        } else {
            activity.registerReceiver(bondReceiver, filter)
        }
        events.setStreamHandler(this)
        methods.setMethodCallHandler { call, result ->
            when (call.method) {
                "refreshPaired" -> refreshPaired()
                "scan" -> scan()
                "connect" -> connect(call.argument<String>("address"))
                "readSettings" -> return@setMethodCallHandler requestSettings(result, null)
                "writeSettings" -> {
                    val bytes = call.arguments as? ByteArray
                    if (bytes == null || bytes.size != SETTINGS_SIZE) {
                        result.error("invalid_settings", "Expected a $SETTINGS_SIZE-byte settings packet.", null)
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
        refreshPaired()
    }

    /**
     * Stops discovery and closes the connection when Flutter releases the event stream.
     *
     * @param arguments optional EventChannel cancellation arguments
     */
    override fun onCancel(arguments: Any?) {
        sink = null
        stopScan()
        closeConnection()
    }

    /** Tears down the bridge, including its broadcast receiver and Flutter channel handlers. */
    fun close() {
        closed = true
        onCancel(null)
        activity.unregisterReceiver(bondReceiver)
        methods.setMethodCallHandler(null)
        events.setStreamHandler(null)
    }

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
        if (closed || requestCode != PERMISSION_REQUEST || !permissionPending) return
        permissionPending = false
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

    private fun granted(permission: String) =
        activity.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED

    private fun canConnect() = Build.VERSION.SDK_INT < 31 || granted(Manifest.permission.BLUETOOTH_CONNECT)

    private fun monitorName(address: String) = "BattMon-${address.takeLast(5).replace(":", "")}"

    /**
     * Trust Android's bond list when it is available. With Bluetooth disabled or permission
     * revoked Android can return an empty list, so retain the last snapshot for display only.
     * Only a successful authenticated report read identifies a monitor independently of its name.
     */
    private fun refreshPaired(authenticated: BluetoothDevice? = null): Map<String, BluetoothDevice> {
        val verified = monitors.getStringSet("verified", null).orEmpty().toMutableSet()
        authenticated?.let { verified.add(it.address) }
        val names = mutableMapOf<String, String>()
        val devices = try {
            val adapter = manager?.adapter
            if (canConnect() && adapter != null && adapter.isEnabled) {
                adapter.bondedDevices?.filter { device ->
                    val name = device.name?.takeIf(MONITOR_NAME::matches)
                    if (name != null || device.address in verified) {
                        names[device.address] = name ?: monitorName(device.address)
                        true
                    } else false
                }?.associateBy { it.address }?.takeIf { adapter.isEnabled }
            } else null
        } catch (_: SecurityException) {
            null
        } catch (_: IllegalStateException) {
            null
        }
        if (devices == null) {
            names.clear()
            for (address in monitors.getStringSet("paired", null).orEmpty()) {
                names[address] = monitorName(address)
            }
            authenticated?.let { names[it.address] = monitorName(it.address) }
        }
        val last = authenticated?.address ?: monitors.getString("lastAddress", null)
        val remembered = last?.takeIf { it in names }
        if (devices != null || authenticated != null) {
            monitors.edit()
                .putStringSet("paired", names.keys.toSet())
                .putStringSet("verified", verified.intersect(names.keys))
                .putString("lastAddress", remembered)
                .apply()
        }
        emit(
            "paired", "devices" to names, "lastAddress" to (remembered ?: names.keys.singleOrNull()),
            "bluetoothOn" to (devices != null)
        )
        return devices.orEmpty()
    }

    /** Reports whether system Location allows BLE scan results on Android 11 and earlier. */
    @Suppress("DEPRECATION")
    private fun locationAvailableForScan(): Boolean = when {
        Build.VERSION.SDK_INT >= 31 -> true
        Build.VERSION.SDK_INT >= 28 ->
            activity.getSystemService(LocationManager::class.java)?.isLocationEnabled == true
        else -> Settings.Secure.getInt(
            activity.contentResolver, Settings.Secure.LOCATION_MODE, Settings.Secure.LOCATION_MODE_OFF
        ) != Settings.Secure.LOCATION_MODE_OFF
    }

    /**
     * Starts a 15-second scan filtered to the BattMon service.
     *
     * A runtime permission prompt can defer the scan until [permissionResult].
     */
    private fun scan() {
        if (closed || connection != null || pendingRetry != null || activeScan != null || permissionPending) return
        val missing = requiredPermissions().filterNot(::granted)
        if (missing.isNotEmpty()) {
            permissionPending = true
            activity.requestPermissions(missing.toTypedArray(), PERMISSION_REQUEST)
            return
        }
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
        val callback = object : ScanCallback() {
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                handler.post {
                    if (activeScan !== this) return@post
                    val device = result.device
                    val name = result.scanRecord?.deviceName ?: monitorName(device.address)
                    discovered[device.address] = device
                    emit("device", "address" to device.address, "name" to name)
                }
            }

            override fun onScanFailed(errorCode: Int) {
                handler.post {
                    if (activeScan === this) fail("Bluetooth scan failed (code $errorCode). Try again.")
                }
            }
        }
        activeScan = callback
        scanner = availableScanner
        status("scanning")
        val filters = listOf(ScanFilter.Builder().setServiceUuid(ParcelUuid(SERVICE)).build())
        try {
            val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
            availableScanner.startScan(filters, settings, callback)
            handler.postDelayed(scanTimeout, 15000)
        } catch (_: SecurityException) {
            fail("Bluetooth permission is required to find BattMon.")
        } catch (_: IllegalStateException) {
            fail(BLUETOOTH_OFF)
        }
    }

    /** Invalidates the scan before calling Android, so queued callbacks cannot publish results. */
    private fun stopScan() {
        handler.removeCallbacks(scanTimeout)
        val currentScanner = scanner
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
            activity.requestPermissions(arrayOf(Manifest.permission.BLUETOOTH_CONNECT), PERMISSION_REQUEST)
            return
        }
        val paired = refreshPaired()
        if (manager?.adapter?.isEnabled != true) return fail(BLUETOOTH_OFF)
        val device = paired[address] ?: discovered[address] ?: return fail("Scan for BattMon first.")
        openConnection(device, retry = false)
    }

    private fun openConnection(device: BluetoothDevice, retry: Boolean) {
        try {
            val bonded = device.bondState == BluetoothDevice.BOND_BONDED
            if (retry && !bonded) return fail("BattMon is no longer paired. Scan to pair again.")
            mayRetryConnection = bonded && !retry
            status("connecting")
            connection = device.connectGatt(activity, false, gattCallbacks, BluetoothDevice.TRANSPORT_LE)
            if (connection == null) return fail("Could not start the Bluetooth connection.")
            handler.postDelayed(connectionTimeout, 60000)
        } catch (_: SecurityException) {
            fail("Bluetooth permission is required to connect.")
        } catch (_: IllegalStateException) {
            fail(BLUETOOTH_OFF)
        }
    }

    /** Retry one transient Android GATT 133 while establishing an existing bond's connection. */
    private fun retryInitialConnection(gatt: BluetoothGatt, result: Int): Boolean {
        if (!mayRetryConnection || result != GATT_ERROR) return false
        val device = gatt.device
        closeConnection()
        val retry = Runnable {
            pendingRetry = null
            if (!closed && connection == null) openConnection(device, retry = true)
        }
        pendingRetry = retry
        handler.postDelayed(retry, 1000)
        return true
    }

    /** Cancels the timeout and clears local state before releasing the GATT client. */
    private fun closeConnection() {
        handler.removeCallbacks(connectionTimeout)
        pendingRetry?.let { handler.removeCallbacks(it) }
        pendingRetry = null
        mayRetryConnection = false
        permissionPending = false
        pendingAddress = null
        waitingForBond = false
        report = null
        val gatt = connection
        connection = null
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
        override fun onConnectionStateChange(gatt: BluetoothGatt, result: Int, state: Int) {
            withConnection(gatt) {
                if (retryInitialConnection(gatt, result)) return@withConnection
                when {
                    result != BluetoothGatt.GATT_SUCCESS -> fail("Bluetooth connection ended (code $result).")
                    state == BluetoothProfile.STATE_DISCONNECTED -> {
                        closeConnection()
                        status("idle")
                    }
                    state == BluetoothProfile.STATE_CONNECTED && !gatt.discoverServices() ->
                        fail("Could not discover the BattMon service.")
                    else -> Unit
                }
            }
        }

        override fun onServicesDiscovered(gatt: BluetoothGatt, result: Int) {
            withConnection(gatt) {
                if (retryInitialConnection(gatt, result)) return@withConnection
                mayRetryConnection = false
                report = gatt.getService(SERVICE)?.getCharacteristic(REPORT)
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

        override fun onDescriptorWrite(gatt: BluetoothGatt, descriptor: BluetoothGattDescriptor, result: Int) {
            withConnection(gatt) {
                val characteristic = report ?: return@withConnection
                if (descriptor.uuid != CCCD || descriptor.characteristic.uuid != REPORT) return@withConnection
                if (result != BluetoothGatt.GATT_SUCCESS || !gatt.readCharacteristic(characteristic)) {
                    fail("Could not subscribe to BattMon readings (code $result).")
                }
            }
        }

        override fun onCharacteristicRead(
            gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray, result: Int
        ) = receiveRead(gatt, characteristic, value, result)

        @Suppress("DEPRECATION", "OVERRIDE_DEPRECATION")
        override fun onCharacteristicRead(
            gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, result: Int
        ) = receiveRead(gatt, characteristic, characteristic.value, result)

        override fun onCharacteristicWrite(
            gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, result: Int
        ) {
            withConnection(gatt) {
                if (characteristic.uuid != SETTINGS || settingsState != SettingsState.WRITING) {
                    return@withConnection
                }
                if (result != BluetoothGatt.GATT_SUCCESS) {
                    finishSettings()?.error("settings_write", "Settings write failed (code $result).", null)
                } else {
                    settingsState = SettingsState.VERIFYING
                    startSettingsOperation(gatt, characteristic, null)
                }
            }
        }

        override fun onCharacteristicChanged(
            gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray
        ) = receiveUpdate(gatt, characteristic, value)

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
                fail("Bluetooth permission is required to read BattMon.")
            }
        }
    }

    /** Serializes settings with connection setup and any pending write or readback. */
    private fun requestSettings(reply: MethodChannel.Result, bytes: ByteArray?) {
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
        val characteristic = gatt.getService(SERVICE)?.getCharacteristic(SETTINGS)
            ?: return reply.error(
                "settings_unsupported",
                "Battery settings are unavailable. Check that the Feather firmware supports settings. " +
                    "If you just updated it, forget this monitor in Bluetooth settings and pair it again.", null
            )
        settingsReply = reply
        settingsState = if (bytes == null) SettingsState.READING else SettingsState.WRITING
        handler.postDelayed(settingsTimeout, 15000)
        startSettingsOperation(gatt, characteristic, bytes)
    }

    /** Sends a write with response, or starts a read for either settings command. */
    @Suppress("DEPRECATION")
    private fun startSettingsOperation(
        gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, bytes: ByteArray?
    ) {
        val started = try {
            if (bytes == null) {
                gatt.readCharacteristic(characteristic)
            } else if (Build.VERSION.SDK_INT >= 33) {
                gatt.writeCharacteristic(
                    characteristic, bytes, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                ) == BluetoothStatusCodes.SUCCESS
            } else {
                characteristic.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                characteristic.value = bytes
                gatt.writeCharacteristic(characteristic)
            }
        } catch (_: SecurityException) {
            finishSettings()?.error("permission", "Bluetooth permission is required for settings.", null)
            return
        } catch (_: IllegalStateException) {
            false
        } catch (_: IllegalArgumentException) {
            false
        }
        if (!started) {
            val message = when (settingsState) {
                SettingsState.VERIFYING -> "Could not confirm the saved settings. Read them again."
                SettingsState.WRITING -> "Could not start the settings write."
                else -> "Could not start the settings read."
            }
            finishSettings()?.error("settings_io", message, null)
        }
    }

    /** Removes the reply before delivering it so each method call completes at most once. */
    private fun finishSettings(next: SettingsState = SettingsState.READY): MethodChannel.Result? {
        handler.removeCallbacks(settingsTimeout)
        settingsState = next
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
        val reading = value?.copyOf()
        withConnection(gatt) {
            if (characteristic.uuid == SETTINGS) {
                val verifying = settingsState == SettingsState.VERIFYING
                if (!verifying && settingsState != SettingsState.READING) return@withConnection
                val reply = finishSettings() ?: return@withConnection
                if (result == BluetoothGatt.GATT_SUCCESS && reading != null) {
                    reply.success(reading)
                } else {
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
                status("connected")
                emit("report", "value" to reading)
                refreshPaired(gatt.device)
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
        val reading = value?.copyOf()
        withConnection(gatt) {
            if (characteristic.uuid == REPORT && reading != null) emit("report", "value" to reading)
        }
    }

    /**
     * Enables local report notifications and writes the server's CCCD.
     *
     * The descriptor callback starts the initial report read after the server accepts the write.
     *
     * @param gatt active GATT client with the report characteristic discovered
     */
    @Suppress("DEPRECATION")
    private fun subscribe(gatt: BluetoothGatt) {
        waitingForBond = false
        val characteristic = report ?: return
        val descriptor = characteristic.getDescriptor(CCCD)
        if (descriptor == null || !gatt.setCharacteristicNotification(characteristic, true)) {
            return fail("BattMon notifications are unavailable.")
        }
        val enabled = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
        val started = if (Build.VERSION.SDK_INT >= 33) {
            gatt.writeDescriptor(descriptor, enabled) == BluetoothStatusCodes.SUCCESS
        } else {
            descriptor.value = enabled
            gatt.writeDescriptor(descriptor)
        }
        if (!started) fail("Could not enable BattMon notifications.")
    }

    private fun status(value: String) = emit("status", "value" to value)

    /** Releases active discovery and connection resources, then reports the error to Flutter. */
    private fun fail(message: String) {
        stopScan()
        closeConnection()
        status("idle")
        emit("error", "value" to message)
    }

    private fun emit(type: String, vararg fields: Pair<String, Any?>) {
        sink?.success(mapOf("type" to type, *fields))
    }
}
