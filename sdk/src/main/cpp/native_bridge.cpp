#include <jni.h>
#include <memory>
#include <mutex>
#include <thread>
#include <chrono>
#include <atomic>
#include <limits>
#include <vector>
#include <utility>
#include <unordered_map>
#include <android/log.h>

#include "core/rtc_core.h"

namespace {
    JavaVM* g_vm = nullptr;

    // JNIEnv 属于当前线程：未附加时临时 Attach，析构时仅 Detach 自己附加的线程
    class ThreadEnv {
    public:
        JNIEnv* env = nullptr;
        bool owned = false;

        ThreadEnv() {
            if (!g_vm) return;
            const jint status = g_vm->GetEnv(
                    reinterpret_cast<void**>(&env),
                    JNI_VERSION_1_6);
            if (status == JNI_EDETACHED) {
                owned = (g_vm->AttachCurrentThread(&env, nullptr) == JNI_OK);
                if (!owned) env = nullptr;
            } else if (status != JNI_OK) {
                env = nullptr;
            }
        }

        ~ThreadEnv() {
            if (owned && g_vm) {
                g_vm->DetachCurrentThread();
            }
        }
    };

    struct Entry {
        jobject receiver = nullptr;
        jmethodID on_event = nullptr;
        rtc_engine* core = nullptr;

        ~Entry() {
            // 1.先销毁并 join core工作线程，保证此后不再有 OnCoreEvent 触发
            rtc_engine_destroy(core);
            core = nullptr;

            // 2. 再释放 Java 全局引用
            if (receiver != nullptr) {
                ThreadEnv thread;
                if (thread.env != nullptr) {
                    thread.env->DeleteGlobalRef(receiver);
                }
                receiver = nullptr;
            }
        }
    };

    std::mutex engine_table_mutex;
    std::unordered_map<jlong, std::shared_ptr<Entry>> engine_table;
    jlong last_engine_id = 0;

    std::shared_ptr<Entry> FindEntry(jlong handle) {
        std::lock_guard<std::mutex> lock(engine_table_mutex);
        auto it = engine_table.find(handle);
        return it == engine_table.end() ? nullptr : it->second;
    }

    void OnCoreEvent(void* user, int32_t event, const uint8_t* bytes, size_t size) {
        auto* entry = static_cast<Entry*>(user);
        __android_log_print(ANDROID_LOG_INFO, "RtcEngineLab",
                            "[native] OnCoreEvent event=%d, size=%zu", event, size);

        ThreadEnv thread;
        JNIEnv* env = thread.env;
        if (!env) {
            __android_log_print(ANDROID_LOG_ERROR, "RtcEngineLab",
                                "[native] OnCoreEvent attach failed");
            return;
        }

        // 防止 size_t 到 jsize (int32_t) 发生截断
        if (size > static_cast<size_t>(std::numeric_limits<jsize>::max())) {
            __android_log_print(ANDROID_LOG_INFO, "RtcEngineLab",
                                "[native] OnCoreEvent payload too large: %zu", size);
            return;
        }

        jbyteArray payload = env->NewByteArray(static_cast<jsize>(size));
        if (payload != nullptr && size > 0 && bytes != nullptr) {
            env->SetByteArrayRegion(
                    payload,
                    0,
                    static_cast<jsize>(size),
                    reinterpret_cast<const jbyte*>(bytes));
        }

        if (!env->ExceptionCheck() && payload != nullptr) {
            env->CallVoidMethod(entry->receiver, entry->on_event, event, payload);
        }

        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            __android_log_print(ANDROID_LOG_ERROR, "RtcEngineLab",
                                "[native] Java event delivery failed");
        }

        if (payload != nullptr) {
            env->DeleteLocalRef(payload);
        }
    }

    jstring HelloFromCpp(JNIEnv* env, jclass){
            return env->NewStringUTF(rtc_core_greeting());
    };

    jstring InspectJniThreads(
            JNIEnv* env,
            jclass){
        if (g_vm == nullptr) {
            return env->NewStringUTF("JavaVM not initialized");
        }

        JNIEnv* main_env = nullptr;
        if (g_vm->GetEnv(reinterpret_cast<void**>(&main_env),JNI_VERSION_1_6)
            != JNI_OK || main_env != env) {
            return env->NewStringUTF(
                    "main thread environment check failed");
        }

        jint worker_initial_status = JNI_ERR;
        jint worker_attach_status = JNI_ERR;
        jint worker_detach_status = JNI_ERR;
        jint worker_jni_version = 0;

        std::thread worker([&]() {
            JNIEnv* worker_env = nullptr;
            worker_initial_status = g_vm->GetEnv(
                    reinterpret_cast<void**>(&worker_env),
                    JNI_VERSION_1_6);
            if (worker_initial_status != JNI_EDETACHED) {
                return;
            }
            worker_attach_status = g_vm->AttachCurrentThread(
                    &worker_env,
                    nullptr);
            if (worker_attach_status != JNI_OK || worker_env == nullptr) {
                return;
            }

            worker_jni_version = worker_env->GetVersion();
            worker_detach_status = g_vm->DetachCurrentThread();
        });
        worker.join();

        if (worker_initial_status == JNI_EDETACHED &&
            worker_attach_status == JNI_OK &&
            worker_jni_version != 0 &&
            worker_detach_status == JNI_OK) {
            return env->NewStringUTF(
                    "main=attached, worker attach=ok, detach=ok");
        }
        return env->NewStringUTF(
                "worker attach/detach check failed");
    }

    jlong CreateEngine(JNIEnv* env, jclass, jobject receiver) {
        if (receiver == nullptr) {
            return 0;
        }

        try {
            auto entry = std::make_shared<Entry>();
            entry->receiver = env->NewGlobalRef(receiver);
            if (entry->receiver == nullptr) {
                return 0;
            }

            jclass clazz = env->GetObjectClass(receiver);
            if (clazz == nullptr) {
                return 0;
            }

            entry->on_event = env->GetMethodID(clazz, "onNativeEvent", "(I[B)V");
            env->DeleteLocalRef(clazz);

            if (entry->on_event == nullptr || env->ExceptionCheck()) {
                env->ExceptionClear();
                return 0;
            }

            if (rtc_engine_create(OnCoreEvent, entry.get(), &entry->core) != RTC_OK) {
                return 0;
            }

            std::lock_guard<std::mutex> lock(engine_table_mutex);
            if (last_engine_id == std::numeric_limits<jlong>::max()) {
                return 0;
            }

            const jlong id = last_engine_id + 1;
            engine_table.emplace(id, std::move(entry));
            last_engine_id = id;
            return id;
        } catch (...) {
            return 0;
        }
    }

    jint StartEngine(JNIEnv* env, jclass, jlong handle) {
        if (handle <= 0) {
            return RTC_E_ARGUMENT;
        }

        try {
            auto entry = FindEntry(handle);
            return entry ? rtc_engine_start(entry->core) : RTC_E_STATE;
        } catch (...) {
            return RTC_E_INTERNAL;
        }
    }

    jint SendData(JNIEnv* env, jclass, jlong handle, jbyteArray data) {
        if (handle <= 0 || data == nullptr) {
            return RTC_E_ARGUMENT;
        }

        try {
            auto entry = FindEntry(handle);
            if (!entry) {
                return RTC_E_STATE;
            }

            const jsize count = env->GetArrayLength(data);
            if (count < 0 || count > 1024 * 1024) {
                return RTC_E_ARGUMENT;
            }

            std::vector<uint8_t> copy(static_cast<size_t>(count));
            if (count > 0) {
                env->GetByteArrayRegion(
                        data,
                        0,
                        count,
                        reinterpret_cast<jbyte*>(copy.data()));
                if (env->ExceptionCheck()) {
                    env->ExceptionClear();
                    return RTC_E_INTERNAL;
                }
            }

            return rtc_engine_send(entry->core, copy.data(), copy.size());
        } catch (...) {
            return RTC_E_INTERNAL;
        }
    }

    jint SendDirectBuffer(
            JNIEnv* env,
            jclass,
            jlong handle,
            jobject buffer,
            jint offset,
            jint size) {
        if (handle <= 0 || buffer == nullptr || offset < 0 || size < 0) {
            return RTC_E_ARGUMENT;
        }

        try {
            auto entry = FindEntry(handle);
            if (!entry) {
                return RTC_E_STATE;
            }

            void* base = env->GetDirectBufferAddress(buffer);
            const jlong capacity = env->GetDirectBufferCapacity(buffer);
            if (base == nullptr || capacity < 0 ||
                static_cast<jlong>(offset) > capacity ||
                static_cast<jlong>(size) > capacity - static_cast<jlong>(offset)) {
                return RTC_E_ARGUMENT;
            }

            const auto* data = static_cast<const uint8_t*>(base) + offset;
            return rtc_engine_send(entry->core, data, static_cast<size_t>(size));
        } catch (...) {
            return RTC_E_INTERNAL;
        }
    }

    jint StopEngine(JNIEnv* env, jclass, jlong handle) {
        if (handle <= 0) {
            return RTC_E_ARGUMENT;
        }

        try {
            auto entry = FindEntry(handle);
            return entry ? rtc_engine_stop(entry->core) : RTC_E_STATE;
        } catch (...) {
            return RTC_E_INTERNAL;
        }
    }


    jint DestroyEngine(JNIEnv*, jclass, jlong handle) {
        if (handle <= 0) {
            return RTC_E_ARGUMENT; // 有效编号从1开始
        }

        try {
            std::shared_ptr<Entry> removed;
            {
                std::lock_guard<std::mutex> lock(engine_table_mutex);
                auto it = engine_table.find(handle);
                if (it == engine_table.end()) {
                    return RTC_E_STATE;
                }
                removed = std::move(it->second);
                engine_table.erase(it);
            }

            __android_log_print(ANDROID_LOG_INFO, "RtcEngineLab",
                                "[native] destroyEngine handle=%lld joining core worker",
                                static_cast<long long>(handle));
            removed.reset(); // 锁外析构 Entry: 先 join 核心线程，再删除全局引用
            __android_log_print(ANDROID_LOG_INFO, "RtcEngineLab",
                                "[native] destroyEngine handle=%lld finished",
                                static_cast<long long>(handle));
            return RTC_OK;
        } catch (... ) {
            return RTC_E_INTERNAL;
        }
    }

    JNINativeMethod kNativeMethods[] = {
            {const_cast<char*>("helloFromCpp"), const_cast<char*>("()Ljava/lang/String;"),
             reinterpret_cast<void*>(HelloFromCpp)},
            {const_cast<char*>("inspectJniThreads"), const_cast<char*>("()Ljava/lang/String;"),
             reinterpret_cast<void*>(InspectJniThreads)},
            {const_cast<char*>("createEngine"), const_cast<char*>("(Lcom/example/androidwebrtclab/RtcEngine;)J"),
             reinterpret_cast<void*>(CreateEngine)},
            {const_cast<char*>("startEngine"), const_cast<char*>("(J)I"),
             reinterpret_cast<void*>(StartEngine)},
            {const_cast<char*>("sendData"), const_cast<char*>("(J[B)I"),
             reinterpret_cast<void*>(SendData)},
            {const_cast<char*>("stopEngine"), const_cast<char*>("(J)I"),
             reinterpret_cast<void*>(StopEngine)},
            {const_cast<char*>("destroyEngine"), const_cast<char*>("(J)I"),
             reinterpret_cast<void*>(DestroyEngine)},
            {const_cast<char*>("sendDirectBuffer"), const_cast<char*>("(JLjava/nio/ByteBuffer;II)I"),
             reinterpret_cast<void*>(SendDirectBuffer),
            }
    };

} // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* java_vm, void*) {
    g_vm = java_vm;

    JNIEnv* env = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK ||
        env == nullptr) {
        return JNI_ERR;
    }

    jclass clazz = env->FindClass("com/example/androidwebrtclab/NativeBridge");
    if (clazz == nullptr) {
        return JNI_ERR;
    }

    const jint status = env->RegisterNatives(
            clazz,
            kNativeMethods,
            static_cast<jint>(sizeof(kNativeMethods) / sizeof(kNativeMethods[0])));
    env->DeleteLocalRef(clazz);

    if (status != JNI_OK) {
        return JNI_ERR;
    }

    __android_log_print(ANDROID_LOG_INFO, "RtcEngineLab",
                        "[native] JNI_OnLoad RegisterNatives ok (count=%zu)",
                        sizeof(kNativeMethods) / sizeof(kNativeMethods[0]));
    return JNI_VERSION_1_6;
}



