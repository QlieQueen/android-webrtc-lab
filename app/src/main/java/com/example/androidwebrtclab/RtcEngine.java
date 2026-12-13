package com.example.androidwebrtclab;

public final class RtcEngine implements AutoCloseable {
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
        return NativeBridge.startEngine(requireHandle());
    }

    public synchronized  int stop() {
        return NativeBridge.stopEngine(requireHandle());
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
