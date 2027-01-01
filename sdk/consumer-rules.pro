# RegisterNatives uses FindClass and binds all native methods by exact name/signature.
-keep class com.example.androidwebrtclab.NativeBridge { *; }

# JNI references RtcEngine in method descriptors and looks up onNativeEvent via GetMethodID.
-keep class com.example.androidwebrtclab.RtcEngine {
    private void onNativeEvent(int, byte[]);
}