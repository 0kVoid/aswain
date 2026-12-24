package com.aswain.mobile

import android.os.Build
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.SocketTimeoutException
import java.nio.charset.StandardCharsets
import java.util.concurrent.Executors
import kotlin.concurrent.thread

/**
 * Lightweight LAN endpoint that lets the desktop app discover this phone and hand playback
 * between devices (Spotify-Connect style). It is intentionally loopback/LAN only and performs
 * no authentication beyond being on the same local network.
 */
class SyncServer(private val callback: Callback) {
    interface Callback {
        fun onSyncState(): JSONObject
        fun onSyncPause(): JSONObject
        fun onSyncResume(): JSONObject
        fun onSyncHandoff(payload: JSONObject): JSONObject
    }

    private val pool = Executors.newCachedThreadPool()
    @Volatile
    private var running = false

    @Volatile
    private var httpServer: ServerSocket? = null

    @Volatile
    private var udpSocket: DatagramSocket? = null

    fun start() {
        if (running) return
        running = true
        thread(name = "aswain-sync-http", isDaemon = true) { httpLoop() }
        thread(name = "aswain-sync-udp", isDaemon = true) { udpLoop() }
    }

    fun stop() {
        running = false
        try {
            httpServer?.close()
        } catch (_: Exception) {
        }
        try {
            udpSocket?.close()
        } catch (_: Exception) {
        }
        pool.shutdownNow()
    }

    private fun httpLoop() {
        try {
            val ss = ServerSocket()
            ss.reuseAddress = true
            ss.bind(InetSocketAddress("0.0.0.0", HTTP_PORT))
            httpServer = ss
            while (running) {
                val socket = try {
                    ss.accept()
                } catch (_: Exception) {
                    if (!running) break
                    continue
                }
                try {
                    pool.execute { handleClient(socket) }
                } catch (_: Exception) {
                    try {
                        socket.close()
                    } catch (_: Exception) {
                    }
                }
            }
        } catch (_: Exception) {
        }
    }

    private fun udpLoop() {
        try {
            val ds = DatagramSocket(null)
            ds.reuseAddress = true
            ds.broadcast = true
            ds.bind(InetSocketAddress("0.0.0.0", UDP_PORT))
            udpSocket = ds
            val buf = ByteArray(2048)
            while (running) {
                val packet = DatagramPacket(buf, buf.size)
                try {
                    ds.receive(packet)
                } catch (_: Exception) {
                    if (!running) break
                    continue
                }
                val text = String(packet.data, packet.offset, packet.length, StandardCharsets.UTF_8).trim()
                if (!text.startsWith("ASWAIN_DISCOVER")) continue
                val reply = JSONObject()
                    .put("app", "aswain")
                    .put("proto", PROTO)
                    .put("port", HTTP_PORT)
                    .put("device", deviceName())
                    .toString()
                    .toByteArray(StandardCharsets.UTF_8)
                try {
                    val out = DatagramPacket(reply, reply.size, packet.address, packet.port)
                    ds.send(out)
                } catch (_: Exception) {
                }
            }
        } catch (_: Exception) {
        }
    }

    private fun handleClient(socket: Socket) {
        try {
            socket.soTimeout = 5000
            val input = BufferedInputStream(socket.getInputStream())
            val head = readHeaders(input) ?: return
            val lines = head.split("\r\n")
            if (lines.isEmpty()) return
            val first = lines[0].split(" ")
            if (first.size < 2) return
            val method = first[0].uppercase()
            val rawTarget = first[1]
            val path = rawTarget.substringBefore('?')
            var contentLength = 0
            for (i in 1 until lines.size) {
                val line = lines[i]
                val idx = line.indexOf(':')
                if (idx <= 0) continue
                if (line.substring(0, idx).trim().equals("Content-Length", ignoreCase = true)) {
                    contentLength = line.substring(idx + 1).trim().toIntOrNull() ?: 0
                }
            }
            contentLength = contentLength.coerceIn(0, 2 * 1024 * 1024)
            val body = if (contentLength > 0) readExactly(input, contentLength) else ByteArray(0)

            if (method == "OPTIONS") {
                writeResponse(socket, 204, "")
                return
            }

            val response: Pair<Int, String> = when {
                method == "GET" && path == "/aswain/ping" ->
                    200 to JSONObject().put("app", "aswain").put("proto", PROTO).put("device", deviceName()).toString()

                method == "GET" && path == "/aswain/state" ->
                    200 to callback.onSyncState().toString()

                method == "POST" && path == "/aswain/pause" ->
                    200 to callback.onSyncPause().toString()

                method == "POST" && path == "/aswain/play" ->
                    200 to callback.onSyncResume().toString()

                method == "POST" && path == "/aswain/handoff" -> {
                    val payload = try {
                        JSONObject(String(body, StandardCharsets.UTF_8))
                    } catch (_: Exception) {
                        JSONObject()
                    }
                    200 to callback.onSyncHandoff(payload).toString()
                }

                else -> 404 to JSONObject().put("ok", false).put("error", "not found").toString()
            }
            writeResponse(socket, response.first, response.second)
        } catch (_: Exception) {
        } finally {
            try {
                socket.close()
            } catch (_: Exception) {
            }
        }
    }

    private fun readHeaders(input: InputStream): String? {
        val out = ByteArrayOutputStream()
        var state = 0
        while (out.size() < 16384) {
            val b = input.read()
            if (b < 0) return null
            out.write(b)
            state = when (state) {
                0 -> if (b == '\r'.code) 1 else 0
                1 -> if (b == '\n'.code) 2 else if (b == '\r'.code) 1 else 0
                2 -> if (b == '\r'.code) 3 else 0
                3 -> if (b == '\n'.code) 4 else if (b == '\r'.code) 1 else 0
                else -> 0
            }
            if (state == 4) break
        }
        return if (state == 4) String(out.toByteArray(), StandardCharsets.ISO_8859_1) else null
    }

    private fun readExactly(input: InputStream, length: Int): ByteArray {
        val data = ByteArray(length)
        var read = 0
        while (read < length) {
            val n = input.read(data, read, length - read)
            if (n < 0) break
            read += n
        }
        return if (read == length) data else data.copyOf(read)
    }

    private fun writeResponse(socket: Socket, status: Int, json: String) {
        val statusText = when (status) {
            200 -> "OK"
            204 -> "No Content"
            400 -> "Bad Request"
            404 -> "Not Found"
            else -> "OK"
        }
        val bodyBytes = if (status == 204) ByteArray(0) else json.toByteArray(StandardCharsets.UTF_8)
        val header = buildString {
            append("HTTP/1.1 ").append(status).append(' ').append(statusText).append("\r\n")
            append("Content-Type: application/json; charset=utf-8\r\n")
            append("Content-Length: ").append(bodyBytes.size).append("\r\n")
            append("Access-Control-Allow-Origin: *\r\n")
            append("Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n")
            append("Access-Control-Allow-Headers: Content-Type\r\n")
            append("Cache-Control: no-store\r\n")
            append("Connection: close\r\n\r\n")
        }.toByteArray(StandardCharsets.ISO_8859_1)
        val out = socket.getOutputStream()
        out.write(header)
        if (bodyBytes.isNotEmpty()) out.write(bodyBytes)
        out.flush()
    }

    companion object {
        const val HTTP_PORT = 57821
        const val UDP_PORT = 47822
        const val PROTO = 1

        fun deviceName(): String {
            val manufacturer = Build.MANUFACTURER?.trim().orEmpty()
            val model = Build.MODEL?.trim().orEmpty()
            if (manufacturer.isEmpty()) return model.ifEmpty { "Android" }
            if (model.isEmpty()) return manufacturer
            return if (model.startsWith(manufacturer, ignoreCase = true)) model else "$manufacturer $model"
        }
    }
}
