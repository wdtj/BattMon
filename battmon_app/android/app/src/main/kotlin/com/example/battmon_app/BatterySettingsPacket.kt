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
        8 -> bytes.size == 42 // v7 plus the Feather's four-byte settings revision.
        else -> false
    }

    /** Presets are portable. Never save the revision from a connected monitor. */
    fun preset(bytes: ByteArray) =
        valid(bytes) && bytes[0].toInt() < 8 && bytes[8].toInt() == -1 && bytes[9].toInt() == -1
}

/** A bonded monitor may be asleep through several direct connection attempts.
 * Cache refresh and recovery after a link is established remain one-shot. */
internal data class ConnectionAttempt(
    private val linkRetries: Int = 0,
    private val retried: Boolean = false,
    private val refreshed: Boolean = false
) {
    companion object {
        const val GATT_ERROR = 133
        // Cover a 300 s advertising interval plus wake and report setup.
        fun timeoutMs(bonded: Boolean) = if (bonded) 330_000L else 60_000L
        const val MAX_LINK_RETRIES = 60
        private const val GATT_CONNECTION_TIMEOUT = 147
    }

    val initial get() = linkRetries == 0 && !retried && !refreshed

    fun afterLinkFailure(status: Int): ConnectionAttempt? {
        if (status != GATT_ERROR && status != GATT_CONNECTION_TIMEOUT) return null
        // Also bound rapid failures when Android returns before its usual 5–10 s timeout.
        return if (linkRetries < MAX_LINK_RETRIES) copy(linkRetries = linkRetries + 1) else null
    }

    fun afterGattError() = if (retried) null else copy(retried = true)
    fun afterRefresh() = if (refreshed) null else copy(refreshed = true)
}

/** A bonded phone may retain the characteristic list from an earlier firmware.
 * Check the live settings format before assuming that any service is missing. */
internal data class MonitorServices(val name: Boolean, val alerts: Boolean, val phones: Boolean) {
    fun needsProbe(attempt: ConnectionAttempt?) =
        !(name && alerts && phones) && attempt?.afterRefresh() != null

    fun missingFromCache(settings: ByteArray?): Boolean {
        if (settings == null || !BatterySettingsPacket.valid(settings)) return false
        val version = settings[0].toInt()
        return (version >= 5 && (!name || !alerts)) || (version >= 7 && !phones)
    }
}
