package com.example.battmon_app

/** Model a launch just after advertising stops, with a one-second gap between attempts. */
private fun checkSleepRetries(status: Int, timeoutSeconds: Int, expectedStart: Int, wakeSeconds: Int = 25) {
    var attempt = ConnectionAttempt()
    var start = 0
    while (start + timeoutSeconds < wakeSeconds) {
        attempt = checkNotNull(attempt.afterLinkFailure(status))
        check(!attempt.initial)
        start += timeoutSeconds + 1
    }
    check(start == expectedStart && start <= wakeSeconds)
    check((wakeSeconds + 15) * 1000L < ConnectionAttempt.timeoutMs(true))
}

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
    checkSleepRetries(133, timeoutSeconds = 5, expectedStart = 24) // Galaxy S9+
    checkSleepRetries(147, timeoutSeconds = 10, expectedStart = 22) // Galaxy S25 Ultra
    for (status in listOf(0, 8, 19, 22, 62, 132, 134, 146, 148, 257)) {
        check(initial.afterLinkFailure(status) == null)
    }
    // Both timeout codes share one limit. Setup recovery can happen in either order.
    var waiting = initial
    var afterSetup = recovered
    check(ConnectionAttempt.timeoutMs(false) == 60_000L)
    checkSleepRetries(133, timeoutSeconds = 5, expectedStart = 300, wakeSeconds = 301)
    checkSleepRetries(147, timeoutSeconds = 10, expectedStart = 297, wakeSeconds = 301)
    repeat(ConnectionAttempt.MAX_LINK_RETRIES) { index ->
        val status = if (index % 2 == 0) 133 else 147
        waiting = checkNotNull(waiting.afterLinkFailure(status))
        afterSetup = checkNotNull(afterSetup.afterLinkFailure(status))
        check(!waiting.initial && !afterSetup.initial)
        check(waiting.afterRefresh()?.afterGattError() == afterSetup)
        check(afterSetup.afterRefresh() == null && afterSetup.afterGattError() == null)
    }
    for (status in listOf(133, 147)) {
        check(waiting.afterLinkFailure(status) == null)
        check(afterSetup.afterLinkFailure(status) == null)
    }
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
