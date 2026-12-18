package com.example.battmon_app

/** Length checks shared by the Bluetooth bridge and private preset storage. */
internal object BatterySettingsPacket {
    fun valid(bytes: ByteArray) = when (bytes.firstOrNull()?.toInt()) {
        1 -> bytes.size == 10
        2 -> bytes.size == 18
        3 -> bytes.size == 26
        4 -> bytes.size == 30
        5, 6 -> bytes.size == 34
        7 -> bytes.size == 38
        else -> false
    }

    fun preset(bytes: ByteArray) =
        valid(bytes) && bytes[8].toInt() == -1 && bytes[9].toInt() == -1
}
