package com.example.battmon_app

import java.nio.charset.CharacterCodingException

/** The first byte counts UTF-8 bytes. A single zero byte restores the factory display name. */
internal object MonitorNamePacket {
    private fun valid(name: String) = name == name.trim() && name.none {
        it.code < 32 || it.code in 127..159 || it == '\u2028' || it == '\u2029'
    }

    fun encode(name: String): ByteArray? {
        if (!valid(name)) return null
        val bytes = try {
            name.encodeToByteArray(throwOnInvalidSequence = true)
        } catch (_: CharacterCodingException) {
            return null
        }
        if (bytes.size > 24) return null
        return byteArrayOf(bytes.size.toByte()) + bytes
    }

    fun decode(bytes: ByteArray?): String? {
        if (bytes == null || bytes.size !in 1..25 || bytes[0].toInt() != bytes.size - 1) return null
        return try {
            bytes.decodeToString(startIndex = 1, throwOnInvalidSequence = true).takeIf(::valid)
        } catch (_: CharacterCodingException) {
            null
        }
    }
}
