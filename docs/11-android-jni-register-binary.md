# Android 第十一课 · `JNI_OnLoad`、`RegisterNatives` 动态注册与二进制 `byte[]` 收发

[第十课](10-android-core-async-queue.md)把异步工作线程、命令队列和纯 C 回调下沉进了 [rtc_core.cpp](../app/src/main/cpp/core/rtc_core.cpp)，并且已经在核心里实现了 `rtc_engine_send()`。这一课**核心代码一行不动**，专注把 JNI 桥接层升级到可交付的工程形态：

1. 用 `JNI_OnLoad` + `RegisterNatives` 替换静态 `Java_com_...` 符号导出，全库只导出一个 `JNI_OnLoad`；
2. 用 `JNI_OnLoad` 全局保存 `JavaVM*`，让 `ThreadEnv` 不再依赖每个 `Entry` 单独保存 `vm`；
3. 把 `onNativeStarted` / `onNativeStopped` 收口为统一入口 `onNativeEvent(int event, byte[] data)`；
4. 打通 Java → JNI → `rtc_core` → JNI → Java 的二进制 `byte[]` 双向拷贝，验证 `00 FF 01 80` 往返无损。

## 一、为什么从静态命名升级为 `JNI_OnLoad` + `RegisterNatives`

前 10 课用的是 JNI 静态命名约定，每个原生函数都必须导出形如 `Java_com_example_androidwebrtclab_NativeBridge_startEngine` 的 C 符号。这种写法在工程变大后有三个痛点：

- 导出函数名冗长，且把大量实现符号直接暴露在 `.so` 的动态符号表里；
- 只有在 Java 第一次真正调用某个 `native` 方法时，虚拟机才去查找符号，签名写错会被推迟到运行时冷门分支才爆；
- 将来在 `CMakeLists.txt` 开启 `CXX_VISIBILITY_PRESET hidden` 隐藏内部符号时，静态导出反而增加了暴露面。

改成动态注册后，[native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp) 把 7 个 JNI 函数和 `kNativeMethods` 映射表全部收进匿名命名空间（内部链接），动态库对外**只导出 `JNI_OnLoad`**。当 [NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java) 执行 `System.loadLibrary("rtc_jni")` 时，Android 运行时自动调用 `JNI_OnLoad`：

```cpp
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
```

只要表里任何一条方法名或描述符写错，`RegisterNatives` 会在加载库的那一刻直接失败（Fail-Fast），不会拖到后面才报错。同时 `g_vm` 在进程加载 `.so` 时初始化一次，`ThreadEnv` 和 `InspectJniThreads` 都能直接使用它。

### 本工程的全部 8 个 JNI 方法描述符

| 方向 | Java 方法声明 | JNI 描述符 |
| --- | --- | --- |
| Java → C++ | `NativeBridge.helloFromCpp()` | `()Ljava/lang/String;` |
| Java → C++ | `NativeBridge.inspectJniThreads()` | `()Ljava/lang/String;` |
| Java → C++ | `NativeBridge.createEngine(RtcEngine)` | `(Lcom/example/androidwebrtclab/RtcEngine;)J` |
| Java → C++ | `NativeBridge.startEngine(long)` | `(J)I` |
| Java → C++ | `NativeBridge.sendData(long, byte[])` | `(J[B)I` |
| Java → C++ | `NativeBridge.stopEngine(long)` | `(J)I` |
| Java → C++ | `NativeBridge.destroyEngine(long)` | `(J)I` |
| C++ → Java | `RtcEngine.onNativeEvent(int, byte[])` | `(I[B)V` |

注意：`NativeBridge` 中的方法全部是 `static`，因此 C++ 函数第二个参数是 `jclass`；而 `RtcEngine.onNativeEvent` 是实例方法，JNI 使用 `GetMethodID` + `CallVoidMethod(entry->receiver, entry->on_event, event, payload)` 调用。

## 二、二进制 `byte[]` 跨 JNI 双向传递

### 1. Java → C++：`GetByteArrayRegion` 拷贝入队

打开 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp) 的 `SendData()`：

```cpp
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
```

这里选用 `GetByteArrayRegion` 而不是 `GetByteArrayElements`：前者直接把 Java 字节拷贝到局部 `std::vector<uint8_t>`，不需要在 GC 堆上钉住（pin）Java 数组，也不会遗漏成对的 `ReleaseByteArrayElements`。`rtc_engine_send()` 返回前已经把数据拷贝进命令队列，没有任何 Java 数组引用跨越这次调用存活。

当 Java 传入空数组 `byteArrayOf()` 时，`count == 0`，代码跳过 `GetByteArrayRegion` 并正常将 0 字节 `RTC_EVENT_DATA` 入队。

### 2. C++ → Java：`NewByteArray` + `SetByteArrayRegion` + `DeleteLocalRef`

在 `OnCoreEvent()` 中，核心回调传入借用指针 `(bytes, size)`。JNI 先防止 `size_t` 转 `jsize`（32 位有符号整数）发生截断，再构造新的 `jbyteArray` 传给 Java：

```cpp
if (size > static_cast<size_t>(std::numeric_limits<jsize>::max())) {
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
```

每次回调后立刻调用 `DeleteLocalRef(payload)` 释放局部引用，是原生回调线程避免局部引用表溢出的标准习惯。

### 3. 为什么 `00 FF 01 80` 在 Java 里打印为 `[0, -1, 1, -128]`

C++ 的 `uint8_t` 是无符号 8 位整数（`0 ～ 255`），而 Java 的 `byte`（对应 JNI 的 `jbyte`）固定是**有符号 8 位整数（`-128 ～ 127`）**。底层 8 个比特位在内存中一模一样：

| 原始十六进制 | C++ `uint8_t` | 二进制补码 | Java `byte` |
| --- | ---: | --- | ---: |
| `0x00` | `0` | `0000 0000` | `0` |
| `0xFF` | `255` | `1111 1111` | `-1` |
| `0x01` | `1` | `0000 0001` | `1` |
| `0x80` | `128` | `1000 0000` | `-128` |

因此看到 `signed=[0, -1, 1, -128]` 与 `hex=[00 FF 01 80]` 完全一致，就证明跨语言边界没有发生任何符号扩展错误或字节损坏。

### 4. Java SDK 与监听器收口

[RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java) 移除了旧的 `onNativeStarted()` 和 `onNativeStopped()`，新增 `send(byte[] data)` 与统一入口 `onNativeEvent(int event, byte[] data)`，按 `EVENT_STARTED (1)` / `EVENT_STOPPED (2)` / `EVENT_DATA (3)` 分发给 [RtcEngineListener.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngineListener.java) 的 `onStarted()`、`onStopped()` 和新增的 `onData(byte[] data)`。

## 三、12 月 30 日实测 Logcat 与多实例线程解读

在 Android Studio 运行 **app**，[KotlinMainActivity.kt](../app/src/main/java/com/example/androidwebrtclab/KotlinMainActivity.kt) 在 `onCreate()` 中对 `engine1` 依次入队 `start()`、`send([00 FF 01 80])`、`send([])`、`stop()`，随后创建 `engine2`、入队 `start()` 并立即 `close()`；约 8 秒后点击中央文字退出并关闭 `engine1`。以下是完整实测 Logcat（进程号 `5144`）：

```text
2026-12-30 00:12:29.123  5144-5144  RtcEngineLab  I  onCreate: KotlinMainActivity
2026-12-30 00:12:29.266  5144-5144  RtcEngineLab  I  [native] JNI_OnLoad RegisterNatives ok (count=7)
2026-12-30 00:12:29.268  5144-5144  RtcEngineLab  I  JNI thread info=main=attached, worker attach=ok, detach=ok
2026-12-30 00:12:29.269  5144-5144  RtcEngineLab  I  Engine created
2026-12-30 00:12:29.271  5144-5181  RtcEngineLab  I  [native] OnCoreEvent event=1, size=0
2026-12-30 00:12:29.271  5144-5144  RtcEngineLab  I  engine1 start queued=0
2026-12-30 00:12:29.271  5144-5144  RtcEngineLab  I  engine1 send queued=0
2026-12-30 00:12:29.271  5144-5144  RtcEngineLab  I  engine1 send empty queued=0
2026-12-30 00:12:29.271  5144-5144  RtcEngineLab  I  engine1 stop queued=0
2026-12-30 00:12:29.271  5144-5181  RtcEngineLab  I  onNativeEvent event=1 data=[] thread=Thread-3
2026-12-30 00:12:29.271  5144-5144  RtcEngineLab  I  Engine2 created
2026-12-30 00:12:29.271  5144-5144  RtcEngineLab  I  engine2 start queued=0
2026-12-30 00:12:29.272  5144-5144  RtcEngineLab  I  [native] destroyEngine handle=2 joining core worker
2026-12-30 00:12:29.272  5144-5181  RtcEngineLab  I  Kotlin onStarted thread=Thread-3
2026-12-30 00:12:29.272  5144-5181  RtcEngineLab  I  [native] OnCoreEvent event=3, size=4
2026-12-30 00:12:29.272  5144-5181  RtcEngineLab  I  onNativeEvent event=3 data=[0, -1, 1, -128] thread=Thread-4
2026-12-30 00:12:29.272  5144-5182  RtcEngineLab  I  [native] OnCoreEvent event=1, size=0
2026-12-30 00:12:29.274  5144-5181  RtcEngineLab  I  Kotlin onData signed=[0, -1, 1, -128] hex=[00 FF 01 80] thread=Thread-4
2026-12-30 00:12:29.274  5144-5181  RtcEngineLab  I  [native] OnCoreEvent event=3, size=0
2026-12-30 00:12:29.274  5144-5182  RtcEngineLab  I  onNativeEvent event=1 data=[] thread=Thread-5
2026-12-30 00:12:29.275  5144-5181  RtcEngineLab  I  onNativeEvent event=3 data=[] thread=Thread-6
2026-12-30 00:12:29.275  5144-5144  RtcEngineLab  I  [native] destroyEngine handle=2 finished
2026-12-30 00:12:29.275  5144-5144  RtcEngineLab  I  Engine2 closed
2026-12-30 00:12:29.275  5144-5181  RtcEngineLab  I  Kotlin onData signed=[] hex=[] thread=Thread-6
2026-12-30 00:12:29.275  5144-5181  RtcEngineLab  I  [native] OnCoreEvent event=2, size=0
2026-12-30 00:12:29.276  5144-5181  RtcEngineLab  I  onNativeEvent event=2 data=[] thread=Thread-7
2026-12-30 00:12:29.276  5144-5181  RtcEngineLab  I  Kotlin onStopped thread=Thread-7
2026-12-30 00:12:37.220  5144-5144  RtcEngineLab  I  [native] destroyEngine handle=1 joining core worker
2026-12-30 00:12:37.220  5144-5144  RtcEngineLab  I  [native] destroyEngine handle=1 finished
2026-12-30 00:12:37.220  5144-5144  RtcEngineLab  I  Engine closed
```

按三条线程拆开读，整段日志非常清晰：

| 线程号（PID-TID） | 角色 | 本次实测观察 |
| --- | --- | --- |
| `5144-5144` | Android 主线程 | 加载库触发 `JNI_OnLoad RegisterNatives ok (count=7)`，随后顺序发起入队与销毁 |
| `5144-5181` | `engine1`（`handle=1`）工作线程 | 严格按 FIFO 依次回调：`event=1` → `event=3 (4B: [0, -1, 1, -128] / [00 FF 01 80])` → `event=3 (0B: [])` → `event=2` |
| `5144-5182` | `engine2`（`handle=2`）工作线程 | 刚好在 `destroyEngine handle=2` 之前取出了 `event=1`；因 `engine2` 未注册监听器，仅打印 `onNativeEvent` 而没有 `Kotlin onStarted` |

### 现场拍到的两个并发细节

1. **为什么 `OnCoreEvent` 可以比 `queued=0` 更早打印？**
   `Log.i(TAG, "engine1 start queued=${currentEngine.start()}")` 会先执行 `currentEngine.start()` 求出返回值 `0`，再拼接字符串打日志。在 `Enqueue()` 执行完 `notify_one()` 的瞬间，工作线程 `5181` 在另一颗 CPU 核心上被立即唤醒并先打印了 `OnCoreEvent`，主线程稍后才打印 `queued=0`。
2. **`destroyEngine` 等待“在途回调”完成才删全局引用**：
   `29.272` 主线程进入 `destroyEngine handle=2 joining core worker` 时，`5182` 正在执行 `engine2` 的 `event=1` 回调。主线程阻塞在 `worker.join()` 等了约 **3 毫秒**，直到 `29.274` `5182` 执行完 `onNativeEvent` 并退出 `Run()`，主线程才在 `29.275` 释放 `GlobalRef` 并打印 `destroyEngine handle=2 finished` 和 `Engine2 closed`。

## 四、本课踩过的坑与代码排查记录

| 现象或报错 | 原因 | 修正 |
| --- | --- | --- |
| `Cannot initialize 'const JNINativeMethod *' with 'JNINativeInterface[7]'` | IDE 自动补全选错了类型名（`JNINativeInterface` 是 `JNIEnv` 底层函数表） | 改为 `JNINativeMethod kNativeMethods[]` |
| 首轮实测返回 `signed=[0, -1, 1, 0]` / `hex=[00 FF 01 00]` | 测试数据最后一字节误写成了 `0x00.toByte()` | 改为 `0x80.toByte()` 后复测得到 `[0, -1, 1, -128]` / `[00 FF 01 80]` |
| `HelloFromCpp` ～ `kNativeMethods` 暴露在全局命名空间 | `native_bridge.cpp` 中 `} // namespace` 提前闭合在 `OnCoreEvent` 之后 | 将 `} // namespace` 移到 `kNativeMethods` 之后、`JNI_OnLoad` 之前，确保仅导出 `JNI_OnLoad` |
| 旧方法残留 | 合并为 `onNativeEvent` 后，`RtcEngine` 中仍留有未使用的 `onNativeStarted`/`onNativeStopped` | 清理旧方法与未使用的局部变量 |

## 五、复习检查

1. **如果把 `kNativeMethods` 里 `sendData` 的签名误写成 `"(J[B)V"`，程序会在哪一步失败，和静态 `Java_...` 命名相比报错时机有什么不同？**
   - 会在 [NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java) 执行 `System.loadLibrary("rtc_jni")` 加载 `.so`、进入 `JNI_OnLoad()` 调用 `env->RegisterNatives(...)` 时**立刻失败**（抛出 `NoSuchMethodError` / `UnsatisfiedLinkError`，`JNI_OnLoad` 返回 `JNI_ERR`），属于 **Fail-Fast（启动即暴露）**。
   - 对比静态 `Java_...` 命名：加载 `.so` 时不校验方法签名，直到运行期第一次真正调用 `NativeBridge.sendData(...)` 时才按命名查找符号并报错；若该路径较冷门，缺陷可能拖到上线后才暴露。

2. **为什么 `SendData` 优先用 `GetByteArrayRegion` 而不是 `GetByteArrayElements`？**
   - 在 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp) 中，`GetByteArrayRegion` 直接把 Java `byte[]` 拷贝进局部 `std::vector<uint8_t>`，**无需配对调用 `ReleaseByteArrayElements`**（杜绝异常或提前 `return` 导致的泄漏），也不会在 GC 堆上钉住（pin）Java 数组影响垃圾回收。
   - 且后续 `rtc_engine_send()` 本身就需要把字节拷贝进跨线程命令队列，直接拷贝语义更清晰安全（只有在超大零拷贝媒体帧等场景下才会考虑 `DirectByteBuffer`）。

3. **为什么多实例调试时，即使 `OnCoreEvent` 没打 `handle`，也能从实测 Logcat 确定 `5144-5182` 属于 `engine2`？**
   - 从实测日志有三条互相印证的证据：
     1. **出现时机**：`engine1` 创建并入队后先活跃的是 `5144-5181`；`Engine2 created` 与 `engine2 start` 之后才出现新的工作线程 `5144-5182`；
     2. **事件序列**：`5144-5181` 完整执行了 `engine1` 的 4 条命令（`event=1 → event=3(4B) → event=3(0B) → event=2`），而 `5144-5182` 只收到 1 条 `event=1`（对应 `engine2` 只调用了 `start()`）；
     3. **监听器与销毁同步**：`5144-5182` 打印了 `onNativeEvent` 却没有打印 `Kotlin onStarted`（代码未给 `engine2` 注册 listener），并且主线程在 `29.272` 进入 `destroyEngine handle=2 joining core worker` 后，一直等到 `29.274` `5144-5182` 执行完回调退出，才在 `29.275` 打印 `destroyEngine handle=2 finished`。

4. **如果 `OnCoreEvent` 忘记调用 `DeleteLocalRef(payload)`，在长时间高频回调场景下可能出现什么问题？**
   - 会引发 **JNI 局部引用表溢出（Local Reference Table Overflow）** 导致进程崩溃，同时拖住 `jbyteArray` 无法及时被 GC 回收造成内存泄漏。
   - 原因：普通 Java 调 Native 方法返回时 JVM 会自动清理该帧的局部引用；但在 C++ 原生线程主动 Attach 回调 Java 的路径上，若线程长期保持 Attach（例如后续高频回调改为常驻 Attach）或单次回调循环中反复创建对象，不主动 `DeleteLocalRef` 会导致局部引用持续堆积直至撑爆上限。

目前 `Kotlin onStarted` / `onData` / `onStopped` 仍然直接跑在 `rtc_core` 的 C++ 工作线程上，既不能直接更新 Android 页面控件，也不能在回调里安全调用 `engine.close()`。下一课（第十二课）我们将在 Java `RtcEngine` 中加入**专用单线程 `ExecutorService` 事件队列**解耦原生回调栈，并把页面升级为带按钮与实时日志区的可交互调试页。
