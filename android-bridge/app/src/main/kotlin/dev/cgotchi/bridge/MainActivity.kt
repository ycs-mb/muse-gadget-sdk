package dev.cgotchi.bridge

import android.app.Activity
import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.widget.LinearLayout
import dev.cgotchi.bridge.core.NoteStore
import dev.cgotchi.bridge.core.isTailscaleAddress
import java.net.NetworkInterface
import java.text.DateFormat
import java.util.Date

/** Status and the note list. Redraws once a second while visible, and only when something changed. */
class MainActivity : Activity() {
    private val app get() = application as BridgeApp
    private val ui = Handler(Looper.getMainLooper())
    private lateinit var column: LinearLayout
    private var shown: Any? = null
    private val tick = object : Runnable {
        override fun run() {
            render()
            ui.postDelayed(this, 1_000)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        column = screen()
    }

    override fun onResume() {
        super.onResume()
        BridgeService.start(this)
        shown = null
        tick.run()
    }

    override fun onPause() {
        ui.removeCallbacks(tick)
        super.onPause()
    }

    private fun render() {
        val notes = app.store.notes().asReversed()
        val rejected = app.store.rejected()
        val status = status()
        val snapshot = Triple(status, notes, rejected)
        if (snapshot == shown) return
        shown = snapshot

        column.removeAllViews()
        column.text("CGOTCHI bridge", 24f)
        column.text(status)
        column.button("Setup") { startActivity(Intent(this, SetupActivity::class.java)) }
        for (id in rejected) {
            column.text("Receive failed (audio did not match its hash): ${id.take(8)}")
            column.button("Retry") { app.store.retry(id) }
        }
        column.text(if (notes.isEmpty()) "No notes yet" else "Notes", 20f)
        val format = DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT)
        for (n in notes) {
            val time = format.format(Date(if (n.recordedAt > 0) n.recordedAt * 1000 else n.firstOfferMs))
            val seconds = n.durationMs / 1000
            val state = when (n.state) {
                NoteStore.State.QUEUED -> if (n.attempts == 0) "Stored on phone, queued" else "Queued, retrying"
                NoteStore.State.QUARANTINED -> "Needs attention"
                NoteStore.State.FORWARDED -> "Forwarded to Mac"
                NoteStore.State.DISCARDED -> "Discarded"
            }
            val partial = if (n.partial) " · partial" else ""
            val error = n.error?.let { "\n$it" }.orEmpty()
            column.text("$time · ${seconds / 60}:${"%02d".format(seconds % 60)}$partial\n$state$error")
            if (n.state == NoteStore.State.QUARANTINED) {
                column.button("Retry") {
                    app.store.retry(n.id)
                    BridgeService.start(this)
                }
                column.button("Discard") {
                    confirm("Discard this note?", "The audio is deleted and will never reach the Mac.", "Discard") {
                        app.store.discard(n.id)
                    }
                }
            }
        }
    }

    private fun status(): String = buildList {
        add("Gotchi: ${app.link}")
        app.receivingPercent?.let { add("Receiving $it%") }
        app.problem?.let { add(it) }
        if (!BridgeService.hasBluetooth(this@MainActivity)) add("Blocked: Bluetooth permission missing (open Setup)")
        val route = app.forwarder.route
        when {
            app.settings.receiverUrl == null -> add("Mac: not configured (open Setup)")
            route.blocked != null -> add("Mac: blocked. ${route.blocked}")
            !tailscaleUp() -> add("Mac: Tailscale down")
            route.error != null -> add("Mac: ${route.error}")
            else -> add("Mac: ready")
        }
        app.forwardProblem?.let { add(it) }
    }.joinToString("\n")

    private fun tailscaleUp() = runCatching {
        NetworkInterface.getNetworkInterfaces().asSequence().any { nic ->
            nic.isUp && nic.name.startsWith("tun") &&
                nic.inetAddresses.asSequence().any { isTailscaleAddress(it.address) }
        }
    }.getOrDefault(false)
}
