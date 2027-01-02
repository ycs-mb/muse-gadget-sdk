package dev.cgotchi.bridge

import android.app.Application
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import dev.cgotchi.bridge.core.Forwarder
import dev.cgotchi.bridge.core.NoteStore
import dev.cgotchi.bridge.core.PinnedTransport
import java.io.File
import java.io.IOException

/** Directory fsync. java.nio cannot open a directory on Android. */
fun syncDirectory(dir: File) {
    try {
        val fd = Os.open(dir.path, OsConstants.O_RDONLY, 0)
        try {
            Os.fsync(fd)
        } finally {
            Os.close(fd)
        }
    } catch (e: ErrnoException) {
        throw IOException("fsync ${dir.name}", e) // the store's callers treat IOException as "not durable"
    }
}

/** The one store and forwarder shared by the service and the screens, plus live status. */
class BridgeApp : Application() {
    private val dir by lazy { File(noBackupFilesDir, "bridge").apply { mkdirs() } }
    val settings by lazy { Settings(dir) }
    val store by lazy { NoteStore(File(dir, "notes"), syncDir = ::syncDirectory) }
    val forwarder by lazy {
        Forwarder(store, { settings.receiver()?.let(::PinnedTransport) }, File(dir, "route"))
    }

    @Volatile var link = "Not started"
    @Volatile var problem: String? = null
    @Volatile var forwardProblem: String? = null
    @Volatile var receivingPercent: Int? = null
}
