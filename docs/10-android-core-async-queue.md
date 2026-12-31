# Android 第十课 · 把异步工作线程、命令队列与 C 回调下沉到 `rtc_core`

[第九课](09-android-jni-threads.md)结束时，我们已经打通了 JNI 后台线程的 `AttachCurrentThread`、`DetachCurrentThread` 和 `NewGlobalRef`。但当时留着三个明显的实验痕迹：

1. 异步任务状态 `active_worker_cancelled` 是进程级全局变量，两个 Engine 无法独立工作；
2. 线程采用 `detach()` 加 `100ms` 轮询，关闭 Engine 时不能保证工作线程已经彻底退出；
3. 业务启停回调仍然写在 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp) 中，而 [rtc_core.cpp](../app/src/main/cpp/core/rtc_core.cpp) 只有一个同步布尔值 `running`。

如果以后要让 Windows 端和 Android 端共享同一份 `rtc_core`，**线程调度、命令排队、事件触发和确定性退出就必须属于 C++ 核心，而不是 JNI 适配层**。这就是第十课完成的结构下沉。

## 本课完成后，四层代码怎样分工

```text
调用方向（同步入队，立刻返回 0 表示 queued）
  KotlinMainActivity
    → RtcEngine.start() / stop()
    → NativeBridge.startEngine(handle) / stopEngine(handle)
    → native_bridge.cpp 按 handle 查表拿到 Entry
    → rtc_engine_start(core) / rtc_engine_stop(core)
    → 写入 rtc_engine::commands 队列，notify_one() 唤醒核心线程

回调方向（异步执行，发生在 rtc_core 自己的工作线程）
  rtc_engine::Run() 醒来取出 Command（先释放 mutex）
    → 调用纯 C 函数指针 callback(user, event, data, size)
    → native_bridge.cpp::OnCoreEvent()
    → ThreadEnv（按需 Attach / Detach 获取当前线程 JNIEnv*）
    → CallVoidMethod(entry->receiver, onNativeStarted / onNativeStopped)
    → RtcEngine → RtcEngineListener → Kotlin 页面
```

这一改动带来两个直接的语义变化：

- **`start()` / `stop()` 返回 `0` 不再代表执行完毕，只代表命令已入队。** 连续入队不会像第四课同步状态机那样因为 `running == true` 返回 `-2`。
- **`onNativeStarted` / `onNativeStopped` 不再跑在 `main` 线程，而是跑在 `rtc_core` 创建的 C++ 后台线程上。**

## 一、纯 C ABI 契约：`core/rtc_core.h`

打开 [rtc_core.h](../app/src/main/cpp/core/rtc_core.h)。本课把核心头文件升级为可直接跨平台复用的 C ABI 形态：

```c
#if defined(_WIN32)
#define RTC_API __declspec(dllexport)
#else
#define RTC_API __attribute__((visibility("default")))
#endif

enum {
    RTC_EVENT_STARTED = 1,
    RTC_EVENT_STOPPED = 2,
    RTC_EVENT_DATA = 3
};

typedef void(*rtc_event_fn) (
        void* user,
        int32_t event,
        const uint8_t* data,
        size_t size);

RTC_API int32_t rtc_engine_create(
        rtc_event_fn callback,
        void* user,
        rtc_engine** out_engine);

RTC_API int32_t rtc_engine_start(rtc_engine* engine);
RTC_API int32_t rtc_engine_send(rtc_engine* engine, const uint8_t* data, size_t size);
RTC_API int32_t rtc_engine_stop(rtc_engine* engine);
RTC_API int32_t rtc_engine_destroy(rtc_engine* engine);
```

这份头文件定下了四条跨端边界契约：

| 契约项 | 含义 |
| --- | --- |
| 不透明指针 `rtc_engine*` | 调用方（JNI 或 Windows 封装层）只持有句柄，不感知结构体内部字段 |
| `rtc_event_fn` + `void* user` | 核心不依赖 JNI、Java 或任何平台类型；JNI 把自己的 `Entry*` 作为 `user` 传进去，回调时原样带回 |
| `data` 借用语义 | 回调传入的 `const uint8_t* data` 仅在本次回调返回前有效；上层若要异步使用必须拷贝 |
| `RTC_API` 导出宏 | Windows 用 `__declspec(dllexport)`，Android/Linux 用 `visibility("default")`，为后续拆分 `librtc_core.so` 并隐藏内部符号做准备（包括 `rtc_core_greeting`） |

本课同时在核心层预留了 `rtc_engine_send` 和 `RTC_EVENT_DATA`，供下一课在 JNI 层接通二进制数组收发。

## 二、`rtc_core.cpp` 里的命令队列、条件变量与确定性退出

打开 [rtc_core.cpp](../app/src/main/cpp/core/rtc_core.cpp)。每个 `rtc_engine` 对象现在自带独立的互斥锁、条件变量、命令队列和一条持久工作线程：

```cpp
struct rtc_engine {
    struct Command {
        int32_t kind;
        std::vector<uint8_t> data;
    };

    rtc_event_fn callback;
    void* user;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Command> commands;
    bool closing = false;
    std::thread worker;

    rtc_engine(rtc_event_fn cb, void* ctx) : callback(cb), user(ctx) {}
    ...
};
```

### 1. 为什么 `Enqueue` 在锁外拷贝输入数据

`Enqueue()` 先检查参数（非空、单次上限 1 MiB），在**加锁之前**把 `data` 拷贝进局部 `Command` 对象，再持锁检查 `closing` 与队列上限（64 条），把命令 `std::move` 进 `deque`，解锁后调用 `notify_one()`。这样能缩短持锁时间，避免把大块内存拷贝放进临界区。

### 2. 为什么 `Run()` 必须带谓词等待且在锁外回调

```cpp
void Run() {
    for (;;) {
        Command command;
        {
            std::unique_lock<std::mutex> lock(mutex);
            changed.wait(lock, [&] { return closing || !commands.empty(); });
            if (closing) {
                return; // 销毁时直接退出，取消尚未取出的待处理命令
            }
            command = std::move(commands.front());
            commands.pop_front();
        }

        try {
            callback(user, command.kind, command.data.data(), command.data.size());
        } catch (...) {
        }
    }
}
```

- **带谓词的 `wait`** 同时防止两种经典并发问题：一是操作系统的虚假唤醒（spurious wakeup），二是 `notify_one()` 早于 `wait()` 执行导致的唤醒丢失。
- **解锁后再调 `callback`** 避免两件事：一是外部回调执行期间阻塞其他线程入队，二是外部回调如果反过来调用 `rtc_engine_start/send/stop` 再次加同一把非递归 `mutex`，不会把自己锁死。
- **`if (closing) return;`** 明确了关闭契约：销毁时会取消队列中尚未取出的命令，不会把未执行完的队列全部跑完才退。

### 3. `rtc_engine_destroy` 的确定性回收与防自毁

```cpp
int32_t rtc_engine_destroy(rtc_engine* engine) {
    if (!engine) {
        return RTC_OK;
    }

    if (engine->worker.get_id() == std::this_thread::get_id()) {
        return RTC_E_STATE;
    }

    {
        std::lock_guard<std::mutex> lock(engine->mutex);
        engine->closing = true;
    }
    engine->changed.notify_one();
    if (engine->worker.joinable()) {
        engine->worker.join();
    }

    delete engine;
    return RTC_OK;
}
```

与第九课 `detach()` 最大的区别在这里：`destroy` 置 `closing = true`、调用 `notify_one()` 立即唤醒睡眠中的工作线程，然后执行 **`worker.join()`**。只要 `rtc_engine_destroy()` 返回 `RTC_OK`，工作线程就已经完全结束，之后绝不可能再触发任何 `callback`。

## 三、JNI 适配层如何收薄：`ThreadEnv` 与 `Entry` 析构顺序

打开 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp)。随着工作线程下沉到 `rtc_core`，第九课那套进程级 `worker_mutex`、`active_worker_cancelled` 和 `inspectJniWorker` / `cancelJniWorker` 全部删除，JNI 层只保留三样核心构件：

### 1. RAII 封装 `ThreadEnv`

`JNIEnv*` 严格属于当前线程。`ThreadEnv` 在构造时查询 `vm->GetEnv(...)`：
- 若当前线程已附加（例如主线程），直接复用 `env`，`owned = false`，析构时**不** Detach；
- 若返回 `JNI_EDETACHED`（例如 `rtc_core` 的 C++ 工作线程），调用 `AttachCurrentThread`，设 `owned = true`，析构时自动调用 `DetachCurrentThread`。

### 2. `Entry` 与不可颠倒的析构顺序

每个已创建的 Engine 在 `engine_table` 中对应一个 `std::shared_ptr<Entry>`：

```cpp
struct Entry {
    JavaVM* vm = nullptr;
    jobject receiver = nullptr;
    jmethodID on_started = nullptr;
    jmethodID on_stopped = nullptr;
    rtc_engine* core = nullptr;

    ~Entry() {
        // 1. 先销毁并 join core 工作线程，保证此后不再有 OnCoreEvent 触发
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
```

**这两步顺序绝对不能颠倒。** 如果先 `DeleteGlobalRef(receiver)` 再 `rtc_engine_destroy(core)`，工作线程在退出前最后一次触发 `OnCoreEvent` 时就会向已经删除的全局引用发 `CallVoidMethod`，直接引发 JNI 崩溃。

同样，`destroyEngine` 也延续了锁外销毁原则：先在 `engine_table_mutex` 内把 `shared_ptr<Entry>` 移出表并擦除表项，释放 `engine_table_mutex` 后再执行 `removed.reset()` 触发 `~Entry()`。

### 3. Java 侧接口随之简化

由于 `createEngine(RtcEngine receiver)` 在创建阶段就把 `receiver` 存为全局引用并缓存了 `jmethodID`，[NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java) 和 [RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java) 都不再需要在每次 `startEngine(handle)` / `stopEngine(handle)` 时重复传递 `this`。

另外，`RtcEngine` 把 `listener` 改成了 `private volatile RtcEngineListener listener;`，保证主线程设置或清空监听器后，`rtc_core` 的 C++ 工作线程在执行 `onNativeStarted` / `onNativeStopped` 时能立即看见最新值。

为了能在 Logcat 中直接打印 C++ 侧的时间戳，[CMakeLists.txt](../app/src/main/cpp/CMakeLists.txt) 链接了 Android 原生 `log` 库：

```cmake
target_link_libraries(rtc_jni PRIVATE log)
```

## 四、12 月 26 日实测 Logcat 与深度拆解

在 Android Studio 运行 **app**，[KotlinMainActivity.kt](../app/src/main/java/com/example/androidwebrtclab/KotlinMainActivity.kt) 在 `onCreate()` 中先对 `engine1` 连续入队 `start()` 和 `stop()`，随后新建第二个独立对象 `engine2`、入队 `start()` 并立即 `engine2.close()`；约 6.5 秒后点击屏幕中央文字退出页面并关闭 `engine1`。以下是实测 Logcat（当时 `OnCoreEvent` 的日志级别为 `E`，提交前已修正为 `ANDROID_LOG_INFO`）：

```text
2026-12-26 20:41:34.428 18628-18628 RtcEngineLab I  onCreate: KotlinMainActivity
2026-12-26 20:41:34.761 18628-18628 RtcEngineLab I  JNI thread info=main=attached, worker attach=ok, detach=ok
2026-12-26 20:41:34.764 18628-18628 RtcEngineLab I  Engine created
2026-12-26 20:41:34.767 18628-18628 RtcEngineLab I  engine1 start queued=0
2026-12-26 20:41:34.767 18628-18628 RtcEngineLab I  engine1 stop queued=0
2026-12-26 20:41:34.768 18628-18628 RtcEngineLab I  Engine2 created
2026-12-26 20:41:34.769 18628-18628 RtcEngineLab I  engine2 start queued=0
2026-12-26 20:41:34.769 18628-18679 RtcEngineLab E  [native] OnCoreEvent event=1, size=0
2026-12-26 20:41:34.769 18628-18628 RtcEngineLab I  [native] destroyEngine handle=2 joining core worker
2026-12-26 20:41:34.769 18628-18679 RtcEngineLab I  onNativeStarted thread=Thread-3
2026-12-26 20:41:34.769 18628-18679 RtcEngineLab I  Kotlin onStarted thread=Thread-3
2026-12-26 20:41:34.769 18628-18679 RtcEngineLab E  [native] OnCoreEvent event=2, size=0
2026-12-26 20:41:34.769 18628-18628 RtcEngineLab I  [native] destroyEngine handle=2 finished
2026-12-26 20:41:34.769 18628-18628 RtcEngineLab I  Engine2 closed
2026-12-26 20:41:34.769 18628-18679 RtcEngineLab I  onNativeStopped thread=Thread-4
2026-12-26 20:41:34.769 18628-18679 RtcEngineLab I  Kotlin onStopped thread=Thread-4
2026-12-26 20:41:41.304 18628-18628 RtcEngineLab I  [native] destroyEngine handle=1 joining core worker
2026-12-26 20:41:41.305 18628-18628 RtcEngineLab I  [native] destroyEngine handle=1 finished
2026-12-26 20:41:41.305 18628-18628 RtcEngineLab I  Engine closed
```

逐项核对四个关键结论：

1. **同步入队 vs 异步执行**：主线程 `18628` 先打印完 `engine1 start queued=0` 和 `engine1 stop queued=0`，之后工作线程 `18679` 才开始消费队列并回调 `onNativeStarted` / `onNativeStopped`。
2. **双 Engine 独立且未取出命令被取消**：`engine2` 拥有独立的核心工作线程。它在 `34.769` 入队 `start` 后立刻执行 `close()`，`destroyEngine handle=2` 置 `closing = true` 并唤醒 `join` 完成，待处理的 `STARTED` 事件被直接丢弃，没有触发任何回调，也没有影响 `engine1`。
3. **毫秒级确定性回收**：退出页面时，`destroyEngine handle=1` 从 `41.304` 到 `41.305` 只耗时 **1 毫秒** 即完成唤醒与 `join()`，随后主线程才打印 `Engine closed`。
4. **为什么同一个系统线程 `18679` 先后打印了 `Thread-3` 和 `Thread-4`？**
   观察线程号列：两次回调都发生在 **`18628-18679`**，说明 `engine1` 自始至终只有一条 OS 工作线程。名字变化是因为每次 `OnCoreEvent` 都用临时 `ThreadEnv` 执行了“Attach → 回调 → Detach”。每次 Attach 时 JVM 会为这个原生线程新建一个 Java `Thread` 包装对象，因此第一次分配了 `Thread-3`，Detach 释放后，第二次 Attach 分配了 `Thread-4`。低频控制事件按需 Attach/Detach 非常干净；未来如果是 60fps 的高频媒体回调，则应避免每帧重复 Attach/Detach。

## 五、本课踩过的坑与一个关键思考题

### 编译与链接排错记录

| 报错 | 原因 | 修正 |
| --- | --- | --- |
| `No matching conversion ... unique_ptr to shared_ptr<EngineEntry>` | 写成了 `std::shared_ptr<T>(...)` 直接调智能指针构造函数，而不是构造被托管对象 | 改用 `std::make_shared<Entry>(...)`，且 `emplace` 传入 `std::move(entry)` |
| `new rtc_engine(cb, user)` 编译失败 | `struct rtc_engine` 漏写接收 `(rtc_event_fn, void*)` 的构造函数 | 补上 `rtc_engine(rtc_event_fn cb, void* ctx) : callback(cb), user(ctx) {}` |
| `ld.lld: error: undefined symbol: __android_log_print` | `#include <android/log.h>` 只提供声明，[CMakeLists.txt](../app/src/main/cpp/CMakeLists.txt) 缺少链接目标 `log` | 补上 `target_link_libraries(rtc_jni PRIVATE log)` |

### 思考题复盘：在 `Kotlin onStarted()` 里直接调用 `engine?.close()` 会怎样？

这是一个非常容易误判的问题。虽然 `rtc_core::Run()` 在回调之前**已经释放了 `mutex`**，但这只能保证在回调里调用 `start()` / `stop()` / `send()` 不会发生互斥锁自死锁——**并不能让在回调里调用 `close()` 变安全**。

因为当前 `Kotlin onStarted()` 仍然跑在 **`rtc_engine::worker` 自己（线程 `18679`）的调用栈上**：

1. `engine.close()` → `destroyEngine()` → `Entry::~Entry()` → `rtc_engine_destroy(core)`。
2. `rtc_engine_destroy()` 撞上防自毁检查 `engine->worker.get_id() == std::this_thread::get_id()`，直接返回 `RTC_E_STATE`（`-2`），因为**线程绝对不能 `join()` 自己**。
3. 更危险的是，`Entry::~Entry()` 无法阻止析构继续执行：它仍会删掉 `GlobalRef` 并释放 `Entry`，而底层 `rtc_engine` 既没有 `closing = true` 也没有被 `delete`，工作线程继续循环取下一条命令时就会访问已经释放的 `Entry*`（Use-After-Free）。
4. 另一方面，如果主线程调用 `synchronized close()` 等待 `join()`，同时工作线程在 `onStarted()` 里调用 `synchronized stop()`，还会发生 Java 对象锁与 `join()` 互相等待的死锁。

**根本解法**正是第十二课（对应指南第 7 章）要引入的架构：在 Java 层 `RtcEngine` 内部增加一条独立的单线程 `ExecutorService` 事件队列，让 JNI 回调只负责“入队并立即返回”，绝不在 `rtc_core` 工作线程的栈上直接执行业务方的监听器代码。

## 六、复习检查

1. **为什么说从这节课起，`start()` 返回 `0` 不再等价于“Engine 已经启动完成”？**
   - 在 [rtc_core.cpp](../app/src/main/cpp/core/rtc_core.cpp) 中，`rtc_engine_start()` 调用 `Enqueue()` 把 `RTC_EVENT_STARTED` 写入 `commands` 队列并 `notify_one()` 后就立刻返回 `RTC_OK (0)`。
   - 此时 `worker` 线程可能尚未被唤醒或调度，真正的启动事件要等 `Run()` 取出命令并触发 `callback`（`RTC_EVENT_STARTED`）才算发生。
   - 因此返回值 `0` 的语义从“同步执行完成”变为**“命令已成功入队（queued）”**；连续调用 `start()` 和 `stop()` 都会返回 `0`，不会像同步状态机那样因状态冲突返回 `-2`。

2. **`Entry::~Entry()` 中，为什么必须先 `rtc_engine_destroy(core)` 再 `DeleteGlobalRef(receiver)`？**
   - 在 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp) 中，`rtc_engine_destroy(core)` 会设置 `closing = true`、唤醒工作线程并同步 `worker.join()`，直到 C++ 工作线程彻底退出后才返回，从而保证此后绝不会再触发 `OnCoreEvent`。
   - 如果顺序颠倒，先删除了全局引用 `receiver`，而工作线程在退出前又触发了一次 `OnCoreEvent` 去调用 `env->CallVoidMethod(entry->receiver, ...)`，就会访问已失效的 JNI 全局引用，直接导致 JNI/ART 崩溃。

3. **为什么实测 Logcat 中同一个 TID `18679` 会先后打印 `Thread-3` 和 `Thread-4`？**
   - `18679` 是操作系统线程 ID（TID），说明 `engine1` 自始至终只有同一条 C++ 工作线程。
   - `OnCoreEvent` 通过局部 `ThreadEnv`（[native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp)）按需执行“Attach → 回调 → Detach”。每次 `AttachCurrentThread` 时，JVM 都会为这条原生线程新建一个 Java `Thread` 包装对象并分配递增名称（先 `Thread-3`，Detach 释放后下次变为 `Thread-4`）。
   - 工程取舍：低频控制事件按需 Attach/Detach 干净安全；高频媒体回调（如 60fps 帧回调）则应避免每帧重复 Attach/Detach，通常在工作线程入口 Attach 一次、退出前 Detach 一次。

4. **既然 `rtc_core::Run()` 已经在回调前释放了 `mutex`，为什么依然禁止在 C 回调栈上直接调用 `rtc_engine_destroy()`？**
   - 锁外回调只避免了**同一把 `mutex` 的重入死锁**（因此在回调里调 `start()` / `send()` / `stop()` 是安全的），但改变不了“当前执行栈就是 `worker` 线程自身”这一事实。
   - 若在回调栈上调用 `rtc_engine_destroy()`：
     1. 线程无法 `join()` 自己，否则必然死锁（或抛出 `resource_deadlock_would_occur`）；
     2. 虽然 [rtc_core.cpp](../app/src/main/cpp/core/rtc_core.cpp) 做了 `engine->worker.get_id() == std::this_thread::get_id()` 检查并返回 `RTC_E_STATE (-2)`，但 `Entry::~Entry()` 无法中止析构，仍会删除 `GlobalRef` 并释放 `Entry`，而底层 `rtc_engine` 线程仍在运行，下一轮回调就会触发 **Use-After-Free**。

下一课（第十一课）我们将继续完善实验 A 的 JNI 层：引入 `JNI_OnLoad` 全局保存 `JavaVM*` 与 **`RegisterNatives` 动态注册**，并接通 `rtc_engine_send` 的 `byte[]` 二进制数据收发闭环。
