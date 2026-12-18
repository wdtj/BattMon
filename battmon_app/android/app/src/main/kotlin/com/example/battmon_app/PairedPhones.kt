package com.example.battmon_app

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.Locale

/** Paired identities on one Feather. The phone codes are opaque bytes in wire order. */
internal class PairedPhones private constructor(
    val revision: Long,
    val current: String,
    val codes: List<String>
) {
    fun result() = mapOf(
        "revision" to revision,
        "phones" to codes.map { mapOf("id" to it, "current" to (it == current)) }
    )

    fun removal(code: String, expected: Long): ByteArray? {
        if (expected != revision || code == current || code !in codes) return null
        val packet = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
            .put(1).putInt(revision.toInt())
        for (pair in code.chunked(2)) packet.put(pair.toInt(16).toByte())
        return packet.array()
    }

    fun confirms(previous: PairedPhones, removed: String) =
        previous.current == current && previous.revision != revision && removed !in codes

    companion object {
        fun decode(bytes: ByteArray?): PairedPhones? {
            if (bytes == null || bytes.size < 10 || bytes[0].toInt() != 1) return null
            val count = bytes[1].toInt()
            val self = bytes[6].toInt()
            if (count !in 1..15 || self !in 0 until count || bytes.size != 7 + 3 * count) return null
            val revision = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
                .getInt(2).toLong() and 0xffffffffL
            if (revision == 0L) return null
            val codes = List(count) { i ->
                val pos = 7 + 3 * i
                String.format(Locale.ROOT, "%02X%02X%02X", bytes[pos], bytes[pos + 1], bytes[pos + 2])
            }
            if (codes.distinct().size != count) return null
            return PairedPhones(revision, codes[self], codes)
        }
    }
}
