package dev.cgotchi.bridge.core

import java.nio.ByteBuffer
import java.nio.ByteOrder

/** An OFFER (§2.3). [id] is the 32-char lowercase hex form of the 16 wire bytes. */
class Offer(
    val id: String,
    val length: Int,
    val durationMs: Long,
    val recordedAt: Long,
    val flags: Int,
    val sha256: ByteArray,
) {
    val partial get() = flags and 1 != 0
    val sha get() = sha256.toHexString()
}

/** Gotchi-to-phone frames. */
sealed interface Inbound {
    class Enrolled(val result: Int) : Inbound
    class Hello(val nonceG: ByteArray, val macG: ByteArray) : Inbound
    data object WrongVersion : Inbound
    class Ready(val notes: Int, val bytes: Long) : Inbound
    class OfferFrame(val offer: Offer) : Inbound
    class Data(val offset: Long, val bytes: ByteArray) : Inbound
    class Gone(val id: String) : Inbound
    class Bye(val reason: Int) : Inbound

    /** Unknown type or wrong length: ignored and counted (rule 10). */
    data object Malformed : Inbound

    /** Right shape, impossible value: the connection ends (rule 10). */
    data object Invalid : Inbound
}

object Frames {
    fun enrol(key: ByteArray) = frame(0x06, 34) { put(Proto.VERSION.toByte()).put(key) }
    fun hello(unixTime: Long, nonceP: ByteArray) =
        frame(0x01, 22) { put(Proto.VERSION.toByte()).putInt(unixTime.toInt()).put(nonceP) }
    fun auth(macP: ByteArray) = frame(0x07, 17) { put(macP) }
    fun accept(id: ByteArray, offset: Int) = frame(0x02, 21) { put(id).putInt(offset) }
    fun window(id: ByteArray, nextOffset: Int) = frame(0x03, 21) { put(id).putInt(nextOffset) }
    fun stored(id: ByteArray, length: Int, sha256: ByteArray, macS: ByteArray) =
        frame(0x04, 69) { put(id).putInt(length).put(sha256).put(macS) }
    fun reject(id: ByteArray, reason: Int) = frame(0x05, 18) { put(id).put(reason.toByte()) }

    private fun frame(type: Int, size: Int, body: ByteBuffer.() -> Unit): ByteArray =
        ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN).put(type.toByte()).apply(body).array()

    fun decode(f: ByteArray): Inbound {
        if (f.isEmpty() || f.size > Proto.MAX_FRAME) return Inbound.Malformed
        val type = f[0].toInt() and 0xff
        // Rule 2: HELLO type+version never move, so check the version before the length.
        if (type == 0x81 && f.size >= 2 && f[1].toInt() != Proto.VERSION) return Inbound.WrongVersion
        val b = ByteBuffer.wrap(f, 1, f.size - 1).order(ByteOrder.LITTLE_ENDIAN)
        fun bytes(n: Int) = ByteArray(n).also { b.get(it) }
        fun u8() = b.get().toInt() and 0xff
        fun u32() = b.int.toLong() and 0xffffffffL
        return when {
            type == 0x86 && f.size == 2 -> Inbound.Enrolled(u8())
            type == 0x81 && f.size == 34 -> {
                b.get()
                Inbound.Hello(bytes(16), bytes(16))
            }
            type == 0x87 && f.size == 7 -> Inbound.Ready(b.short.toInt() and 0xffff, u32())
            type == 0x82 && f.size == 66 -> {
                val id = bytes(16).toHexString()
                val length = u32()
                val duration = u32()
                val recordedAt = b.long
                val flags = u8()
                if (length !in 1..Proto.MAX_NOTE.toLong() || flags and 1.inv() != 0) Inbound.Invalid
                else Inbound.OfferFrame(Offer(id, length.toInt(), duration, recordedAt, flags, bytes(32)))
            }
            type == 0x83 && f.size == 5 -> Inbound.Invalid
            type == 0x83 && f.size > 5 -> Inbound.Data(u32(), bytes(b.remaining()))
            type == 0x85 && f.size == 17 -> Inbound.Gone(bytes(16).toHexString())
            type == 0x84 && f.size == 2 -> Inbound.Bye(u8())
            else -> Inbound.Malformed
        }
    }
}
