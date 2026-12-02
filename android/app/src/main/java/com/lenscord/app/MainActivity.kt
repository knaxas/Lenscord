package com.lenscord.app

import android.Manifest
import android.app.Activity
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.view.Gravity
import android.view.View
import android.view.WindowManager
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import org.json.JSONObject
import java.nio.ByteBuffer
import java.nio.ByteOrder

class MainActivity : Activity(), StreamServer.Listener, CameraStreamer.Listener {
    private lateinit var server: StreamServer
    private lateinit var streamer: CameraStreamer
    private lateinit var statusView: TextView
    private lateinit var hintView: TextView
    private lateinit var dot: View
    private lateinit var dimButton: Button
    private var dimmed = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        buildUi()
        streamer = CameraStreamer(this, this)
        server = StreamServer(this)
        if (checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED) {
            server.start()
        } else {
            requestPermissions(arrayOf(Manifest.permission.CAMERA), 1)
        }
        setState("Warte auf PC…", COLOR_IDLE,
            "Verbinde das Gerät per USB mit dem PC (USB-Debugging an) und starte Lenscord unter Windows.")
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        if (grantResults.firstOrNull() == PackageManager.PERMISSION_GRANTED) {
            server.start()
        } else {
            setState("Kein Kamerazugriff", COLOR_ERROR, "Erlaube den Kamerazugriff in den App-Einstellungen.")
        }
    }

    override fun onDestroy() {
        streamer.stop()
        super.onDestroy()
    }

    override fun onClientConnected() {
        val name = (if (Build.VERSION.SDK_INT >= 25) Settings.Global.getString(contentResolver, Settings.Global.DEVICE_NAME) else null)
            ?: "${Build.MANUFACTURER} ${Build.MODEL}"
        val hello = JSONObject()
            .put("proto", 1)
            .put("name", name)
            .put("model", Build.MODEL)
            .put("platform", "android")
            .put("codecs", streamer.supportedCodecs())
            .put("cameras", streamer.describe())
        server.send(Proto.HELLO, 0, hello.toString().toByteArray())
        setState("Mit PC verbunden", COLOR_CONNECTED, "Auflösung und Bildrate wählst du in Lenscord am PC.")
    }

    override fun onClientDisconnected() {
        streamer.stop()
        setState("Warte auf PC…", COLOR_IDLE,
            "Verbinde das Gerät per USB mit dem PC (USB-Debugging an) und starte Lenscord unter Windows.")
    }

    override fun onPacket(type: Int, flags: Int, payload: ByteArray) {
        val json = runCatching { JSONObject(String(payload)) }.getOrDefault(JSONObject())
        when (type) {
            Proto.START -> streamer.start(json)
            Proto.STOP -> {
                streamer.stop()
                server.send(Proto.STATUS, 0, JSONObject().put("state", "idle").toString().toByteArray())
                setState("Mit PC verbunden", COLOR_CONNECTED, "Übertragung gestoppt.")
            }
            Proto.KEYFRAME_REQUEST -> streamer.requestKeyframe()
            Proto.CONTROL -> streamer.control(json)
        }
    }

    override fun onEncoded(data: ByteArray, ptsUs: Long, keyframe: Boolean) {
        val payload = ByteBuffer.allocate(8 + data.size).order(ByteOrder.LITTLE_ENDIAN).putLong(ptsUs).put(data).array()
        if (!server.send(Proto.VIDEO, if (keyframe) Proto.FLAG_KEYFRAME else 0, payload, isVideo = true)) {
            streamer.requestKeyframe()
        }
    }

    override fun onStatus(status: JSONObject) {
        server.send(Proto.STATUS, 0, status.toString().toByteArray())
        when (status.optString("state")) {
            "streaming" -> setState(
                "Überträgt · ${status.optInt("width")} × ${status.optInt("height")} · ${status.optInt("fps")} fps",
                COLOR_STREAMING,
                "Lass die App im Vordergrund geöffnet. Android erlaubt keinen Kamerazugriff im Hintergrund."
            )
            "error" -> setState(status.optString("message"), COLOR_ERROR, "Wähle am PC eine andere Auflösung oder Bildrate.")
        }
    }

    private fun setState(status: String, color: Int, hint: String) = runOnUiThread {
        statusView.text = status
        hintView.text = hint
        (dot.background as GradientDrawable).setColor(color)
        dimButton.visibility = if (color == COLOR_STREAMING) View.VISIBLE else View.GONE
        if (color != COLOR_STREAMING && dimmed) toggleDim()
    }

    private fun toggleDim() {
        dimmed = !dimmed
        window.attributes = window.attributes.apply {
            screenBrightness = if (dimmed) 0.01f else WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
        }
        dimButton.text = if (dimmed) "Bildschirm aufhellen" else "Bildschirm abdunkeln"
    }

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    private fun buildUi() {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundColor(Color.rgb(13, 15, 19))
            setPadding(dp(32), dp(32), dp(32), dp(32))
        }
        val title = TextView(this).apply {
            text = "Lenscord"
            textSize = 30f
            setTextColor(Color.WHITE)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            gravity = Gravity.CENTER
        }
        val pill = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(18), dp(10), dp(18), dp(10))
            background = GradientDrawable().apply { cornerRadius = dp(24).toFloat(); setColor(Color.rgb(28, 32, 40)) }
        }
        dot = View(this).apply {
            background = GradientDrawable().apply { shape = GradientDrawable.OVAL; setColor(COLOR_IDLE) }
        }
        statusView = TextView(this).apply {
            textSize = 18f
            setTextColor(Color.WHITE)
            setPadding(dp(10), 0, 0, 0)
        }
        pill.addView(dot, LinearLayout.LayoutParams(dp(10), dp(10)))
        pill.addView(statusView)
        hintView = TextView(this).apply {
            textSize = 15f
            setTextColor(Color.rgb(150, 156, 170))
            gravity = Gravity.CENTER
            maxWidth = dp(480)
        }
        dimButton = Button(this).apply {
            text = "Bildschirm abdunkeln"
            isAllCaps = false
            setTextColor(Color.WHITE)
            background = GradientDrawable().apply { cornerRadius = dp(24).toFloat(); setColor(Color.rgb(38, 42, 52)) }
            setPadding(dp(18), dp(8), dp(18), dp(8))
            setOnClickListener { toggleDim() }
            visibility = View.GONE
        }
        fun spaced(top: Int) = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(top); gravity = Gravity.CENTER_HORIZONTAL }
        root.addView(title, spaced(0))
        root.addView(pill, spaced(22))
        root.addView(hintView, spaced(18))
        root.addView(dimButton, spaced(22))
        setContentView(root)
    }

    companion object {
        private val COLOR_IDLE = Color.rgb(140, 146, 160)
        private val COLOR_CONNECTED = Color.rgb(77, 141, 255)
        private val COLOR_STREAMING = Color.rgb(61, 214, 140)
        private val COLOR_ERROR = Color.rgb(240, 106, 106)
    }
}
