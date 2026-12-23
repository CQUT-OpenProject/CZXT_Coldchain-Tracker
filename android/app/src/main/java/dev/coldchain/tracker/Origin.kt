package dev.coldchain.tracker

import java.net.URI
import java.net.URISyntaxException

/** 规范化后的 HTTPS 源标识（小写主机名 + 端口号）。 */
internal data class Origin(val host: String, val port: Int)

/**
 * 解析并校验受信任的 HTTPS 源：
 * - 拒绝非 https 协议、携带 userinfo（如 user:pass@host）、空端口后缀（host:）以及非法端口范围；
 * - 未显式指定端口时规范化为默认 HTTPS 端口 443。
 */
internal fun httpsOrigin(url: String): Origin? {
    val uri = try {
        URI(url).parseServerAuthority()
    } catch (_: URISyntaxException) {
        return null
    }
    val host = uri.host ?: return null
    val isHttps = uri.scheme.equals("https", ignoreCase = true)
    val hasInvalidAuthority =
        uri.rawUserInfo != null || uri.rawAuthority.endsWith(":") || uri.port == 0 || uri.port > 65535
    if (!isHttps || hasInvalidAuthority) {
        return null
    }
    val normalizedPort = if (uri.port == -1) 443 else uri.port
    return Origin(host.lowercase(), normalizedPort)
}
