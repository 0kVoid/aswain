package com.aswain.mobile

import android.util.Base64
import okhttp3.MediaType
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import org.json.JSONArray
import org.json.JSONObject
import java.util.concurrent.TimeUnit
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.min

enum class RefreshResult { SUCCESS, NO_REFRESH_TOKEN, INVALID_GRANT, TRANSIENT_ERROR }

private fun parseJwtPayload(token: String): JSONObject? {
    val parts = token.split('.')
    if (parts.size < 2) return null
    return try {
        val raw = Base64.decode(parts[1], Base64.URL_SAFE or Base64.NO_WRAP or Base64.NO_PADDING)
        JSONObject(String(raw, Charsets.UTF_8))
    } catch (_: Exception) {
        null
    }
}

private fun parseJwtExp(token: String): Long = parseJwtPayload(token)?.optLong("exp", 0L) ?: 0L
private fun parseJwtClientId(token: String): String = parseJwtPayload(token)?.optString("client_id", "") ?: ""

data class HttpResult(val code: Int = 0, val body: String = "", val error: String = "") {
    val ok: Boolean get() = code in 200..299
    val message: String
        get() = when {
            error.isNotEmpty() -> error
            code > 0 -> "HTTP $code"
            else -> "Request failed"
        }
}

data class SessionCheck(
    val user: User? = null,
    val error: String = "",
    val authInvalid: Boolean = false,
    val transient: Boolean = false,
)

data class DiscoverData(
    val sections: List<MixSection> = emptyList(),
    val charts: List<Track> = emptyList(),
    val error: String = "",
)

class SoundCloudApi(val prefs: Prefs) {
    private val client = OkHttpClient.Builder()
        .connectTimeout(15, TimeUnit.SECONDS)
        .readTimeout(25, TimeUnit.SECONDS)
        .writeTimeout(25, TimeUnit.SECONDS)
        .callTimeout(35, TimeUnit.SECONDS)
        .followRedirects(true)
        .followSslRedirects(true)
        .retryOnConnectionFailure(true)
        .build()

    private val jsonMedia = "application/json; charset=utf-8".toMediaType()
    private val formMedia = "application/x-www-form-urlencoded".toMediaType()
    private val refreshLock = Any()
    private val userAgent =
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36"

    private val trackCache = object : LinkedHashMap<Long, Track>(256, 0.75f, true) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<Long, Track>?): Boolean = size > 2500
    }
    private val playlistCache = HashMap<String, Playlist>()

    @Volatile
    var token: String = prefs.token
        private set

    @Volatile
    var refreshToken: String = prefs.refreshToken
        private set

    /** Bumped only when the session is explicitly replaced or cleared (not on token refresh). */
    @Volatile
    var sessionEpoch: Long = 0L
        private set

    @Volatile
    private var tokenExpiresAtSec: Long = 0L
    @Volatile
    private var deadRefreshToken: String = ""

    /** Invoked after a successful refresh with (oldToken, newToken, newRefreshToken). */
    var onTokensRefreshed: ((String, String, String) -> Unit)? = null

    @Volatile
    var clientId: String = prefs.clientId
        private set

    init {
        tokenExpiresAtSec = parseJwtExp(token)
    }

    @Volatile
    var appVersion: String = prefs.appVersion
        private set

    @Volatile
    var meUserId: Long = prefs.meUserId

    val likedIds: MutableSet<Long> = java.util.Collections.synchronizedSet(LinkedHashSet(prefs.csvToLongs(prefs.likedCsv)))
    val followedIds: MutableSet<Long> = java.util.Collections.synchronizedSet(LinkedHashSet(prefs.csvToLongs(prefs.followedCsv)))
    val repostedIds: MutableSet<Long> = java.util.Collections.synchronizedSet(LinkedHashSet(prefs.csvToLongs(prefs.repostedCsv)))

    val hasToken: Boolean get() = token.isNotEmpty()

    fun setSession(newToken: String, newClientId: String = "", newRefreshToken: String = "") {
        val clean = newToken.trim()
        val sameToken = clean == token
        token = clean
        prefs.token = token
        if (newClientId.isNotEmpty()) {
            clientId = newClientId
            prefs.clientId = newClientId
        } else if (clientId.isEmpty()) {
            val claimCid = parseJwtClientId(clean)
            if (claimCid.isNotEmpty()) {
                clientId = claimCid
                prefs.clientId = claimCid
            }
        }
        if (newRefreshToken.isNotEmpty()) {
            refreshToken = newRefreshToken
            prefs.refreshToken = newRefreshToken
        } else if (!sameToken) {
            // Switching to another token must not inherit the previous account's refresh token.
            refreshToken = ""
            prefs.refreshToken = ""
        }
        deadRefreshToken = ""
        tokenExpiresAtSec = parseJwtExp(token)
        sessionEpoch++
    }

    fun clearSession() {
        token = ""
        prefs.token = ""
        refreshToken = ""
        prefs.refreshToken = ""
        deadRefreshToken = ""
        tokenExpiresAtSec = 0L
        meUserId = 0
        prefs.meUserId = 0
        sessionEpoch++
    }

    fun adoptRefreshToken(oauthToken: String, newRefreshToken: String): Boolean {
        if (oauthToken.isEmpty() || newRefreshToken.isEmpty()) return false
        if (oauthToken != token || refreshToken.isNotEmpty()) return false
        refreshToken = newRefreshToken
        prefs.refreshToken = newRefreshToken
        deadRefreshToken = ""
        return true
    }

    fun isRefreshDead(): Boolean {
        val r = refreshToken
        return r.isEmpty() || (deadRefreshToken.isNotEmpty() && deadRefreshToken == r)
    }

    fun refreshSession(failedToken: String = ""): RefreshResult {
        synchronized(refreshLock) {
            val oldToken = token
            if (oldToken.isEmpty()) return RefreshResult.NO_REFRESH_TOKEN
            if (failedToken.isNotEmpty() && oldToken != failedToken) return RefreshResult.SUCCESS
            val refresh = refreshToken
            if (refresh.isEmpty()) return RefreshResult.NO_REFRESH_TOKEN
            if (deadRefreshToken.isNotEmpty() && deadRefreshToken == refresh) return RefreshResult.INVALID_GRANT
            var cid = parseJwtClientId(oldToken)
            if (cid.isEmpty()) cid = clientId
            if (cid.isEmpty()) {
                if (ensureClientId(false)) cid = clientId
                if (cid.isEmpty()) cid = parseJwtClientId(oldToken)
            }
            if (cid.isEmpty()) return RefreshResult.TRANSIENT_ERROR
            val body = "grant_type=refresh_token&refresh_token=" + urlEncode(refresh) +
                "&client_id=" + urlEncode(cid)
            val headers = linkedMapOf(
                "Accept" to "application/json",
                "Origin" to "https://soundcloud.com",
                "Referer" to "https://soundcloud.com/",
            )
            val resp = execute("POST", "https://secure.soundcloud.com/oauth/token", headers, body, formMedia)
            if (resp.code == 0) return RefreshResult.TRANSIENT_ERROR
            if (!resp.ok) {
                if (resp.code == 400 || resp.code == 401) {
                    val err = try {
                        (parseJson(resp.body) as? JSONObject)?.str("error") ?: ""
                    } catch (_: Exception) {
                        ""
                    }
                    if (err == "invalid_grant") {
                        if (token == oldToken && refreshToken == refresh) deadRefreshToken = refresh
                        return RefreshResult.INVALID_GRANT
                    }
                }
                return RefreshResult.TRANSIENT_ERROR
            }
            val j = parseJson(resp.body) as? JSONObject ?: return RefreshResult.TRANSIENT_ERROR
            val newToken = j.str("access_token")
            if (newToken.isEmpty()) return RefreshResult.TRANSIENT_ERROR
            var newRefresh = j.str("refresh_token")
            if (newRefresh.isEmpty()) newRefresh = refresh
            val expiresIn = j.i64("expires_in")
            var newExp = parseJwtExp(newToken)
            if (newExp <= 0L && expiresIn > 0L) newExp = System.currentTimeMillis() / 1000 + expiresIn
            if (token != oldToken) return RefreshResult.SUCCESS
            token = newToken
            prefs.token = newToken
            refreshToken = newRefresh
            prefs.refreshToken = newRefresh
            deadRefreshToken = ""
            tokenExpiresAtSec = newExp
            try {
                onTokensRefreshed?.invoke(oldToken, newToken, newRefresh)
            } catch (_: Exception) {
            }
            return RefreshResult.SUCCESS
        }
    }

    private fun ensureFreshToken(): Boolean {
        val tok = token
        if (tok.isEmpty()) return true
        var exp = tokenExpiresAtSec
        if (exp <= 0L) {
            exp = parseJwtExp(tok)
            if (exp <= 0L) return true
            if (token == tok) tokenExpiresAtSec = exp
        }
        val now = System.currentTimeMillis() / 1000
        if (now + 120 < exp) return true
        if (isRefreshDead()) return false
        return refreshSession(tok) == RefreshResult.SUCCESS
    }

    // ---------------------------------------------------------------- HTTP

    fun urlEncode(value: String): String {
        val sb = StringBuilder()
        for (b in value.toByteArray(Charsets.UTF_8)) {
            val c = b.toInt() and 0xFF
            val ch = c.toChar()
            if (ch in 'A'..'Z' || ch in 'a'..'z' || ch in '0'..'9' || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
                sb.append(ch)
            } else {
                sb.append('%').append(String.format("%02X", c))
            }
        }
        return sb.toString()
    }

    private fun execute(
        method: String,
        url: String,
        headers: Map<String, String>,
        body: String?,
        bodyMedia: MediaType = jsonMedia,
    ): HttpResult {
        return try {
            val builder = Request.Builder().url(url).header("User-Agent", userAgent)
            for ((k, v) in headers) builder.header(k, v)
            val reqBody = when {
                body != null -> body.toRequestBody(bodyMedia)
                method == "POST" || method == "PUT" -> "".toRequestBody(null)
                else -> null
            }
            builder.method(method, reqBody)
            client.newCall(builder.build()).execute().use { resp ->
                val text = resp.body?.string() ?: ""
                HttpResult(code = resp.code, body = text)
            }
        } catch (e: Exception) {
            HttpResult(error = e.message ?: e.javaClass.simpleName)
        }
    }

    private fun apiHeaders(includeAuth: Boolean = true): MutableMap<String, String> {
        val h = linkedMapOf(
            "Accept" to "application/json",
            "Cache-Control" to "no-cache",
            "Pragma" to "no-cache",
            "Origin" to "https://soundcloud.com",
            "Referer" to "https://soundcloud.com/",
        )
        if (includeAuth && token.isNotEmpty()) h["Authorization"] = "OAuth $token"
        return h
    }

    @Synchronized
    fun ensureClientId(forceRefresh: Boolean = false): Boolean {
        if (!forceRefresh && clientId.isNotEmpty()) return true
        val page = execute("GET", "https://soundcloud.com/discover", mapOf("Accept" to "text/html"), null)
        if (!page.ok) return false
        val html = page.body
        Regex("__sc_version=\"([0-9]{6,14})\"").find(html)?.groupValues?.getOrNull(1)?.let {
            appVersion = it
            prefs.appVersion = it
        }
        val scripts = LinkedHashSet<String>()
        Regex("https://a-v2\\.sndcdn\\.com/assets/[^\"'\\s]+\\.js").findAll(html).forEach { scripts.add(it.value) }
        if (scripts.isEmpty()) {
            Regex("https://[^\"'\\s]+\\.js").findAll(html).forEach { scripts.add(it.value) }
        }
        val list = scripts.toList()
        val start = max(0, list.size - 8)
        for (i in list.size - 1 downTo start) {
            val js = execute("GET", list[i], emptyMap(), null)
            if (!js.ok) continue
            val found = Regex("client_id\\s*:\\s*\"([a-zA-Z0-9]{20,40})\"").find(js.body)?.groupValues?.getOrNull(1)
            if (!found.isNullOrEmpty()) {
                clientId = found
                prefs.clientId = found
                return true
            }
        }
        return false
    }

    fun appendClientId(urlOrPath: String): String {
        var out = urlOrPath
        val cid = clientId
        if (!out.startsWith("http")) {
            if (!out.startsWith("/")) out = "/$out"
            out = "https://api-v2.soundcloud.com$out"
        }
        if (cid.isNotEmpty() && !out.contains("client_id=")) {
            out += if (out.contains('?')) "&client_id=" else "?client_id="
            out += urlEncode(cid)
        }
        return out
    }

    fun apiGet(pathOrUrl: String, allowClientIdRetry: Boolean = true): HttpResult {
        if (!ensureClientId(false)) return HttpResult(error = "Unable to resolve SoundCloud client_id")
        ensureFreshToken()
        val tokenUsed = token
        var resp = execute("GET", appendClientId(pathOrUrl), apiHeaders(), null)
        if ((resp.code == 401 || resp.code == 403) && tokenUsed.isNotEmpty()) {
            // Expired or revoked access token: refresh once and replay.
            if (refreshSession(tokenUsed) == RefreshResult.SUCCESS) {
                resp = execute("GET", appendClientId(pathOrUrl), apiHeaders(), null)
            }
        }
        if ((resp.code == 401 || resp.code == 403) && allowClientIdRetry) {
            if (ensureClientId(true)) {
                resp = execute("GET", appendClientId(pathOrUrl), apiHeaders(), null)
            }
        }
        return resp
    }

    private fun buildActionUrl(path: String): String {
        ensureClientId(false)
        var url = appendClientId(path)
        if (appVersion.isNotEmpty()) {
            url += if (url.contains('?')) "&app_version=" else "?app_version="
            url += urlEncode(appVersion)
        }
        url += if (url.contains('?')) "&app_locale=en" else "?app_locale=en"
        return url
    }

    private fun authHeaders(fixedToken: String): MutableMap<String, String> {
        val h = linkedMapOf(
            "Accept" to "application/json",
            "Cache-Control" to "no-cache",
            "Pragma" to "no-cache",
            "Origin" to "https://soundcloud.com",
            "Referer" to "https://soundcloud.com/",
        )
        if (fixedToken.isNotEmpty()) h["Authorization"] = "OAuth $fixedToken"
        return h
    }

    private fun parseMe(resp: HttpResult): User? {
        if (!resp.ok) return null
        val j = parseJson(resp.body) as? JSONObject ?: return null
        val u = parseUserJson(j)
        return if (u.id > 0) u else null
    }

    /**
     * Validates the stored OAuth token without throwing away a healthy session on transient
     * failures. SoundCloud returns 401/403 both for genuinely revoked tokens and for a stale
     * client_id or momentary edge hiccups, so we refresh client_id once, retry briefly and only
     * report authInvalid after the token itself is still rejected.
     */
    fun verifySession(): SessionCheck {
        val startEpoch = sessionEpoch
        if (token.isEmpty()) return SessionCheck(error = "Sign in required", authInvalid = true)
        fun meUrl(useClientId: Boolean): String {
            val cid = if (useClientId) clientId else ""
            return if (cid.isNotEmpty()) {
                "https://api-v2.soundcloud.com/me?client_id=" + urlEncode(cid)
            } else {
                "https://api-v2.soundcloud.com/me"
            }
        }
        fun call(useClientId: Boolean, tok: String): HttpResult {
            if (sessionEpoch != startEpoch || token != tok) return HttpResult(error = "Session changed")
            return execute("GET", meUrl(useClientId), authHeaders(tok), null)
        }
        fun accepted(resp: HttpResult, tok: String): SessionCheck? {
            val u = parseMe(resp) ?: return null
            if (token == tok) {
                meUserId = u.id
                prefs.meUserId = u.id
            }
            return SessionCheck(user = u)
        }
        fun expiredOrTransient(hadRefreshSuccess: Boolean): SessionCheck {
            return if (!hadRefreshSuccess && (refreshToken.isEmpty() || isRefreshDead())) {
                SessionCheck(error = "Session expired", authInvalid = true)
            } else {
                SessionCheck(error = "Session refresh failed", transient = true)
            }
        }

        if (clientId.isEmpty()) ensureClientId(false)
        // Proactively rotate a token that is about to expire (ignores transient errors).
        if (refreshToken.isNotEmpty() && !isRefreshDead()) ensureFreshToken()
        if (sessionEpoch != startEpoch) return SessionCheck(error = "Session changed", transient = true)
        var authToken = token
        var hadRefreshSuccess = false
        var resp = call(true, authToken)
        accepted(resp, authToken)?.let { return it }

        if (resp.code == 401 || resp.code == 403) {
            if (sessionEpoch != startEpoch || token != authToken) return SessionCheck(error = "Session changed", transient = true)
            // A stale client_id is the usual reason an otherwise valid OAuth token gets rejected.
            if (ensureClientId(true)) resp = call(true, authToken)
            accepted(resp, authToken)?.let { return it }
            if (resp.code == 401 || resp.code == 403) {
                // Retry the bare endpoint without client_id before judging the token.
                resp = call(false, authToken)
                accepted(resp, authToken)?.let { return it }
            }
        }

        if (resp.code == 401 || resp.code == 403) {
            if (sessionEpoch != startEpoch || token != authToken) return SessionCheck(error = "Session changed", transient = true)
            // Access token expired or revoked: try the refresh flow before declaring the session dead.
            when (refreshSession(authToken)) {
                RefreshResult.SUCCESS -> {
                    hadRefreshSuccess = true
                    if (sessionEpoch != startEpoch) return SessionCheck(error = "Session changed", transient = true)
                    authToken = token
                    resp = call(true, authToken)
                    accepted(resp, authToken)?.let { return it }
                    if (resp.code == 401 || resp.code == 403) {
                        resp = call(false, authToken)
                        accepted(resp, authToken)?.let { return it }
                    }
                }
                RefreshResult.NO_REFRESH_TOKEN, RefreshResult.INVALID_GRANT -> {
                    return SessionCheck(error = "Session expired", authInvalid = true)
                }
                RefreshResult.TRANSIENT_ERROR -> {
                    return SessionCheck(error = "Session refresh failed", transient = true)
                }
            }
        }

        if (resp.code == 401 || resp.code == 403) {
            try {
                Thread.sleep(700)
            } catch (_: InterruptedException) {
                return SessionCheck(error = "Cancelled", transient = true)
            }
            resp = call(false, authToken)
            accepted(resp, authToken)?.let { return it }
            if (resp.code == 401 || resp.code == 403) {
                return expiredOrTransient(hadRefreshSuccess)
            }
        }

        // Network hiccup, timeout, 429 or 5xx: retry with a short backoff and never invalidate.
        for (attempt in 0 until 2) {
            if (sessionEpoch != startEpoch || token != authToken) return SessionCheck(error = "Session changed", transient = true)
            try {
                Thread.sleep(if (attempt == 0) 500L else 1200L)
            } catch (_: InterruptedException) {
                return SessionCheck(error = "Cancelled", transient = true)
            }
            resp = call(false, authToken)
            accepted(resp, authToken)?.let { return it }
            if (resp.code == 401 || resp.code == 403) {
                // Re-check with a fresh client_id in case the earlier refresh failed due to the network.
                ensureClientId(true)
                resp = call(true, authToken)
                accepted(resp, authToken)?.let { return it }
                if (resp.code == 401 || resp.code == 403) {
                    return expiredOrTransient(hadRefreshSuccess)
                }
            }
        }
        return SessionCheck(error = resp.message, transient = true)
    }

    private fun sendWrite(method: String, url: String, body: String): HttpResult {
        if (token.isEmpty()) return HttpResult(error = "Sign in required")
        ensureFreshToken()
        val usedToken = token
        var resp = execute(method, url, apiHeaders(true), body.ifEmpty { null })
        if (resp.code == 401) {
            // Token may have been revoked/expired between refreshes: force a refresh and retry once.
            if (refreshSession(usedToken) == RefreshResult.SUCCESS && token != usedToken) {
                resp = execute(method, url, apiHeaders(true), body.ifEmpty { null })
            }
        }
        return resp
    }

    // ------------------------------------------------------------- Parsing

    fun parseJson(body: String): Any? {
        return try {
            val t = body.trimStart()
            when {
                t.startsWith("{") -> JSONObject(t)
                t.startsWith("[") -> JSONArray(t)
                else -> null
            }
        } catch (_: Exception) {
            null
        }
    }

    fun parseUserJson(j: JSONObject): User {
        var username = j.str("username")
        if (username.isEmpty()) username = j.str("full_name")
        return User(
            id = j.i64("id"),
            username = username,
            permalinkUrl = j.str("permalink_url"),
            avatarUrl = upgradeArtworkUrl(j.str("avatar_url"), "t300x300"),
            city = j.str("city"),
            country = j.str("country_code"),
            description = j.str("description"),
            followersCount = j.i64("followers_count"),
            followingsCount = j.i64("followings_count"),
            trackCount = j.i64("track_count"),
            playlistCount = j.i64("playlist_count"),
            likesCount = j.i64("likes_count"),
            verified = j.bool("verified"),
        )
    }

    fun parseTrackJson(j: JSONObject): Track {
        val artist = j.obj("user")
        var artistId = 0L
        var artistName = ""
        var artistAvatar = ""
        if (artist != null) {
            artistId = artist.i64("id")
            artistName = artist.str("username")
            artistAvatar = upgradeArtworkUrl(artist.str("avatar_url"), "t300x300")
        }
        var art = j.str("artwork_url")
        if (art.isEmpty()) art = artistAvatar
        val duration = j.i64("duration")
        val transcodings = ArrayList<Transcoding>()
        val media = j.obj("media")
        val tcs = media?.arr("transcodings")
        if (tcs != null) {
            for (i in 0 until tcs.length()) {
                val item = tcs.optJSONObject(i) ?: continue
                val url = item.str("url")
                if (url.isEmpty()) continue
                val fmt = item.obj("format")
                transcodings.add(
                    Transcoding(
                        url = url,
                        preset = item.str("preset"),
                        quality = item.str("quality"),
                        protocol = fmt?.str("protocol") ?: "",
                        mimeType = fmt?.str("mime_type") ?: "",
                        snipped = item.bool("snipped"),
                    )
                )
            }
        }
        val policy = j.str("policy")
        val isSnipped = policy == "SNIP" ||
            (transcodings.isNotEmpty() && transcodings.all { it.snipped })
        return Track(
            id = j.i64("id"),
            urn = j.str("urn"),
            title = j.str("title"),
            artistName = artistName,
            artistId = artistId,
            artistAvatarUrl = artistAvatar,
            genre = j.str("genre"),
            description = j.str("description"),
            tagList = j.str("tag_list"),
            createdAt = j.str("created_at"),
            artworkUrl = upgradeArtworkUrl(art),
            waveformUrl = j.str("waveform_url"),
            permalinkUrl = j.str("permalink_url"),
            durationMs = duration,
            fullDurationMs = j.i64("full_duration", duration),
            playbackCount = j.i64("playback_count"),
            likesCount = j.i64("likes_count"),
            repostsCount = j.i64("reposts_count"),
            commentCount = j.i64("comment_count"),
            policy = policy,
            trackAuthorization = j.str("track_authorization"),
            transcodings = transcodings,
            isSnipped = isSnipped,
        )
    }

    fun parseCommentJson(j: JSONObject): Comment {
        val u = j.obj("user")
        var username = u?.str("username") ?: ""
        if (username.isEmpty()) username = u?.str("full_name") ?: ""
        return Comment(
            id = j.i64("id"),
            body = j.str("body"),
            createdAt = j.str("created_at"),
            timestampMs = j.i64("timestamp", -1),
            userId = u?.i64("id") ?: 0,
            username = username,
            avatarUrl = upgradeArtworkUrl(u?.str("avatar_url") ?: "", "t300x300"),
        )
    }

    fun parseCommentsJson(j: JSONObject): CommentCollection {
        val out = ArrayList<Comment>()
        val arr = j.arr("collection")
        if (arr != null) {
            for (i in 0 until arr.length()) {
                val item = arr.optJSONObject(i) ?: continue
                val c = parseCommentJson(item)
                if (c.id > 0 && c.body.isNotEmpty()) out.add(c)
            }
        }
        return CommentCollection(out, j.str("next_href"))
    }

    private fun resolvePlaylistArtwork(j: JSONObject, tracks: List<Track>): String {
        var art = j.str("artwork_url")
        if (art.isEmpty()) art = j.str("calculated_artwork_url")
        if (art.isNotEmpty()) return upgradeArtworkUrl(art)
        for (t in tracks) if (t.artworkUrl.isNotEmpty()) return t.artworkUrl
        val user = j.obj("user")
        if (user != null) return upgradeArtworkUrl(user.str("avatar_url"))
        return ""
    }

    fun parsePlaylistJson(j: JSONObject): Playlist {
        val urn = j.str("urn").ifEmpty { j.str("id") }
        val shortTitle = j.str("short_title")
        var title = j.str("title")
        if (title.isEmpty()) title = shortTitle
        val description = j.str("description").ifEmpty { j.str("short_description") }
        val systemHint = j.str("set_type") == "system-playlist" || j.str("kind") == "system-playlist"
        val p = Playlist(
            id = j.i64("id"),
            urn = urn,
            title = title,
            shortTitle = shortTitle,
            description = description,
            permalinkUrl = j.str("permalink_url"),
            trackingFeatureName = j.str("tracking_feature_name"),
            isAlbum = j.bool("is_album"),
            isPublic = j.str("sharing") != "private",
            trackCount = j.i64("track_count").toInt(),
            durationMs = j.i64("duration"),
            isMix = systemHint || urn.contains("system-playlists"),
        )
        val u = j.obj("user") ?: j.obj("made_for")
        if (u != null) {
            p.creatorId = u.i64("id")
            p.creatorName = u.str("username")
        }
        val tracks = j.arr("tracks")
        if (tracks != null) {
            for (i in 0 until tracks.length()) {
                val item = tracks.optJSONObject(i) ?: continue
                val t = parseTrackJson(item)
                if (t.id <= 0) continue
                if (t.isStub) p.stubTrackIds.add(t.id)
                p.tracks.add(t)
            }
        }
        if (p.trackCount == 0 && p.tracks.isNotEmpty()) p.trackCount = p.tracks.size
        p.artworkUrl = resolvePlaylistArtwork(j, p.tracks)
        return p
    }

    fun parseMixedSelectionsJson(j: JSONObject): List<MixSection> {
        val out = ArrayList<MixSection>()
        val collection = j.arr("collection") ?: return out
        for (i in 0 until collection.length()) {
            val entry = collection.optJSONObject(i) ?: continue
            val items = entry.obj("items")?.arr("collection") ?: continue
            val seen = HashSet<String>()
            val pls = ArrayList<Playlist>()
            for (k in 0 until items.length()) {
                val item = items.optJSONObject(k) ?: continue
                val kind = item.str("kind")
                if (kind == "playlist" || kind == "system-playlist" || item.has("tracks") || item.has("track_count")) {
                    val pl = parsePlaylistJson(item)
                    if (kind == "system-playlist") pl.isMix = true
                    val key = pl.urn.ifEmpty { if (pl.id > 0) pl.id.toString() else pl.title }
                    if (pl.title.isNotEmpty() && seen.add(key)) pls.add(pl)
                }
            }
            if (pls.isNotEmpty()) {
                out.add(MixSection(entry.str("urn"), entry.str("title"), entry.str("description"), pls))
            }
        }
        return out
    }

    fun parseStreamJson(j: JSONObject): FeedCollection {
        val fc = FeedCollection(nextHref = j.str("next_href"))
        val collection = j.arr("collection") ?: return fc
        val seenTracks = HashSet<Long>()
        val seenPls = HashSet<String>()
        for (i in 0 until collection.length()) {
            val entry = collection.optJSONObject(i) ?: continue
            val type = entry.str("type")
            var reposter = ""
            if (type.contains("repost")) {
                reposter = entry.obj("user")?.str("username") ?: ""
            }
            var itemObj: JSONObject? = null
            var explicitPlaylist = false
            if (entry.obj("track") != null) {
                itemObj = entry.obj("track")
            } else if (entry.obj("playlist") != null) {
                itemObj = entry.obj("playlist")
                explicitPlaylist = true
            } else if (entry.obj("origin") != null) {
                itemObj = entry.obj("origin")
            } else {
                val ek = entry.str("kind")
                if (ek == "track" || ek == "playlist" || ek == "system-playlist") itemObj = entry
            }
            val obj = itemObj ?: continue
            val itemKind = obj.str("kind")
            val isPl = explicitPlaylist || itemKind == "playlist" || itemKind == "system-playlist" || obj.has("tracks")
            if (isPl) {
                val p = parsePlaylistJson(obj)
                if (p.id > 0 && p.title.isNotEmpty()) {
                    val key = p.urn.ifEmpty { p.id.toString() }
                    if (seenPls.add(key)) fc.playlists.add(p)
                    for (pt in p.tracks) {
                        if (!pt.isStub && pt.id > 0 && pt.title.isNotEmpty() && seenTracks.add(pt.id)) {
                            if (reposter.isNotEmpty() && pt.repostedBy.isEmpty()) pt.repostedBy = reposter
                            fc.tracks.add(pt)
                        }
                    }
                }
            } else {
                val t = parseTrackJson(obj)
                if (reposter.isNotEmpty()) t.repostedBy = reposter
                if (t.id > 0 && t.title.isNotEmpty() && seenTracks.add(t.id)) fc.tracks.add(t)
            }
        }
        return fc
    }

    fun parseCollectionJson(j: JSONObject, kindHint: String): FeedCollection {
        val fc = FeedCollection(nextHref = j.str("next_href"))
        val collection = j.arr("collection") ?: return fc
        for (i in 0 until collection.length()) {
            val item = collection.optJSONObject(i) ?: continue
            val trackObj = item.obj("track")
            if (trackObj != null) {
                val t = parseTrackJson(trackObj)
                if (t.id > 0 && t.title.isNotEmpty()) fc.tracks.add(t)
                continue
            }
            val playlistObj = item.obj("playlist")
            if (playlistObj != null) {
                val p = parsePlaylistJson(playlistObj)
                if (p.id > 0 && p.title.isNotEmpty()) fc.playlists.add(p)
                continue
            }
            val sysPlaylistObj = item.obj("system_playlist")
            if (sysPlaylistObj != null) {
                val p = parsePlaylistJson(sysPlaylistObj)
                p.isMix = true
                if ((p.urn.isNotEmpty() || p.id > 0) && p.title.isNotEmpty()) fc.playlists.add(p)
                continue
            }
            val kind = item.str("kind").ifEmpty { kindHint }
            when (kind) {
                "track" -> {
                    val t = parseTrackJson(item)
                    if (t.id > 0 && t.title.isNotEmpty()) fc.tracks.add(t)
                }
                "playlist", "system-playlist" -> {
                    val p = parsePlaylistJson(item)
                    if (p.id > 0 && p.title.isNotEmpty()) fc.playlists.add(p)
                }
                "user" -> {
                    val u = parseUserJson(item)
                    if (u.id > 0 && u.username.isNotEmpty()) fc.users.add(u)
                }
            }
        }
        return fc
    }

    fun parseChartsJson(j: JSONObject): List<Track> {
        val out = ArrayList<Track>()
        val collection = j.arr("collection") ?: return out
        for (i in 0 until collection.length()) {
            val entry = collection.optJSONObject(i) ?: continue
            val tr = entry.obj("track") ?: continue
            val t = parseTrackJson(tr)
            if (t.id > 0 && t.title.isNotEmpty()) out.add(t)
        }
        return out
    }

    fun parseWaveformJson(j: JSONObject, targetBars: Int): WaveformData {
        val samples = j.arr("samples") ?: return WaveformData()
        val width = j.i64("width").toInt()
        val height = j.i64("height", 140).toInt().let { if (it <= 0) 140 else it }
        val raw = ArrayList<Float>(samples.length())
        for (i in 0 until samples.length()) {
            val v = samples.optDouble(i, Double.NaN)
            if (!v.isNaN()) raw.add((v / height).coerceIn(0.04, 1.0).toFloat())
        }
        if (raw.isEmpty()) return WaveformData(width, height, emptyList())
        if (targetBars <= 0 || raw.size <= targetBars) return WaveformData(width, height, raw)
        val out = ArrayList<Float>(targetBars)
        val step = raw.size.toDouble() / targetBars.toDouble()
        for (i in 0 until targetBars) {
            val start = floor(i * step).toInt()
            val end = min(raw.size, ceil((i + 1) * step).toInt())
            var peak = 0.05f
            for (idx in start until end) peak = max(peak, raw[idx])
            out.add(peak)
        }
        return WaveformData(width, height, out)
    }

    // -------------------------------------------------------------- Caches

    fun applyLikedFlags(tracks: Collection<Track>) {
        for (t in tracks) {
            t.liked = synchronized(likedIds) { likedIds.contains(t.id) }
            t.reposted = synchronized(repostedIds) { repostedIds.contains(t.id) }
            t.offlineCached = false
        }
        cacheTracks(tracks)
    }

    fun cacheTracks(tracks: Collection<Track>) {
        synchronized(trackCache) {
            for (t in tracks) {
                if (t.id > 0 && t.transcodings.isNotEmpty()) {
                    val old = trackCache[t.id]
                    if (old != null) {
                        t.liked = t.liked || old.liked
                        t.reposted = t.reposted || old.reposted
                    }
                    trackCache[t.id] = t
                }
            }
        }
    }

    fun getCachedTrack(trackId: Long): Track? = synchronized(trackCache) { trackCache[trackId] }

    fun cachePlaylist(pl: Playlist) {
        if (pl.title.isEmpty()) return
        synchronized(playlistCache) {
            if (playlistCache.size > 500) playlistCache.clear()
            val copy = pl.copy(tracks = mutableListOf(), stubTrackIds = mutableListOf())
            if (pl.urn.isNotEmpty()) playlistCache["u:" + pl.urn] = copy
            if (pl.id > 0) playlistCache["i:" + pl.id] = copy
        }
    }

    fun getCachedPlaylist(id: Long, urn: String): Playlist? = synchronized(playlistCache) {
        if (urn.isNotEmpty()) playlistCache["u:$urn"]?.let { return it }
        if (id > 0) playlistCache["i:$id"]?.let { return it }
        null
    }

    fun markTrackLikedLocal(trackId: Long, like: Boolean) {
        synchronized(likedIds) {
            if (like) likedIds.add(trackId) else likedIds.remove(trackId)
            prefs.likedCsv = prefs.longsToCsv(likedIds)
        }
        synchronized(trackCache) { trackCache[trackId]?.liked = like }
    }

    fun markArtistFollowedLocal(artistId: Long, follow: Boolean) {
        synchronized(followedIds) {
            if (follow) followedIds.add(artistId) else followedIds.remove(artistId)
            prefs.followedCsv = prefs.longsToCsv(followedIds)
        }
    }

    fun markTrackRepostedLocal(trackId: Long, reposted: Boolean) {
        synchronized(repostedIds) {
            if (reposted) repostedIds.add(trackId) else repostedIds.remove(trackId)
            prefs.repostedCsv = prefs.longsToCsv(repostedIds)
        }
        synchronized(trackCache) { trackCache[trackId]?.reposted = reposted }
    }

    fun isTrackLikedLocal(trackId: Long): Boolean = synchronized(likedIds) { likedIds.contains(trackId) }
    fun isArtistFollowedLocal(artistId: Long): Boolean = synchronized(followedIds) { followedIds.contains(artistId) }
    fun isTrackRepostedLocal(trackId: Long): Boolean = synchronized(repostedIds) { repostedIds.contains(trackId) }

    // ------------------------------------------------------------ Read APIs

    fun fetchMe(): Pair<User?, String> {
        if (!hasToken) return Pair(null, "Sign in required")
        val check = verifySession()
        return Pair(check.user, check.error)
    }

    fun fetchDiscover(forceRefresh: Boolean = false): DiscoverData {
        val mixResp = apiGet("/mixed-selections?limit=20&offset=0")
        val chartsResp = apiGet("/charts?kind=trending&genre=soundcloud%3Agenres%3Aall-music&limit=25&offset=0")
        var error = ""
        var sections: List<MixSection> = emptyList()
        var charts: List<Track> = emptyList()
        if (mixResp.ok) {
            try {
                sections = parseMixedSelectionsJson(parseJson(mixResp.body) as JSONObject)
                for (sec in sections) for (pl in sec.items) cachePlaylist(pl)
            } catch (e: Exception) {
                error = e.message ?: "Parse error"
            }
        } else {
            error = mixResp.message
        }
        if (chartsResp.ok) {
            try {
                charts = parseChartsJson(parseJson(chartsResp.body) as JSONObject)
                applyLikedFlags(charts)
            } catch (_: Exception) {
            }
        } else if (error.isEmpty()) {
            error = chartsResp.message
        }
        return DiscoverData(sections, charts, error)
    }

    fun fetchTrackDetail(trackId: Long): Track? {
        val resp = apiGet("/tracks/$trackId")
        if (!resp.ok) return null
        return try {
            val t = parseTrackJson(parseJson(resp.body) as JSONObject)
            if (t.id <= 0) return null
            applyLikedFlags(listOf(t))
            cacheTracks(listOf(t))
            t
        } catch (_: Exception) {
            null
        }
    }

    private fun hydrateTrackIds(ids: List<Long>): List<Track> {
        val out = ArrayList<Track>()
        var offset = 0
        while (offset < ids.size) {
            val end = min(ids.size, offset + 50)
            val idList = ids.subList(offset, end).joinToString(",")
            val resp = apiGet("/tracks?ids=$idList")
            if (resp.ok) {
                val arr = parseJson(resp.body) as? JSONArray
                if (arr != null) {
                    for (i in 0 until arr.length()) {
                        val item = arr.optJSONObject(i) ?: continue
                        val t = parseTrackJson(item)
                        if (t.id > 0 && t.title.isNotEmpty()) out.add(t)
                    }
                }
            }
            offset = end
        }
        return out
    }

    fun fetchPlaylistDetail(playlistId: Long, urn: String, permalinkHint: String = ""): Pair<Playlist?, String> {
        val isSystem = urn.contains("system-playlists")
        var endpoint = when {
            isSystem -> "/system-playlists/" + urlEncode(urn)
            playlistId > 0 -> "/playlists/$playlistId?representation=full"
            urn.isNotEmpty() -> "/playlists/" + urlEncode(urn)
            permalinkHint.isNotEmpty() -> "/resolve?url=" + urlEncode(permalinkHint)
            else -> return Pair(null, "Invalid playlist identifier")
        }
        var resp = apiGet(endpoint)
        if (!resp.ok && isSystem) {
            resp = apiGet("/system-playlists/$urn")
            if (!resp.ok && playlistId > 0) resp = apiGet("/playlists/$playlistId?representation=full")
        }
        if (!resp.ok && (permalinkHint.isNotEmpty() || isSystem)) {
            var resolveStr = permalinkHint
            if (resolveStr.isEmpty() && isSystem) {
                val prefix = "soundcloud:system-playlists:"
                if (urn.startsWith(prefix)) resolveStr = "https://soundcloud.com/discover/sets/" + urn.removePrefix(prefix)
            }
            if (resolveStr.isNotEmpty()) {
                val r = apiGet("/resolve?url=" + urlEncode(resolveStr))
                if (r.ok) resp = r
            }
        }
        if (!resp.ok) {
            val cached = getCachedPlaylist(playlistId, urn)
            if (cached != null && cached.tracks.isNotEmpty()) return Pair(cached, "")
            return Pair(null, resp.message)
        }
        return try {
            val pl = parsePlaylistJson(parseJson(resp.body) as JSONObject)
            if (pl.stubTrackIds.isNotEmpty()) {
                val full = hydrateTrackIds(pl.stubTrackIds)
                val byId = full.associateBy { it.id }
                val cleaned = ArrayList<Track>()
                for (existing in pl.tracks) {
                    if (existing.isStub) {
                        byId[existing.id]?.let { cleaned.add(it) }
                    } else {
                        cleaned.add(existing)
                    }
                }
                pl.tracks = cleaned
                pl.stubTrackIds.clear()
            }
            applyLikedFlags(pl.tracks)
            cachePlaylist(pl)
            Pair(pl, "")
        } catch (e: Exception) {
            Pair(null, e.message ?: "Parse error")
        }
    }

    fun fetchUserDetail(userId: Long): UserDetail {
        val userResp = apiGet("/users/$userId")
        if (!userResp.ok) return UserDetail(error = userResp.message)
        val user = try {
            parseUserJson(parseJson(userResp.body) as JSONObject)
        } catch (e: Exception) {
            return UserDetail(error = e.message ?: "Parse error")
        }
        user.followed = isArtistFollowedLocal(user.id)
        var tracks: List<Track> = emptyList()
        var playlists: List<Playlist> = emptyList()
        val tracksResp = apiGet("/users/$userId/tracks?limit=30")
        if (tracksResp.ok) {
            try {
                tracks = parseCollectionJson(parseJson(tracksResp.body) as JSONObject, "track").tracks
                applyLikedFlags(tracks)
            } catch (_: Exception) {
            }
        }
        val plResp = apiGet("/users/$userId/playlists?limit=20")
        if (plResp.ok) {
            try {
                playlists = parseCollectionJson(parseJson(plResp.body) as JSONObject, "playlist").playlists
                for (pl in playlists) {
                    applyLikedFlags(pl.tracks)
                    cachePlaylist(pl)
                }
            } catch (_: Exception) {
            }
        }
        return UserDetail(user, tracks, playlists, "")
    }

    fun fetchRelatedTracks(trackId: Long): Pair<List<Track>, String> {
        val resp = apiGet("/tracks/$trackId/related?limit=30")
        if (!resp.ok) return Pair(emptyList(), resp.message)
        return try {
            val fc = parseCollectionJson(parseJson(resp.body) as JSONObject, "track")
            applyLikedFlags(fc.tracks)
            Pair(fc.tracks, "")
        } catch (e: Exception) {
            Pair(emptyList(), e.message ?: "Parse error")
        }
    }

    fun fetchTrackComments(trackId: Long, nextHref: String): Pair<CommentCollection, String> {
        val endpoint = if (nextHref.isEmpty()) "/tracks/$trackId/comments?limit=40&threaded=0" else nextHref
        val resp = apiGet(endpoint)
        if (!resp.ok) return Pair(CommentCollection(emptyList(), ""), resp.message)
        return try {
            Pair(parseCommentsJson(parseJson(resp.body) as JSONObject), "")
        } catch (e: Exception) {
            Pair(CommentCollection(emptyList(), ""), e.message ?: "Parse error")
        }
    }

    fun search(query: String, category: String, nextHref: String): Pair<FeedCollection, String> {
        var endpoint: String
        var hint = "track"
        if (nextHref.isNotEmpty()) {
            endpoint = nextHref
        } else {
            val q = urlEncode(query)
            when (category) {
                "playlists" -> {
                    endpoint = "/search/playlists?q=$q&limit=24"; hint = "playlist"
                }
                "albums" -> {
                    endpoint = "/search/albums?q=$q&limit=24"; hint = "playlist"
                }
                "users" -> {
                    endpoint = "/search/users?q=$q&limit=24"; hint = "user"
                }
                "all" -> {
                    endpoint = "/search?q=$q&limit=30"; hint = ""
                }
                else -> {
                    endpoint = "/search/tracks?q=$q&limit=30"; hint = "track"
                }
            }
        }
        val resp = apiGet(endpoint)
        if (!resp.ok) return Pair(FeedCollection(), resp.message)
        return try {
            val fc = parseCollectionJson(parseJson(resp.body) as JSONObject, hint)
            applyLikedFlags(fc.tracks)
            fc.tracks.forEach { if (hint == "track" && it.artistName.isNotEmpty()) { /* keep */ } }
            if (hint == "user") {
                for (u in fc.users) u.followed = isArtistFollowedLocal(u.id)
            }
            Pair(fc, "")
        } catch (e: Exception) {
            Pair(FeedCollection(), e.message ?: "Parse error")
        }
    }

    fun searchSuggestions(query: String, limit: Int = 8): List<String> {
        val q = query.trim()
        if (q.isEmpty() || limit <= 0) return emptyList()
        val resp = apiGet("/search/queries?q=" + urlEncode(q) + "&limit=10&offset=0")
        if (!resp.ok) return emptyList()
        return try {
            val j = parseJson(resp.body) as? JSONObject ?: return emptyList()
            val col = j.optJSONArray("collection") ?: return emptyList()
            val out = ArrayList<String>()
            val seen = HashSet<String>()
            for (i in 0 until col.length()) {
                val item = col.opt(i)
                val raw = when (item) {
                    is String -> item
                    is JSONObject -> {
                        val a = if (item.isNull("query")) "" else item.optString("query")
                        if (a.isNotEmpty()) a else if (item.isNull("output")) "" else item.optString("output")
                    }
                    else -> ""
                }
                val text = raw.trim()
                if (text.isEmpty()) continue
                if (!seen.add(text.lowercase())) continue
                out.add(text)
                if (out.size >= limit) break
            }
            out
        } catch (_: Exception) {
            emptyList()
        }
    }

    fun resolveUrl(inputUrl: String): UrlResolveResult {
        var normalized = inputUrl.trim()
        if (normalized.isEmpty()) return UrlResolveResult(error = "Empty SoundCloud URL")
        if (!normalized.startsWith("http://") && !normalized.startsWith("https://")) {
            normalized = "https://$normalized"
        }
        val resp = apiGet("/resolve?url=" + urlEncode(normalized))
        if (!resp.ok) return UrlResolveResult(error = resp.message)
        return try {
            val j = parseJson(resp.body) as JSONObject
            when (val kind = j.str("kind")) {
                "track" -> {
                    val t = parseTrackJson(j)
                    if (t.id <= 0) return UrlResolveResult(error = "Invalid track data")
                    applyLikedFlags(listOf(t))
                    UrlResolveResult(kind = "track", track = t)
                }
                "playlist", "system-playlist" -> {
                    var pl = parsePlaylistJson(j)
                    if (pl.stubTrackIds.isNotEmpty()) {
                        val (hydrated, _) = fetchPlaylistDetail(pl.id, pl.urn, pl.permalinkUrl)
                        if (hydrated != null) pl = hydrated
                    } else {
                        applyLikedFlags(pl.tracks)
                    }
                    UrlResolveResult(kind = "playlist", playlist = pl)
                }
                "user" -> {
                    val uid = j.i64("id")
                    if (uid <= 0) return UrlResolveResult(error = "Invalid user")
                    val detail = fetchUserDetail(uid)
                    UrlResolveResult(kind = "user", user = detail.user, userDetail = detail)
                }
                else -> UrlResolveResult(error = "Unsupported SoundCloud link type: $kind")
            }
        } catch (e: Exception) {
            UrlResolveResult(error = e.message ?: "Parse error")
        }
    }

    fun fetchWaveform(waveformUrl: String, targetBars: Int = 120): WaveformData {
        if (waveformUrl.isEmpty()) return WaveformData()
        val resp = execute("GET", waveformUrl, mapOf("Accept" to "application/json"), null)
        if (!resp.ok) return WaveformData()
        return try {
            parseWaveformJson(parseJson(resp.body) as JSONObject, targetBars)
        } catch (_: Exception) {
            WaveformData()
        }
    }

    // -------------------------------------------------------------- Streams

    fun resolveStream(track: Track): ResolvedStream {
        if (track.policy == "BLOCK" || track.transcodings.isEmpty()) {
            return ResolvedStream(error = "Track is unavailable for playback")
        }
        fun score(tc: Transcoding): Int {
            val isMp3 = tc.mimeType.contains("audio/mpeg") && !tc.mimeType.contains("mpegurl")
            val isMp4 = tc.mimeType.contains("audio/mp4")
            val progressive = tc.protocol == "progressive"
            val hls = tc.protocol == "hls"
            var s = when {
                progressive && isMp3 -> 100
                hls && isMp3 -> 90
                hls && isMp4 -> 80
                progressive -> 60
                else -> 10
            }
            if (tc.preset == "abr_sq") s -= 50
            if (tc.snipped) s -= 5
            return s
        }
        val candidates = track.transcodings
            .filter { it.url.isNotEmpty() }
            .map { Pair(score(it), it) }
            .filter { it.first >= 20 }
            .sortedByDescending { it.first }
        if (candidates.isEmpty()) return ResolvedStream(error = "No compatible MP3 or AAC stream available for this track")
        var lastErr = ""
        for ((_, tc) in candidates) {
            var reqUrl = tc.url
            if (track.trackAuthorization.isNotEmpty()) {
                reqUrl += if (reqUrl.contains('?')) "&" else "?"
                reqUrl += "track_authorization=" + urlEncode(track.trackAuthorization)
            }
            val resp = apiGet(reqUrl, true)
            if (!resp.ok) {
                lastErr = resp.message
                continue
            }
            try {
                val j = parseJson(resp.body) as? JSONObject ?: continue
                val resolvedUrl = j.str("url")
                if (resolvedUrl.isNotEmpty()) {
                    return ResolvedStream(resolvedUrl, tc.protocol, tc.mimeType, tc.snipped)
                }
                lastErr = "Resolved stream URL is empty"
            } catch (e: Exception) {
                lastErr = e.message ?: "Parse error"
            }
        }
        return ResolvedStream(error = lastErr.ifEmpty { "No compatible stream URL resolved" })
    }

    /** Resolves a playable stream URL for a track id, refreshing track details if cached data is stale. */
    fun resolveStreamForTrackId(trackId: Long): ResolvedStream {
        val cached = getCachedTrack(trackId)
        var fetchedFresh = false
        var track: Track? = cached
        if (track == null || track.transcodings.isEmpty()) {
            track = fetchTrackDetail(trackId)
            fetchedFresh = track != null
        }
        if (track == null) return ResolvedStream(error = "Track is unavailable for playback")
        var resolved = resolveStream(track)
        if ((resolved.error.isNotEmpty() || resolved.url.isEmpty()) && !fetchedFresh) {
            val fresh = fetchTrackDetail(trackId)
            if (fresh != null) {
                track.liked = track.liked || fresh.liked
                track.reposted = track.reposted || fresh.reposted
                resolved = resolveStream(fresh)
            }
        }
        return resolved
    }

    // --------------------------------------------------------------- Writes

    fun setTrackLike(meId: Long, trackId: Long, like: Boolean): HttpResult {
        val url = buildActionUrl("/users/$meId/track_likes/$trackId")
        var resp = sendWrite(if (like) "PUT" else "DELETE", url, if (like) "{}" else "")
        if (!resp.ok && resp.code == 403) {
            // DataDome may return a captcha challenge even though the write was already applied.
            // Verify the real server state instead of rolling the UI back on a false negative.
            for (attempt in 0 until 2) {
                if (refreshLikedIds()) {
                    val isLiked = synchronized(likedIds) { likedIds.contains(trackId) }
                    if (isLiked == like) {
                        resp = HttpResult(code = 200)
                        break
                    }
                }
                if (attempt == 0) {
                    try {
                        Thread.sleep(400)
                    } catch (_: InterruptedException) {
                        Thread.currentThread().interrupt()
                        break
                    }
                }
            }
        }
        if (resp.ok) markTrackLikedLocal(trackId, like)
        return resp
    }

    fun setArtistFollowed(artistId: Long, follow: Boolean): HttpResult {
        val url = buildActionUrl("/me/followings/$artistId")
        val resp = sendWrite(if (follow) "PUT" else "DELETE", url, if (follow) "{}" else "")
        if (resp.ok) markArtistFollowedLocal(artistId, follow)
        return resp
    }

    fun setTrackReposted(trackId: Long, repost: Boolean): HttpResult {
        val url = buildActionUrl("/me/track_reposts/$trackId")
        val resp = sendWrite(if (repost) "PUT" else "DELETE", url, if (repost) "{}" else "")
        if (resp.ok) markTrackRepostedLocal(trackId, repost)
        return resp
    }

    fun postTrackComment(trackId: Long, body: String, timestampMs: Long): Pair<Comment?, HttpResult> {
        val comment = JSONObject().put("body", body)
        if (timestampMs >= 0) comment.put("timestamp", timestampMs)
        val payload = JSONObject().put("comment", comment)
        val resp = sendWrite("POST", buildActionUrl("/tracks/$trackId/comments"), payload.toString())
        if (!resp.ok) return Pair(null, resp)
        return try {
            val c = parseCommentJson(parseJson(resp.body) as JSONObject)
            Pair(c, resp)
        } catch (_: Exception) {
            Pair(null, resp)
        }
    }

    fun deleteTrackComment(commentId: Long): HttpResult =
        sendWrite("DELETE", buildActionUrl("/comments/$commentId"), "")

    fun createPlaylist(title: String, isPublic: Boolean, trackIds: List<Long>): Pair<Playlist?, HttpResult> {
        val pl = JSONObject()
            .put("title", title)
            .put("sharing", if (isPublic) "public" else "private")
            .put("tracks", JSONArray(trackIds))
        val payload = JSONObject().put("playlist", pl)
        val resp = sendWrite("POST", buildActionUrl("/playlists"), payload.toString())
        if (!resp.ok) return Pair(null, resp)
        return try {
            val created = parsePlaylistJson(parseJson(resp.body) as JSONObject)
            applyLikedFlags(created.tracks)
            cachePlaylist(created)
            Pair(created, resp)
        } catch (_: Exception) {
            Pair(null, resp)
        }
    }

    fun updatePlaylistTracks(playlistId: Long, trackIds: List<Long>): Pair<Playlist?, HttpResult> {
        val payload = JSONObject().put("playlist", JSONObject().put("tracks", JSONArray(trackIds)))
        val resp = sendWrite("PUT", buildActionUrl("/playlists/$playlistId"), payload.toString())
        if (!resp.ok) return Pair(null, resp)
        synchronized(playlistCache) { playlistCache.remove("i:$playlistId") }
        return try {
            val pl = parsePlaylistJson(parseJson(resp.body) as JSONObject)
            applyLikedFlags(pl.tracks)
            cachePlaylist(pl)
            Pair(pl, resp)
        } catch (_: Exception) {
            Pair(null, resp)
        }
    }

    fun deletePlaylist(playlistId: Long): HttpResult {
        val resp = sendWrite("DELETE", buildActionUrl("/playlists/$playlistId"), "")
        if (resp.ok) synchronized(playlistCache) { playlistCache.remove("i:$playlistId") }
        return resp
    }

    fun recordPlay(track: Track, contextUrn: String) {
        if (track.id <= 0 || !hasToken) return
        try {
            val body = JSONObject().put("track_urn", "soundcloud:tracks:${track.id}")
            if (contextUrn.startsWith("soundcloud:")) body.put("context_urn", contextUrn)
            val resp = execute("POST", buildActionUrl("/me/play-history"), apiHeaders(true), body.toString())
            if (!resp.ok) { /* best effort */ }
        } catch (_: Exception) {
        }
    }

    fun clearPlayHistoryRemote() {
        if (!hasToken) return
        try {
            execute("DELETE", buildActionUrl("/me/play-history"), apiHeaders(true), null)
        } catch (_: Exception) {
        }
    }

    // ---------------------------------------------------------- ID refresh

    private fun fetchPaginatedIds(initialEndpoint: String): Set<Long>? {
        if (!hasToken) return null
        val ids = LinkedHashSet<Long>()
        var endpoint = initialEndpoint
        var anyOk = false
        var page = 0
        while (page < 6 && endpoint.isNotEmpty()) {
            page++
            val resp = apiGet(endpoint)
            if (!resp.ok) break
            anyOk = true
            try {
                val j = parseJson(resp.body) as JSONObject
                val arr = j.arr("collection")
                if (arr != null) {
                    for (i in 0 until arr.length()) {
                        val v = arr.optLong(i, 0L)
                        if (v > 0) ids.add(v)
                    }
                }
                endpoint = j.str("next_href")
            } catch (_: Exception) {
                break
            }
        }
        return if (anyOk) ids else null
    }

    fun refreshLikedIds(): Boolean {
        val ids = fetchPaginatedIds("/me/track_likes/ids?limit=5000") ?: return false
        synchronized(likedIds) {
            likedIds.clear(); likedIds.addAll(ids)
            prefs.likedCsv = prefs.longsToCsv(likedIds)
        }
        synchronized(trackCache) { for ((id, t) in trackCache) t.liked = ids.contains(id) }
        return true
    }

    fun refreshFollowedIds(): Boolean {
        val ids = fetchPaginatedIds("/me/followings/ids?limit=5000") ?: return false
        synchronized(followedIds) {
            followedIds.clear(); followedIds.addAll(ids)
            prefs.followedCsv = prefs.longsToCsv(followedIds)
        }
        return true
    }

    fun refreshRepostedIds(): Boolean {
        val ids = fetchPaginatedIds("/me/track_reposts/ids?limit=5000") ?: return false
        synchronized(repostedIds) {
            repostedIds.clear(); repostedIds.addAll(ids)
            prefs.repostedCsv = prefs.longsToCsv(repostedIds)
        }
        synchronized(trackCache) { for ((id, t) in trackCache) t.reposted = ids.contains(id) }
        return true
    }

    fun likedIdsSnapshot(): List<Long> = synchronized(likedIds) { likedIds.toList() }
    fun followedIdsSnapshot(): List<Long> = synchronized(followedIds) { followedIds.toList() }
    fun repostedIdsSnapshot(): List<Long> = synchronized(repostedIds) { repostedIds.toList() }

    // ------------------------------------------------- Feed / library reads

    fun fetchStream(nextHref: String, forceRefresh: Boolean): FeedCollection {
        if (!hasToken) return FeedCollection(nextHref = "")
        val endpoint = nextHref.ifEmpty { "/stream?limit=40" }
        var resp = apiGet(endpoint)
        if (!resp.ok && nextHref.isEmpty()) {
            val uid = meUserId
            if (uid > 0) resp = apiGet("/stream/users/$uid?limit=40")
        }
        if (!resp.ok) return FeedCollection(error = resp.message)
        return try {
            val fc = parseStreamJson(parseJson(resp.body) as JSONObject)
            val seenTracks = HashSet<Long>()
            for (t in fc.tracks) seenTracks.add(t.id)
            // second page when the first page is sparse or on forced refresh
            if (nextHref.isEmpty() && fc.nextHref.isNotEmpty() && (forceRefresh || fc.tracks.size < 25)) {
                val page2 = apiGet(fc.nextHref)
                if (page2.ok) {
                    try {
                        val fc2 = parseStreamJson(parseJson(page2.body) as JSONObject)
                        fc.nextHref = fc2.nextHref
                        for (t in fc2.tracks) if (t.id > 0 && seenTracks.add(t.id)) fc.tracks.add(t)
                        val seenPl = fc.playlists.map { it.urn.ifEmpty { it.id.toString() } }.toHashSet()
                        for (p in fc2.playlists) {
                            val k = p.urn.ifEmpty { p.id.toString() }
                            if (seenPl.add(k)) fc.playlists.add(p)
                        }
                    } catch (_: Exception) {
                    }
                }
            }
            // enrich sparse feed with fresh uploads from followed artists
            if (nextHref.isEmpty() && (forceRefresh || fc.tracks.size < 25)) {
                val followed = followedIdsSnapshot().shuffled().take(if (forceRefresh) 4 else 3)
                for (artistId in followed) {
                    if (fc.tracks.size >= 60) break
                    val trResp = apiGet("/users/$artistId/tracks?limit=8")
                    if (!trResp.ok) continue
                    try {
                        val aFc = parseCollectionJson(parseJson(trResp.body) as JSONObject, "track")
                        for (t in aFc.tracks.shuffled()) {
                            if (t.id > 0 && t.isPlayable && seenTracks.add(t.id)) fc.tracks.add(t)
                        }
                    } catch (_: Exception) {
                    }
                }
                if (fc.tracks.size < 16) {
                    val seeds = ArrayList<Long>()
                    val likes = likedIdsSnapshot().shuffled()
                    for (id in likes) { if (seeds.size >= 2) break; seeds.add(id) }
                    for (t in loadLocalHistory()) { if (seeds.size >= 3) break; if (t.id > 0) seeds.add(t.id) }
                    for (sid in seeds) {
                        if (fc.tracks.size >= 30) break
                        val (rel, _) = fetchRelatedTracks(sid)
                        for (t in rel.shuffled()) {
                            if (t.id > 0 && t.isPlayable && seenTracks.add(t.id)) {
                                fc.tracks.add(t)
                                if (fc.tracks.size >= 30) break
                            }
                        }
                    }
                }
            }
            applyLikedFlags(fc.tracks)
            cacheTracks(fc.tracks)
            for (pl in fc.playlists) {
                applyLikedFlags(pl.tracks)
                cachePlaylist(pl)
            }
            fc
        } catch (e: Exception) {
            FeedCollection(error = e.message ?: "Parse error")
        }
    }

    fun fetchLikes(nextHref: String): FeedCollection {
        if (!hasToken) return FeedCollection(error = "Auth required")
        var uid = meUserId
        if (uid <= 0) {
            val (me, err) = fetchMe()
            if (me != null) uid = me.id else return FeedCollection(error = err)
        }
        if (uid <= 0) return FeedCollection(error = "Unable to resolve current user")
        val endpoint = nextHref.ifEmpty { "/users/$uid/track_likes?limit=50" }
        val resp = apiGet(endpoint)
        if (!resp.ok) return FeedCollection(error = resp.message)
        return try {
            val fc = parseCollectionJson(parseJson(resp.body) as JSONObject, "track")
            if (nextHref.isEmpty()) refreshLikedIds()
            synchronized(likedIds) {
                for (t in fc.tracks) {
                    t.liked = true
                    likedIds.add(t.id)
                }
                prefs.likedCsv = prefs.longsToCsv(likedIds)
            }
            for (t in fc.tracks) {
                t.reposted = isTrackRepostedLocal(t.id)
                t.offlineCached = false
            }
            cacheTracks(fc.tracks)
            fc
        } catch (e: Exception) {
            FeedCollection(error = e.message ?: "Parse error")
        }
    }

    fun fetchLibraryPlaylists(): Pair<List<Playlist>, String> {
        if (!hasToken) return Pair(emptyList(), "Auth required")
        var resp = apiGet("/me/library/all?limit=50")
        if (!resp.ok) resp = apiGet("/me/playlists?limit=50")
        if (!resp.ok) return Pair(emptyList(), resp.message)
        return try {
            val fc = parseCollectionJson(parseJson(resp.body) as JSONObject, "playlist")
            for (pl in fc.playlists) {
                applyLikedFlags(pl.tracks)
                cachePlaylist(pl)
            }
            Pair(fc.playlists, "")
        } catch (e: Exception) {
            Pair(emptyList(), e.message ?: "Parse error")
        }
    }

    fun loadLocalHistory(): List<Track> {
        val arr = prefs.jsonArrayFromString(prefs.localHistoryJson)
        val out = ArrayList<Track>()
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val t = Track.fromUiJson(o) ?: continue
            out.add(t)
        }
        return out
    }

    fun recordLocalPlay(track: Track, contextUrn: String) {
        if (track.id <= 0) return
        val arr = prefs.jsonArrayFromString(prefs.localHistoryJson)
        val out = ArrayList<Track>()
        out.add(track)
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val t = Track.fromUiJson(o) ?: continue
            if (t.id == track.id) continue
            out.add(t)
            if (out.size >= 60) break
        }
        val ja = JSONArray()
        for (t in out) ja.put(t.toJson())
        prefs.localHistoryJson = ja.toString()
        synchronized(likedIds) { } // no-op placeholder to keep ordering explicit
        if (contextUrn.isNotEmpty()) {
            val cached = getCachedPlaylist(0, contextUrn)
            if (cached != null && cached.trackingFeatureName != "personalized-tracks" && !cached.title.startsWith("Related tracks:")) {
                recordMixPlay(cached)
            }
        }
    }

    fun clearLocalHistory() {
        prefs.localHistoryJson = "[]"
    }

    fun clearPlayHistory() {
        clearLocalHistory()
        if (hasToken) {
            try {
                execute("DELETE", buildActionUrl("/me/play-history"), apiHeaders(true), null)
            } catch (_: Exception) {
            }
        }
    }

    fun fetchPlayHistory(): Pair<List<Track>, String> {
        val merged = ArrayList<Track>()
        val seen = HashSet<Long>()
        for (t in loadLocalHistory()) if (t.id > 0 && t.title.isNotEmpty() && seen.add(t.id)) merged.add(t)
        var err = ""
        if (hasToken) {
            val resp = apiGet("/me/play-history/tracks?limit=40")
            if (resp.ok) {
                try {
                    val fc = parseCollectionJson(parseJson(resp.body) as JSONObject, "track")
                    for (t in fc.tracks) if (t.id > 0 && t.title.isNotEmpty() && seen.add(t.id)) merged.add(t)
                } catch (e: Exception) {
                    err = e.message ?: "Parse error"
                }
            }
        }
        applyLikedFlags(merged)
        return Pair(merged, err)
    }

    private fun isStationPlaylist(pl: Playlist): Boolean =
        pl.trackingFeatureName == "personalized-tracks" || pl.title.startsWith("Related tracks:")

    fun recordMixPlay(mix: Playlist) {
        if (mix.urn.startsWith("local:custom_mix:") || isStationPlaylist(mix) || mix.title.isEmpty()) return
        cachePlaylist(mix)
        val arr = prefs.jsonArrayFromString(prefs.recentMixesJson)
        val out = ArrayList<JSONObject>()
        out.add(mix.summaryJson())
        val key = mix.urn.ifEmpty { mix.id.toString() }
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val ou = o.str("urn").ifEmpty { o.i64("id").toString() }
            if (ou == key) continue
            out.add(o)
            if (out.size >= 12) break
        }
        val ja = JSONArray()
        for (o in out) ja.put(o)
        prefs.recentMixesJson = ja.toString()
    }

    fun fetchRecentMixes(): List<Playlist> {
        val out = ArrayList<Playlist>()
        val seen = HashSet<String>()
        fun addSummary(j: JSONObject) {
            val p = Playlist(
                id = j.i64("id"),
                urn = j.str("urn"),
                title = j.str("title"),
                shortTitle = j.str("shortTitle"),
                description = j.str("description"),
                artworkUrl = j.str("artworkUrl"),
                permalinkUrl = j.str("permalinkUrl"),
                creatorName = j.str("creatorName"),
                creatorId = j.i64("creatorId"),
                trackingFeatureName = j.str("trackingFeatureName"),
                isAlbum = j.bool("isAlbum"),
                isMix = j.bool("isMix"),
                isPublic = j.bool("isPublic", true),
                trackCount = j.i64("trackCount").toInt(),
                durationMs = j.i64("durationMs"),
            )
            if (p.title.isEmpty() || isStationPlaylist(p)) return
            val key = p.urn.ifEmpty { if (p.id > 0) p.id.toString() else p.title }
            if (key.isNotEmpty() && seen.add(key)) out.add(p)
        }
        val local = prefs.jsonArrayFromString(prefs.recentMixesJson)
        for (i in 0 until local.length()) local.optJSONObject(i)?.let { addSummary(it) }
        if (hasToken) {
            val resp = apiGet("/me/play-history/contexts?limit=25")
            if (resp.ok) {
                try {
                    val j = parseJson(resp.body) as JSONObject
                    val coll = j.arr("collection") ?: JSONArray()
                    for (i in 0 until coll.length()) {
                        val entry = coll.optJSONObject(i) ?: continue
                        val item = entry.obj("playlist") ?: entry.obj("playlist_repost")?.obj("playlist") ?: continue
                        val p = parsePlaylistJson(item)
                        if (p.title.isEmpty() || isStationPlaylist(p)) continue
                        cachePlaylist(p)
                        val key = p.urn.ifEmpty { p.id.toString() }
                        if (seen.add(key)) out.add(p)
                        if (out.size >= 20) break
                    }
                } catch (_: Exception) {
                }
            }
        }
        return out
    }

    // --------------------------------------------------------------- Dislikes

    private val dislikedIds: MutableSet<Long> =
        java.util.Collections.synchronizedSet(LinkedHashSet(prefs.csvToLongs(prefs.dislikedCsv)))

    fun dislikedIdsSnapshot(): List<Long> = synchronized(dislikedIds) { dislikedIds.toList() }
    fun dislikedCount(): Int = synchronized(dislikedIds) { dislikedIds.size }

    fun setTrackDisliked(trackId: Long, disliked: Boolean) {
        synchronized(dislikedIds) {
            if (disliked) dislikedIds.add(trackId) else dislikedIds.remove(trackId)
            prefs.dislikedCsv = prefs.longsToCsv(dislikedIds)
        }
    }

    fun clearDislikedTracks() {
        synchronized(dislikedIds) {
            dislikedIds.clear()
            prefs.dislikedCsv = ""
        }
    }

    // ------------------------------------------------------------ Wave helper

    /**
     * Builds a fresh batch of playable recommendations for My Wave from related tracks of a
     * seed, liked/followed artists and charts, filtering excluded/disliked/duplicate ids.
     */
    fun fetchWaveBatch(excludeIds: Collection<Long>, seedTrackId: Long, limit: Int = 24): WaveBatch {
        val excluded = HashSet<Long>(excludeIds)
        excluded.addAll(dislikedIdsSnapshot())
        val seen = HashSet<Long>(excluded)
        val out = ArrayList<Track>()
        val rng = java.util.Random()

        fun addCandidates(list: List<Track>, maxAdd: Int) {
            val shuffled = list.shuffled(rng)
            var added = 0
            for (t in shuffled) {
                if (added >= maxAdd || out.size >= limit) break
                if (t.id > 0 && t.isPlayable && t.title.isNotEmpty() && seen.add(t.id)) {
                    out.add(t); added++
                }
            }
        }

        var basis = "taste"
        if (seedTrackId > 0) {
            val (rel, _) = fetchRelatedTracks(seedTrackId)
            if (rel.isNotEmpty()) {
                addCandidates(rel, 14)
                basis = "related"
            }
        }
        if (out.size < limit) {
            val likes = likedIdsSnapshot().shuffled(rng)
            for (lid in likes) {
                if (out.size >= limit - 4) break
                val (rel, _) = fetchRelatedTracks(lid)
                addCandidates(rel, 6)
            }
        }
        if (out.size < limit) {
            val followed = followedIdsSnapshot().shuffled(rng)
            for (artistId in followed) {
                if (out.size >= limit) break
                val resp = apiGet("/users/$artistId/tracks?limit=20")
                if (!resp.ok) continue
                try {
                    val fc = parseCollectionJson(parseJson(resp.body) as JSONObject, "track")
                    addCandidates(fc.tracks, 8)
                } catch (_: Exception) {
                }
            }
        }
        if (out.size < limit) {
            val discover = fetchDiscover()
            if (discover.charts.isNotEmpty()) {
                addCandidates(discover.charts, limit - out.size)
                if (out.isNotEmpty() && basis == "taste") basis = "charts"
            }
        }
        applyLikedFlags(out)
        cacheTracks(out)

        // taste snapshot from liked/followed artists & track genres
        val artists = ArrayList<String>()
        val genres = LinkedHashSet<String>()
        val liked = ArrayList<Track>()
        synchronized(trackCache) {
            for (id in likedIdsSnapshot()) trackCache[id]?.let { liked.add(it) }
        }
        for (t in liked.shuffled(rng)) {
            if (artists.size < 8 && t.artistName.isNotEmpty() && artists.add(t.artistName)) { /* add */ }
            if (genres.size < 6 && t.genre.isNotEmpty()) genres.add(t.genre)
            if (artists.size >= 8 && genres.size >= 6) break
        }
        for (t in out) {
            if (artists.size < 8 && t.artistName.isNotEmpty() && !artists.contains(t.artistName)) artists.add(t.artistName)
        }
        val err = if (out.isEmpty()) "No recommendations available" else ""
        return WaveBatch(out, basis, artists, genres.toList(), err)
    }

    fun checkConnectivity(): HttpResult = execute(
        "GET",
        "https://soundcloud.com/discover",
        mapOf("Accept" to "text/html"),
        null
    )
}
