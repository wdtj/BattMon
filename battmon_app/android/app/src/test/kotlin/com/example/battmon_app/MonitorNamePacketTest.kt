package com.example.battmon_app

// kotlinc MonitorNamePacket.kt MonitorNamePacketTest.kt -include-runtime -d names.jar && java -jar names.jar
fun main() {
    val reset = byteArrayOf(0)
    check(MonitorNamePacket.encode("").contentEquals(reset))
    check(MonitorNamePacket.decode(reset) == "")
    val full = "🔋".repeat(6)
    val packet = checkNotNull(MonitorNamePacket.encode(full))
    check(packet.size == 25 && packet[0].toInt() == 24)
    check(MonitorNamePacket.decode(packet) == full)
    check(MonitorNamePacket.encode(full + "A") == null)
    check(MonitorNamePacket.decode(packet + 1.toByte()) == null)
    check(MonitorNamePacket.decode(byteArrayOf(1, 0xc0.toByte())) == null)
    check(MonitorNamePacket.decode(byteArrayOf(2, 65)) == null)
    check(MonitorNamePacket.decode(byteArrayOf()) == null)
    check(MonitorNamePacket.encode("\ud800") == null)
    for (name in listOf(" Battery", "Battery ", "x\u0000", "x\u007f", "x\u0085", "x\u2028y", "x\u2029y")) {
        check(MonitorNamePacket.encode(name) == null)
        val bytes = name.encodeToByteArray()
        check(MonitorNamePacket.decode(byteArrayOf(bytes.size.toByte()) + bytes) == null)
    }
    println("Monitor name checks passed.")
}
