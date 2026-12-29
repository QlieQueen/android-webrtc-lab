package com.example.androidwebrtclab;

import android.util.Log;

import java.util.Arrays;

public final class RtcEngine implements AutoCloseable {
    private static final String TAG = "RtcEngineLab";
    private long nativeHandle;
    public static final int EVENT_STARTED = 1;
    public static final int EVENT_STOPPED = 2;
    public static final int EVENT_DATA = 3;

    private volatile RtcEngineListener listener;
    public RtcEngine() {
        nativeHandle = NativeBridge.createEngine(this);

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
        return NativeBridge.startEngine(requireHandle());
    }

    public synchronized  int send(byte[] data) {
        if (data == null) {
            throw new IllegalArgumentException("data is null");
        }
        return NativeBridge.sendData(requireHandle(), data);
    }

    public synchronized  int stop() {
        return NativeBridge.stopEngine(requireHandle());
    }

    // 由 rtc_core 工作线程经 JNI 异步回调，签名：(I[B)V
    private void onNativeEvent(int event, byte[] data) {
        Log.i(TAG, "onNativeEvent event=" + event
            + " data=" + Arrays.toString(data)
            + " thread=" + Thread.currentThread().getName());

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
        listener = null;
    }

}
