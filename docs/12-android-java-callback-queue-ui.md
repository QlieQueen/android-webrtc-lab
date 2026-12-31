# Android 第十二课 · Java 专用 `ExecutorService` 事件队列防死锁与可交互调试页

[第十一课](11-android-jni-register-binary.md)打通了 `JNI_OnLoad`、`RegisterNatives` 和 `byte[]` 双向收发，但当时业务监听器 `onStarted` / `onData` / `onStopped` 仍然直接跑在 `rtc_core` 的 C++ 工作线程上。这会留下三个隐患：

1. **在监听器里直接调用 `engine.close()`**：会落到 `rtc_core` 工作线程自己 `join()` 自己，触发自毁拒绝与 `Entry` 悬空风险（第十课思考题）；
2. **主线程调用 `synchronized close()` 等 `join()`，同时监听器里调用 `synchronized stop()` / `send()`**：两条线程形成锁反转死锁；
3. **在监听器里直接更新 Android 控件**：非主线程操作 View 树会直接抛出 `CalledFromWrongThreadException`。

本课 **C++ 层（`rtc_core.{h,cpp}`、`native_bridge.cpp`）和 `NativeBridge.java` 一行不动**，只在 Java SDK 层与 Kotlin 页面层完成两项升级：引入 Java 专用单线程事件队列解耦原生回调栈，并把单文字页面升级为可反复验证的交互调试台。

## 一、三线程流水线：每一条线程只干自己的事

```text
1. C++ 核心工作线程（Thread-3 / Thread-4 ...）
   └─ OnCoreEvent → RtcEngine.onNativeEvent(int event, byte[] data)
      [不加 synchronized；只判断 closed 后把任务投入 Java 队列，微秒级返回]
              │
              ▼ 单线程 FIFO 队列
2. Java 专用回调派发线程（rtc-callback）
   └─ 再次检查 !closed → 调用 RtcEngineListener.onStarted / onData / onStopped
      [允许业务方在这里安全调用 engine.close() 或 engine.stop()，不在 C++ 线程栈上]
              │
              ▼ 页面更新界面时
3. Android 主线程（main，经 runOnUiThread 切换）
   └─ 安全更新屏幕上的 ScrollView / TextView 日志区与按钮状态
```

## 二、Java SDK 如何解耦原生回调栈：[RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java)

### 1. 命名的单线程 `ExecutorService`

```java
private final ExecutorService callbacks = Executors.newSingleThreadExecutor(runnable -> {
    Thread thread = new Thread(runnable, "rtc-callback");
    thread.setDaemon(true);
    return thread;
});
```

使用单线程线程池有两个直接收益：
- 严格保留 C++ 核心发出事件的 **FIFO 顺序**（`STARTED → DATA → STOPPED` 不会乱序）；
- 线程名固定为 `rtc-callback`，在 Logcat 中一眼就能与主线程 `main` 和 C++ 临时 Attach 线程 `Thread-X` 区分开。

### 2. `onNativeEvent` 只入队、不持锁、不跑用户代码

```java
private void onNativeEvent(int event, byte[] data) {
    Log.i(TAG, "onNativeEvent event=" + event
        + " data=" + Arrays.toString(data)
        + " thread=" + Thread.currentThread().getName());

    if (closed) {
        return;
    }

    try {
        callbacks.execute(() -> {
            if (closed) {
                return;
            }
            RtcEngineListener currentListener = listener;
            if (currentListener == null) {
                return;
            }

            if (event == EVENT_STARTED) {
                currentListener.onStarted();
            } else if (event == EVENT_STOPPED) {
                currentListener.onStopped();
            } else if (event == EVENT_DATA) {
                currentListener.onData(data);
            }
        });
    } catch (RejectedExecutionException ignored) {
        // close() 可能在判断 closed 之后刚好调用了 callbacks.shutdownNow()
    }
}
```

这里有四处关键细节：
- `onNativeEvent` **没有 `synchronized`**：即便另一条线程正在 `synchronized close()` 中等待 `destroyEngine()` 的 C++ `join()`，C++ 工作线程在 `onNativeEvent` 里也绝不会去抢 `RtcEngine` 的对象锁。
- **双重 `closed` 检查**：入队前检查一次减少无用提交；在 `rtc-callback` 真正执行前再检查一次，拦截掉已经进队列但尚未执行的过时事件。
- **捕获 `RejectedExecutionException`**：`close()` 可能在 `if (closed)` 检查与 `callbacks.execute(...)` 之间调用 `shutdownNow()`，属于关闭窗口期的正常竞态，静默忽略即可。
- **创建失败不漏线程**：构造函数中若 `NativeBridge.createEngine(this)` 返回 `0`，会先设置 `closed = true` 并调用 `callbacks.shutdownNow()` 再抛异常。

### 3. `close()` 的顺序与诚实的并发契约

```java
@Override
public synchronized void close() {
    if (closed) {
        return;
    }
    closed = true;

    long handleToDestroy = nativeHandle;
    nativeHandle = 0;
    listener = null;

    int status = 0;
    try {
        if (handleToDestroy != 0) {
            status = NativeBridge.destroyEngine(handleToDestroy);
        }
    } finally {
        callbacks.shutdownNow();
    }

    if (status != 0) {
        throw new IllegalStateException(
                "Failed to destroy RTC engine, status=" + status);
    }
}
```

`close()` 必须明确区分**能保证的**和**不能保证的**边界：

| 语义项 | `close()` 是否保证 | 原因 |
| --- | --- | --- |
| C++ 核心工作线程已彻底退出、JNI 全局引用已释放 | **保证** | `NativeBridge.destroyEngine()` 同步 `join()` 核心线程后才返回 |
| Java 队列里尚未开始执行的事件不再派发给 listener | **保证** | 先置 `volatile boolean closed = true`，随后 `callbacks.shutdownNow()` 清空待执行队列 |
| 另一条线程调用 `close()` 时，已经在 `rtc-callback` 上开始运行的某个 Java listener 立即终止或已结束 | **不保证** | 不能在 `close()` 中调用 `callbacks.awaitTermination()`——否则当业务方在 `rtc-callback` 回调内部自己调用 `close()` 时，会立刻触发自己等自己的死锁；同时 `shutdownNow()` 只发协作式 `interrupt()`，无法强杀正在运行的 Java 业务代码 |

同时要注意 `shutdown()` 与 `shutdownNow()` 的区别：`shutdown()` 只是不再接收新任务，仍会把队列里剩余任务逐一取出；`shutdownNow()` 则会直接清空待执行队列并中断空闲线程，更符合关闭时快速收口的要求。

## 三、把页面升级为可交互调试台

[activity_main.xml](../app/src/main/res/layout/activity_main.xml) 改为纵向 `LinearLayout`（保留 `main` 和 `message_text` 两个 ID，确保旧的 [MainActivity.java](../app/src/main/java/com/example/androidwebrtclab/MainActivity.java) 仍能正常编译），并新增三个实验按钮与一个可滚动的 `monospace` 日志区：

1. **按钮 1（`btn_run_echo`）**：关闭旧 Engine → 新建 `RtcEngine` → 注册监听器 → 依次入队 `start()`、`send(00 FF 01 80)`、`send([])`、`stop()`，可反复点击测试重建；
2. **按钮 2（`btn_close_in_callback`）**：新建临时 `RtcEngine`，故意在 **`listener.onData()` 回调内部直接调用 `tempEngine.close()`**，验证解耦后既不自 `join` 报错也不死锁，且后续已入队的 `onStopped` 被拦截；
3. **按钮 3（`btn_close_engine`）**：手动关闭当前 `engine`，释放原生资源。

在 [KotlinMainActivity.kt](../app/src/main/java/com/example/androidwebrtclab/KotlinMainActivity.kt) 中，所有写屏日志统一经过 `appendLog()`：

```kotlin
private fun appendLog(text: String) {
    Log.i(TAG, text)
    runOnUiThread {
        if (isDestroyed) {
            return@runOnUiThread
        }
        if (logText.length() > 16_000) {
            logText.text = ""
        }
        logText.append(text + "\n")
        logScroll.post {
            logScroll.fullScroll(View.FOCUS_DOWN)
        }
    }
}
```

因为 `RtcEngineListener` 的回调运行在 `rtc-callback` 线程而非主线程，`runOnUiThread` 把界面更新投递回主线程，并在更新前检查 `isDestroyed`，同时把界面文本长度限制在 16,000 字符以内避免无限增长。

## 四、12 月 31 日实测 Logcat 与关键证据

在模拟器上依次点击 **按钮 1 → 按钮 2 → 按钮 3 → 连续 3 次按钮 1**，以下是实测 Logcat 关键节选（进程号 `18318`）：

### 1. 按钮 1：三线程流水线清晰分离（`handle=1`）

```text
02:09:37.266 18318-18318 RtcEngineLab I  --- 1. C ABI echo start ---
02:09:37.268 18318-18458 RtcEngineLab I  [native] OnCoreEvent event=1, size=0
02:09:37.268 18318-18458 RtcEngineLab I  onNativeEvent event=1 data=[] thread=Thread-3
02:09:37.269 18318-18458 RtcEngineLab I  [native] OnCoreEvent event=3, size=4
02:09:37.270 18318-18458 RtcEngineLab I  onNativeEvent event=3 data=[0, -1, 1, -128] thread=Thread-4
02:09:37.271 18318-18459 RtcEngineLab I  onStarted thread=rtc-callback
02:09:37.275 18318-18459 RtcEngineLab I  onData signed=[0, -1, 1, -128] hex=[00 FF 01 80] thread=rtc-callback
02:09:37.275 18318-18458 RtcEngineLab I  onNativeEvent event=3 data=[] thread=Thread-5
02:09:37.276 18318-18458 RtcEngineLab I  onNativeEvent event=2 data=[] thread=Thread-6
02:09:37.276 18318-18459 RtcEngineLab I  onData signed=[] hex=[] thread=rtc-callback
02:09:37.276 18318-18459 RtcEngineLab I  onStopped thread=rtc-callback
```

三条线程一目了然：`18318` 是主线程、`18458` 是 C++ 核心工作线程、`18459` 是 Java `rtc-callback` 线程。

### 2. 按钮 2：回调内部 `close()` 成功解毒并拦住已入队的 `STOPPED`（`handle=2`）

```text
02:09:39.266 18318-18318 RtcEngineLab I  --- 2. Close inside onData callback ---
02:09:39.270 18318-18462 RtcEngineLab I  SelfClose onStarted thread=rtc-callback
02:09:39.271 18318-18461 RtcEngineLab I  onNativeEvent event=3 data=[10, 11] thread=Thread-8
02:09:39.271 18318-18461 RtcEngineLab I  [native] OnCoreEvent event=2, size=0
02:09:39.272 18318-18461 RtcEngineLab I  onNativeEvent event=2 data=[] thread=Thread-9
02:09:39.272 18318-18462 RtcEngineLab I  SelfClose onData hex=[0A 0B] thread=rtc-callback -> calling close()
02:09:39.273 18318-18462 RtcEngineLab I  [native] destroyEngine handle=2 joining core worker
02:09:39.273 18318-18462 RtcEngineLab I  [native] destroyEngine handle=2 finished
02:09:39.274 18318-18462 RtcEngineLab I  SelfClose close() returned cleanly!
```

这里现场拍到了最能说明问题的一幕：
- `39.272` 时，C++ 线程 `18461` 已经把 `event=2`（`STOPPED`）放进了 Java 事件队列；
- 紧接着 `rtc-callback` 线程 `18462` 在 `SelfClose onData` 中调用 `tempEngine.close()`，由 **`18462`** 去 `join()` C++ 线程 **`18461`**（不再是线程自 `join`），耗时不到 1 毫秒安全返回；
- 已经排在 Java 队列里的 `event=2` 被 `closed = true` 拦截，`SelfClose onStopped` 没有触发。

### 3. 按钮 3 与连续重建（`handle=1, 3, 4, 5`）

```text
02:09:42.354 18318-18318 RtcEngineLab I  [native] destroyEngine handle=1 joining core worker
02:09:42.355 18318-18318 RtcEngineLab I  [native] destroyEngine handle=1 finished
02:09:42.356 18318-18318 RtcEngineLab I  Engine closed (Manual close)
...
02:09:45.439 18318-18318 RtcEngineLab I  [native] destroyEngine handle=3 joining core worker
02:09:45.440 18318-18318 RtcEngineLab I  [native] destroyEngine handle=3 finished
02:09:45.440 18318-18318 RtcEngineLab I  Engine closed (Recreate engine)
...
02:09:46.234 18318-18318 RtcEngineLab I  [native] destroyEngine handle=4 joining core worker
02:09:46.234 18318-18318 RtcEngineLab I  [native] destroyEngine handle=4 finished
02:09:46.234 18318-18318 RtcEngineLab I  Engine closed (Recreate engine)
```

反复点击按钮 1 和按钮 3，`handle` 依次分配到 `5`，每次关闭旧实例都在 1 毫秒内完成回收，页面日志区与 Logcat 同步刷新，无崩溃、无死锁。

## 五、复习检查

1. **如果 `RtcEngine.onNativeEvent()` 加上 `synchronized`，在什么场景下会立刻和 `close()` 产生死锁？**
   - 当主线程（或其他外部线程）调用 `synchronized close()` 与 C++ 工作线程在途触发 `onNativeEvent()` 并发发生时，会立刻产生**对象锁 + `join()` 反转死锁**：
     1. 外部线程持有 `RtcEngine` 的 `this` 监视器锁进入 `NativeBridge.destroyEngine()`，阻塞在 C++ 层的 `worker.join()`（期间不会释放 `this` 锁）；
     2. C++ 工作线程刚好在退出前回调 `RtcEngine.onNativeEvent()`，尝试获取同一把 `this` 锁；
     3. 两条线程互相等待对方释放条件，永久卡死。
   - 因此 [RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java) 中 `onNativeEvent()` 绝不能加 `synchronized`，仅靠 `volatile boolean closed` 与捕获 `RejectedExecutionException` 处理关闭竞态。

2. **为什么按钮 2 在 `onData` 回调里直接调 `close()` 不再触发第十课所说的自 `join` 错误？**
   - 因为执行线程已经彻底解耦：C++ 工作线程（如 `18461`）在 `onNativeEvent()` 里只负责把任务提交给 `callbacks` 队列便立刻返回；业务监听器 `onData()` 运行在独立的 Java 单线程 `rtc-callback`（如 `18462`）上。
   - 在 `onData()` 中调用 `tempEngine.close()` 时，是 Java 线程 `18462` 去 `join()` C++ 工作线程 `18461`——两条完全不同的 OS 线程，不会触发 `rtc_engine_destroy` 的同线程自毁检查，也能正常等待核心线程退出并借助 `closed = true` 拦截后续已入队的 `onStopped`。

3. **为什么 `RtcEngine.close()` 不能调用 `callbacks.awaitTermination()` 等待 Java 回调线程结束？**
   - 这会导致**Java 侧的自等待死锁**：一旦业务方在 `rtc-callback` 线程内部（如按钮 2 的 `onData()` 回调里）调用 `engine.close()`，若 `close()` 执行 `callbacks.awaitTermination(...)`，就会变成 `rtc-callback` 线程阻塞等待自己退出，必然卡死到超时。
   - 因此 [RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java) 的 `close()` 只保证同步 `join()` C++ 核心线程、置 `closed = true` 并调用 `callbacks.shutdownNow()` 清空待执行队列，而不阻塞等待已在运行中的 Java listener 返回。

4. **为什么 `KotlinMainActivity` 在监听器回调里不能直接调用 `logText.append(...)`，而必须经过 `runOnUiThread`？**
   - Android 的 View 树不是线程安全的，`ViewRootImpl.checkThread()` 强制要求只有创建视图的原始线程（Android 主线程 `main`）才能修改 UI 控件。
   - `RtcEngineListener` 的回调运行在后台线程 `rtc-callback` 上，直接调用 `logText.append(...)` 会抛出 `CalledFromWrongThreadException` 导致崩溃；通过 [KotlinMainActivity.kt](../app/src/main/java/com/example/androidwebrtclab/KotlinMainActivity.kt) 的 `appendLog()` 使用 `runOnUiThread` 切回主线程（并检查 `isDestroyed`）才能安全更新界面。

至此，实验 A 的代码逻辑已经全部打通。下一课（第十三课）将完成实验 A 的工程化收官：在 CMake 中拆分 `librtc_core.so` 与 `librtc_jni.so`（`CXX_VISIBILITY_PRESET hidden` + `c++_shared`），抽离独立的 `:sdk` 模块打 **Release AAR**，验证 **R8 混淆规则** 与 **16 KB 页对齐**，并补充 `DirectByteBuffer` 大块内存传递边界。
