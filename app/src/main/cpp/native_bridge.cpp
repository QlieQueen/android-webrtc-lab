#include <jni.h>
#include "core/rtc_core.h"

extern "C" JNIEXPORT jstring JNICALL
        Java_com_example_androidwebrtclab_NativeBridge_helloFromCpp(JNIEnv* env, jclass){
        const char* greeting = rtc_core_greeting();
        return env->NewStringUTF(greeting);
};
