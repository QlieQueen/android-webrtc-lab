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
        JNIEnv*, jclass, jlong handle) {
    if (handle <= 0) {
        return RTC_E_ARGUMENT;
    }

    try {
        std::lock_guard<std::mutex> lock(engine_table_mutex);

        auto it = engine_table.find(handle);
        if (it == engine_table.end()) {
            return RTC_E_STATE;
        }

        return rtc_engine_start(it->second.get());
    } catch (...) {
        return RTC_E_INTERNAL;
    }
}

extern "C" JNIEXPORT jint JNICALL
Java_com_example_androidwebrtclab_NativeBridge_stopEngine(
        JNIEnv*, jclass, jlong handle) {
    if (handle <= 0) {
        return RTC_E_ARGUMENT;
    }

    try {
        std::lock_guard<std::mutex> lock(engine_table_mutex);

        auto it = engine_table.find(handle);
        if (it == engine_table.end()) {
            return RTC_E_STATE;
        }

        return rtc_engine_stop(it->second.get());
    } catch (...) {
        return RTC_E_INTERNAL;
    }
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
