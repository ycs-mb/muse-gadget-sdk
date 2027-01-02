package dev.cgotchi.bridge

import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.security.keystore.KeyProtection
import dev.cgotchi.bridge.core.Hmac
import dev.cgotchi.bridge.core.ReceiverConfig
import dev.cgotchi.bridge.core.readProps
import dev.cgotchi.bridge.core.writeAtomic
import java.io.File
import java.security.KeyStore
import java.util.Base64
import java.util.Properties
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.Mac
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * Enrolment and receiver configuration, under noBackupFilesDir. Secrets are in Android Keystore:
 * the enrolment key is imported and never read back, the token is stored AES-GCM encrypted.
 * Neither key requires user authentication or an unlocked screen.
 */
class Settings(dir: File) {
    private val enrolment = File(dir, "enrolment")
    private val receiver = File(dir, "receiver")
    private val keys = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }

    val enrolledAddress: String? get() = readProps(enrolment)?.getProperty("address")

    fun hmac(): Hmac? {
        val key = keys.getKey(ENROL_ALIAS, null) as? SecretKey ?: return null
        return Hmac { data ->
            Mac.getInstance("HmacSHA256").run {
                init(key)
                doFinal(data)
            }
        }
    }

    /** Only after the Gotchi answered ENROLLED 0, so a failed replacement keeps the old pairing. */
    fun saveEnrolment(address: String, rawKey: ByteArray) {
        keys.setEntry(
            ENROL_ALIAS,
            KeyStore.SecretKeyEntry(SecretKeySpec(rawKey, "HmacSHA256")),
            KeyProtection.Builder(KeyProperties.PURPOSE_SIGN).build(),
        )
        writeAtomic(enrolment, Properties().apply { setProperty("address", address) }, ::syncDirectory)
    }

    fun forgetEnrolment() {
        enrolment.delete()
        keys.deleteEntry(ENROL_ALIAS)
    }

    fun receiver(): ReceiverConfig? {
        val p = readProps(receiver) ?: return null
        fun bytes(k: String) = Base64.getDecoder().decode(p.getProperty(k))
        val cipher = Cipher.getInstance(AES).apply {
            init(Cipher.DECRYPT_MODE, tokenKey(), GCMParameterSpec(128, bytes("iv")))
        }
        return ReceiverConfig(p.getProperty("url"), String(cipher.doFinal(bytes("token"))), bytes("cert"))
    }

    val receiverUrl: String? get() = readProps(receiver)?.getProperty("url")

    fun saveReceiver(c: ReceiverConfig) {
        val cipher = Cipher.getInstance(AES).apply { init(Cipher.ENCRYPT_MODE, tokenKey()) }
        fun text(b: ByteArray) = Base64.getEncoder().encodeToString(b)
        val p = Properties()
        p.setProperty("url", c.url)
        p.setProperty("cert", text(c.certDer))
        p.setProperty("token", text(cipher.doFinal(c.token.toByteArray())))
        p.setProperty("iv", text(cipher.iv))
        writeAtomic(receiver, p, ::syncDirectory)
    }

    private fun tokenKey(): SecretKey =
        keys.getKey(TOKEN_ALIAS, null) as? SecretKey
            ?: KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore").run {
                init(
                    KeyGenParameterSpec.Builder(TOKEN_ALIAS, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                        .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                        .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                        .build(),
                )
                generateKey()
            }

    private companion object {
        const val ENROL_ALIAS = "cgotchi-enrolment"
        const val TOKEN_ALIAS = "cgotchi-token"
        const val AES = "AES/GCM/NoPadding"
    }
}
