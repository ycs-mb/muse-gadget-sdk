package dev.cgotchi.bridge.core

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

/** Independent mock of the Gotchi side of protocol v3 §2.3: frames and MACs are built by hand here. */
class FakeGotchi(val key: ByteArray = ByteArray(32) { it.toByte() }) {
    val nonceG = ByteArray(16) { 0x22 }
    val hmac = Hmac { hmacSha256(key, it) }

    private var transcript = ByteArray(0)

    class Note(
        val id: ByteArray,
        val audio: ByteArray,
        val durationMs: Long = 4_000,
        val recordedAt: Long = 1_800_000_000,
        val flags: Int = 0,
        val sha: ByteArray = MessageDigest.getInstance("SHA-256").digest(audio),
    ) {
        val hex = id.joinToString("") { "%02x".format(it) }
    }

    fun note(seed: Int, size: Int) =
        Note(ByteArray(16) { seed.toByte() }, ByteArray(size) { (it * 31 + seed).toByte() })

    /** Answers the phone's HELLO with a HELLO carrying a valid mac_g. */
    fun hello(phoneHello: ByteArray, version: Int = 1): ByteArray {
        check(phoneHello.size == 22 && phoneHello[0] == 0x01.toByte())
        transcript = phoneHello.copyOfRange(1, 22) + nonceG
        return byteArrayOf(0x81.toByte(), version.toByte()) + nonceG + mac("CG24-G", ByteArray(0))
    }

    fun expectedAuth(): ByteArray = byteArrayOf(0x07) + mac("CG24-P", ByteArray(0))

    fun expectedStored(n: Note): ByteArray =
        byteArrayOf(0x04) + n.id + le32(n.audio.size) + n.sha +
            mac("CG24-S", n.id + le32(n.audio.size) + n.sha)

    private fun mac(label: String, tail: ByteArray) =
        hmacSha256(key, label.toByteArray() + transcript + tail).copyOf(16)

    fun ready(notes: Int = 1, bytes: Int = 100) =
        buf(7).put(0x87.toByte()).putShort(notes.toShort()).putInt(bytes).array()

    fun offer(n: Note, length: Int = n.audio.size): ByteArray =
        buf(66).put(0x82.toByte()).put(n.id).putInt(length).putInt(n.durationMs.toInt())
            .putLong(n.recordedAt).put(n.flags.toByte()).put(n.sha).array()

    fun data(n: Note, offset: Int, size: Int): ByteArray =
        byteArrayOf(0x83.toByte()) + le32(offset) + n.audio.copyOfRange(offset, offset + size)

    /** DATA frames of at most [chunk] bytes covering [from, to). */
    fun stream(n: Note, from: Int = 0, to: Int = n.audio.size, chunk: Int = 239): List<ByteArray> =
        (from until to step chunk).map { data(n, it, minOf(chunk, to - it)) }

    fun gone(n: Note) = byteArrayOf(0x85.toByte()) + n.id
    fun bye(reason: Int) = byteArrayOf(0x84.toByte(), reason.toByte())
}

fun hmacSha256(key: ByteArray, data: ByteArray): ByteArray =
    Mac.getInstance("HmacSHA256").run {
        init(SecretKeySpec(key, "HmacSHA256"))
        doFinal(data)
    }

fun buf(n: Int): ByteBuffer = ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN)
fun le32(v: Int): ByteArray = buf(4).putInt(v).array()
fun accept(n: FakeGotchi.Note, offset: Int) = byteArrayOf(0x02) + n.id + le32(offset)
fun window(n: FakeGotchi.Note, offset: Int) = byteArrayOf(0x03) + n.id + le32(offset)
fun reject(n: FakeGotchi.Note, reason: Int) = byteArrayOf(0x05) + n.id + byteArrayOf(reason.toByte())
fun ByteArray.hx() = joinToString("") { "%02x".format(it) }
