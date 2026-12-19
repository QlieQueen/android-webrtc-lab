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

        val currentEngine = checkNotNull(engine)

        val workerStatus = NativeBridge.inspectJniWorker(currentEngine)

        Log.i(TAG, "worker task accepted status=$workerStatus")

        val secondWorkerStatus =
            NativeBridge.inspectJniWorker(currentEngine)

        Log.i(
            TAG,
            "second worker task status=$secondWorkerStatus"
        )

        // 创建 Engine 事件监听器
        val listener = object : RtcEngineListener {
            override fun onStarted() {
                Log.i(TAG, "Kotlin onStarted thread=${Thread.currentThread().name}")
            }

            override fun onStopped() {
                Log.i(TAG, "Kotlin onStopped thread=${Thread.currentThread().name}")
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

        // 第一次启动
        var status = currentEngine.start()
        Log.i(TAG, "start status=$status")

        // 重复启动
        status = currentEngine.start()
        Log.i(TAG, "start again status=$status")

        // 第一次停止
        status = currentEngine.stop()
        Log.i(TAG, "stop status=$status")

        // 重复停止
        status = currentEngine.stop()
        Log.i(TAG, "stop again status=$status")

        currentEngine.setListener(null)
        Log.i(TAG, "Listener removed")

        // 重新启动
        status = currentEngine.start()
        Log.i(TAG, "restart status=$status")

        // 再次停止
        status = currentEngine.stop()
        Log.i(TAG, "stop status=$status")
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