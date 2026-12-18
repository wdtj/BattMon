package com.example.battmon_app

fun main() {
    val packet = byteArrayOf(1, 2, 1, 2, 3, -1, 1, 0, -1, 15, -128, 0, 2)
    val phones = checkNotNull(PairedPhones.decode(packet))
    check(phones.revision == 0xff030201L)
    check(phones.current == "800002")
    check(phones.codes == listOf("00FF0F", "800002"))
    check(phones.removal("00FF0F", phones.revision)!!.contentEquals(
        byteArrayOf(1, 1, 2, 3, -1, 0, -1, 15)
    ))
    check(phones.removal("800002", phones.revision) == null)
    check(phones.removal("00FF0F", 1) == null)
    check(phones.removal("010203", phones.revision) == null)
    check(!phones.confirms(phones, "00FF0F"))
    val updated = checkNotNull(PairedPhones.decode(byteArrayOf(1, 1, 2, 2, 3, -1, 0, -128, 0, 2)))
    check(updated.confirms(phones, "00FF0F"))
    check(PairedPhones.decode(packet.copyOf(12)) == null)
    check(PairedPhones.decode(packet.clone().apply { this[6] = 2 }) == null)
    check(PairedPhones.decode(packet.clone().apply { fill(0, 2, 6) }) == null)
    check(PairedPhones.decode(packet.clone().apply { fill(0, 7, 13) }) == null)
    println("Paired phone list and removal checks passed.")
}
