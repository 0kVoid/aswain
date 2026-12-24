package com.aswain.mobile

import org.json.JSONArray
import org.json.JSONObject

internal fun JSONObject.str(key: String, def: String = ""): String {
    if (!has(key) || isNull(key)) return def
    val v = opt(key)
    return if (v is String) v else def
}

internal fun JSONObject.i64(key: String, def: Long = 0L): Long {
    if (!has(key) || isNull(key)) return def
    val v = opt(key)
    return when (v) {
        is Number -> v.toLong()
        is String -> v.toLongOrNull() ?: def
        else -> def
    }
}

internal fun JSONObject.dbl(key: String, def: Double = 0.0): Double {
    if (!has(key) || isNull(key)) return def
    val v = opt(key)
    return when (v) {
        is Number -> v.toDouble()
        is String -> v.toDoubleOrNull() ?: def
        else -> def
    }
}

internal fun JSONObject.bool(key: String, def: Boolean = false): Boolean {
    if (!has(key) || isNull(key)) return def
    val v = opt(key)
    return when (v) {
        is Boolean -> v
        is Number -> v.toInt() != 0
        else -> def
    }
}

internal fun JSONObject.obj(key: String): JSONObject? {
    if (!has(key) || isNull(key)) return null
    return optJSONObject(key)
}

internal fun JSONObject.arr(key: String): JSONArray? {
    if (!has(key) || isNull(key)) return null
    return optJSONArray(key)
}

internal fun upgradeArtworkUrl(url: String, sizeToken: String = "t500x500"): String {
    if (url.isEmpty()) return ""
    val pos = url.lastIndexOf("-large.")
    if (pos < 0) return url
    return url.substring(0, pos) + "-" + sizeToken + "." + url.substring(pos + 7)
}

data class Transcoding(
    val url: String,
    val preset: String,
    val quality: String,
    val protocol: String,
    val mimeType: String,
    val snipped: Boolean,
)

data class Track(
    val id: Long,
    var urn: String = "",
    var title: String = "",
    var artistName: String = "",
    var artistId: Long = 0,
    var artistAvatarUrl: String = "",
    var genre: String = "",
    var description: String = "",
    var tagList: String = "",
    var createdAt: String = "",
    var artworkUrl: String = "",
    var waveformUrl: String = "",
    var permalinkUrl: String = "",
    var durationMs: Long = 0,
    var fullDurationMs: Long = 0,
    var playbackCount: Long = 0,
    var likesCount: Long = 0,
    var repostsCount: Long = 0,
    var commentCount: Long = 0,
    var policy: String = "",
    var trackAuthorization: String = "",
    var transcodings: List<Transcoding> = emptyList(),
    var isSnipped: Boolean = false,
    var repostedBy: String = "",
    var liked: Boolean = false,
    var reposted: Boolean = false,
    var offlineCached: Boolean = false,
    var offlineFormat: String = "",
    var offlineSizeBytes: Long = 0,
) {
    val isStub: Boolean get() = title.isEmpty() && transcodings.isEmpty()
    val isPlayable: Boolean get() = policy != "BLOCK" && transcodings.isNotEmpty()

    fun toJson(): JSONObject = JSONObject()
        .put("id", id)
        .put("urn", urn)
        .put("title", title)
        .put("artistName", artistName)
        .put("artistId", artistId)
        .put("artistAvatarUrl", artistAvatarUrl)
        .put("genre", genre)
        .put("description", description)
        .put("tagList", tagList)
        .put("createdAt", createdAt)
        .put("artworkUrl", artworkUrl)
        .put("waveformUrl", waveformUrl)
        .put("permalinkUrl", permalinkUrl)
        .put("durationMs", durationMs)
        .put("fullDurationMs", fullDurationMs)
        .put("playbackCount", playbackCount)
        .put("likesCount", likesCount)
        .put("repostsCount", repostsCount)
        .put("commentCount", commentCount)
        .put("policy", policy)
        .put("repostedBy", repostedBy)
        .put("liked", liked)
        .put("reposted", reposted)
        .put("offlineCached", offlineCached)
        .put("isSnipped", isSnipped)
        .put("playable", isPlayable)

    companion object {
        fun fromUiJson(j: JSONObject): Track? {
            val id = j.i64("id")
            if (id <= 0) return null
            return Track(
                id = id,
                urn = j.str("urn"),
                title = j.str("title"),
                artistName = j.str("artistName"),
                artistId = j.i64("artistId"),
                artistAvatarUrl = j.str("artistAvatarUrl"),
                genre = j.str("genre"),
                description = j.str("description"),
                tagList = j.str("tagList"),
                createdAt = j.str("createdAt"),
                artworkUrl = j.str("artworkUrl"),
                waveformUrl = j.str("waveformUrl"),
                permalinkUrl = j.str("permalinkUrl"),
                durationMs = j.i64("durationMs"),
                fullDurationMs = j.i64("fullDurationMs", j.i64("durationMs")),
                playbackCount = j.i64("playbackCount"),
                likesCount = j.i64("likesCount"),
                repostsCount = j.i64("repostsCount"),
                commentCount = j.i64("commentCount"),
                policy = j.str("policy"),
                isSnipped = j.bool("isSnipped"),
                repostedBy = j.str("repostedBy"),
                liked = j.bool("liked"),
                reposted = j.bool("reposted"),
                offlineCached = j.bool("offlineCached"),
            )
        }
    }
}

data class Playlist(
    val id: Long = 0,
    var urn: String = "",
    var title: String = "",
    var shortTitle: String = "",
    var description: String = "",
    var artworkUrl: String = "",
    var permalinkUrl: String = "",
    var creatorName: String = "",
    var creatorId: Long = 0,
    var trackingFeatureName: String = "",
    var isAlbum: Boolean = false,
    var isMix: Boolean = false,
    var isPublic: Boolean = true,
    var trackCount: Int = 0,
    var durationMs: Long = 0,
    var tracks: MutableList<Track> = mutableListOf(),
    var stubTrackIds: MutableList<Long> = mutableListOf(),
) {
    fun summaryJson(): JSONObject = toJson(false)

    fun toJson(includeTracks: Boolean): JSONObject {
        val j = JSONObject()
            .put("id", id)
            .put("urn", urn)
            .put("title", title)
            .put("shortTitle", shortTitle)
            .put("description", description)
            .put("artworkUrl", artworkUrl)
            .put("permalinkUrl", permalinkUrl)
            .put("creatorName", creatorName)
            .put("creatorId", creatorId)
            .put("trackingFeatureName", trackingFeatureName)
            .put("isAlbum", isAlbum)
            .put("isMix", isMix)
            .put("isPublic", isPublic)
            .put("trackCount", trackCount)
            .put("durationMs", durationMs)
        if (includeTracks) {
            val arr = JSONArray()
            for (t in tracks) {
                if (!t.isStub) arr.put(t.toJson())
            }
            j.put("tracks", arr)
        }
        return j
    }
}

data class User(
    val id: Long = 0,
    var username: String = "",
    var permalinkUrl: String = "",
    var avatarUrl: String = "",
    var city: String = "",
    var country: String = "",
    var description: String = "",
    var followersCount: Long = 0,
    var followingsCount: Long = 0,
    var trackCount: Long = 0,
    var playlistCount: Long = 0,
    var likesCount: Long = 0,
    var verified: Boolean = false,
    var followed: Boolean = false,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("id", id)
        .put("username", username)
        .put("permalinkUrl", permalinkUrl)
        .put("avatarUrl", avatarUrl)
        .put("city", city)
        .put("country", country)
        .put("description", description)
        .put("followersCount", followersCount)
        .put("followingsCount", followingsCount)
        .put("trackCount", trackCount)
        .put("playlistCount", playlistCount)
        .put("likesCount", likesCount)
        .put("verified", verified)
        .put("followed", followed)
}

data class Comment(
    val id: Long = 0,
    var body: String = "",
    var createdAt: String = "",
    var timestampMs: Long = -1,
    var userId: Long = 0,
    var username: String = "",
    var avatarUrl: String = "",
) {
    fun toJson(): JSONObject = JSONObject()
        .put("id", id)
        .put("body", body)
        .put("createdAt", createdAt)
        .put("timestampMs", timestampMs)
        .put("userId", userId)
        .put("username", username)
        .put("avatarUrl", avatarUrl)
}

data class CommentCollection(val comments: List<Comment>, val nextHref: String)

data class FeedCollection(
    val tracks: MutableList<Track> = mutableListOf(),
    val playlists: MutableList<Playlist> = mutableListOf(),
    val users: MutableList<User> = mutableListOf(),
    var nextHref: String = "",
    var error: String = "",
)

data class MixSection(
    val urn: String,
    val title: String,
    val subtitle: String,
    val items: List<Playlist>,
) {
    fun toJson(): JSONObject {
        val arr = JSONArray()
        for (pl in items) arr.put(pl.summaryJson())
        return JSONObject()
            .put("urn", urn)
            .put("title", title)
            .put("subtitle", subtitle)
            .put("items", arr)
    }
}

data class WaveBatch(
    val tracks: List<Track> = emptyList(),
    val basis: String = "",
    val tasteArtists: List<String> = emptyList(),
    val tasteGenres: List<String> = emptyList(),
    val error: String = "",
)

data class PlaybackContext(
    val kind: String = "",
    val id: Long = 0,
    val urn: String = "",
    val title: String = "",
    val permalinkUrl: String = "",
) {
    val isEmpty: Boolean get() = title.isEmpty() && urn.isEmpty() && id <= 0L

    fun toJson(): JSONObject? {
        if (isEmpty) return null
        return JSONObject()
            .put("kind", kind)
            .put("id", id)
            .put("urn", urn)
            .put("title", title)
            .put("permalinkUrl", permalinkUrl)
    }

    companion object {
        fun fromJson(j: JSONObject?): PlaybackContext {
            if (j == null) return PlaybackContext()
            return PlaybackContext(
                kind = j.str("kind"),
                id = j.i64("id"),
                urn = j.str("urn"),
                title = j.str("title"),
                permalinkUrl = j.str("permalinkUrl"),
            )
        }
    }
}

data class ResolvedStream(
    val url: String = "",
    val protocol: String = "",
    val mimeType: String = "",
    val isSnipped: Boolean = false,
    val error: String = "",
)

data class UserDetail(
    val user: User? = null,
    val tracks: List<Track> = emptyList(),
    val playlists: List<Playlist> = emptyList(),
    val error: String = "",
)

data class UrlResolveResult(
    val kind: String = "",
    val track: Track? = null,
    val playlist: Playlist? = null,
    val user: User? = null,
    val userDetail: UserDetail? = null,
    val error: String = "",
)

data class WaveformData(val width: Int = 0, val height: Int = 0, val samples: List<Float> = emptyList())
