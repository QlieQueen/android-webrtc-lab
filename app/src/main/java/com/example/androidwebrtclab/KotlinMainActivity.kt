package com.example.androidwebrtclab

import android.os.Bundle
import android.util.Log
import android.view.View
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat

private const val TAG = "RtcEngineLab"

class KotlinMainActivity : AppCompatActivity() {

    private var engine: RtcEngine? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        Log.i(TAG, "onCreate: ${javaClass.simpleName}")

        WindowCompat.enableEdgeToEdge(window)

        setContentView(R.layout.activity_main)

        val messageView = checkNotNull(
            findViewById<TextView>(R.id.message_text)
        )

        val messageFromCpp = NativeBridge.helloFromCpp()
        messageView.text = messageFromCpp

        val jniThreadInfo = NativeBridge.inspectJniThreads()
        Log.i(TAG, "JNI thread info=$jniThreadInfo");

        try {
            engine = RtcEngine()
            Log.i(TAG, "Engine created")
        } catch (e: IllegalStateException) {
            Log.e(TAG, "Failed to create engine", e)
            finish()
            return
        }

        // 创建 Engine 事件监听器
        val listener = object : RtcEngineListener {
            override fun onStarted() {
                Log.i(TAG, "Kotlin onStarted thread=${Thread.currentThread().name}")
            }

            override fun onStopped() {
                Log.i(TAG, "Kotlin onStopped thread=${Thread.currentThread().name}")
            }

            override fun onData(data: ByteArray) {
                val hex = data.joinToString(" ") { "%02X".format(it) }
                Log.i(
                    TAG,
                    "Kotlin onData signed=${data.contentToString()} hex=[$hex] thread=${Thread.currentThread().name}"
                )
            }
        }

        // 注册监听器
        engine?.setListener(listener)

        // 执行 Engine 启停实验
        runEngineChecks()

        messageView.setOnClickListener {
            finish()
        }

        val rootView = checkNotNull(
            findViewById<View>(R.id.main)
        )

        ViewCompat.setOnApplyWindowInsetsListener(rootView) { view, insets ->
            val systemBars = insets.getInsets(
                WindowInsetsCompat.Type.systemBars()
            )

            view.setPadding(
                systemBars.left,
                systemBars.top,
                systemBars.right,
                systemBars.bottom
            )

            insets
        }
    }

    private fun runEngineChecks() {
        val currentEngine = engine ?: return

        // 1.异步入队：start / stop 返回 0 表示已入队，事件稍后在 C++ worker 线程回调
        Log.i(TAG, "engine1 start queued=${currentEngine.start()}")

        val payload = byteArrayOf(0, 0xFF.toByte(), 1, 0x80.toByte())
        Log.i(TAG, "engine1 send queued=${currentEngine.send(payload)}")
        Log.i(TAG, "engine1 send empty queued=${currentEngine.send(byteArrayOf())}")

        Log.i(TAG, "engine1 stop queued=${currentEngine.stop()}")

        // 2.验证第二个 Engine 独立拥有自己的 core 工作线程，且可确定性关闭
        val engine2 = RtcEngine()
        Log.i(TAG, "Engine2 created")
        Log.i(TAG, "engine2 start queued=${engine2.start()}")
        engine2.close()
        Log.i(TAG, "Engine2 closed")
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