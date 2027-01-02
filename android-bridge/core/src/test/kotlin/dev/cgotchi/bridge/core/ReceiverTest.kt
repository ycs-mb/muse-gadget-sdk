package dev.cgotchi.bridge.core

import com.sun.net.httpserver.HttpsConfigurator
import com.sun.net.httpserver.HttpsServer
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.ClassRule
import org.junit.Test
import org.junit.rules.ExternalResource
import org.junit.rules.TemporaryFolder
import java.io.File
import java.net.InetAddress
import java.net.InetSocketAddress
import java.security.KeyStore
import java.security.MessageDigest
import java.util.Base64
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext

class ReceiverTest {
    private fun json(url: String = "https://100.101.102.103:8444", token: String = "abc", cert: String = certB64, v: Int = 1) =
        """{"v":$v,"url":"$url","token":"$token","cert":"$cert"}"""

    @Test fun parsesPasteLine() {
        val c = ReceiverConfig.parse("  " + json() + "\n")
        assertEquals("https://100.101.102.103:8444", c.url)
        assertEquals("abc", c.token)
        assertArrayEquals(certDer, c.certDer)
        val hex = MessageDigest.getInstance("SHA-256").digest(certDer).joinToString(":") { "%02X".format(it) }
        assertEquals(hex, c.fingerprint)
        assertTrue("token must not leak into logs", "abc" !in c.toString())
    }

    @Test fun rejectsBadPastes() {
        val bad = listOf(
            "", "abc", json(v = 2), json(url = "http://100.1.1.1:8444"), json(url = "https://"),
            json(url = "https://user@host:8444"), json(url = "https://host:8444/x?y=1"), json(token = ""),
            json(token = "a b"), json(token = "a\\nb"), json(cert = "!!"), json(cert = "aGVsbG8="),
        )
        for (b in bad) assertThrows(b, IllegalArgumentException::class.java) { ReceiverConfig.parse(b) }
    }

    @Test fun postsToNotesWithBearerTokenAndExactBody() {
        val body = tmp.newFile().apply { writeBytes(ByteArray(70_000) { it.toByte() }) }
        val t = PinnedTransport(ReceiverConfig(base, "secret", certDer))
        val r = t.post(mapOf("X-Note-Id" to "ab", "Content-Type" to "audio/ogg"), body)
        assertEquals(201, r.status)
        assertEquals("POST /notes Bearer secret ab audio/ogg", server.line)
        assertArrayEquals(body.readBytes(), server.body)
        assertEquals("reply", r.body)
    }

    @Test fun otherCertificateIsPinMismatch() {
        val other = makeKeyStore("other").getCertificate("k").encoded
        val t = PinnedTransport(ReceiverConfig(base, "secret", other))
        server.line = null
        assertThrows(PinMismatch::class.java) { t.post(emptyMap(), tmp.newFile()) }
        assertEquals("bearer must never reach an unpinned peer", null, server.line)
    }

    @Test fun redirectIsNotFollowed() {
        val t = PinnedTransport(ReceiverConfig("$base/redirect", "secret", certDer))
        assertEquals(302, t.post(emptyMap(), tmp.newFile()).status)
    }

    @Test fun tailscaleAddressRanges() {
        fun ts(a: String) = isTailscaleAddress(InetAddress.getByName(a).address)
        assertTrue(ts("100.64.0.1"))
        assertTrue(ts("100.127.255.254"))
        assertTrue(ts("fd7a:115c:a1e0::1"))
        assertEquals(false, ts("100.128.0.1"))
        assertEquals(false, ts("100.63.0.1"))
        assertEquals(false, ts("192.168.1.2"))
        assertEquals(false, ts("fd00::1"))
    }

    class Server : ExternalResource() {
        @Volatile var line: String? = null
        @Volatile var body = ByteArray(0)
        private lateinit var https: HttpsServer
        val port get() = https.address.port

        override fun before() {
            val kmf = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm())
            kmf.init(keyStore, PASS)
            val ctx = SSLContext.getInstance("TLS").apply { init(kmf.keyManagers, null, null) }
            https = HttpsServer.create(InetSocketAddress(InetAddress.getLoopbackAddress(), 0), 0)
            https.httpsConfigurator = HttpsConfigurator(ctx)
            https.createContext("/") { x ->
                val h = x.requestHeaders
                line = "${x.requestMethod} ${x.requestURI} ${h.getFirst("Authorization")} ${h.getFirst("X-Note-Id")} ${h.getFirst("Content-Type")}"
                body = x.requestBody.readBytes()
                if (x.requestURI.path.startsWith("/redirect")) {
                    x.responseHeaders.add("Location", "/notes")
                    x.sendResponseHeaders(302, -1)
                } else {
                    x.sendResponseHeaders(201, 5)
                    x.responseBody.write("reply".toByteArray())
                }
                x.close()
            }
            https.start()
        }

        override fun after() = https.stop(0)
    }

    companion object {
        private val PASS = "changeit".toCharArray() // throwaway store generated per test run

        @get:ClassRule(order = 0) @JvmStatic val tmp = TemporaryFolder()
        @get:ClassRule(order = 1) @JvmStatic val server = Server()

        private val keyStore by lazy { makeKeyStore("server") }
        private val certDer by lazy { keyStore.getCertificate("k").encoded }
        private val certB64 by lazy { Base64.getEncoder().encodeToString(certDer) }
        private val base by lazy {
            val host = InetAddress.getLoopbackAddress().hostAddress!!
            "https://${if (':' in host) "[$host]" else host}:${server.port}"
        }

        /** Self-signed certificate with no name matching the address: only the pin can make it pass. */
        private fun makeKeyStore(name: String): KeyStore {
            val file = File(tmp.root, "$name.p12")
            val keytool = File(System.getProperty("java.home"), "bin/keytool").path
            val p = ProcessBuilder(
                keytool, "-genkeypair", "-alias", "k", "-keyalg", "EC", "-dname", "CN=cgotchi-test",
                "-validity", "2", "-storetype", "PKCS12", "-keystore", file.path,
                "-storepass", String(PASS), "-keypass", String(PASS),
            ).redirectErrorStream(true).start()
            val out = p.inputStream.bufferedReader().readText()
            check(p.waitFor() == 0) { out }
            return KeyStore.getInstance("PKCS12").apply { file.inputStream().use { load(it, PASS) } }
        }
    }
}
