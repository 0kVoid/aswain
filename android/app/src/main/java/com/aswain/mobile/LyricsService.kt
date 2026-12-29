package com.aswain.mobile

import org.json.JSONArray
import org.json.JSONObject
import java.net.URLEncoder

/** Pure lyrics logic shared with the desktop backend (LRCLIB lookup rules, LRC parsing). */
object Lyrics {
    data class Line(val time: Double, val text: String)
    data class Query(val artist: String, val track: String)
    data class Record(
        val id: Long,
        val trackName: String,
        val artistName: String,
        val duration: Double,
        val instrumental: Boolean,
        val plainLyrics: String,
        val syncedLyrics: String,
    )
    data class Match(val record: Record, val synced: Boolean)
    data class Lookup(val record: Record?, val synced: Boolean, val searched: Query?)

    private const val MAX_LYRICS = 100000
    private const val MAX_NAME = 300
    private const val SYNCED_TOLERANCE = 5.0
    private const val PLAIN_TOLERANCE = 30.0
    private const val API = "https://lrclib.net/api"

    private val stampRe = Regex("^\\[(\\d{1,3}):(\\d{1,2})(?:[.:](\\d{1,3}))?]")
    private val offsetRe = Regex("^\\s*\\[offset:\\s*([+-]?\\d+)\\s*]\\s*$", RegexOption.IGNORE_CASE)
    private val anyTagRe = Regex("\\[[^]]*]")
    private val bracketRe = Regex("[(\\[{][^)\\]}]*[)\\]}]+")
    private val packagingRe = Regex(
        "\\b(official|video|audio|lyrics?|visuali[sz]er|music video|hd|hq|4k|free\\s*(download|dl)|out now|premiere|explicit|clean|prod\\.?|produced by|remaster(ed)?|full song|extended)\\b",
        RegexOption.IGNORE_CASE,
    )
    private val taglineRe = Regex("\\s+\\|\\s+.*$")
    private val trailingDashRe = Regex("\\s+-\\s*$")
    private val bracketFeatRe = Regex("\\s*[(\\[]\\s*(feat\\.?|ft\\.?|featuring)\\s[^)\\]]*[)\\]]", RegexOption.IGNORE_CASE)
    private val inlineFeatRe = Regex("\\s+(feat\\.?|ft\\.?|featuring)\\s.*$", RegexOption.IGNORE_CASE)
    private val splitRe = Regex("^(.+?)\\s+[-\\u2013\\u2014\\u2015]\\s+(.+)$")

    fun cleanLine(text: String): String {
        val sb = StringBuilder(text.length)
        var pendingSpace = false
        for (ch in text) {
            if (ch.isWhitespace()) {
                pendingSpace = sb.isNotEmpty()
                continue
            }
            if (ch.isISOControl()) continue
            if (pendingSpace) {
                sb.append(' ')
                pendingSpace = false
            }
            sb.append(ch)
        }
        while (sb.isNotEmpty() && sb[sb.length - 1] == ' ') sb.setLength(sb.length - 1)
        val s = sb.toString()
        return if (s.length > 500) s.substring(0, 500) else s
    }

    fun parseLrc(text: String): List<Line> {
        val out = ArrayList<Line>()
        var offsetSec = 0.0
        for (raw in text.take(MAX_LYRICS).split("\n")) {
            val line = raw.trimEnd('\r').trim()
            val om = offsetRe.matchEntire(line)
            if (om != null) {
                offsetSec = (om.groupValues[1].toLongOrNull() ?: 0L) / 1000.0
                continue
            }
            var rest = line
            val stamps = ArrayList<Double>()
            while (true) {
                val m = stampRe.find(rest) ?: break
                if (m.range.first != 0) break
                val minutes = m.groupValues[1].toIntOrNull() ?: 0
                val seconds = m.groupValues[2].toIntOrNull() ?: 0
                val frac = if (m.groupValues[3].isNotEmpty()) {
                    ("0." + m.groupValues[3]).toDoubleOrNull() ?: 0.0
                } else 0.0
                stamps.add(minutes * 60.0 + seconds + frac)
                rest = rest.substring(m.range.last + 1)
            }
            if (stamps.isEmpty()) continue
            val words = cleanLine(rest)
            for (t in stamps) {
                val time = Math.round(Math.max(0.0, t - offsetSec) * 1000.0) / 1000.0
                out.add(Line(time, words))
            }
        }
        out.sortBy { it.time }
        return out
    }

    fun plainLines(text: String): List<String> {
        val out = ArrayList<String>()
        for (raw in text.take(MAX_LYRICS).split("\n")) {
            val line = cleanLine(raw.trimEnd('\r'))
            if (line.isEmpty() && (out.isEmpty() || out[out.size - 1].isEmpty())) continue
            out.add(line)
        }
        while (out.isNotEmpty() && out[out.size - 1].isEmpty()) out.removeAt(out.size - 1)
        return out
    }

    private fun stripTimestamps(text: String): String = anyTagRe.replace(text, "")

    private fun tidy(text: String): String {
        var s = cleanLine(text)
        s = s.trim('"', '\'')
        return s.trim().take(MAX_NAME)
    }

    private fun withoutFeature(text: String): String {
        var s = bracketFeatRe.replace(text, "")
        s = inlineFeatRe.replace(s, "")
        return s.trim()
    }

    private fun stripPackaging(title: String): String {
        var s = bracketRe.replace(title) { m ->
            if (packagingRe.containsMatchIn(m.value)) "" else m.value
        }
        s = taglineRe.replace(s, "")
        s = trailingDashRe.replace(s, "")
        return s
    }

    fun lyricsQueries(title: String, uploader: String): List<Query> {
        val queries = ArrayList<Query>()
        fun add(artist: String, track: String) {
            val a = tidy(artist)
            val t = tidy(track)
            if (a.isEmpty() || t.isEmpty()) return
            val candidates = listOf(Query(a, t), Query(withoutFeature(a), withoutFeature(t)))
            for (c in candidates) {
                if (c.artist.isEmpty() || c.track.isEmpty()) continue
                val seen = queries.any { it.artist.equals(c.artist, true) && it.track.equals(c.track, true) }
                if (!seen && queries.size < 4) queries.add(c)
            }
        }
        val stripped = stripPackaging(title)
        val split = splitRe.find(stripped)
        if (split != null) add(split.groupValues[1], split.groupValues[2])
        add(uploader, stripped)
        return queries.take(4)
    }

    fun readRecord(obj: JSONObject?): Record? {
        if (obj == null) return null
        val idv = obj.opt("id")
        if (idv !is Number) return null
        val idd = idv.toDouble()
        if (!idd.isFinite() || idd < 0 || idd != Math.floor(idd)) return null
        fun text(key: String, max: Int): String {
            val v = obj.opt(key)
            return if (v is String) v.take(max) else ""
        }
        val dv = obj.opt("duration")
        val dur = if (dv is Number && dv.toDouble().isFinite() && dv.toDouble() > 0) dv.toDouble() else 0.0
        return Record(
            id = idd.toLong(),
            trackName = cleanLine(text("trackName", MAX_NAME)),
            artistName = cleanLine(text("artistName", MAX_NAME)),
            duration = dur,
            instrumental = obj.opt("instrumental") == true,
            plainLyrics = text("plainLyrics", MAX_LYRICS),
            syncedLyrics = text("syncedLyrics", MAX_LYRICS),
        )
    }

    fun bestMatch(records: List<Record>, duration: Double): Match? {
        val usable = records.filter { it.instrumental || it.syncedLyrics.isNotEmpty() || it.plainLyrics.isNotEmpty() }
        if (usable.isEmpty()) return null
        if (duration <= 0.0) {
            val timed = usable.firstOrNull { it.syncedLyrics.isNotEmpty() }
            return if (timed != null) Match(timed, true) else Match(usable.first(), false)
        }
        fun distance(r: Record): Double =
            if (r.duration > 0.0) Math.abs(r.duration - duration) else Double.POSITIVE_INFINITY
        val byDistance = usable.sortedBy { distance(it) }
        val timed = byDistance.firstOrNull { it.syncedLyrics.isNotEmpty() && distance(it) <= SYNCED_TOLERANCE }
        if (timed != null) return Match(timed, true)
        val close = byDistance.firstOrNull { distance(it) <= PLAIN_TOLERANCE }
        return if (close != null) Match(close, false) else null
    }

    fun buildState(record: Record, useTiming: Boolean): JSONObject {
        val match = JSONObject()
            .put("artist", record.artistName)
            .put("track", record.trackName)
            .put("id", record.id)
        if (record.instrumental) {
            return JSONObject().put("state", "instrumental").put("match", match)
        }
        if (useTiming && record.syncedLyrics.isNotEmpty()) {
            val timed = parseLrc(record.syncedLyrics)
            if (timed.isNotEmpty()) {
                val arr = JSONArray()
                for (l in timed) arr.put(JSONObject().put("time", l.time).put("text", l.text))
                return JSONObject().put("state", "synced").put("lines", arr).put("match", match)
            }
        }
        val plainText = if (record.plainLyrics.isNotEmpty()) record.plainLyrics else stripTimestamps(record.syncedLyrics)
        val plain = plainLines(plainText)
        if (plain.isNotEmpty()) {
            val arr = JSONArray()
            for (l in plain) arr.put(l)
            return JSONObject().put("state", "plain").put("lines", arr).put("match", match)
        }
        return JSONObject().put("state", "none")
    }

    fun urlEncode(value: String): String = URLEncoder.encode(value, "UTF-8").replace("+", "%20")

    fun lookUpLyrics(
        title: String,
        uploader: String,
        duration: Double,
        fetch: (String) -> Pair<Int, String>?,
    ): Lookup {
        val queries = lyricsQueries(title, uploader)
        if (queries.isEmpty()) return Lookup(null, false, null)
        var requests = 0
        fun ask(path: String, params: List<Pair<String, String>>): Any? {
            requests++
            val url = "$API/$path?" + params.joinToString("&") { "${urlEncode(it.first)}=${urlEncode(it.second)}" }
            val res = fetch(url) ?: throw java.io.IOException("LRCLIB unreachable")
            if (res.first != 200) return null
            return try {
                val t = res.second.trim()
                if (t.startsWith("[")) JSONArray(t) else JSONObject(t)
            } catch (_: Exception) {
                null
            }
        }
        for (q in queries.take(2)) {
            val params = ArrayList<Pair<String, String>>()
            params.add("artist_name" to q.artist)
            params.add("track_name" to q.track)
            if (duration > 0.0) params.add("duration" to Math.round(duration).toString())
            val rec = readRecord(ask("get", params) as? JSONObject)
            if (rec != null && (rec.instrumental || rec.syncedLyrics.isNotEmpty() || rec.plainLyrics.isNotEmpty())) {
                return Lookup(rec, true, q)
            }
        }
        for (q in queries) {
            if (requests >= 4) break
            val resp = ask("search", listOf("track_name" to q.track, "artist_name" to q.artist))
            val records = ArrayList<Record>()
            if (resp is JSONArray) {
                val limit = Math.min(20, resp.length())
                for (i in 0 until limit) {
                    val r = readRecord(resp.optJSONObject(i))
                    if (r != null) records.add(r)
                }
            }
            val best = bestMatch(records, duration)
            if (best != null) return Lookup(best.record, best.synced, q)
        }
        return Lookup(null, false, queries.first())
    }
}
