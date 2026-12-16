package com.example.battmon_app

import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine

/** Hosts the Flutter UI and owns the native BattMon Bluetooth bridge for its engine. */
class MainActivity : FlutterActivity() {
    /** Bluetooth bridge for the attached engine, null before setup and after cleanup. */
    private var bluetooth: BattMonBluetooth? = null

    /**
     * Registers the BattMon channels on the Flutter engine's binary messenger.
     *
     * @param flutterEngine engine attached to this activity
     */
    override fun configureFlutterEngine(flutterEngine: FlutterEngine) {
        super.configureFlutterEngine(flutterEngine)
        bluetooth = BattMonBluetooth(this, flutterEngine.dartExecutor.binaryMessenger)
    }

    /**
     * Releases Bluetooth resources and removes the channel handlers before detaching the engine.
     *
     * @param flutterEngine engine being detached from this activity
     */
    override fun cleanUpFlutterEngine(flutterEngine: FlutterEngine) {
        bluetooth?.close()
        bluetooth = null
        super.cleanUpFlutterEngine(flutterEngine)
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
