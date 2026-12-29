package com.aswain.mobile

import android.content.Context
import org.json.JSONArray

class Prefs(context: Context) {
    private val sp = context.getSharedPreferences("aswain_prefs", Context.MODE_PRIVATE)

    fun getString(key: String, def: String = ""): String = sp.getString(key, def) ?: def
    fun putString(key: String, value: String) {
        // commit() so a freshly refreshed token / session survives the process being killed right away.
        sp.edit().putString(key, value).commit()
    }

    var token: String
        get() = getString("oauth_token")
        set(value) = putString("oauth_token", value)

    var clientId: String
        get() = getString("client_id")
        set(value) = putString("client_id", value)

    var refreshToken: String
        get() = getString("refresh_token")
        set(value) = putString("refresh_token", value)

    var appVersion: String
        get() = getString("app_version")
        set(value) = putString("app_version", value)

    var meUserId: Long
        get() = getString("me_user_id", "0").toLongOrNull() ?: 0L
        set(value) = putString("me_user_id", value.toString())

    var cacheBytes: Long
        get() = getString("cache_bytes", "0").toLongOrNull() ?: 0L
        set(value) = putString("cache_bytes", value.toString())

    var settingsJson: String
        get() = getString("settings", "")
        set(value) = putString("settings", value)

    var settingsDirtyBackup: String
        get() = getString("settings", "")
        set(value) = putString("settings", value)

    var localHistoryJson: String
        get() = getString("local_history", "[]")
        set(value) = putString("local_history", value)

    var recentMixesJson: String
        get() = getString("recent_mixes", "[]")
        set(value) = putString("recent_mixes", value)

    var queueJson: String
        get() = getString("queue_state", "")
        set(value) = putString("queue_state", value)

    var accountsJson: String
        get() = getString("accounts", "[]")
        set(value) = putString("accounts", value)

    var activeAccountToken: String
        get() = getString("active_account_token")
        set(value) = putString("active_account_token", value)

    var dislikedCsv: String
        get() = getString("disliked_ids", "")
        set(value) = putString("disliked_ids", value)

    var likedCsv: String
        get() = getString("liked_ids", "")
        set(value) = putString("liked_ids", value)

    var followedCsv: String
        get() = getString("followed_ids", "")
        set(value) = putString("followed_ids", value)

    var repostedCsv: String
        get() = getString("reposted_ids", "")
        set(value) = putString("reposted_ids", value)

    var waveHistoryCsv: String
        get() = getString("wave_history", "")
        set(value) = putString("wave_history", value)

    var statsJson: String
        get() = getString("stats", "")
        set(value) = putString("stats", value)

    var tasteJson: String
        get() = getString("taste", "")
        set(value) = putString("taste", value)

    var offlineJson: String
        get() = getString("offline", "[]")
        set(value) = putString("offline", value)

    var customMixesJson: String
        get() = getString("custom_mixes", "{}")
        set(value) = putString("custom_mixes", value)

    fun csvToLongs(csv: String): MutableSet<Long> {
        val out = LinkedHashSet<Long>()
        for (part in csv.split(',')) {
            val v = part.trim().toLongOrNull()
            if (v != null && v > 0) out.add(v)
        }
        return out
    }

    fun longsToCsv(values: Collection<Long>): String = values.joinToString(",")

    fun jsonArrayFromString(raw: String): JSONArray {
        return try {
            JSONArray(raw)
        } catch (_: Exception) {
            JSONArray()
        }
    }
}
