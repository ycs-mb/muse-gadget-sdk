package dev.cgotchi.bridge.core

import java.io.File
import java.util.Properties

/**
 * Durable audio plus the dedup ledger (§3.4–§3.6). One small fsynced file per note instead of a
 * database: the spec allows "SQLite synchronous=FULL or fsynced sidecar", and this one runs in
 * plain JVM tests with real files.
 *
 * rec/<id>       ledger row, written only after the audio is durable
 * audio/<id>.ogg verified audio, deleted once the row says forwarded or discarded
 * staging/<id>.{part,offer}  receive in progress
 */
class NoteStore(
    private val root: File,
    private val freeSpace: () -> Long = { root.usableSpace },
    private val now: () -> Long = System::currentTimeMillis,
    private val syncDir: (File) -> Unit = ::nioSyncDirectory,
) {
    enum class State {
        QUEUED, QUARANTINED, FORWARDED, DISCARDED;

        val terminal get() = this == FORWARDED || this == DISCARDED
    }

    data class Note(
        val id: String,
        val sha256: String,
        val length: Int,
        val durationMs: Long,
        val recordedAt: Long,
        val partial: Boolean,
        val firstOfferMs: Long,
        val seq: Long = 0,
        val state: State = State.QUEUED,
        val attempts: Int = 0,
        val nextAttemptMs: Long = 0,
        val ackedMs: Long = 0,
        val hashFails: Int = 0,
        val error: String? = null,
    )

    sealed interface Reply {
        data object Stored : Reply
        data class Accept(val offset: Int) : Reply
        data class Reject(val reason: Int, val why: String) : Reply
    }

    private val rows = File(root, "rec")
    private val audioDir = File(root, "audio")
    private val staging = File(root, "staging")

    init {
        listOf(rows, audioDir, staging).forEach { it.mkdirs() }
        syncDir(root)
    }

    fun audio(id: String) = File(audioDir, "$id.ogg")
    private fun part(id: String) = File(staging, "$id.part")
    private fun sidecar(id: String) = File(staging, "$id.offer")

    @Synchronized fun get(id: String): Note? = load(File(rows, id), id)

    // shortcut: reads every row file on each call; fine for ~1k rows, add a cache if the list lags.
    @Synchronized fun notes(): List<Note> =
        rows.list().orEmpty().filterNot { it.endsWith(".tmp") }.mapNotNull { get(it) }.sortedBy { it.seq }

    /** Receives the Gotchi refused to keep retrying (hash failed twice). */
    @Synchronized fun rejected(): List<String> =
        stagedIds().filter { (staged(it)?.hashFails ?: 0) >= 2 }

    /** Decides the answer to an OFFER. STORED is only ever returned on proof of custody (§3.5). */
    @Synchronized fun offer(o: Offer): Reply {
        val id = o.id
        val row = get(id)
        if (row != null) {
            if (row.sha256 != o.sha || row.length != o.length) {
                save(row.copy(error = "Gotchi offered different audio under this ID"))
                return Reply.Reject(2, "Same note ID with different audio")
            }
            if (row.state.terminal) {
                dropStaging(id)
                return Reply.Stored
            }
            if (matches(audio(id), row.sha256, row.length)) return Reply.Stored
            // A row without its audio proves nothing.
            File(rows, id).delete()
            audio(id).delete()
            syncDir(rows)
        }

        var side = staged(id)
        if (side != null && (side.sha256 != o.sha || side.length != o.length)) side = null
        if (side == null) {
            part(id).delete()
            side = stagedFrom(o)
            writeStaged(side)
        }
        if (side.hashFails >= 2) return Reply.Reject(2, "Audio failed its hash check twice")
        if (matches(audio(id), o.sha, o.length)) {
            commit(side)
            return Reply.Stored
        }
        if (part(id).length() > o.length) part(id).delete()
        val have = part(id).length().toInt()
        if (have == o.length) return complete(o)
        if (freeSpace() < o.length - have + COMMIT_OVERHEAD) return Reply.Reject(1, "Phone storage full")
        return Reply.Accept(have)
    }

    /** Not fsynced on purpose (rule 6): the final hash catches a lost tail. */
    fun append(id: String, bytes: ByteArray) = part(id).appendBytes(bytes)

    /** Verify, fsync, rename, fsync directory, write the row — and only then STORED. */
    @Synchronized fun complete(o: Offer): Reply {
        val part = part(o.id)
        val side = staged(o.id) ?: stagedFrom(o)
        if (!matches(part, o.sha, o.length)) {
            part.delete()
            val fails = side.hashFails + 1
            writeStaged(side.copy(hashFails = fails))
            return if (fails == 1) Reply.Accept(0) else Reply.Reject(2, "Audio failed its hash check twice")
        }
        syncFile(part)
        rename(part, audio(o.id))
        commit(side)
        return Reply.Stored
    }

    /** §3.8: drop the prefix. A completed note is never touched. */
    @Synchronized fun gone(id: String) = dropStaging(id)

    @Synchronized fun update(id: String, change: (Note) -> Note) {
        get(id)?.let { save(change(it)) }
    }

    /** Durable Mac receipt first, unlink second. */
    @Synchronized fun markForwarded(id: String) = finish(id, State.FORWARDED)

    @Synchronized fun discard(id: String) {
        dropStaging(id)
        if (get(id)?.state?.terminal == false) finish(id, State.DISCARDED)
    }

    @Synchronized fun retry(id: String) {
        if (get(id) == null) return dropStaging(id)
        update(id) {
            if (it.state.terminal) it
            else it.copy(state = State.QUEUED, attempts = 0, nextAttemptMs = 0, error = null)
        }
    }

    /** New enrolment is a retry trigger for everything quarantined (§3.7). */
    @Synchronized fun retryQuarantined() {
        rejected().forEach(::dropStaging)
        notes().filter { it.state == State.QUARANTINED }.forEach { retry(it.id) }
    }

    /** Startup and periodic housekeeping: finish interrupted steps, then expire. */
    @Synchronized fun reconcile() {
        for (dir in listOf(rows, staging)) {
            dir.listFiles().orEmpty().filter { it.name.endsWith(".tmp") }.forEach { it.delete() }
        }
        for (note in notes()) {
            if (!note.state.terminal) continue
            audio(note.id).delete()
            dropStaging(note.id)
            if (now() - note.ackedMs > RECEIPT_MS) File(rows, note.id).delete()
        }
        // Renamed but not yet in the ledger: re-verify and adopt.
        for (file in audioDir.listFiles().orEmpty()) {
            val id = file.name.removeSuffix(".ogg")
            if (get(id) != null) continue
            val side = staged(id) ?: continue
            if (matches(file, side.sha256, side.length)) commit(side)
        }
        for (id in stagedIds()) {
            val side = staged(id)
            val part = part(id)
            val touched = if (part.exists()) part.lastModified() else side?.firstOfferMs ?: 0
            if (now() - touched <= STAGING_MS) continue
            part.delete()
            if (side == null || side.hashFails < 2) sidecar(id).delete()
        }
    }

    private fun commit(side: Note) {
        syncFile(audio(side.id))
        syncDir(audioDir)
        save(side.copy(seq = (notes().maxOfOrNull { it.seq } ?: 0) + 1, hashFails = 0))
        dropStaging(side.id)
    }

    private fun finish(id: String, state: State) {
        update(id) { it.copy(state = state, ackedMs = now(), error = null) }
        audio(id).delete()
    }

    private fun matches(f: File, sha: String, length: Int) =
        f.isFile && f.length() == length.toLong() && sha256Hex(f) == sha

    private fun stagedFrom(o: Offer) =
        Note(o.id, o.sha, o.length, o.durationMs, o.recordedAt, o.partial, firstOfferMs = now())

    private fun stagedIds() =
        staging.list().orEmpty().filterNot { it.endsWith(".tmp") }.map { it.substringBefore('.') }.distinct()

    private fun staged(id: String) = load(sidecar(id), id)
    private fun writeStaged(n: Note) = writeAtomic(sidecar(n.id), n.toProps(), syncDir)
    private fun save(n: Note) = writeAtomic(File(rows, n.id), n.toProps(), syncDir)

    private fun dropStaging(id: String) {
        part(id).delete()
        sidecar(id).delete()
    }

    private fun load(f: File, id: String): Note? {
        val p = readProps(f) ?: return null
        return runCatching {
            fun s(k: String) = p.getProperty(k)!!
            Note(
                id, s("sha256"), s("length").toInt(), s("durationMs").toLong(), s("recordedAt").toLong(),
                s("partial").toBoolean(), s("firstOfferMs").toLong(), s("seq").toLong(), State.valueOf(s("state")),
                s("attempts").toInt(), s("nextAttemptMs").toLong(), s("ackedMs").toLong(), s("hashFails").toInt(),
                p.getProperty("error"),
            )
        }.getOrNull()
    }

    private fun Note.toProps() = Properties().also { p ->
        fun put(k: String, v: Any) = p.setProperty(k, v.toString())
        put("sha256", sha256)
        put("length", length)
        put("durationMs", durationMs)
        put("recordedAt", recordedAt)
        put("partial", partial)
        put("firstOfferMs", firstOfferMs)
        put("seq", seq)
        put("state", state)
        put("attempts", attempts)
        put("nextAttemptMs", nextAttemptMs)
        put("ackedMs", ackedMs)
        put("hashFails", hashFails)
        error?.let { put("error", it) }
    }

    private companion object {
        const val COMMIT_OVERHEAD = 1L shl 20
        const val STAGING_MS = 7 * 86_400_000L // §3.4
        const val RECEIPT_MS = 90 * 86_400_000L // §3.5
    }
}
