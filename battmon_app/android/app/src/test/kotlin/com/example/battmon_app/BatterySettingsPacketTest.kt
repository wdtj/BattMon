package com.example.battmon_app

fun main() {
    check(!BatterySettingsPacket.valid(byteArrayOf()))
    val lengths = listOf(10, 18, 26, 30, 34, 34, 38, 42)
    for ((index, length) in lengths.withIndex()) {
        val bytes = ByteArray(length)
        val version = index + 1
        bytes[0] = version.toByte()
        check(BatterySettingsPacket.valid(bytes))
        check(!BatterySettingsPacket.valid(bytes.copyOf(length - 1)))
        check(!BatterySettingsPacket.valid(bytes.copyOf(length + 1)))
        check(!BatterySettingsPacket.preset(bytes))
        bytes[8] = -2 // Wait for full charge is an initialization request.
        bytes[9] = -1
        check(!BatterySettingsPacket.preset(bytes))
        bytes[8] = -1
        check(BatterySettingsPacket.preset(bytes) == (version < 8))
    }
    check(!BatterySettingsPacket.valid(ByteArray(34).apply { this[0] = 7 }))
    check(!BatterySettingsPacket.valid(ByteArray(38).apply { this[0] = 6 }))
    check(!BatterySettingsPacket.valid(ByteArray(38).apply { this[0] = 8 }))
    check(!BatterySettingsPacket.valid(ByteArray(42).apply { this[0] = 7 }))
    check(!BatterySettingsPacket.valid(ByteArray(42).apply { this[0] = 9 }))
    val beforeNames = MonitorServices(name = false, alerts = false, phones = false)
    val beforePhones = MonitorServices(name = true, alerts = true, phones = false)
    val complete = MonitorServices(name = true, alerts = true, phones = true)
    val initial = ConnectionAttempt()
    check(initial.initial)
    check(beforeNames.needsProbe(initial))
    check(!beforeNames.needsProbe(null)) // Unbonded peer.
    check(!complete.needsProbe(initial))
    val refreshed = checkNotNull(initial.afterRefresh())
    val retried = checkNotNull(initial.afterGattError())
    check(!refreshed.initial && !retried.initial)
    check(!beforeNames.needsProbe(refreshed))
    check(beforeNames.needsProbe(retried))
    check(retried.afterGattError() == null)
    val recovered = checkNotNull(refreshed.afterGattError())
    check(recovered == retried.afterRefresh())
    check(recovered.afterGattError() == null && recovered.afterRefresh() == null)
    check(!beforeNames.missingFromCache(null))
    check(!beforeNames.missingFromCache(ByteArray(30).apply { this[0] = 4 }))
    check(!beforeNames.missingFromCache(ByteArray(34).apply { this[0] = 7 }))
    for (version in 5..8) {
        val packet = ByteArray(lengths[version - 1]).apply { this[0] = version.toByte() }
        check(beforeNames.missingFromCache(packet))
        check(complete.copy(name = false).missingFromCache(packet))
        check(complete.copy(alerts = false).missingFromCache(packet))
        check(beforePhones.missingFromCache(packet) == (version >= 7))
        check(!complete.missingFromCache(packet))
    }
    println("Battery settings, preset and Bluetooth service checks passed.")
}
