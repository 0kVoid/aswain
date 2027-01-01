package com.aswain.mobile

import android.webkit.CookieManager

/**
 * Removes SoundCloud auth/session cookies from the WebView cookie jar while keeping
 * third-party cookies (Google, Apple, ...) so provider sign-in stays convenient.
 *
 * The mobile SoundCloud site keeps its web session in cookies on several hosts:
 * `oauth_token` / `oauth_refresh_token` on soundcloud.com hosts and `_soundcloud_session`
 * on api-auth.soundcloud.com. A stale one makes `m.soundcloud.com/signin` silently
 * bounce through `secure.soundcloud.com/web-auth` -> `/signin/callback` ->
 * `/signin/post-signin-redirect`, where the page waits forever for `/me` (the app token
 * is missing), so the login/registration form never appears.
 */
object WebAuthCookies {
    private val soundCloudHosts = listOf(
        "https://soundcloud.com",
        "https://www.soundcloud.com",
        "https://m.soundcloud.com",
        "https://secure.soundcloud.com",
        "https://api-auth.soundcloud.com",
        "https://api-v2.soundcloud.com",
        "https://api-mobi.soundcloud.com",
        "https://api-music.soundcloud.com",
        "https://api.soundcloud.com"
    )

    private val domainScoped = listOf(
        "https://soundcloud.com",
        "https://www.soundcloud.com",
        "https://m.soundcloud.com",
        "https://secure.soundcloud.com"
    )

    private const val EXPIRED = "Max-Age=0; Expires=Thu, 01 Jan 1970 00:00:00 GMT; Path=/"

    fun clearSoundCloudCookies() {
        try {
            val cm = CookieManager.getInstance()
            val names = linkedSetOf("oauth_token", "oauth_refresh_token", "_soundcloud_session")
            for (host in soundCloudHosts) {
                val cookie = try {
                    cm.getCookie(host)
                } catch (_: Exception) {
                    null
                } ?: continue
                for (part in cookie.split(';')) {
                    val name = part.substringBefore('=', "").trim()
                    if (name.isNotEmpty()) names.add(name)
                }
            }
            for (host in soundCloudHosts) {
                for (name in names) {
                    try {
                        cm.setCookie(host, "$name=; $EXPIRED")
                    } catch (_: Exception) {
                    }
                }
            }
            for (host in domainScoped) {
                for (name in names) {
                    try {
                        cm.setCookie(host, "$name=; $EXPIRED; Domain=.soundcloud.com")
                        cm.setCookie(host, "$name=; $EXPIRED; Domain=soundcloud.com")
                    } catch (_: Exception) {
                    }
                }
            }
            cm.flush()
        } catch (_: Exception) {
        }
    }
}
