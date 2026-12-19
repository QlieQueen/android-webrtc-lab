# Android 第九课 · C++ 工作线程、JNI 线程附加与异步回调

[第八课](08-android-engine-listener.md)结束时，启动和停止事件已经可以从 C++ 同步回调到 Java，再由 Java 转发给 Kotlin。那一组日志里的线程名全部是 main：

~~~text
onNativeStarted thread=main
Kotlin onStarted thread=main
onNativeStopped thread=main
Kotlin onStopped thread=main
~~~

真实的 WebRTC SDK 会把网络协商、ICE 处理、媒体采集和编解码放到工作线程。工作线程完成任务后，应用仍然需要收到 Java 或 Kotlin 事件。因此这一课把调用模型从“Java 主线程同步进入 C++”扩展到“C++ 工作线程异步回到 Java”。

本课完成了七个实验目标：

- 从 JNIEnv 获取 JavaVM。
- 观察 Java 主线程和 C++ 新线程的 JNI 附加状态。
- 使用 AttachCurrentThread 为 C++ 工作线程获取自己的 JNIEnv。
- 使用 DetachCurrentThread 结束工作线程的 JNI 生命周期。
- 使用全局引用把 Java RtcEngine 对象交给另一个线程。
- 让工作线程在 native 方法返回后异步调用 Java。
- 使用取消标记、互斥锁和 Java 关闭保护管理迟到回调。

本课仍然使用日志完成实验。工作线程没有连接真实的 WebRTC 网络，也没有改变 Engine 的媒体功能。

## 先回到上一课的同步调用

上一课的 start 调用链可以画成：

~~~text
KotlinMainActivity
    ↓
RtcEngine.start()
    ↓
NativeBridge.startEngine(handle, this)
    ↓
JNI startEngine()
    ↓
rtc_engine_start()
    ↓
CallVoidMethod(receiver, onNativeStarted)
    ↓
RtcEngine.onNativeStarted()
    ↓
RtcEngineListener.onStarted()
    ↓
start() 返回
~~~

这条链路中的每一步都在调用 start 的线程上执行。JNIEnv 由 JNI 入口传入，receiver 也是这次调用中的 Java 引用。

工作线程的模型不同：

~~~text
Java 主线程                         C++ 工作线程
    │                                    │
    ├─ 调用 inspectJniWorker()            │
    │                                    │
    ├─ native 方法返回                    ├─ AttachCurrentThread()
    │                                    ├─ 等待或执行任务
    │                                    ├─ CallVoidMethod()
    │                                    ├─ DeleteGlobalRef()
    │                                    └─ DetachCurrentThread()
~~~

工作线程没有 Java 调用自动提供的 JNIEnv，也不能直接拿主线程的局部引用来回调 Java。

## JavaVM 和 JNIEnv 的职责

### JavaVM 管理虚拟机

JavaVM 指向 Android 进程中的 Java 虚拟机。它可以作为线程之间共享的入口，用来查询或改变当前线程的附加状态。

本课通过下面的代码获取它：

~~~cpp
JavaVM* vm = nullptr;

const jint get_vm_status = env->GetJavaVM(&vm);
~~~

### JNIEnv 代表当前线程的 JNI 环境

JNIEnv 与线程相关。它用于调用 Java 方法、创建字符串、创建引用和检查异常。

| 对象 | 作用 | 线程关系 |
| --- | --- | --- |
| JavaVM* | 管理 JVM 和线程附加状态 | 可以在线程之间传递 |
| JNIEnv* | 访问当前线程的 JNI 接口 | 每个线程使用自己的环境 |
| jobject 局部引用 | 指向一次 JNI 调用中的 Java 对象 | 受引用所属线程和调用范围约束 |
| jobject 全局引用 | 跨调用和跨线程保持 Java 对象 | 使用完毕后必须释放 |

JavaVM::GetEnv 查询的是调用它的当前线程。它不会把主线程的 JNIEnv 转交给工作线程，也不会自动附加线程。

~~~cpp
JNIEnv* current_env = nullptr;

jint status = vm->GetEnv(
        reinterpret_cast<void**>(&current_env),
        JNI_VERSION_1_6);
~~~

常见返回值如下：

| 返回值 | 含义 |
| --- | --- |
| JNI_OK | 当前线程已经附加，可以使用输出的 JNIEnv |
| JNI_EDETACHED | 当前线程还没有附加 |
| JNI_EVERSION | 请求的 JNI 版本不受支持 |

刚创建的 std::thread 可以调用 GetEnv，但在附加前通常会得到 JNI_EDETACHED。它需要先调用 AttachCurrentThread。

## 实验一：检查主线程和新线程

### Java 声明

在 [NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java) 中增加：

~~~java
public static native String inspectJniThreads();
~~~

在 [KotlinMainActivity.kt](../app/src/main/java/com/example/androidwebrtclab/KotlinMainActivity.kt) 中调用：

~~~kotlin
val jniThreadInfo = NativeBridge.inspectJniThreads()
Log.i(TAG, "JNI thread info=$jniThreadInfo")
~~~

### C++ 查询主线程

[native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp) 先检查 JNI 入口传入的环境：

~~~cpp
JavaVM* vm = nullptr;

const jint get_vm_status = env->GetJavaVM(&vm);

JNIEnv* main_env = nullptr;

const jint main_env_status = vm->GetEnv(
        reinterpret_cast<void**>(&main_env),
        JNI_VERSION_1_6);

if (main_env_status != JNI_OK || main_env != env) {
    return env->NewStringUTF(
            "main thread environment check failed");
}
~~~

main_env 等于 env 验证了两件事：

- 当前 JNI 函数是在已经附加的 Java 线程上执行。
- GetEnv 查到的环境与 JNI 入口参数相同。

### C++ 新线程首次查询

实验线程只执行 GetEnv，随后调用 join：

~~~cpp
std::thread worker([
        vm,
        &worker_initial_status]() {
    JNIEnv* worker_env = nullptr;

    worker_initial_status = vm->GetEnv(
            reinterpret_cast<void**>(&worker_env),
            JNI_VERSION_1_6);
});

worker.join();
~~~

实际日志为：

~~~text
JNI thread info=main=attached, worker=detached
~~~

worker=detached 是预期结果。新建的 C++ 线程还没有进入 JVM 的线程集合。

## 实验二：附加工作线程并解除附加

工作线程需要自己的 JNI 环境。正确的生命周期如下：

~~~text
std::thread 创建
    ↓
GetEnv() → JNI_EDETACHED
    ↓
AttachCurrentThread()
    ↓
获得 worker_env
    ↓
使用 worker_env
    ↓
DetachCurrentThread()
    ↓
线程结束
~~~

代码中的核心部分是：

~~~cpp
JNIEnv* worker_env = nullptr;

const jint initial_status = vm->GetEnv(
        reinterpret_cast<void**>(&worker_env),
        JNI_VERSION_1_6);

if (initial_status != JNI_EDETACHED) {
    return;
}

const jint attach_status = vm->AttachCurrentThread(
        &worker_env,
        nullptr);

if (attach_status != JNI_OK || worker_env == nullptr) {
    return;
}

worker_jni_version = worker_env->GetVersion();

worker_detach_status = vm->DetachCurrentThread();
~~~

这次实验仍然使用 join，所以 native 方法会等待工作线程完成检查。

实测日志为：

~~~text
JNI thread info=main=attached, worker attach=ok, detach=ok
~~~

### 为什么 JavaVM 可以传递而 JNIEnv 不能传递

主线程可以把 JavaVM 复制给工作线程：

~~~cpp
std::thread worker([vm]() {
    // 使用 vm 查询当前工作线程的状态
});
~~~

每个线程随后通过自己的 GetEnv 或 AttachCurrentThread 获得 JNIEnv。主线程的 env 不应当捕获到工作线程中使用。

## 实验三：工作线程回调 Java

### 增加 Java 回调方法

[RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java) 增加了一个用于实验的私有方法：

~~~java
private synchronized void onNativeWorkerCallback() {
    if (nativeHandle == 0) {
        Log.i(TAG, "onNativeWorkerCallback ignored: engine closed");
        return;
    }

    Log.i(TAG, "onNativeWorkerCallback thread="
            + Thread.currentThread().getName());
}
~~~

[NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java) 声明：

~~~java
public static native int inspectJniWorker(RtcEngine receiver);
~~~

Kotlin 把当前的 Java Engine 作为接收对象传给 JNI：

~~~kotlin
val workerStatus =
    NativeBridge.inspectJniWorker(currentEngine)

Log.i(TAG, "worker task accepted status=$workerStatus")
~~~

### 为什么需要 NewGlobalRef

JNI 入口收到的 receiver 是当前调用线程中的局部引用：

~~~cpp
jobject receiver
~~~

局部引用适合在当前 JNI 调用中使用。工作线程稍后才会执行回调，调用线程可能已经返回，因此不能把这个局部引用直接交给工作线程。

代码先创建全局引用：

~~~cpp
jobject global_receiver =
        env->NewGlobalRef(receiver);
~~~

工作线程使用全局引用调用 Java：

~~~cpp
worker_env->CallVoidMethod(
        global_receiver,
        callback_method);
~~~

回调完成后释放：

~~~cpp
worker_env->DeleteGlobalRef(global_receiver);
~~~

全局引用的生命周期由代码明确管理：

~~~text
NewGlobalRef()
    ↓
工作线程保存 global_receiver
    ↓
CallVoidMethod()
    ↓
DeleteGlobalRef()
~~~

方法查找失败时也必须使用 DeleteGlobalRef。当前代码已经修正了这一异常路径，避免留下全局引用。

### 方法描述符

JNI 查找的 Java 方法是：

~~~java
private synchronized void onNativeWorkerCallback()
~~~

它没有参数，返回类型是 void，所以描述符为：

~~~text
()V
~~~

查找代码如下：

~~~cpp
jmethodID callback_method = env->GetMethodID(
        receiver_class,
        "onNativeWorkerCallback",
        "()V");
~~~

### 同步工作线程回调

第一版工作线程执行完回调后才返回 native 方法。实测日志显示：

~~~text
Engine created
onNativeWorkerCallback thread=Thread-3
worker callback status=0
onNativeStarted thread=main
~~~

Thread-3 证明回调已经离开主线程。此时 worker.join 仍然存在，所以 worker callback status=0 在回调之后打印。

## 实验四：join 与 detach

### join 的行为

~~~cpp
worker.join();
~~~

调用线程会等待工作线程。它适合第一版实验，因为引用和线程的结束顺序容易理解。

### detach 的行为

~~~cpp
worker.detach();
return RTC_OK;
~~~

调用线程创建工作线程后立即返回。工作线程继续执行，稍后再回调 Java。

这时返回值的含义发生了变化：

~~~text
worker task accepted status=0
~~~

它表示任务已经创建并交给工作线程。它不表示 Java 回调已经完成。

为了让时间顺序容易观察，工作线程每次等待 100 毫秒，并且最多等待 3 秒。工作线程在每次等待之间检查取消标记。

异步调用链变成：

~~~text
Kotlin 调用 inspectJniWorker()
    ↓
NewGlobalRef(receiver)
    ↓
创建并 detach 工作线程
    ↓
inspectJniWorker() 返回 0
    ↓
Kotlin 打印 worker task accepted
    ↓
工作线程 AttachCurrentThread()
    ↓
等待或执行任务
    ↓
CallVoidMethod()
    ↓
DeleteGlobalRef()
    ↓
DetachCurrentThread()
~~~

## 实验五：Engine 关闭后的迟到回调

异步线程可能在 RtcEngine.close 之后才完成。Java 回调方法使用 synchronized，并检查 nativeHandle：

~~~java
private synchronized void onNativeWorkerCallback() {
    if (nativeHandle == 0) {
        Log.i(TAG, "onNativeWorkerCallback ignored: engine closed");
        return;
    }

    Log.i(TAG, "onNativeWorkerCallback thread="
            + Thread.currentThread().getName());
}
~~~

close 也是同步方法：

~~~java
public synchronized void close()
~~~

两个方法使用同一个 RtcEngine 对象锁。这样可以保证 nativeHandle 的读取和清零不会并发交错。

### 回调先到达

第一次延迟实验中，回调发生在关闭之前：

~~~text
worker task accepted status=0
onNativeWorkerCallback thread=Thread-3
Engine closed
~~~

### 关闭先完成

把等待时间调整为 3 秒并提前关闭页面后，日志变成：

~~~text
Engine closed
onNativeWorkerCallback ignored: engine closed
~~~

这说明 Java 保护逻辑可以过滤迟到事件。这个保护不会停止 C++ 工作线程，工作线程仍会继续到自己的清理路径。

## 实验六：为异步任务增加取消标记

仅依赖 Java 的 nativeHandle 检查，任务仍然会继续消耗线程时间。于是本课增加了 native 侧的取消入口。

### 共享状态

[native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp) 的匿名命名空间中增加：

~~~cpp
std::mutex worker_mutex;
std::shared_ptr<std::atomic_bool>
        active_worker_cancelled;
~~~

active_worker_cancelled 保存当前实验任务的取消标记。它是一个 shared_ptr，因为工作线程和 JNI 调用线程需要共同持有同一个标记对象。

创建任务时初始化：

~~~cpp
auto cancellation =
        std::make_shared<std::atomic_bool>(false);
~~~

初始值 false 表示任务继续执行。随后在锁保护下注册当前任务：

~~~cpp
{
    std::lock_guard<std::mutex> lock(worker_mutex);

    if (active_worker_cancelled != nullptr) {
        env->DeleteGlobalRef(global_receiver);
        return RTC_E_STATE;
    }

    active_worker_cancelled = cancellation;
}
~~~

### if 判断和 worker_mutex 的分工

第二次启动任务时返回 -2，直接原因是：

~~~cpp
if (active_worker_cancelled != nullptr) {
    return RTC_E_STATE;
}
~~~

它表达的是任务规则。当前实验只允许一个活动任务。

worker_mutex 保护的是“检查再写入”这一整段操作：

~~~text
检查 active_worker_cancelled
    ↓
确认为空
    ↓
写入 cancellation
~~~

如果两个线程同时执行，没有互斥锁时可能出现：

~~~text
线程 A 检查，发现为空
线程 B 检查，也发现为空
线程 A 写入 token A
线程 B 写入 token B
~~~

这样两个任务都会启动，后写入的 token 还会覆盖前一个 token。

有锁时，第二个线程必须等待第一个线程完成检查和写入：

~~~text
线程 A 加锁
线程 A 检查并写入 token A
线程 A 解锁

线程 B 加锁
线程 B 发现 token A
线程 B 返回 RTC_E_STATE
线程 B 解锁
~~~

因此三者的职责如下：

| 代码 | 职责 |
| --- | --- |
| if (active_worker_cancelled != nullptr) | 拒绝第二个活动任务 |
| worker_mutex | 保护共享指针的检查、赋值和重置 |
| std::atomic_bool | 在线程之间传递取消状态 |

### 工作线程检查取消状态

工作线程把等待拆成多个小步骤：

~~~cpp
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
}
~~~

每次 load 读取同一个原子标记。取消线程执行 store(true) 后，工作线程会在下一次检查时跳出循环，跳过 Java 回调。

### JNI 取消入口

[NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java) 声明：

~~~java
public static native int cancelJniWorker();
~~~

C++ 实现如下：

~~~cpp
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
~~~

这里的 store(true) 是取消请求。它不等待工作线程结束，也不代表全局引用已经马上释放。

### 关闭时发起取消

[RtcEngine.close()](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java) 在销毁 Engine 之前请求取消：

~~~java
int cancelStatus = NativeBridge.cancelJniWorker();

Log.i(TAG, "cancel worker status=" + cancelStatus);

int status = NativeBridge.destroyEngine(nativeHandle);
~~~

关闭调用链如下：

~~~text
RtcEngine.close()
    ↓
NativeBridge.cancelJniWorker()
    ↓
active_worker_cancelled->store(true)
    ↓
工作线程下一次 load() 读到 true
    ↓
跳过 CallVoidMethod()
    ↓
DeleteGlobalRef()
    ↓
DetachCurrentThread()
    ↓
destroyEngine()
~~~

## 最终实验日志

下面是加入第二次任务尝试后的最终日志。进程号为本次运行的实际值：

~~~text
2026-12-20 06:24:40.554  16676-16676  RtcEngineLab  onCreate: KotlinMainActivity
2026-12-20 06:24:40.667  16676-16676  RtcEngineLab  JNI thread info=main=attached, worker attach=ok, detach=ok
2026-12-20 06:24:40.668  16676-16676  RtcEngineLab  Engine created
2026-12-20 06:24:40.668  16676-16676  RtcEngineLab  worker task accepted status=0
2026-12-20 06:24:40.670  16676-16676  RtcEngineLab  second worker task status=-2
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  onNativeStarted thread=main
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  Kotlin onStarted thread=main
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  start status=0
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  start again status=-2
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  onNativeStopped thread=main
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  Kotlin onStopped thread=main
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  stop status=0
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  stop again status=-2
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  Listener removed
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  onNativeStarted thread=main
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  restart status=0
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  onNativeStopped thread=main
2026-12-20 06:24:40.672  16676-16676  RtcEngineLab  stop status=0
2026-12-20 06:24:42.995  16676-16676  RtcEngineLab  cancel worker status=0
2026-12-20 06:24:42.995  16676-16676  RtcEngineLab  Engine closed
~~~

逐行解读：

| 日志 | 含义 |
| --- | --- |
| main=attached, worker attach=ok, detach=ok | C++ 线程完成了 JNI 附加和解除附加 |
| worker task accepted status=0 | 第一个异步任务注册成功 |
| second worker task status=-2 | 第二个任务被活动任务检查拒绝 |
| onNativeStarted thread=main | Engine 同步启动回调仍然在主线程 |
| onNativeStopped thread=main | Engine 同步停止回调仍然在主线程 |
| cancel worker status=0 | 取消标记成功写入 |
| 没有 onNativeWorkerCallback | 工作线程取消后跳过了 Java 回调 |
| Engine closed | Java 释放了当前 Engine |

这组日志同时说明了同步事件和异步任务可以并存。Engine 的 start 和 stop 回调发生在 main，独立的 JNI 工作任务由 Thread-3 执行。最终运行中任务在回调前被取消，所以没有打印工作线程回调日志。

## 本课的所有对象和状态

~~~text
KotlinMainActivity
    │
    ├─ 持有 Java RtcEngine
    │       │
    │       ├─ nativeHandle
    │       │       └─ C++ engine_table 中的 rtc_engine
    │       │
    │       └─ onNativeWorkerCallback()
    │
    └─ 调用 NativeBridge.inspectJniWorker(receiver)
            │
            ├─ JavaVM* vm
            ├─ jobject global_receiver
            ├─ jmethodID callback_method
            └─ shared_ptr<atomic_bool> cancellation
                    │
                    └─ C++ detached worker
                            ├─ AttachCurrentThread()
                            ├─ cancellation->load()
                            ├─ CallVoidMethod()
                            ├─ DeleteGlobalRef()
                            └─ DetachCurrentThread()
~~~

任务状态可以概括为：

~~~text
没有活动任务
    ↓ inspectJniWorker()
任务活动，取消标记为 false
    ├─ 第二次 inspectJniWorker() → RTC_E_STATE
    ├─ cancelJniWorker() → 标记为 true
    └─ 工作线程完成回调或取消 → 清理任务
~~~

## 当前实验的边界

本课代码已经覆盖 JNI 跨线程的核心规则，仍然保留了实验性质：

- active_worker_cancelled 是进程级单任务状态，暂时没有做到每个 Engine 一个任务。
- 工作线程使用 detach，close 发起取消后不会等待线程结束。
- 取消检查以 100 毫秒为间隔，实际 SDK 可以使用条件变量或正式任务队列唤醒线程。
- Java 的 synchronized 保护了回调读取 nativeHandle 的过程，C++ 取消标记负责尽早跳过回调，两层保护解决的是不同问题。
- 当前回调只打印日志。真实 SDK 还需要定义事件队列、回调线程、关闭时的回调顺序和对象所有权。

特别要区分两个结果：

~~~text
cancel worker status=0
~~~

表示取消请求成功写入。它没有表达工作线程已经结束。工作线程还要完成 DeleteGlobalRef、DetachCurrentThread 和活动任务指针清理。

## 复习问题

可以用下面的问题检查自己是否真正理解了本课：

1. 为什么工作线程可以捕获 JavaVM，却不能捕获主线程的 JNIEnv？
2. GetEnv 在新建的 C++ 线程上为什么返回 JNI_EDETACHED？
3. NewGlobalRef(receiver) 解决了哪一个生命周期问题？
4. join 和 detach 对 native 方法返回时机有什么影响？
5. 第二个任务返回 RTC_E_STATE 的直接原因是什么？
6. worker_mutex 和 std::atomic_bool 各自保护什么？
7. Java 的 onNativeWorkerCallback 为什么仍然需要检查 nativeHandle？
8. cancel worker status=0 为什么不能直接理解成工作线程已经结束？

下一课可以把当前进程级的单任务状态移动到 Engine 对象中，再讨论 Engine 销毁时如何等待或回收自己的工作线程。
