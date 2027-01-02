package dev.cgotchi.bridge.core

import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.time.Instant
import java.time.temporal.ChronoUnit
import java.util.Properties
import kotlin.math.roundToLong
import kotlin.random.Random

class Response(val status: Int, val body: String, val retryAfterSec: Long?)

fun interface Transport {
    @Throws(IOException::class)
    fun post(headers: Map<String, String>, body: File): Response
}

class PinMismatch : IOException("Receiver certificate does not match the pasted one")

private const val MINUTE = 60_000L
private const val MAX_BACKOFF = 30 * MINUTE

/** §4.1: 30 s, 2 min, 10 min, then 30 min, jittered ±20 %, never above the cap. */
fun backoffMs(attempt: Int, random: Double): Long {
    val steps = longArrayOf(30_000, 2 * MINUTE, 10 * MINUTE, MAX_BACKOFF)
    val base = steps[(attempt - 1).coerceIn(0, steps.lastIndex)]
    return (base * (0.8 + 0.4 * random)).roundToLong().coerceAtMost(MAX_BACKOFF)
}

/** The state shared by every note, persisted so a restart keeps blocks and deadlines. */
data class Route(
    val blocked: String? = null,
    val attempts: Int = 0,
    val nextAt: Long = 0,
    val network: Boolean = false,
    val error: String? = null,
)

/** §4.1 forwarding. Call every method from one thread: there is exactly one active forwarder. */
class Forwarder(
    private val store: NoteStore,
    private val transport: () -> Transport?,
    private val routeFile: File,
    private val now: () -> Long = System::currentTimeMillis,
    private val random: () -> Double = { Random.nextDouble() },
) {
    @Volatile var route: Route = loadRoute()
        private set

    /** A new pasted configuration lifts a route block. */
    fun repaired() = saveRoute(Route())

    /** VPN is back: forget a network backoff, but not one the server asked for. */
    fun networkBack() {
        if (route.network) saveRoute(route.copy(nextAt = 0))
    }

    /**
     * Sends everything that is due. Returns when to call again (epoch ms), or null when only an
     * outside event (new note, new config, user action) can create work.
     */
    fun pump(allowed: () -> Boolean): Long? {
        while (true) {
            val t = transport() ?: return null
            if (route.blocked != null) return null
            val time = now()
            // No deadline is ever more than one backoff ahead; anything further means the clock moved.
            fun waiting(at: Long) = at > time && at - time <= MAX_BACKOFF
            if (waiting(route.nextAt)) return route.nextAt
            val queued = store.notes().filter { it.state == NoteStore.State.QUEUED }
            if (queued.isEmpty()) return null
            val note = queued.firstOrNull { !waiting(it.nextAttemptMs) } ?: return queued.minOf { it.nextAttemptMs }
            if (!allowed()) return time + 10 * MINUTE
            send(t, note)
        }
    }

    private fun send(t: Transport, note: NoteStore.Note) {
        val audio = store.audio(note.id)
        if (audio.length() != note.length.toLong() || sha256Hex(audio) != note.sha256) {
            return quarantine(note, "Audio file missing or damaged")
        }
        val r = try {
            t.post(headers(note), audio)
        } catch (e: PinMismatch) {
            return saveRoute(Route(blocked = "${e.message}: paste the configuration again from the Mac"))
        } catch (e: IOException) {
            return retryRoute(null, network = true, error = "Mac unreachable: ${e.message}")
        }
        val status = r.status
        when {
            (status == 200 || status == 201) && acknowledges(r.body, note.id) -> {
                store.markForwarded(note.id)
                saveRoute(Route())
            }
            status == 401 || status == 403 ->
                saveRoute(Route(blocked = "Receiver refused the token ($status): paste a new one from the Mac"))
            status == 429 -> retryRoute(r.retryAfterSec, network = false, error = "Receiver is rate limiting")
            status in 400..499 && status != 408 -> quarantine(note, "Receiver rejected this note ($status)")
            else -> retryNote(note, r.retryAfterSec, "Receiver answered $status without a matching ack")
        }
    }

    private fun headers(n: NoteStore.Note) = buildMap {
        put("Content-Type", "audio/ogg")
        put("X-Note-Id", n.id)
        if (n.recordedAt > 0) put("X-Note-Timestamp", n.recordedAt.toString())
        else put("X-Note-Recorded-At", Instant.ofEpochMilli(n.firstOfferMs).truncatedTo(ChronoUnit.SECONDS).toString())
        put("X-Note-Duration-Ms", n.durationMs.toString())
        put("X-Note-Partial", if (n.partial) "1" else "0")
    }

    private fun acknowledges(body: String, id: String) = runCatching {
        JSONObject(body).let { it.getString("id") == id && it.getString("note_id") == id }
    }.getOrDefault(false)

    private fun delay(attempt: Int, retryAfterSec: Long?) =
        maxOf(backoffMs(attempt, random()), (retryAfterSec ?: 0).coerceIn(0, MAX_BACKOFF / 1000) * 1000)

    private fun retryRoute(retryAfterSec: Long?, network: Boolean, error: String) {
        val attempt = route.attempts + 1
        saveRoute(Route(attempts = attempt, nextAt = now() + delay(attempt, retryAfterSec), network = network, error = error))
    }

    private fun retryNote(note: NoteStore.Note, retryAfterSec: Long?, error: String) {
        saveRoute(Route()) // the server answered, so the route itself is fine
        store.update(note.id) {
            if (it.state != NoteStore.State.QUEUED) it
            else it.copy(attempts = it.attempts + 1, nextAttemptMs = now() + delay(it.attempts + 1, retryAfterSec), error = error)
        }
    }

    private fun quarantine(note: NoteStore.Note, why: String) = store.update(note.id) {
        if (it.state != NoteStore.State.QUEUED) it else it.copy(state = NoteStore.State.QUARANTINED, error = why)
    }

    private fun loadRoute(): Route {
        val p = readProps(routeFile) ?: return Route()
        return Route(
            p.getProperty("blocked"),
            p.getProperty("attempts")?.toIntOrNull() ?: 0,
            p.getProperty("nextAt")?.toLongOrNull() ?: 0,
            p.getProperty("network").toBoolean(),
            p.getProperty("error"),
        )
    }

    private fun saveRoute(r: Route) {
        if (r == route) return
        route = r
        val p = Properties()
        r.blocked?.let { p.setProperty("blocked", it) }
        p.setProperty("attempts", r.attempts.toString())
        p.setProperty("nextAt", r.nextAt.toString())
        p.setProperty("network", r.network.toString())
        r.error?.let { p.setProperty("error", it) }
        // Losing this file only costs one early retry, so the directory is not fsynced.
        writeAtomic(routeFile, p) {}
    }
}
