package dev.cgotchi.bridge.core

import org.json.JSONObject
import java.io.ByteArrayInputStream
import java.io.File
import java.io.IOException
import java.net.Proxy
import java.net.URI
import java.net.URL
import java.security.MessageDigest
import java.security.cert.CertificateException
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import java.util.Base64
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import javax.net.ssl.HostnameVerifier
import javax.net.ssl.HttpsURLConnection
import javax.net.ssl.SSLContext
import javax.net.ssl.X509TrustManager

/** The pasted receiver configuration (§4.2). */
class ReceiverConfig(val url: String, val token: String, val certDer: ByteArray) {
    val fingerprint: String
        get() = MessageDigest.getInstance("SHA-256").digest(certDer).joinToString(":") { "%02X".format(it) }

    override fun toString() = "ReceiverConfig($url, token redacted)"

    companion object {
        /** `{"v":1,"url":"https://…:8444","token":"…","cert":"<base64 DER>"}` */
        fun parse(text: String): ReceiverConfig = try {
            val o = JSONObject(text.trim())
            require(o.getInt("v") == 1)
            val url = o.getString("url")
            val u = URI(url)
            require(u.scheme == "https" && !u.host.isNullOrEmpty() && u.userInfo == null)
            require(u.query == null && u.fragment == null && (u.path.isEmpty() || u.path == "/"))
            val token = o.getString("token")
            require(token.isNotEmpty() && token.all { it.code in 0x21..0x7e })
            val der = Base64.getDecoder().decode(o.getString("cert"))
            val cert = CertificateFactory.getInstance("X.509").generateCertificate(ByteArrayInputStream(der))
            require(cert.encoded.contentEquals(der))
            ReceiverConfig(url, token, der)
        } catch (e: Exception) {
            // No cause: parser messages quote their input, which contains the token.
            throw IllegalArgumentException("Not a valid v1 receiver configuration line")
        }
    }
}

/** HTTPS POST that trusts exactly the pasted certificate and never follows a redirect. */
class PinnedTransport(private val config: ReceiverConfig) : Transport {
    override fun post(headers: Map<String, String>, body: File): Response {
        var mismatch = false
        fun pinned(cert: Any?) = (cert as? X509Certificate)?.encoded?.contentEquals(config.certDer) == true
        val trust = object : X509TrustManager {
            override fun checkServerTrusted(chain: Array<X509Certificate>, authType: String) {
                if (!pinned(chain.firstOrNull())) {
                    mismatch = true
                    throw CertificateException("certificate pin mismatch")
                }
            }

            override fun checkClientTrusted(chain: Array<X509Certificate>, authType: String) =
                throw CertificateException("not a server")

            override fun getAcceptedIssuers() = emptyArray<X509Certificate>()
        }
        val tls = SSLContext.getInstance("TLS").apply { init(null, arrayOf(trust), null) }
        val c = URL(config.url.trimEnd('/') + "/notes").openConnection(Proxy.NO_PROXY) as HttpsURLConnection
        var stall = watchdog.schedule({ c.disconnect() }, STALL_S, TimeUnit.SECONDS)
        try {
            c.sslSocketFactory = tls.socketFactory
            // The pin is the identity; a self-signed receiver certificate need not name its address.
            c.hostnameVerifier = HostnameVerifier { _, s -> pinned(s.peerCertificates.firstOrNull()) }
            c.instanceFollowRedirects = false
            c.connectTimeout = 15_000
            c.readTimeout = 60_000
            c.requestMethod = "POST"
            c.doOutput = true
            c.useCaches = false
            headers.forEach(c::setRequestProperty)
            c.setRequestProperty("Authorization", "Bearer ${config.token}")
            c.setFixedLengthStreamingMode(body.length())
            c.outputStream.use { out ->
                body.inputStream().use { input ->
                    val buf = ByteArray(16 * 1024)
                    while (true) {
                        val n = input.read(buf)
                        if (n < 0) break
                        out.write(buf, 0, n)
                        stall.cancel(false) // progress: push the 60 s deadline out
                        stall = watchdog.schedule({ c.disconnect() }, STALL_S, TimeUnit.SECONDS)
                    }
                }
            }
            stall.cancel(false) // the read timeout covers the response
            val status = c.responseCode
            val stream = if (status < 400) c.inputStream else c.errorStream
            val reply = stream?.use { s ->
                val buf = ByteArray(16 * 1024)
                var size = 0
                while (size < buf.size) {
                    val n = s.read(buf, size, buf.size - size)
                    if (n < 0) break
                    size += n
                }
                String(buf, 0, size)
            }.orEmpty()
            return Response(status, reply, c.getHeaderField("Retry-After")?.trim()?.toLongOrNull())
        } catch (e: IOException) {
            throw if (mismatch) PinMismatch() else e
        } finally {
            stall.cancel(false)
            c.disconnect()
        }
    }

    private companion object {
        const val STALL_S = 60L
        val watchdog = Executors.newSingleThreadScheduledExecutor { Thread(it).apply { isDaemon = true } }
    }
}

/** Tailscale's ranges: 100.64.0.0/10 and fd7a:115c:a1e0::/48. */
fun isTailscaleAddress(a: ByteArray): Boolean = when (a.size) {
    4 -> a[0].toInt() == 100 && a[1].toInt() and 0xC0 == 0x40
    16 -> a.copyOf(6).toHexString() == "fd7a115ca1e0"
    else -> false
}
