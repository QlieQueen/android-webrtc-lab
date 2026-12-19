package com.example.androidwebrtclab;

public class NativeBridge {
    static {
        System.loadLibrary("rtc_jni");
    }
    public static native String helloFromCpp();
    public static native String inspectJniThreads();
    public static native int inspectJniWorker(RtcEngine receiver);
    public static native int cancelJniWorker();
    public static native long createEngine();
    public static native int startEngine(long handle, RtcEngine receiver);
    public static native int stopEngine(long handle, RtcEngine receiver);
    public static native int destroyEngine(long handle);
}
