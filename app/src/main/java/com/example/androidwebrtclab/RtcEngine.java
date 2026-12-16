package com.example.androidwebrtclab;

import android.util.Log;

public final class RtcEngine implements AutoCloseable {
    private static final String TAG = "RtcEngineLab";
    private long nativeHandle;
    public RtcEngine() {
        nativeHandle = NativeBridge.createEngine();

        if (nativeHandle == 0) {
            throw  new IllegalStateException("Failed to create RTC engine");
        }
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
        return NativeBridge.stopEngine(requireHandle());
    }

    // 由JNI 在启动成功后同步调用
    // 运行在调用start()的线程上，仅在本次调用期间使用。
    private void onNativeStarted() {
        Log.i(TAG, "onNativeStarted thread="
                + Thread.currentThread().getName());
    }

    @Override
    public synchronized void close() {
        if (nativeHandle == 0) {
            return;
        }

        int status = NativeBridge.destroyEngine(nativeHandle);

        if (status != 0) {
            throw new IllegalStateException(
                    "Failed to destroy RTC engine, status=" + status);
        }

        nativeHandle = 0;
    }

}
