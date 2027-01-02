package dev.cgotchi.bridge.core

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.IOException

class SessionTest {
    @get:Rule val tmp = TemporaryFolder()

    private val g = FakeGotchi()
    private var clock = 1_800_000_100_000L
    private var free = Long.MAX_VALUE
    private var syncFails = false

    private val root by lazy { tmp.newFolder("notes") }
    private fun store() = NoteStore(root, { free }, { clock }, { if (syncFails) throw IOException("fsync") })

    private val store by lazy { store() }

    private fun session(s: NoteStore = store) = Session(s, g.hmac, 1_800_000_100, ByteArray(16) { 0x11 })

    /** A session past HELLO/AUTH/READY. */
    private fun authed(s: NoteStore = store): Session {
        val session = session(s)
        val auth = session.onFrame(g.hello(session.hello()))
        assertEquals(g.expectedAuth().hx(), auth.send.single().hx())
        session.onFrame(g.ready())
        return session
    }

    private fun Session.feed(frames: List<ByteArray>): List<Session.Step> = frames.map { onFrame(it) }
    private fun List<Session.Step>.sent() = flatMap { it.send }.map { it.hx() }
    private fun Session.sends(frame: ByteArray) = onFrame(frame).send.map { it.hx() }

    private fun transfer(session: Session, n: FakeGotchi.Note): List<String> {
        val first = session.sends(g.offer(n))
        return first + session.feed(g.stream(n)).sent()
    }

    @Test fun helloFrameCarriesVersionTimeAndNonce() {
        assertEquals("01" + "01" + le32(1_800_000_100).hx() + "11".repeat(16), session().hello().hx())
    }

    @Test fun badMacGDisconnectsWithoutAnswering() {
        val s = session()
        val hello = g.hello(s.hello()).also { it[33] = (it[33] + 1).toByte() }
        val step = s.onFrame(hello)
        assertTrue(step.send.isEmpty())
        assertNotNull(step.drop)
    }

    @Test fun otherVersionDisconnects() {
        val s = session()
        val step = s.onFrame(g.hello(s.hello(), version = 2))
        assertTrue(step.send.isEmpty())
        assertNotNull(step.drop)
    }

    @Test fun offerBeforeAuthGetsNothing() {
        val s = session()
        s.hello()
        assertTrue(s.sends(g.offer(g.note(1, 100))).isEmpty())
        assertTrue(store.notes().isEmpty())
    }

    @Test fun fullTransferWindowsEvery8192AndStoresBeforeStored() {
        val n = g.note(1, 20_000)
        val s = authed()
        val sent = transfer(s, n)
        // 239-byte chunks: first write total >= 8192 is 8365, next >= 16557 is 16730.
        assertEquals(
            listOf(accept(n, 0), window(n, 8365), window(n, 16730), g.expectedStored(n)).map { it.hx() },
            sent,
        )
        assertArrayEquals(n.audio, store.audio(n.hex).readBytes())
        assertEquals(NoteStore.State.QUEUED, store.get(n.hex)!!.state)
        assertTrue(File(root, "staging").list()!!.isEmpty())
    }

    @Test fun finalRemainderNeedsNoWindow() {
        val n = g.note(1, 16_384)
        val s = authed()
        s.sends(g.offer(n))
        val sent = s.feed(g.stream(n, chunk = 128)).sent()
        assertEquals(listOf(window(n, 8192), g.expectedStored(n)).map { it.hx() }, sent)
    }

    @Test fun belowWindowThresholdSendsNoWindow() {
        val n = g.note(1, 8_191)
        val sent = transfer(authed(), n)
        assertEquals(listOf(accept(n, 0), g.expectedStored(n)).map { it.hx() }, sent)
    }

    @Test fun commitReportsStoredEvent() {
        val n = g.note(1, 100)
        val s = authed()
        s.sends(g.offer(n))
        assertTrue(s.onFrame(g.data(n, 0, 100)).stored)
    }

    @Test fun gapAsksOnceDropsUntilRestartThenSecondGapDisconnects() {
        val n = g.note(1, 2_000)
        val s = authed()
        s.sends(g.offer(n))
        s.onFrame(g.data(n, 0, 239))
        assertEquals(listOf(accept(n, 239).hx()), s.sends(g.data(n, 478, 239)))
        assertTrue(s.sends(g.data(n, 717, 239)).isEmpty())
        assertNull(s.onFrame(g.data(n, 956, 239)).drop)
        assertTrue(s.sends(g.data(n, 239, 239)).isEmpty())
        val second = s.onFrame(g.data(n, 956, 239))
        assertNotNull(second.drop)
        assertTrue(second.send.isEmpty())
    }

    @Test fun linkLossResumesAtPartLength() {
        val n = g.note(1, 3_000)
        val first = authed()
        first.sends(g.offer(n))
        first.feed(g.stream(n, to = 1_195))
        val second = authed(store())
        assertEquals(listOf(accept(n, 1_195).hx()), second.sends(g.offer(n)))
        assertEquals(listOf(g.expectedStored(n).hx()), second.feed(g.stream(n, from = 1_195)).sent())
        assertArrayEquals(n.audio, store.audio(n.hex).readBytes())
    }

    @Test fun completePartIsVerifiedAndStoredWithoutAccept() {
        val n = g.note(1, 1_000)
        File(root, "staging").mkdirs()
        val first = authed()
        first.sends(g.offer(n))
        File(root, "staging/${n.hex}.part").writeBytes(n.audio)
        assertEquals(listOf(g.expectedStored(n).hx()), authed(store()).sends(g.offer(n)))
    }

    @Test fun lostStoredIsReAckedWithoutData() {
        val n = g.note(1, 1_000)
        transfer(authed(), n)
        assertEquals(listOf(g.expectedStored(n).hx()), authed(store()).sends(g.offer(n)))
    }

    @Test fun forwardedReceiptReAcksAfterAudioDeleted() {
        val n = g.note(1, 1_000)
        transfer(authed(), n)
        store.markForwarded(n.hex)
        assertTrue(!store.audio(n.hex).exists())
        assertEquals(listOf(g.expectedStored(n).hx()), authed(store()).sends(g.offer(n)))
    }

    @Test fun queuedRowWithoutVerifiedAudioIsNeverReAcked() {
        val n = g.note(1, 1_000)
        transfer(authed(), n)
        store.audio(n.hex).writeBytes(ByteArray(1_000))
        assertEquals(listOf(accept(n, 0).hx()), authed(store()).sends(g.offer(n)))
        assertNull(store.get(n.hex))
    }

    @Test fun sameIdDifferentHashIsRejectedAndNothingOverwritten() {
        val n = g.note(1, 1_000)
        transfer(authed(), n)
        val other = FakeGotchi.Note(n.id, ByteArray(1_000) { 7 })
        assertEquals(listOf(reject(n, 2).hx()), authed().sends(g.offer(other)))
        assertArrayEquals(n.audio, store.audio(n.hex).readBytes())
        assertNotNull(store.get(n.hex)!!.error)
    }

    @Test fun hashFailureRetriesOnceThenQuarantinesAcrossConnections() {
        val good = g.note(1, 500)
        val n = FakeGotchi.Note(good.id, good.audio, sha = ByteArray(32) { 1 })
        val s = authed()
        s.sends(g.offer(n))
        assertEquals(listOf(accept(n, 0).hx()), s.feed(g.stream(n)).sent())
        val s2 = authed(store())
        assertEquals(listOf(accept(n, 0).hx()), s2.sends(g.offer(n)))
        assertEquals(listOf(reject(n, 2).hx()), s2.feed(g.stream(n)).sent())
        assertEquals(listOf(reject(n, 2).hx()), authed(store()).sends(g.offer(n)))
        assertNull(store.get(n.hex))
        assertEquals(listOf(n.hex), store.rejected())
        store.retry(n.hex)
        assertEquals(listOf(accept(n, 0).hx()), authed().sends(g.offer(n)))
    }

    @Test fun partForDifferentOfferIsDiscarded() {
        val n = g.note(1, 1_000)
        val s = authed()
        s.sends(g.offer(n))
        s.feed(g.stream(n, to = 478))
        val changed = FakeGotchi.Note(n.id, ByteArray(900) { 9 })
        assertEquals(listOf(accept(n, 0).hx()), authed(store()).sends(g.offer(changed)))
    }

    @Test fun noSpaceRejectsCantNow() {
        free = 500
        val n = g.note(1, 1_000)
        val step = authed().onFrame(g.offer(n))
        assertEquals(listOf(reject(n, 1).hx()), step.send.map { it.hx() })
        assertNotNull(step.problem)
    }

    @Test fun failedDurabilityNeverSendsStored() {
        val n = g.note(1, 1_000)
        val s = authed()
        s.sends(g.offer(n))
        syncFails = true
        val sent = s.feed(g.stream(n)).sent()
        assertEquals(listOf(reject(n, 1).hx()), sent)
        syncFails = false
        // Whatever survived on disk may only be acked after it is verified and committed again.
        assertEquals(listOf(g.expectedStored(n).hx()), authed(store()).sends(g.offer(n)))
        assertNotNull(store.get(n.hex))
    }

    @Test fun finalFileWithoutRowIsAdoptedAtStartup() {
        val n = g.note(1, 1_000)
        val s = authed()
        s.sends(g.offer(n))
        s.feed(g.stream(n, to = 478))
        // Crash after rename, before the ledger row: audio present, offer sidecar present, no row.
        File(root, "staging/${n.hex}.part").delete()
        store.audio(n.hex).writeBytes(n.audio)
        val recovered = store()
        recovered.reconcile()
        assertEquals(NoteStore.State.QUEUED, recovered.get(n.hex)!!.state)
    }

    @Test fun finalFileWithoutRowIsAdoptedAtOffer() {
        val n = g.note(1, 1_000)
        store.audio(n.hex).writeBytes(n.audio)
        val sent = authed().sends(g.offer(n))
        assertEquals(listOf(g.expectedStored(n).hx()), sent)
        assertNotNull(store.get(n.hex))
    }

    @Test fun goneDropsStagingOnly() {
        val n = g.note(1, 1_000)
        val s = authed()
        s.sends(g.offer(n))
        s.feed(g.stream(n, to = 478))
        assertTrue(s.sends(g.gone(n)).isEmpty())
        assertTrue(File(root, "staging").list()!!.isEmpty())
        assertTrue(s.sends(g.data(n, 478, 239)).isEmpty())
        assertTrue(store.notes().isEmpty())

        val done = g.note(2, 100)
        transfer(s, done)
        s.onFrame(g.gone(done))
        assertTrue(store.audio(done.hex).exists())
        assertNotNull(store.get(done.hex))
    }

    @Test fun dataAfterStoredIsIgnored() {
        val n = g.note(1, 100)
        val s = authed()
        transfer(s, n)
        val step = s.onFrame(g.data(n, 0, 100))
        assertTrue(step.send.isEmpty())
        assertNull(step.drop)
    }

    @Test fun invalidValuesDisconnect() {
        val n = g.note(1, 100)
        assertNotNull(authed().onFrame(g.offer(n, 0)).drop)
        val s = authed()
        s.sends(g.offer(n))
        val past = byteArrayOf(0x83.toByte()) + le32(0) + ByteArray(101)
        val step = s.onFrame(past)
        assertNotNull(step.drop)
        assertTrue(step.send.isEmpty())
        assertTrue(store.notes().isEmpty())
    }

    @Test fun threeMalformedFramesDisconnect() {
        val s = authed()
        assertNull(s.onFrame(byteArrayOf(0x55)).drop)
        assertNull(s.onFrame(byteArrayOf(0x55)).drop)
        assertNotNull(s.onFrame(byteArrayOf(0x55)).drop)
    }

    @Test fun byeIsReported() {
        assertEquals(3, session().onFrame(g.bye(3)).bye)
    }

    @Test fun firstOfferTimeSurvivesReconnects() {
        val n = g.note(1, 1_000)
        val first = clock
        authed().sends(g.offer(n))
        clock += 60_000
        transfer(authed(store()), n)
        assertEquals(first, store.get(n.hex)!!.firstOfferMs)
    }

    @Test fun retentionExpiresReceiptsAndStagingButNeverUnforwardedAudio() {
        val sent = g.note(1, 100)
        val queued = g.note(2, 100)
        val partial = g.note(3, 1_000)
        val s = authed()
        transfer(s, sent)
        transfer(s, queued)
        s.sends(g.offer(partial))
        s.feed(g.stream(partial, to = 239))
        val part = File(root, "staging/${partial.hex}.part")
        part.setLastModified(clock)
        store.markForwarded(sent.hex)

        clock += 6 * DAY
        store.reconcile()
        assertTrue(part.exists())
        clock += 2 * DAY
        store.reconcile()
        assertTrue(!part.exists())
        clock += 81 * DAY
        store.reconcile()
        assertNotNull(store.get(sent.hex))
        clock += 2 * DAY
        store.reconcile()
        assertNull(store.get(sent.hex))
        clock += 1000 * DAY
        store.reconcile()
        assertNotNull(store.get(queued.hex))
        assertTrue(store.audio(queued.hex).exists())
    }

    @Test fun startupDeletesAudioLeftBehindByAForwardedRow() {
        val n = g.note(1, 100)
        transfer(authed(), n)
        store.markForwarded(n.hex)
        store.audio(n.hex).writeBytes(n.audio) // crash between receipt and unlink
        store().reconcile()
        assertTrue(!store.audio(n.hex).exists())
    }

    private companion object {
        const val DAY = 86_400_000L
    }
}
