package com.example.battmon_app

import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Wire order also specifies bit positions in the active warning mask. */
internal enum class Warning(val kind: String, val title: String) {
    LOW_CHARGE("lowCharge", "Low battery charge"),
    LOW_VOLTAGE("lowVoltage", "Low battery voltage"),
    HIGH_VOLTAGE("highVoltage", "High battery voltage")
}

/** A per-phone snapshot. IDs are unsigned and only zero means that no ACK is due. */
internal class AlertPacket private constructor(private val data: ByteBuffer) {
    companion object {
        fun decode(bytes: ByteArray?): AlertPacket? {
            if (bytes == null || bytes.size != 14 || bytes[0].toInt() != 1) return null
            val mask = bytes[1].toInt()
            if (mask !in 0..7 || (mask and 6) == 6) return null
            return AlertPacket(ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN))
        }
    }

    fun active(warning: Warning) = data[1].toInt() and (1 shl warning.ordinal) != 0

    /** Only echo IDs for events durably received. Leave the other slots pending on the monitor. */
    fun acknowledge(receive: (Warning, Long) -> Boolean): ByteArray? {
        val ack = data.array().copyOf()
        var send = false
        for (warning in Warning.values()) {
            val offset = 2 + warning.ordinal * 4
            val id = data.getInt(offset).toLong() and 0xffffffffL
            if (id == 0L) continue
            if (receive(warning, id)) send = true
            else ack.fill(0, offset, offset + 4)
        }
        return if (send) ack else null
    }
}

/** One inbox per connection. Receipt IDs, supplied by the caller, survive reconnects. */
internal class AlertInbox(
    private val lastReceived: (Warning) -> Long,
    private val persist: (Warning, Long) -> Boolean
) {
    private var first = true
    private val deferred = mutableMapOf<Warning, Long>()
    private val unsaved = mutableMapOf<Warning, Long>()

    /** Return false from [deliver] if neither the UI nor a notification could present the event. */
    fun receive(
        packet: AlertPacket, deliver: (warning: Warning, id: Long, active: Boolean, missed: Boolean) -> Boolean
    ): ByteArray? {
        val ack = packet.acknowledge { warning, id ->
            if (unsaved[warning] != id) {
                if (lastReceived(warning) == id) return@acknowledge true
                val active = packet.active(warning)
                val missed = first || !active || deferred[warning] == id
                if (!deliver(warning, id, active, missed)) {
                    deferred[warning] = id
                    return@acknowledge false
                }
                deferred.remove(warning)
            }
            // A transient storage failure retries the commit without repeating the notification.
            val saved = persist(warning, id)
            if (saved) unsaved.remove(warning) else unsaved[warning] = id
            saved
        }
        first = false
        return ack
    }
}
