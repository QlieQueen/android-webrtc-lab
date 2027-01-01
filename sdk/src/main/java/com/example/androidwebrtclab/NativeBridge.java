package com.example.androidwebrtclab;

import java.nio.ByteBuffer;

public class NativeBridge {
    static {
        System.loadLibrary("rtc_jni");
    }
    public static native String helloFromCpp();
    public static native String inspectJniThreads();
    public static native long createEngine(RtcEngine receiver);
    public static native int startEngine(long handle);
    public static native int sendData(long handle, byte[] data);
    public static native int stopEngine(long handle);
    public static native int destroyEngine(long handle);
    public static native int sendDirectBuffer(long handle, ByteBuffer buffer, int offset, int size);

}
