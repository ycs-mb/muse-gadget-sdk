package dev.cgotchi.bridge.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.IOException

class ForwarderTest {
    @get:Rule val tmp = TemporaryFolder()

    private var clock = 1_800_000_000_000L
    private var allowed = true
    private val root by lazy { tmp.newFolder("notes") }
    private val store by lazy { NoteStore(root, { Long.MAX_VALUE }, { clock }) }

    private val posted = mutableListOf<Map<String, String>>()
    private var answer: (String) -> Response = { ok(it) }
    private val transport = Transport { headers, _ ->
        posted += headers
        answer(headers.getValue("X-Note-Id"))
    }
    private val routeFile by lazy { File(root, "route") }
    private fun forwarder() = Forwarder(store, { transport }, routeFile, { clock }, { 0.5 })
    private val forwarder by lazy { forwarder() }

    private fun ok(id: String, status: Int = 201) = Response(status, """{"id":"$id","note_id":"$id"}""", null)
    private fun status(code: Int, retryAfter: Long? = null) = Response(code, "", retryAfter)

    private fun add(seed: Int, recordedAt: Long = 1_700_000_000, partial: Boolean = false): String {
        val g = FakeGotchi()
        val n = g.note(seed, 100)
        val offer = Offer(n.hex, 100, 4_200, recordedAt, if (partial) 1 else 0, n.sha)
        store.offer(offer)
        store.append(n.hex, n.audio)
        assertEquals(NoteStore.Reply.Stored, store.complete(offer))
        return n.hex
    }

    private fun pump() = forwarder.pump { allowed }

    @Test fun sendsImmutableHeadersAndDeletesAudioOnlyOnAck() {
        val id = add(1, partial = true)
        pump()
        assertEquals(
            mapOf(
                "Content-Type" to "audio/ogg",
                "X-Note-Id" to id,
                "X-Note-Timestamp" to "1700000000",
                "X-Note-Duration-Ms" to "4200",
                "X-Note-Partial" to "1",
            ),
            posted.single(),
        )
        assertEquals(NoteStore.State.FORWARDED, store.get(id)!!.state)
        assertFalse(store.audio(id).exists())
    }

    @Test fun unknownRecordTimeSendsFirstOfferTimeAsRecordedAt() {
        add(1, recordedAt = 0)
        answer = { status(500) }
        pump()
        clock += 3_600_000
        pump()
        assertEquals(2, posted.size)
        for (h in posted) {
            assertNull(h["X-Note-Timestamp"])
            assertEquals("2027-01-15T08:00:00Z", h["X-Note-Recorded-At"])
        }
    }

    @Test fun duplicate200IsAnAck() {
        val id = add(1)
        answer = { ok(it, 200) }
        pump()
        assertEquals(NoteStore.State.FORWARDED, store.get(id)!!.state)
    }

    @Test fun unparseableOrMismatchedAckKeepsAudio() {
        val id = add(1)
        for (body in listOf("", "ok", "{}", """{"id":"$id"}""", """{"id":"$id","note_id":"other"}""")) {
            answer = { Response(201, body, null) }
            pump()
            clock += 3_600_000
            assertEquals(body, NoteStore.State.QUEUED, store.get(id)!!.state)
            assertTrue(store.audio(id).exists())
        }
    }

    @Test fun conflictQuarantinesThatNoteAndHealthyNotesPass() {
        val bad = add(1)
        val good = add(2)
        answer = { if (it == bad) status(409) else ok(it) }
        pump()
        assertEquals(NoteStore.State.QUARANTINED, store.get(bad)!!.state)
        assertTrue(store.audio(bad).exists())
        assertEquals(NoteStore.State.FORWARDED, store.get(good)!!.state)
    }

    @Test fun otherQuarantiningStatuses() {
        for ((i, code) in listOf(400, 413, 404, 422).withIndex()) {
            val id = add(10 + i)
            answer = { status(code) }
            pump()
            assertEquals("$code", NoteStore.State.QUARANTINED, store.get(id)!!.state)
        }
    }

    @Test fun authFailureBlocksTheRouteUntilRepaired() {
        val a = add(1)
        add(2)
        answer = { status(401) }
        assertNull(pump())
        clock += 86_400_000
        assertNull(pump())
        assertEquals(1, posted.size)
        assertNotNull(forwarder.route.blocked)
        assertNotNull(forwarder().route.blocked) // survives process death
        answer = { ok(it) }
        forwarder.repaired()
        pump()
        assertEquals(NoteStore.State.FORWARDED, store.get(a)!!.state)
        assertEquals(3, posted.size)
    }

    @Test fun pinMismatchBlocksTheRoute() {
        add(1)
        answer = { throw PinMismatch() }
        assertNull(pump())
        assertNotNull(forwarder.route.blocked)
    }

    @Test fun networkErrorBacksOffTheWholeRouteAndKeepsOrder() {
        val a = add(1)
        val b = add(2)
        answer = { throw IOException("unreachable") }
        val due = pump()!!
        assertEquals(clock + 30_000, due)
        clock += 29_000
        assertEquals(due, pump())
        assertEquals(1, posted.size)
        answer = { ok(it) }
        clock += 1_000
        pump()
        assertEquals(listOf(a, a, b), posted.map { it["X-Note-Id"] })
    }

    @Test fun vpnReconnectEndsNetworkBackoffOnly() {
        add(1)
        answer = { throw IOException("unreachable") }
        pump()
        forwarder.networkBack()
        answer = { status(429, 120) }
        assertEquals(clock + 120_000, pump())
        forwarder.networkBack()
        assertEquals(clock + 120_000, pump())
        assertEquals(2, posted.size)
    }

    @Test fun serverErrorDelaysOnlyThatNote() {
        val a = add(1)
        val b = add(2)
        answer = { if (it == a) status(503) else ok(it) }
        assertEquals(clock + 30_000, pump())
        assertEquals(NoteStore.State.FORWARDED, store.get(b)!!.state)
        assertEquals(1, store.get(a)!!.attempts)
    }

    @Test fun clockJumpingBackwardsDoesNotStallForwarding() {
        val a = add(1)
        answer = { status(503) }
        pump()
        answer = { throw IOException("unreachable") }
        clock += 3_600_000
        pump()
        clock -= 30L * 86_400_000
        answer = { ok(it) }
        pump()
        assertEquals(NoteStore.State.FORWARDED, store.get(a)!!.state)
    }

    @Test fun retryAfterIsBounded() {
        add(1)
        answer = { status(429, 999_999) }
        assertEquals(clock + 30 * 60_000, pump())
    }

    @Test fun lowBatteryDefers() {
        add(1)
        allowed = false
        assertNotNull(pump())
        assertTrue(posted.isEmpty())
    }

    @Test fun missingAudioQuarantinesInsteadOfLooping() {
        val id = add(1)
        store.audio(id).delete()
        pump()
        assertEquals(NoteStore.State.QUARANTINED, store.get(id)!!.state)
        assertTrue(posted.isEmpty())
    }

    @Test fun userDiscardAndRetry() {
        val id = add(1)
        answer = { status(409) }
        pump()
        store.retry(id)
        assertEquals(NoteStore.State.QUEUED, store.get(id)!!.state)
        store.discard(id)
        assertEquals(NoteStore.State.DISCARDED, store.get(id)!!.state)
        assertFalse(store.audio(id).exists())
        store.retry(id)
        assertEquals(NoteStore.State.DISCARDED, store.get(id)!!.state)
    }

    @Test fun backoffSchedule() {
        assertEquals(listOf(30_000L, 120_000L, 600_000L, 1_800_000L, 1_800_000L), (1..5).map { backoffMs(it, 0.5) })
        assertEquals(24_000L, backoffMs(1, 0.0))
        assertEquals(1_800_000L, backoffMs(9, 1.0))
    }
}
