package dev.cgotchi.bridge.core

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class FramesTest {
    private val g = FakeGotchi()

    // Vectors computed independently (Python hmac): key=00..1f, T = 01 | 78563412 | 11*16 | 22*16.
    private val transcript = Auth.transcript(0x12345678, ByteArray(16) { 0x11 }, ByteArray(16) { 0x22 })

    @Test fun transcriptMatchesWireLayout() {
        assertEquals("0178563412" + "11".repeat(16) + "22".repeat(16), transcript.hx())
    }

    @Test fun macVectors() {
        assertEquals("5286861c402d61ddd4732c441e14ea42", Auth.macG(g.hmac, transcript).hx())
        assertEquals("5f43344fe8a16d3db0a98b3089adb2e2", Auth.macP(g.hmac, transcript).hx())
        assertEquals(
            "e6dcec38e13f3eea1d11526313acf7bb",
            Auth.macS(g.hmac, transcript, ByteArray(16) { 0x33 }, 1000, ByteArray(32) { 0x44 }).hx(),
        )
    }

    @Test fun encodesPhoneFramesLittleEndian() {
        val id = ByteArray(16) { 0x33 }
        assertEquals("0601" + g.key.hx(), Frames.enrol(g.key).hx())
        assertEquals("010178563412" + "11".repeat(16), Frames.hello(0x12345678, ByteArray(16) { 0x11 }).hx())
        assertEquals("07" + "aa".repeat(16), Frames.auth(ByteArray(16) { 0xaa.toByte() }).hx())
        assertEquals("02" + "33".repeat(16) + "00200000", Frames.accept(id, 8192).hx())
        assertEquals("03" + "33".repeat(16) + "00400000", Frames.window(id, 16384).hx())
        assertEquals("05" + "33".repeat(16) + "02", Frames.reject(id, 2).hx())
        assertEquals(69, Frames.stored(id, 1000, ByteArray(32), ByteArray(16)).size)
    }

    @Test fun decodesOfferWithUnsignedFields() {
        val n = g.note(5, 1000)
        val f = Frames.decode(g.offer(n)) as Inbound.OfferFrame
        assertEquals(n.hex, f.offer.id)
        assertEquals(1000, f.offer.length)
        assertEquals(4_000L, f.offer.durationMs)
        assertEquals(1_800_000_000L, f.offer.recordedAt)
        assertEquals(false, f.offer.partial)
        assertArrayEquals(n.sha, f.offer.sha256)
    }

    @Test fun decodesOtherGotchiFrames() {
        assertEquals(1, (Frames.decode(byteArrayOf(0x86.toByte(), 1)) as Inbound.Enrolled).result)
        assertEquals(3, (Frames.decode(g.ready(3, 9)) as Inbound.Ready).notes)
        assertEquals(5, (Frames.decode(g.bye(5)) as Inbound.Bye).reason)
        val n = g.note(1, 500)
        assertEquals(n.hex, (Frames.decode(g.gone(n)) as Inbound.Gone).id)
        val d = Frames.decode(g.data(n, 239, 239)) as Inbound.Data
        assertEquals(239L, d.offset)
        assertArrayEquals(n.audio.copyOfRange(239, 478), d.bytes)
    }

    @Test fun unknownTypeOrWrongLengthIsMalformed() {
        for (bad in listOf(byteArrayOf(), byteArrayOf(0x55), g.ready() + 0, g.bye(0) + 0, byteArrayOf(0x84.toByte()))) {
            assertTrue(bad.hx(), Frames.decode(bad) === Inbound.Malformed)
        }
    }

    @Test fun invalidValuesAreInvalidNeverClamped() {
        val n = g.note(1, 10)
        val reserved = g.offer(n).also { it[33] = 2 }
        for (bad in listOf(g.offer(n, 0), g.offer(n, Proto.MAX_NOTE + 1), g.offer(n, -1), reserved, byteArrayOf(0x83.toByte(), 0, 0, 0, 0))) {
            assertTrue(bad.hx(), Frames.decode(bad) === Inbound.Invalid)
        }
    }

    @Test fun otherHelloVersionIsRecognisedBeforeLength() {
        assertTrue(Frames.decode(byteArrayOf(0x81.toByte(), 2, 9, 9)) === Inbound.WrongVersion)
    }
}
