package dev.cgotchi.bridge.core

import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Full HMAC-SHA256 under the enrolment key; on Android the key stays inside Keystore. */
fun interface Hmac {
    fun mac(data: ByteArray): ByteArray
}

/** §2.3 mutual authentication. */
object Auth {
    fun transcript(unixTime: Long, nonceP: ByteArray, nonceG: ByteArray): ByteArray =
        byteArrayOf(Proto.VERSION.toByte()) + le32(unixTime.toInt()) + nonceP + nonceG

    fun macG(hmac: Hmac, t: ByteArray) = truncated(hmac, "CG24-G", t)
    fun macP(hmac: Hmac, t: ByteArray) = truncated(hmac, "CG24-P", t)
    fun macS(hmac: Hmac, t: ByteArray, id: ByteArray, length: Int, sha256: ByteArray) =
        truncated(hmac, "CG24-S", t + id + le32(length) + sha256)

    private fun truncated(hmac: Hmac, label: String, data: ByteArray) =
        hmac.mac(label.toByteArray(Charsets.US_ASCII) + data).copyOf(16)

    private fun le32(v: Int) = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v).array()
}
