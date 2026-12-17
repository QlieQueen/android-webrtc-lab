#include <jni.h>
#include <memory>
#include <mutex>
#include <limits>
#include <utility>
#include <unordered_map>

#include "core/rtc_core.h"

namespace {
    using EngineOwner = std::unique_ptr<rtc_engine, decltype(&rtc_engine_destroy)>;

    std::mutex engine_table_mutex;
    std::unordered_map<jlong, EngineOwner> engine_table;
    jlong last_engine_id = 0;
} // namespace

extern "C" JNIEXPORT jstring JNICALL
        Java_com_example_androidwebrtclab_NativeBridge_helloFromCpp(JNIEnv* env, jclass){
        const char* greeting = rtc_core_greeting();
        return env->NewStringUTF(greeting);
};

extern "C" JNIEXPORT jlong JNICALL
Java_com_example_androidwebrtclab_NativeBridge_createEngine(JNIEnv*, jclass) {
    try {
        rtc_engine* raw_engine = nullptr;
        if (rtc_engine_create(&raw_engine) != 0) {
            return 0;
        }
        EngineOwner owner(raw_engine, &rtc_engine_destroy);

        std::lock_guard<std::mutex> lock(engine_table_mutex);
        if (last_engine_id == std::numeric_limits<jlong>::max()) {
            return 0;
        }

        const jlong id = last_engine_id + 1;
        engine_table.emplace(id, std::move(owner));
        last_engine_id = id;
        return id;
    } catch (...) {
        return 0;
    }
}

extern "C" JNIEXPORT jint JNICALL
Java_com_example_androidwebrtclab_NativeBridge_startEngine(
        JNIEnv* env, jclass, jlong handle, jobject receiver) {
    if (handle <= 0 || receiver == nullptr) {
        return RTC_E_ARGUMENT;
    }

    // 获取 Java 回调对象所属的类
    jclass clazz = env->GetObjectClass(receiver);
    if (clazz == nullptr) {
        return RTC_E_INTERNAL;
    }

    // 获取 Java 回调方法的标识符
    jmethodID  method = env->GetMethodID(
            clazz,                    // 去哪个类中查找
            "onNativeStarted",  // 查找哪个方法
            "()V");               // 方法的参数和返回值类型

    if (method == nullptr) {
        return RTC_E_INTERNAL;
    }

    int32_t status;

    try {
        std::lock_guard<std::mutex> lock(engine_table_mutex);

        auto it = engine_table.find(handle);
        if (it == engine_table.end()) {
            return RTC_E_STATE;
        }

        status = rtc_engine_start(it->second.get());

    } catch (...) {
        return RTC_E_INTERNAL;
    }

    // 启动成功后，同步回调 Java
    if (status == RTC_OK) {
        env->CallVoidMethod(receiver, method);

        if (env->ExceptionCheck()) {
            return RTC_E_INTERNAL;
        }
    }

    return status;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_example_androidwebrtclab_NativeBridge_stopEngine(
        JNIEnv* env, jclass, jlong handle, jobject receiver) {
    if (handle <= 0 || receiver == nullptr) {
        return RTC_E_ARGUMENT;
    }

    // 获取 Java 回调对象所属的类
    jclass clazz = env->GetObjectClass(receiver);
    if (clazz == nullptr) {
        return RTC_E_INTERNAL;
    }

    // 获取 Java 回调方法的标识符
    jmethodID method = env->GetMethodID(
            clazz,
            "onNativeStopped",
            "()V");

    if (method == nullptr) {
        return RTC_E_INTERNAL;
    }

    int32_t status;

    try {
        std::lock_guard<std::mutex> lock(engine_table_mutex);

        auto it = engine_table.find(handle);
        if (it == engine_table.end()) {
            return RTC_E_STATE;
        }

        status = rtc_engine_stop(it->second.get());
    } catch (...) {
        return RTC_E_INTERNAL;
    }

    if (status == RTC_OK) {
        env->CallVoidMethod(receiver, method);

        if (env->ExceptionCheck()) {
            return RTC_E_INTERNAL;
        }
    }

    return status;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_example_androidwebrtclab_NativeBridge_destroyEngine(JNIEnv*, jclass, jlong handle) {
    if (handle <= 0) {
        return -1; // 有效编号从1开始
    }

    try {
        EngineOwner owner(nullptr, &rtc_engine_destroy);
        {
            std::lock_guard<std::mutex> lock(engine_table_mutex);
            auto it = engine_table.find(handle);
            if (it == engine_table.end()) {
                return -2; // 编号不存在，或者已销毁
            }

            owner = std::move(it->second);
            engine_table.erase(it);
        }

        return rtc_engine_destroy(owner.release());
    } catch (... ) {
        return -3;
    }
}
