package com.example.androidwebrtclab

import android.os.Bundle
import android.util.Log
import android.view.View
import android.widget.Button
import android.widget.ScrollView
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import java.nio.ByteBuffer

private const val TAG = "RtcEngineLab"

class KotlinMainActivity : AppCompatActivity() {

    private  var engine: RtcEngine? = null
    private lateinit var logText: TextView
    private lateinit var logScroll: ScrollView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        Log.i(TAG, "onCreate: ${javaClass.simpleName}")
        WindowCompat.enableEdgeToEdge(window)
        setContentView(R.layout.activity_main)

        val rootView = checkNotNull(findViewById<View>(R.id.main))
        val dp16 = (16 * resources.displayMetrics.density).toInt()
        ViewCompat.setOnApplyWindowInsetsListener(rootView) { view, insets ->
            val systemBars = insets.getInsets(WindowInsetsCompat.Type.systemBars())
            view.setPadding(
                systemBars.left + dp16,
                systemBars.top + dp16,
                systemBars.right + dp16,
                systemBars.bottom + dp16
            )
            insets
        }

        val messageView = checkNotNull(findViewById<TextView>(R.id.message_text))
        messageView.text = NativeBridge.helloFromCpp()

        logText = checkNotNull(findViewById(R.id.log_text))
        logScroll = checkNotNull(findViewById(R.id.log_scroll))

        val btnRunEcho = checkNotNull(findViewById<Button>(R.id.btn_run_echo))
        val btnCloseInCallback = checkNotNull(findViewById<Button>(R.id.btn_close_in_callback))
        val btnCloseEngine = checkNotNull(findViewById<Button>(R.id.btn_close_engine))

        btnRunEcho.setOnClickListener { runEchoTest() }
        btnCloseInCallback.setOnClickListener { runCloseInsideCallbackTest() }
        btnCloseEngine.setOnClickListener { closeCurrentEngine("Manual close") }

        appendLog("Ready.${NativeBridge.inspectJniThreads()}")
    }

    private fun appendLog(text: String) {
        Log.i(TAG, text)
        runOnUiThread {
            if (isDestroyed) {
                return@runOnUiThread
            }
            if (logText.length() > 16_000) {
                logText.text = ""
            }
            logText.append(text + "\n")
            logScroll.post{
                logScroll.fullScroll(View.FOCUS_DOWN)
            }
        }
    }

    private fun runEchoTest() {
        try {
            closeCurrentEngine("Recreate engine")
            val newEngine = RtcEngine()
            engine = newEngine

            newEngine.setListener(object : RtcEngineListener {
                override fun onStarted() {
                    appendLog("onStarted thread=${Thread.currentThread().name}")
                }

                override fun onData(data: ByteArray) {
                    val hex = data.joinToString(" ") { "%02X".format(it) }
                    appendLog(
                        "onData signed=${data.contentToString()} hex=[$hex]" +
                                " thread=${Thread.currentThread().name}"
                    )
                }

                override fun onStopped() {
                    appendLog("onStopped thread=${Thread.currentThread().name}")
                }
            })

            appendLog("--- 1. C ABI echo start ---")
            appendLog("start queued${newEngine.start()}")
            val payload = byteArrayOf(0, 0xFF.toByte(), 1, 0x80.toByte())
            appendLog("send queued${newEngine.send(payload)}")
            appendLog("send empty queued=${newEngine.send(byteArrayOf())}")
            val direct = ByteBuffer.allocateDirect(6).apply {
                put(0x11.toByte())
                put(0xDE.toByte())
                put(0xAD.toByte())
                put(0xBE.toByte())
                put(0xEF.toByte())
                put(0x22.toByte())
            }
            appendLog("sendDirect(offset=1,size=4) queued=${newEngine.sendDirect(direct, 1, 4)}")
            appendLog("sendDirect(out-of-bounds) status=${newEngine.sendDirect(direct, 4, 4)}")
            appendLog("stop queued=${newEngine.stop()}")

        } catch (e: RuntimeException) {
            appendLog("Echo test failed: ${e.message}")
            Log.e(TAG, "Echo test failed", e)
        }
    }

    private fun runCloseInsideCallbackTest(){
        try {
            appendLog("--- 2. Close inside onData callback ---")
            val tempEngine = RtcEngine()
            tempEngine.setListener(object : RtcEngineListener {
                override fun onStarted() {
                    appendLog("SelfClose onStarted thread=${Thread.currentThread().name}")
                }

                override fun onData(data: ByteArray) {
                    val hex = data.joinToString(" ") { "%02X".format(it) }
                    appendLog(
                        "SelfClose onData hex=[$hex] thread=${Thread.currentThread().name} -> calling close()"
                    )
                    tempEngine.close()
                    appendLog("SelfClose close() returned cleanly!")
                }

                override fun onStopped() {
                    appendLog("SelfClose onStopped (should NOT appear after close)")
                }
            })

            appendLog("SelfClose start queued=${tempEngine.start()}")
            appendLog("SelfClose send queued=${tempEngine.send(byteArrayOf(0x0A, 0x0B))}")
            appendLog("SelfClose stop queued=${tempEngine.stop()}")

        } catch (e: RuntimeException) {
            appendLog("SelfClose test failed: ${e.message}")
            Log.e(TAG, "SelfClose test failed", e)
        }
    }

    private fun closeCurrentEngine(reason: String) {
        try {
            engine?.let { currentEngine ->
                currentEngine.close()
                engine = null
                appendLog("Engine closed ($reason)")
            }
        } catch (e: IllegalStateException) {
            appendLog("Failed to close engine: ${e.message}")
            Log.e(TAG, "Failed to close engine", e)
        }
    }

    override fun onDestroy() {
        try {
            engine?.let { currentEngine ->
                currentEngine.close()
                engine = null

                Log.i(TAG, "Engine closed")
            }
        } catch (e: IllegalStateException) {
            Log.e(TAG, "Failed to close engine", e)
        } finally {
            super.onDestroy()
        }
    }

}