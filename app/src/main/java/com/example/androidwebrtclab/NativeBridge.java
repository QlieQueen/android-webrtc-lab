package com.example.androidwebrtclab;

public class NativeBridge {
    static {
        System.loadLibrary("rtc_jni");
    }
    public static native String helloFromCpp();
    public static native long createEngine();
    public static native int destroyEngine(long handle);
}
