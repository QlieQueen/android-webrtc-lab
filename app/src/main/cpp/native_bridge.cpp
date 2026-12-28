#include <jni.h>
#include <memory>
#include <mutex>
#include <thread>
#include <chrono>
#include <atomic>
#include <limits>
#include <utility>
#include <unordered_map>
#include <android/log.h>

#include "core/rtc_core.h"

namespace {
    // JNIEnv 属于当前线程：未附加时临时 Attach，析构时仅 Detach 自己附加的线程
    class ThreadEnv {
    public:
        JNIEnv* env = nullptr;
        bool owned = false;

        explicit ThreadEnv(JavaVM* java_vm) : vm_(java_vm) {
            if (!vm_) return;
            const jint status = vm_->GetEnv(
                    reinterpret_cast<void**>(&env),
                    JNI_VERSION_1_6);
            if (status == JNI_EDETACHED) {
                owned = (vm_->AttachCurrentThread(&env, nullptr) == JNI_OK);
                if (!owned) env = nullptr;
            } else if (status != JNI_OK) {
                env = nullptr;
            }
        }

        ~ThreadEnv() {
            if (owned && vm_) {
                vm_->DetachCurrentThread();
            }
        }

    private:
        JavaVM* vm_ = nullptr;
    };

    struct Entry {
        JavaVM* vm = nullptr;
        jobject receiver = nullptr;
        jmethodID on_started = nullptr;
        jmethodID on_stopped = nullptr;
        rtc_engine* core = nullptr;

        ~Entry() {
            // 1.先销毁并 join core工作线程，保证此后不再有 OnCoreEvent 触发
            rtc_engine_destroy(core);
            core = nullptr;

            // 2. 再释放 Java 全局引用
            if (vm && receiver) {
                ThreadEnv thread(vm);
                if (thread.env) {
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

    void OnCoreEvent(void* user, int32_t event, const uint8_t*, size_t size) {
        auto* entry = static_cast<Entry*>(user);
        __android_log_print(ANDROID_LOG_INFO, "RtcEngineLab",
                            "[native] OnCoreEvent event=%d, size=%zu", event, size);

        ThreadEnv thread(entry->vm);
        JNIEnv* env = thread.env;
        if (!env) {
            __android_log_print(ANDROID_LOG_ERROR, "RtcEngineLab",
                                "[native] OnCoreEvent attach failed");
            return;
        }

        jmethodID method = nullptr;
        if (event == RTC_EVENT_STARTED) {
            method = entry->on_started;
        } else if (event == RTC_EVENT_STOPPED) {
            method = entry->on_stopped;
        }

        if (method != nullptr) {
            env->CallVoidMethod(entry->receiver, method);
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                __android_log_print(ANDROID_LOG_ERROR, "RtcEngineLab",
                                    "[native] Java event callback threw exception");
            }
        }
    }

} // namespace

extern "C" JNIEXPORT jstring JNICALL
        Java_com_example_androidwebrtclab_NativeBridge_helloFromCpp(JNIEnv* env, jclass){
        const char* greeting = rtc_core_greeting();
        return env->NewStringUTF(greeting);
};

extern "C" JNIEXPORT jstring JNICALL
Java_com_example_androidwebrtclab_NativeBridge_inspectJniThreads(
        JNIEnv* env,
        jclass){
    JavaVM* vm = nullptr;

    const jint get_vm_status = env->GetJavaVM(&vm);

    if (get_vm_status != JNI_OK || vm == nullptr) {
        return env->NewStringUTF("GetJavaVM failed");
    }

    JNIEnv* main_env = nullptr;

    const jint main_env_status = vm->GetEnv(
            reinterpret_cast<void**>(&main_env),
            JNI_VERSION_1_6);

    if (main_env_status != JNI_OK || main_env != env) {
        return env->NewStringUTF(
                "main thread environment check failed");
    }

    jint worker_initial_status = JNI_ERR;
    jint worker_attach_status = JNI_ERR;
    jint worker_detach_status = JNI_ERR;
    jint worker_jni_version = 0;

    std::thread worker([
            vm,
            &worker_initial_status,
            &worker_attach_status,
            &worker_detach_status,
            &worker_jni_version]() {
        JNIEnv* worker_env = nullptr;

        worker_initial_status = vm->GetEnv(
                reinterpret_cast<void**>(&worker_env),
                JNI_VERSION_1_6);

        if (worker_initial_status != JNI_EDETACHED) {
            return;
        }

        worker_attach_status = vm->AttachCurrentThread(
                &worker_env,
                nullptr);

        if (worker_attach_status != JNI_OK || worker_env == nullptr) {
            return;
        }

        worker_jni_version = worker_env->GetVersion();

        worker_detach_status = vm->DetachCurrentThread();
    });

    worker.join();

    if (worker_initial_status == JNI_EDETACHED &&
        worker_attach_status == JNI_OK &&
        worker_jni_version != 0 &&
        worker_detach_status == JNI_OK) {
        return env->NewStringUTF(
                "main=attached, worker attach=ok, detach=ok");
    }

    if (worker_attach_status != JNI_OK) {
        return env->NewStringUTF(
                "worker AttachCurrentThread failed");
    }

    if (worker_detach_status != JNI_OK) {
        return env->NewStringUTF(
                "worker DetachCurrentThread failed");
    }

    return env->NewStringUTF(
            "worker attach/detach check failed");
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_example_androidwebrtclab_NativeBridge_createEngine(
        JNIEnv* env, jclass, jobject receiver) {
    if (receiver == nullptr) {
        return 0;
    }

    try {
        auto entry = std::make_shared<Entry>();
        if (env->GetJavaVM(&entry->vm) != JNI_OK || entry->vm == nullptr) {
            return 0;
        }

        entry->receiver = env->NewGlobalRef(receiver);
        if (entry->receiver == nullptr) {
            return 0;
        }

        jclass clazz = env->GetObjectClass(receiver);
        if (clazz == nullptr) {
            return 0;
        }

        entry->on_started = env->GetMethodID(clazz, "onNativeStarted", "()V");
        entry->on_stopped = env->GetMethodID(clazz, "onNativeStopped", "()V");
        env->DeleteLocalRef(clazz);

        if (entry->on_started == nullptr || entry->on_stopped == nullptr ||
            env->ExceptionCheck()) {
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

extern "C" JNIEXPORT jint JNICALL
Java_com_example_androidwebrtclab_NativeBridge_startEngine(
        JNIEnv* env, jclass, jlong handle) {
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

extern "C" JNIEXPORT jint JNICALL
Java_com_example_androidwebrtclab_NativeBridge_stopEngine(
        JNIEnv* env, jclass, jlong handle) {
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

extern "C" JNIEXPORT jint JNICALL
Java_com_example_androidwebrtclab_NativeBridge_destroyEngine(
        JNIEnv*, jclass, jlong handle) {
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
