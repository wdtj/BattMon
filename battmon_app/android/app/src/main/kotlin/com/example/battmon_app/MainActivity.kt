package com.example.battmon_app

import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodChannel

/** Attaches each Flutter engine to the current foreground monitoring session. */
class MainActivity : FlutterActivity() {
    /** Bluetooth bridge for the attached engine, null before setup and after cleanup. */
    private var bluetooth: BattMonBluetooth? = null
    private var presets: MethodChannel? = null

    /**
     * Registers the BattMon channels on the Flutter engine's binary messenger.
     *
     * @param flutterEngine engine attached to this activity
     */
    override fun configureFlutterEngine(flutterEngine: FlutterEngine) {
        super.configureFlutterEngine(flutterEngine)
        val client = MonitoringService.session ?: BattMonBluetooth(applicationContext)
        client.attach(this, flutterEngine.dartExecutor.binaryMessenger)
        bluetooth = client
        presets = MethodChannel(flutterEngine.dartExecutor.binaryMessenger, "battmon/presets").apply {
            setMethodCallHandler(BatteryPresets(applicationContext))
        }
    }

    /**
     * Releases UI references without stopping an established monitoring session.
     *
     * @param flutterEngine engine being detached from this activity
     */
    override fun cleanUpFlutterEngine(flutterEngine: FlutterEngine) {
        presets?.setMethodCallHandler(null)
        presets = null
        bluetooth?.detach(this)
        bluetooth = null
        super.cleanUpFlutterEngine(flutterEngine)
    }

    override fun onResume() {
        super.onResume()
        bluetooth?.visibilityChanged(this, true)
    }

    override fun onPause() {
        bluetooth?.visibilityChanged(this, false)
        super.onPause()
    }

    /**
     * Forwards a permission result so the bridge can recheck permissions and resume discovery.
     *
     * @param requestCode code identifying the permission request
     * @param permissions names of the permissions requested
     * @param results grant or denial values in the same order as [permissions]
     */
    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<String>, results: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, results)
        bluetooth?.permissionResult(requestCode)
    }
}
