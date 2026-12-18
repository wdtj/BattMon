package com.example.battmon_app

import java.nio.ByteBuffer
import java.nio.ByteOrder

// Run without an Android SDK or emulator:
// kotlinc AlertPacket.kt AlertPacketTest.kt -include-runtime -d alerts.jar && java -jar alerts.jar
private fun bytes(mask: Int, charge: Int, low: Int, high: Int) =
    ByteBuffer.allocate(14).order(ByteOrder.LITTLE_ENDIAN)
        .put(1).put(mask.toByte()).putInt(charge).putInt(low).putInt(high).array()

fun main() {
    check(AlertPacket.decode(null) == null)
    check(AlertPacket.decode(ByteArray(13)) == null)
    check(AlertPacket.decode(ByteArray(14)) == null)
    check(AlertPacket.decode(bytes(6, 0, 0, 0)) == null)
    check(AlertPacket.decode(bytes(8, 0, 0, 0)) == null)
    val empty = checkNotNull(AlertPacket.decode(bytes(0, 0, 0, 0)))
    val seen = mutableMapOf<Warning, Long>()
    var canSave = true
    fun connect() = AlertInbox({ seen[it] ?: 0L }) { type, id ->
        if (canSave) seen[type] = id
        canSave
    }

    // A cleared warning, a still-active one and a rejected delivery in a single read.
    val original = bytes(5, 0x12345678, -1, 42)
    val packet = checkNotNull(AlertPacket.decode(original))
    val client = connect()
    val received = client.receive(packet) { type, id, active, missed ->
        check(missed)
        when (type) {
            Warning.LOW_CHARGE -> check(active && id == 0x12345678L)
            Warning.LOW_VOLTAGE -> check(!active && id == 0xffffffffL)
            Warning.HIGH_VOLTAGE -> check(active && id == 42L)
        }
        type != Warning.HIGH_VOLTAGE
    }
    check(received.contentEquals(bytes(5, 0x12345678, -1, 0)))
    val resumed = client.receive(packet) { type, _, active, missed ->
        check(type == Warning.HIGH_VOLTAGE && active && missed)
        true
    }
    check(resumed.contentEquals(original))
    // A lost ACK after process restart is resent with no repeat notification.
    check(connect().receive(packet) { _, _, _, _ -> error("duplicate") }.contentEquals(original))
    check(client.receive(empty) { _, _, _, _ -> error("zero ID") } == null)

    val fresh = checkNotNull(AlertPacket.decode(bytes(2, 0, 43, 0)))
    check(client.receive(fresh) { type, _, active, missed ->
        check(type == Warning.LOW_VOLTAGE && active && !missed)
        false // No notification permission and the UI was in the background.
    } == null)
    canSave = false
    check(client.receive(fresh) { _, _, active, missed -> check(active && missed); true } == null)
    canSave = true
    val retry = client.receive(fresh) { _, _, _, _ -> error("duplicate after failed save") }
    check(retry.contentEquals(bytes(2, 0, 43, 0)))
    println("Alert delivery and acknowledgment checks passed.")
}
