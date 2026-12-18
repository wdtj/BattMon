package com.example.battmon_app

import android.content.Context
import android.util.Base64
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel

/** Private to this app installation, independent of Bluetooth addresses and bonds. */
internal class BatteryPresets(context: Context) : MethodChannel.MethodCallHandler {
    private val store = context.getSharedPreferences("battery_presets", Context.MODE_PRIVATE)

    override fun onMethodCall(call: MethodCall, result: MethodChannel.Result) {
        if (call.method == "list") {
            val entries = mutableMapOf<String, ByteArray>()
            for ((key, value) in store.all) {
                if (value !is String) continue
                entries[key] = try {
                    Base64.decode(value, Base64.NO_WRAP)
                } catch (_: IllegalArgumentException) {
                    // Preserve the name so a damaged entry can still be removed.
                    byteArrayOf()
                }
            }
            return result.success(entries)
        }
        val name = call.argument<String>("name")?.trim().orEmpty()
        if (name.isEmpty() || name.codePointCount(0, name.length) > 40 || name.any { it.isISOControl() }) {
            return result.error("invalid_name", "Enter a name of 1 to 40 characters.", null)
        }
        val edit = store.edit()
        when (call.method) {
            "save" -> {
                val bytes = call.argument<ByteArray>("settings")
                if (bytes == null || bytes.size < 10 || bytes[8].toInt() != -1 || bytes[9].toInt() != -1) {
                    return result.error("invalid_preset", "Invalid battery preset.", null)
                }
                edit.putString(name, Base64.encodeToString(bytes, Base64.NO_WRAP))
            }
            "delete" -> edit.remove(name)
            else -> return result.notImplemented()
        }
        if (edit.commit()) result.success(null)
        else result.error("storage_error", "Could not save the change on this phone.", null)
    }
}
