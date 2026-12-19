#include <jni.h>
#include <memory>
#include <mutex>
#include <thread>
#include <chrono>
#include <atomic>
#include <limits>
#include <utility>
#include <unordered_map>

#include "core/rtc_core.h"

namespace {
    using EngineOwner = std::unique_ptr<rtc_engine, decltype(&rtc_engine_destroy)>;

    std::mutex engine_table_mutex;
    std::unordered_map<jlong, EngineOwner> engine_table;
    jlong last_engine_id = 0;
    std::mutex worker_mutex;
    std::shared_ptr<std::atomic_bool> active_worker_cancelled;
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

extern "C" JNIEXPORT jint JNICALL
Java_com_example_androidwebrtclab_NativeBridge_inspectJniWorker(
        JNIEnv* env,
        jclass,
        jobject receiver) {
    if (receiver == nullptr) {
        return RTC_E_ARGUMENT;
    }

    JavaVM* vm = nullptr;

    if (env->GetJavaVM(&vm) != JNI_OK || vm == nullptr) {
        return RTC_E_INTERNAL;
    }

    // 将当前线程中的局部引用转化成全局引用
    jobject  global_receiver = env->NewGlobalRef(receiver);

    if (global_receiver == nullptr) {
        return RTC_E_INTERNAL;
    }

    // 在当前线程查找 Java 回调方法
    jclass receiver_class = env->GetObjectClass(receiver);

    if (receiver_class == nullptr) {
        env->DeleteGlobalRef(global_receiver);
        return RTC_E_INTERNAL;
    }

    jmethodID callback_method = env->GetMethodID(
            receiver_class,
            "onNativeWorkerCallback",
            "()V");

    env->DeleteLocalRef(receiver_class);

    if (callback_method == nullptr || env->ExceptionCheck()) {
        env->ExceptionClear();
        env->DeleteGlobalRef(global_receiver);
        return RTC_E_INTERNAL;
    }

    auto cancellation =
            std::make_shared<std::atomic_bool>(false);
    {
        std::lock_guard<std::mutex> lock(worker_mutex);

        if (active_worker_cancelled != nullptr) {
            env->DeleteGlobalRef(global_receiver);
            return RTC_E_STATE;
        }

        active_worker_cancelled = cancellation;
    }

    try {
        std::thread worker([
                vm,
                global_receiver,
                callback_method,
                cancellation]() {
            JNIEnv* worker_env = nullptr;

            const jint initial_status = vm->GetEnv(
                    reinterpret_cast<void**>(&worker_env),
                    JNI_VERSION_1_6);

            if (initial_status != JNI_EDETACHED) {
                std::lock_guard<std::mutex> lock(worker_mutex);

                if (active_worker_cancelled == cancellation) {
                    active_worker_cancelled.reset();
                }

                return;
            }

            const jint attach_status = vm->AttachCurrentThread(
                    &worker_env,
                    nullptr);

            if (attach_status != JNI_OK ||
                worker_env == nullptr) {
                std::lock_guard<std::mutex> lock(worker_mutex);

                if (active_worker_cancelled == cancellation) {
                    active_worker_cancelled.reset();
                }

                return;
            }

            for (int step = 0; step < 30; ++step) {
                if (cancellation->load()) {
                    break;
                }

                std::this_thread::sleep_for(
                        std::chrono::milliseconds(100));

            }

            if (!cancellation->load()) {
                worker_env->CallVoidMethod(
                        global_receiver,
                        callback_method);

                if (worker_env->ExceptionCheck()) {
                    worker_env->ExceptionClear();
                }
            }

            worker_env->DeleteGlobalRef(global_receiver);

            vm->DetachCurrentThread();

            {
                std::lock_guard<std::mutex> lock(worker_mutex);

                if (active_worker_cancelled == cancellation) {
                    active_worker_cancelled.reset();
                }
            }
        });

        worker.detach();
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(worker_mutex);

            if (active_worker_cancelled == cancellation) {
                active_worker_cancelled.reset();
            }

            env->DeleteGlobalRef(global_receiver);
            return RTC_E_INTERNAL;
        }
    }

    return RTC_OK;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_example_androidwebrtclab_NativeBridge_cancelJniWorker(
        JNIEnv*,
        jclass) {
    std::lock_guard<std::mutex> lock(worker_mutex);

    if (active_worker_cancelled == nullptr) {
        return RTC_E_STATE;
    }

    active_worker_cancelled->store(true);

    return RTC_OK;
}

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
