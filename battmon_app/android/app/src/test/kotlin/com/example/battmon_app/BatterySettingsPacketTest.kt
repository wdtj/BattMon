package com.example.battmon_app

fun main() {
    check(!BatterySettingsPacket.valid(byteArrayOf()))
    for ((index, length) in listOf(10, 18, 26, 30, 34, 34, 38).withIndex()) {
        val bytes = ByteArray(length)
        bytes[0] = (index + 1).toByte()
        check(BatterySettingsPacket.valid(bytes))
        check(!BatterySettingsPacket.valid(bytes.copyOf(length - 1)))
        check(!BatterySettingsPacket.valid(bytes.copyOf(length + 1)))
        check(!BatterySettingsPacket.preset(bytes))
        bytes[8] = -2 // Wait for full charge is an initialization request.
        bytes[9] = -1
        check(!BatterySettingsPacket.preset(bytes))
        bytes[8] = -1
        check(BatterySettingsPacket.preset(bytes))
    }
    check(!BatterySettingsPacket.valid(ByteArray(34).apply { this[0] = 7 }))
    check(!BatterySettingsPacket.valid(ByteArray(38).apply { this[0] = 6 }))
    check(!BatterySettingsPacket.valid(ByteArray(38).apply { this[0] = 8 }))
    println("Battery settings packet and preset checks passed.")
}
