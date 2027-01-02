package dev.cgotchi.bridge.core

import java.io.IOException
import java.security.MessageDigest

/**
 * The phone side of one BLE connection after TX notifications are enabled (§1.4, §2.3, §3).
 * Pure: frames in, frames out. Single threaded.
 */
class Session(
    private val store: NoteStore,
    private val hmac: Hmac,
    private val unixTime: Long,
    private val nonceP: ByteArray,
) {
    class Step(
        val send: List<ByteArray> = emptyList(),
        /** Non-null: disconnect now, for this reason. */
        val drop: String? = null,
        /** A STORED is in [send]: there may be new work to forward. */
        val stored: Boolean = false,
        /** BYE reason from the Gotchi (or 3 for a version mismatch seen here). */
        val bye: Int? = null,
        /** Something the user should see. */
        val problem: String? = null,
    )

    private var transcript: ByteArray? = null // set once mac_g is verified
    private var current: Offer? = null
    private var offset = 0
    private var credited = 0 // last ACCEPT/WINDOW offset
    private var awaitingRestart = false
    private var gaps = 0
    private var malformed = 0
    private var dead = false

    /** Bytes written and total for the note being received, if any. */
    val progress: Pair<Int, Int>? get() = current?.let { offset to it.length }

    fun hello(): ByteArray = Frames.hello(unixTime, nonceP)

    fun onFrame(frame: ByteArray): Step {
        if (dead) return Step()
        return try {
            handle(Frames.decode(frame))
        } catch (e: IOException) {
            // Anything that stops us making bytes durable is "can't now": never STORED.
            val why = "Phone storage error: ${e.message}"
            val o = current ?: return Step(problem = why)
            current = null
            Step(send = listOf(Frames.reject(o.id.hexToByteArray(), 1)), problem = why)
        }
    }

    private fun handle(f: Inbound): Step = when (f) {
        Inbound.Malformed -> if (++malformed >= 3) drop("three unreadable frames") else Step()
        Inbound.Invalid -> drop("invalid value from Gotchi")
        Inbound.WrongVersion -> drop("protocol version mismatch", bye = 3)
        is Inbound.Hello -> onHello(f)
        is Inbound.Bye -> {
            current = null
            Step(bye = f.reason)
        }
        else -> if (transcript == null) Step() else onAuthed(f)
    }

    private fun onHello(f: Inbound.Hello): Step {
        if (transcript != null) return Step()
        val t = Auth.transcript(unixTime, nonceP, f.nonceG)
        if (!MessageDigest.isEqual(Auth.macG(hmac, t), f.macG)) return drop("Gotchi failed authentication")
        transcript = t
        return Step(send = listOf(Frames.auth(Auth.macP(hmac, t))))
    }

    private fun onAuthed(f: Inbound): Step = when (f) {
        is Inbound.OfferFrame -> {
            current = f.offer
            gaps = 0
            reply(f.offer, store.offer(f.offer))
        }
        is Inbound.Data -> onData(f)
        is Inbound.Gone -> {
            if (current?.id == f.id) current = null
            store.gone(f.id)
            Step()
        }
        else -> Step() // READY counts are advisory
    }

    private fun onData(f: Inbound.Data): Step {
        val o = current ?: return Step() // no live offer: ignore (rule 3)
        if (f.offset + f.bytes.size > o.length) return drop("DATA past the offered length")
        if (f.offset != offset.toLong()) { // rule 5
            if (awaitingRestart) return Step()
            if (++gaps >= 2) return drop("second gap in one note")
            awaitingRestart = true
            credited = offset
            return Step(send = listOf(Frames.accept(o.id.hexToByteArray(), offset)))
        }
        awaitingRestart = false
        store.append(o.id, f.bytes)
        offset += f.bytes.size
        if (offset == o.length) return reply(o, store.complete(o))
        if (offset - credited < Proto.WINDOW_STEP) return Step()
        credited = offset
        return Step(send = listOf(Frames.window(o.id.hexToByteArray(), offset)))
    }

    private fun reply(o: Offer, r: NoteStore.Reply): Step {
        val id = o.id.hexToByteArray()
        return when (r) {
            NoteStore.Reply.Stored -> {
                current = null
                val mac = Auth.macS(hmac, transcript!!, id, o.length, o.sha256)
                Step(send = listOf(Frames.stored(id, o.length, o.sha256, mac)), stored = true)
            }
            is NoteStore.Reply.Accept -> {
                current = o
                offset = r.offset
                credited = r.offset
                awaitingRestart = false
                Step(send = listOf(Frames.accept(id, r.offset)))
            }
            is NoteStore.Reply.Reject -> {
                current = null
                Step(send = listOf(Frames.reject(id, r.reason)), problem = r.why)
            }
        }
    }

    private fun drop(why: String, bye: Int? = null): Step {
        dead = true
        current = null
        return Step(drop = why, bye = bye, problem = why)
    }
}
