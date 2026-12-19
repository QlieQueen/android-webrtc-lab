package com.example.androidwebrtclab;

import android.util.Log;

import java.lang.annotation.Native;

public final class RtcEngine implements AutoCloseable {
    private static final String TAG = "RtcEngineLab";
    private long nativeHandle;
    private RtcEngineListener listener;
    public RtcEngine() {
        nativeHandle = NativeBridge.createEngine();

        if (nativeHandle == 0) {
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
        if (nativeHandle == 0) {
            throw new IllegalStateException("RTC engine is closed");
        }

        return nativeHandle;
    }

    public synchronized int start() {
        return NativeBridge.startEngine(requireHandle(), this);
    }

    public synchronized  int stop() {
        return NativeBridge.stopEngine(requireHandle(), this);
    }

    // 由JNI 在启动成功后同步调用
    // 运行在调用start()的线程上，仅在本次调用期间使用。
    private void onNativeStarted() {
        Log.i(TAG, "onNativeStarted thread="
                + Thread.currentThread().getName());
        RtcEngineListener currentListener = listener;

        if (currentListener != null) {
            currentListener.onStarted();
        }
    }

    private void onNativeStopped() {
        Log.i(TAG, "onNativeStopped thread="
                + Thread.currentThread().getName());
        RtcEngineListener currentListener = listener;

        if (currentListener != null) {
            currentListener.onStopped();
        }
    }

    // 由C++ 工作线程回调
    // 用于验证跨线程 JNI 调用
    private synchronized  void onNativeWorkerCallback() {
        if (nativeHandle == 0) {
            Log.i(TAG, "onNativeWorkerCallback ignored: engine closed");
            return;
        }

        Log.i(TAG, "onNativeWorkerCallback thread="
                + Thread.currentThread().getName());
    }

    @Override
    public synchronized void close() {
        if (nativeHandle == 0) {
            return;
        }

        int cancelStatus = NativeBridge.cancelJniWorker();

        Log.i(TAG, "cancel worker status=" + cancelStatus);

        int status = NativeBridge.destroyEngine(nativeHandle);

        if (status != 0) {
            throw new IllegalStateException(
                    "Failed to destroy RTC engine, status=" + status);
        }

        nativeHandle = 0;
        listener = null;
    }

}
