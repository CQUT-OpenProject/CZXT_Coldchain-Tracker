package dev.coldchain.tracker

import java.net.URI
import java.net.URISyntaxException

internal data class Origin(val host: String, val port: Int)

internal fun httpsOrigin(url: String): Origin? {
    val uri = try {
        URI(url).parseServerAuthority()
    } catch (_: URISyntaxException) {
        return null
    }
    val host = uri.host ?: return null
    if (!uri.scheme.equals("https", true) || uri.rawUserInfo != null ||
        uri.rawAuthority.endsWith(":") || uri.port == 0 || uri.port > 65535) return null
    return Origin(host.lowercase(), if (uri.port == -1) 443 else uri.port)
}
