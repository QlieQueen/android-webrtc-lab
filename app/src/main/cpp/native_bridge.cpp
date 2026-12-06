#include <jni.h>

extern "C" JNIEXPORT jstring JNICALL
        Java_com_example_androidwebrtclab_NativeBridge_helloFromCpp(JNIEnv* env, jclass){
return env->NewStringUTF("Hello from C++");
};
