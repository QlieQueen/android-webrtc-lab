package com.example.androidwebrtclab;

import android.util.Log;

import java.util.Arrays;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;
import java.nio.ByteBuffer;

/**
 * 所有 RtcEngineListener 回调都运行在独立的 Java 单线程（rtc-callback)上。
 * 页面更新 UI 时必须切回Android 主线程
 * close() 会同步等待 C++ 工作线程退出，并阻止队列中尚未执行的事件继续派发
 */
public final class RtcEngine implements AutoCloseable {
    private static final String TAG = "RtcEngineLab";

    public static final int EVENT_STARTED = 1;
    public static final int EVENT_STOPPED = 2;
    public static final int EVENT_DATA = 3;
    private final ExecutorService callbacks = Executors.newSingleThreadExecutor(runnable -> {
        Thread thread = new Thread(runnable, "rtc-callback");
        thread.setDaemon(true);
        return thread;
    });

    private long nativeHandle;
    private volatile boolean closed;
    private volatile RtcEngineListener listener;

    public RtcEngine() {
        nativeHandle = NativeBridge.createEngine(this);

        if (nativeHandle == 0) {
            closed = true;
            callbacks.shutdownNow();
            throw  new IllegalStateException("Failed to create RTC engine");
        }
    }

    /**
     * 注册 Engine 事件监听器
     * 传入null表示取消注册
     * 同一时间只保存一个监听器
     */
    public synchronized  void setListener(RtcEngineListener listener) {
        requireHandle();
        this.listener = listener;
    }

    private long requireHandle() {
        if (closed || nativeHandle == 0) {
            throw new IllegalStateException("RTC engine is closed");
        }

        return nativeHandle;
    }

    public synchronized int start() {
        return NativeBridge.startEngine(requireHandle());
    }

    public synchronized  int send(byte[] data) {
        if (data == null) {
            throw new IllegalArgumentException("data is null");
        }
        return NativeBridge.sendData(requireHandle(), data);
    }

    public synchronized int sendDirect(ByteBuffer buffer, int offset, int size) {
        if (buffer == null) {
            throw new IllegalArgumentException("buffer is null");
        }
        if (!buffer.isDirect()) {
            throw new IllegalArgumentException("DirectByteBuffer required");
        }
        return NativeBridge.sendDirectBuffer(requireHandle(), buffer, offset, size);
    }

    public synchronized int stop() {
        return NativeBridge.stopEngine(requireHandle());
    }

    // 由 rtc_core 工作线程经 JNI 异步回调，签名：(I[B)V
    // 只负责转发入队，绝不在此线程执行业务回调代码
    private void onNativeEvent(int event, byte[] data) {
        Log.i(TAG, "onNativeEvent event=" + event
            + " data=" + Arrays.toString(data)
            + " thread=" + Thread.currentThread().getName());

        if (closed) {
            return;
        }

        try {
            callbacks.execute(() -> {
                if (closed) {
                    return;
                }
                RtcEngineListener currentListener = listener;
                if (currentListener == null) {
                    return;
                }

                if (event == EVENT_STARTED) {
                    currentListener.onStarted();
                } else if (event == EVENT_STOPPED) {
                    currentListener.onStopped();
                } else if (event == EVENT_DATA) {
                    currentListener.onData(data);
                }
            });

        } catch (RejectedExecutionException ignored) {
            // close() 可能在判断 closed 之后刚好调用了 callbacks.shutdownNow()
        }
    }

    @Override
    public synchronized void close() {
        if (closed) {
            return;
        }
        closed = true;

        long handleToDestroy = nativeHandle;
        nativeHandle = 0;
        listener = null;

        int status = 0;
        try {
            if (handleToDestroy != 0) {
                status = NativeBridge.destroyEngine(handleToDestroy);
            }
        } finally {
            callbacks.shutdownNow();
        }

        if (status != 0) {
            throw new IllegalStateException(
                    "Failed to destroy RTC engine, status=" + status);
        }
    }
}
