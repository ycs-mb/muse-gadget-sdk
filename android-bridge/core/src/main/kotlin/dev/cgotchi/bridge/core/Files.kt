package dev.cgotchi.bridge.core

import java.io.File
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.nio.channels.FileChannel
import java.nio.file.Files
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardOpenOption.READ
import java.security.MessageDigest
import java.util.Properties

/** Directory fsync on a desktop JVM. Android passes its own (android.system.Os). */
fun nioSyncDirectory(dir: File) = FileChannel.open(dir.toPath(), READ).use { it.force(true) }

internal fun syncFile(f: File) = RandomAccessFile(f, "rw").use { it.fd.sync() }

internal fun rename(from: File, to: File) {
    Files.move(from.toPath(), to.toPath(), ATOMIC_MOVE)
}

/** Write-new, fsync, rename over, fsync directory: readers see the old file or the new one. */
fun writeAtomic(target: File, props: Properties, syncDir: (File) -> Unit) {
    val tmp = File(target.path + ".tmp")
    FileOutputStream(tmp).use {
        props.store(it, null)
        it.fd.sync()
    }
    rename(tmp, target)
    syncDir(target.absoluteFile.parentFile!!)
}

fun readProps(f: File): Properties? =
    if (!f.isFile) null else Properties().apply { f.inputStream().use { load(it) } }

internal fun sha256Hex(f: File): String {
    val digest = MessageDigest.getInstance("SHA-256")
    f.inputStream().use { input ->
        val buf = ByteArray(16 * 1024)
        while (true) {
            val n = input.read(buf)
            if (n < 0) break
            digest.update(buf, 0, n)
        }
    }
    return digest.digest().toHexString()
}
