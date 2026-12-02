package com.lenscord.app

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Rect
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.util.Range
import android.view.Surface
import org.json.JSONArray
import org.json.JSONObject
import java.nio.ByteBuffer

class CameraStreamer(context: Context, private val listener: Listener) {
    interface Listener {
        fun onEncoded(data: ByteArray, ptsUs: Long, keyframe: Boolean)
        fun onStatus(status: JSONObject)
    }

    private val manager = context.getSystemService(CameraManager::class.java)
    private val thread = HandlerThread("lenscord-camera").apply { start() }
    private val handler = Handler(thread.looper)

    private var camera: CameraDevice? = null
    private var session: CameraCaptureSession? = null
    private var codec: MediaCodec? = null
    private var inputSurface: Surface? = null
    private var request: CaptureRequest.Builder? = null
    private var characteristics: CameraCharacteristics? = null
    private var codecConfig: ByteArray? = null
    private var generation = 0

    private val encoders: List<MediaCodecInfo> =
        MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter { it.isEncoder }

    private fun encoderCaps(mime: String) = encoders.mapNotNull { info ->
        if (info.supportedTypes.any { it.equals(mime, ignoreCase = true) })
            info.getCapabilitiesForType(mime).videoCapabilities else null
    }

    fun describe(): JSONArray {
        val avc = encoderCaps(MediaFormat.MIMETYPE_VIDEO_AVC)
        val cameras = JSONArray()
        for (id in manager.cameraIdList) {
            val ch = manager.getCameraCharacteristics(id)
            val map = ch.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) ?: continue
            val sizes = map.getOutputSizes(MediaCodec::class.java) ?: continue
            val aeRates = ch.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)
                ?.map { it.upper }?.distinct() ?: listOf(30)

            val modes = JSONArray()
            for (size in sizes) {
                if (size.width < 320 || size.width % 2 != 0 || size.height % 2 != 0) continue
                val minDuration = map.getOutputMinFrameDuration(MediaCodec::class.java, size)
                val sizeMax = if (minDuration > 0) 1e9 / minDuration else 30.0
                val fps = aeRates.filter { rate ->
                    rate <= sizeMax + 0.5 &&
                        avc.any { it.areSizeAndRateSupported(size.width, size.height, rate.toDouble()) }
                }.sortedDescending()
                if (fps.isEmpty()) continue
                modes.put(JSONObject().put("w", size.width).put("h", size.height).put("fps", JSONArray(fps)))
            }
            if (modes.length() == 0) continue

            val facing = when (ch.get(CameraCharacteristics.LENS_FACING)) {
                CameraCharacteristics.LENS_FACING_FRONT -> "front"
                CameraCharacteristics.LENS_FACING_BACK -> "back"
                else -> "external"
            }
            val focal = ch.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.firstOrNull()
            val side = when (facing) { "front" -> "Frontkamera"; "back" -> "Rückkamera"; else -> "Externe Kamera" }
            val name = if (focal != null) "$side · %.1f mm (ID $id)".format(focal) else "$side (ID $id)"

            val maxZoom = if (Build.VERSION.SDK_INT >= 30)
                ch.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE)?.upper?.toDouble() ?: 1.0
            else ch.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM)?.toDouble() ?: 1.0

            cameras.put(
                JSONObject()
                    .put("id", id)
                    .put("name", name)
                    .put("facing", facing)
                    .put("maxZoom", maxZoom)
                    .put("torch", ch.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true)
                    .put("modes", modes)
            )
        }
        return cameras
    }

    fun supportedCodecs(): JSONArray {
        val list = JSONArray().put("h264")
        if (encoderCaps(MediaFormat.MIMETYPE_VIDEO_HEVC).isNotEmpty()) list.put("hevc")
        return list
    }

    fun start(cfg: JSONObject) = handler.post { startInternal(cfg) }
    fun stop() = handler.post { stopInternal() }

    fun requestKeyframe() = handler.post {
        codec?.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) })
    }

    fun control(cfg: JSONObject) = handler.post {
        val req = request ?: return@post
        val ch = characteristics ?: return@post
        if (cfg.has("zoom")) applyZoom(req, ch, cfg.getDouble("zoom").toFloat())
        if (cfg.has("torch")) {
            req.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
            req.set(
                CaptureRequest.FLASH_MODE,
                if (cfg.getBoolean("torch")) CaptureRequest.FLASH_MODE_TORCH else CaptureRequest.FLASH_MODE_OFF
            )
        }
        runCatching { session?.setRepeatingRequest(req.build(), null, handler) }
    }

    @SuppressLint("MissingPermission")
    private fun startInternal(cfg: JSONObject) {
        stopInternal()
        val gen = ++generation
        val id = cfg.optString("camera", manager.cameraIdList.firstOrNull() ?: return)
        val width = cfg.optInt("width", 1920)
        val height = cfg.optInt("height", 1080)
        val fps = cfg.optInt("fps", 30)
        val hevc = cfg.optString("codec") == "hevc"
        var bitrate = cfg.optInt("bitrate", 0)
        if (bitrate <= 0) bitrate = (width.toLong() * height * fps / 10).toInt()

        val mime = if (hevc) MediaFormat.MIMETYPE_VIDEO_HEVC else MediaFormat.MIMETYPE_VIDEO_AVC
        val format = MediaFormat.createVideoFormat(mime, width, height).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
            setInteger(MediaFormat.KEY_FRAME_RATE, fps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2)
            setInteger(MediaFormat.KEY_PRIORITY, 0)
            if (Build.VERSION.SDK_INT >= 29) setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
        }

        val enc = try {
            MediaCodec.createEncoderByType(mime).also {
                it.setCallback(EncoderCallback(gen), handler)
                it.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            }
        } catch (e: Exception) {
            return fail("Encoder unterstützt ${width}×$height @ $fps fps nicht")
        }
        codec = enc
        inputSurface = enc.createInputSurface()
        enc.start()
        codecConfig = null

        val ch = manager.getCameraCharacteristics(id)
        characteristics = ch
        try {
            manager.openCamera(id, object : CameraDevice.StateCallback() {
                override fun onOpened(device: CameraDevice) {
                    if (gen != generation) { device.close(); return }
                    camera = device
                    createSession(gen, device, ch, width, height, fps, hevc, bitrate)
                }
                override fun onDisconnected(device: CameraDevice) {
                    device.close()
                    if (gen == generation) fail("Kamera getrennt (von einer anderen App belegt?)")
                }
                override fun onError(device: CameraDevice, error: Int) {
                    device.close()
                    if (gen == generation) fail("Kamerafehler $error")
                }
            }, handler)
        } catch (e: Exception) {
            fail("Kamera konnte nicht geöffnet werden: ${e.message}")
        }
    }

    @Suppress("DEPRECATION")
    private fun createSession(
        gen: Int, device: CameraDevice, ch: CameraCharacteristics,
        width: Int, height: Int, fps: Int, hevc: Boolean, bitrate: Int
    ) {
        val surface = inputSurface ?: return
        device.createCaptureSession(listOf(surface), object : CameraCaptureSession.StateCallback() {
            override fun onConfigured(s: CameraCaptureSession) {
                if (gen != generation) { s.close(); return }
                session = s
                val req = device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD).apply {
                    addTarget(surface)
                    set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, chooseFpsRange(ch, fps))
                    set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_OFF)
                    val af = ch.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES)
                    if (af?.contains(CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO) == true)
                        set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                }
                request = req
                listener.onStatus(
                    JSONObject().put("state", "streaming").put("width", width).put("height", height)
                        .put("fps", fps).put("codec", if (hevc) "hevc" else "h264").put("bitrate", bitrate)
                )
                try {
                    s.setRepeatingRequest(req.build(), null, handler)
                } catch (e: Exception) {
                    fail("Aufnahme konnte nicht gestartet werden: ${e.message}")
                }
            }

            override fun onConfigureFailed(s: CameraCaptureSession) {
                if (gen == generation) fail("Kamera unterstützt ${width}×$height @ $fps fps nicht")
            }
        }, handler)
    }

    private fun chooseFpsRange(ch: CameraCharacteristics, fps: Int): Range<Int> {
        val ranges = ch.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES) ?: return Range(fps, fps)
        return ranges.filter { it.upper == fps }.maxByOrNull { it.lower }
            ?: ranges.filter { it.upper >= fps }.minByOrNull { it.upper }
            ?: ranges.maxByOrNull { it.upper }!!
    }

    private fun applyZoom(req: CaptureRequest.Builder, ch: CameraCharacteristics, zoom: Float) {
        if (Build.VERSION.SDK_INT >= 30) {
            val range = ch.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE) ?: return
            req.set(CaptureRequest.CONTROL_ZOOM_RATIO, zoom.coerceIn(range.lower, range.upper))
        } else {
            val active = ch.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE) ?: return
            val max = ch.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM) ?: 1f
            val z = zoom.coerceIn(1f, max)
            val w = (active.width() / z).toInt()
            val h = (active.height() / z).toInt()
            val left = (active.width() - w) / 2
            val top = (active.height() - h) / 2
            req.set(CaptureRequest.SCALER_CROP_REGION, Rect(left, top, left + w, top + h))
        }
    }

    private fun stopInternal() {
        generation++
        runCatching { session?.close() }
        runCatching { camera?.close() }
        runCatching { codec?.stop() }
        runCatching { codec?.release() }
        runCatching { inputSurface?.release() }
        session = null
        camera = null
        codec = null
        inputSurface = null
        request = null
    }

    private fun fail(message: String) {
        stopInternal()
        listener.onStatus(JSONObject().put("state", "error").put("message", message))
    }

    private inner class EncoderCallback(private val gen: Int) : MediaCodec.Callback() {
        override fun onInputBufferAvailable(codec: MediaCodec, index: Int) {}

        override fun onOutputBufferAvailable(codec: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
            if (gen != generation) return
            val buffer: ByteBuffer = codec.getOutputBuffer(index) ?: return codec.releaseOutputBuffer(index, false)
            val bytes = ByteArray(info.size)
            buffer.position(info.offset)
            buffer.get(bytes, 0, info.size)
            codec.releaseOutputBuffer(index, false)

            if (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0) {
                codecConfig = bytes
                return
            }
            if (info.size == 0) return
            val key = info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME != 0
            val config = codecConfig
            val payload = if (key && config != null && !startsWith(bytes, config)) config + bytes else bytes
            listener.onEncoded(payload, info.presentationTimeUs, key)
        }

        override fun onError(codec: MediaCodec, e: MediaCodec.CodecException) {
            if (gen == generation) fail("Encoderfehler: ${e.diagnosticInfo}")
        }

        override fun onOutputFormatChanged(codec: MediaCodec, format: MediaFormat) {
            val csd0 = format.getByteBuffer("csd-0") ?: return
            val csd1 = format.getByteBuffer("csd-1")
            fun ByteBuffer.bytes() = ByteArray(remaining()).also { duplicate().get(it) }
            codecConfig = csd0.bytes() + (csd1?.bytes() ?: ByteArray(0))
        }
    }

    private fun startsWith(data: ByteArray, prefix: ByteArray): Boolean {
        if (data.size < prefix.size) return false
        for (i in prefix.indices) if (data[i] != prefix[i]) return false
        return true
    }
}
