package dev.coldchain.tracker

import org.junit.Assert.*
import org.junit.Test

class OriginTest {
    @Test fun strictHttps() {
        val origin = httpsOrigin("https://EXAMPLE.org/app")
        assertEquals(Origin("example.org", 443), origin)
        assertEquals(origin, httpsOrigin("https://example.org:443/?next=1"))
        assertNotEquals(origin, httpsOrigin("https://example.org:444"))
        assertNotEquals(origin, httpsOrigin("https://example.org.example.com"))
        listOf("http://example.org", "https://user@example.org", "https://example.org:",
            "https://example.org:65536", "data:text/plain,x", "//example.org").forEach {
            assertNull(httpsOrigin(it))
        }
    }
}
