package com.lenscord.app

import java.io.BufferedInputStream
import java.io.DataInputStream
import java.io.IOException
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicInteger
import kotlin.concurrent.thread

object Proto {
    const val PORT = 47800
    const val HELLO = 1
    const val START = 2
    const val STOP = 3
    const val VIDEO = 4
    const val KEYFRAME_REQUEST = 5
    const val STATUS = 6
    const val CONTROL = 7
    const val FLAG_KEYFRAME = 1
    const val MAX_PACKET = 64 * 1024 * 1024
}

class StreamServer(private val listener: Listener) {
    interface Listener {
        fun onClientConnected()
        fun onClientDisconnected()
        fun onPacket(type: Int, flags: Int, payload: ByteArray)
    }

    @Volatile private var client: Socket? = null
    private val sendExecutor = Executors.newSingleThreadExecutor()
    private val queuedVideo = AtomicInteger(0)
    @Volatile private var running = false

    fun start() {
        if (running) return
        running = true
        thread(name = "lenscord-accept", isDaemon = true) {
            while (running) {
                try {
                    ServerSocket().use { ss ->
                        ss.reuseAddress = true
                        ss.bind(InetSocketAddress(InetAddress.getLoopbackAddress(), Proto.PORT))
                        while (running) {
                            val s = ss.accept()
                            s.tcpNoDelay = true
                            s.sendBufferSize = 4 * 1024 * 1024
                            client?.let { runCatching { it.close() } }
                            client = s
                            queuedVideo.set(0)
                            thread(name = "lenscord-read", isDaemon = true) { readLoop(s) }
                        }
                    }
                } catch (e: IOException) {
                    Thread.sleep(1000)
                }
            }
        }
    }

    val isConnected: Boolean get() = client != null

    fun send(type: Int, flags: Int, payload: ByteArray, isVideo: Boolean = false): Boolean {
        val s = client ?: return false
        if (isVideo) {
            if (queuedVideo.get() >= 6) return false
            queuedVideo.incrementAndGet()
        }
        sendExecutor.execute {
            try {
                val header = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
                    .putInt(payload.size).putShort(type.toShort()).putShort(flags.toShort()).array()
                val out = s.getOutputStream()
                out.write(header)
                out.write(payload)
                out.flush()
            } catch (e: IOException) {
                runCatching { s.close() }
            } finally {
                if (isVideo) queuedVideo.decrementAndGet()
            }
        }
        return true
    }

    private fun readLoop(s: Socket) {
        listener.onClientConnected()
        try {
            val input = DataInputStream(BufferedInputStream(s.getInputStream()))
            val header = ByteArray(8)
            while (true) {
                input.readFully(header)
                val bb = ByteBuffer.wrap(header).order(ByteOrder.LITTLE_ENDIAN)
                val length = bb.int
                val type = bb.short.toInt() and 0xFFFF
                val flags = bb.short.toInt() and 0xFFFF
                if (length < 0 || length > Proto.MAX_PACKET) break
                val payload = ByteArray(length)
                input.readFully(payload)
                listener.onPacket(type, flags, payload)
            }
        } catch (_: IOException) {
        } finally {
            runCatching { s.close() }
            if (client === s) {
                client = null
                listener.onClientDisconnected()
            }
        }
    }
}
