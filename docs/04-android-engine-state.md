# Android 第四课 · 停止后，为什么还能用同一个编号启动 Engine

[第三课](03-android-engine-lifecycle.md)里，我们打开页面创建 Engine，点击文字退出页面时再销毁它。这次在中间加一个动作：用户暂时停止使用 Engine，过一会儿又想继续。Java 还握着原来的编号，能不能直接再调一次 `startEngine()`？

**可以。停止改变的是对象的运行状态，销毁才会让这个编号失效。** 本课先用一个布尔值练习这条规则。这里的“启动”只把 `running` 设为 `true`，还没有接入 WebRTC、打开摄像头或启动工作线程。

## 先看这次实测：两个 -2 和一次重新启动

这是 2026 年 12 月 13 日最后一次运行的 Logcat，保留了时间、进程号与线程号、标签和消息。读到每一行时，可以先猜一下此刻的 `running` 是什么值。

```text
20:15:19.703  4142-4142  RtcEngineLab  createEngine handle=1
20:15:19.703  4142-4142  RtcEngineLab  startEngine status=0
20:15:19.703  4142-4142  RtcEngineLab  startEngine again status=-2
20:15:19.703  4142-4142  RtcEngineLab  stopEngine status=0
20:15:19.703  4142-4142  RtcEngineLab  stopEngine status=-2
20:15:19.703  4142-4142  RtcEngineLab  restartEngine status=0
20:15:19.703  4142-4142  RtcEngineLab  stopEngine status=0
20:15:40.180  4142-4142  RtcEngineLab  destroyEngine handle=1 status=0
```

前七行来自 [MainActivity.java](../app/src/main/java/com/example/androidwebrtclab/MainActivity.java) 的 `onCreate()`。页面只创建了一次 Engine。拿到正数编号后，Java 在主线程上连续调用六次启停接口，每次等 JNI 返回后才打印结果。最后一行晚了约 20 秒，因为这段时间页面在等你点击中间的文字。

这里有个容易看错的地方：**`restartEngine` 是日志里的文字。** 找到打印它的那两行：

```java
status = NativeBridge.startEngine(engineHandle);
Log.i(TAG, "restartEngine status=" + status);
```

它和第一次启动调用的是同一个方法，参数也还是 `1`。三次启动分别返回了 `0`、`-2`、`0`，差别就在于调用前 C++ 对象的状态。我们沿着第二次启动走一遍，看看是哪一行代码做出了判断。

## 跟着第二次 startEngine(1) 走一遍

### 1. Java 交给 JNI 的是编号

[NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java) 增加了两个方法：

```java
public static native int startEngine(long handle);
public static native int stopEngine(long handle);
```

`static` 让页面可以直接用类名调用方法，`native` 表示实现由原生库提供。Java 的 `long handle` 到了 JNI 入口是 `jlong handle`，返回的 `jint` 由页面里的 `int status` 接住。注意分清两个变量：`engineHandle` 一直保存编号，`status` 每次都会被这次操作的结果覆盖。

### 2. JNI 找到同一个对象，借用它的指针

打开 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp)，找到以 `NativeBridge_startEngine` 结尾的函数。入口先排除非正数编号。传入 `1` 后，接着执行：

```cpp
std::lock_guard<std::mutex> lock(engine_table_mutex);

auto it = engine_table.find(handle);
if (it == engine_table.end()) {
    return RTC_E_STATE;
}

return rtc_engine_start(it->second.get());
```

`it->first` 是编号，`it->second` 是持有对象的 `EngineOwner`。调用 `get()` 取得 `rtc_engine*`，表里的智能指针继续持有这个对象。第一次启动没有移走表项，第二次查找自然还能找到它。

为什么锁一直持有到核心函数返回？如果查完表就解锁，另一个线程可能在调用 `rtc_engine_start()` 前销毁对象，留下一个悬空指针。这里的 `return` 会先求出函数返回值，再析构局部变量 `lock`，所以通过这张表执行的销毁操作要等本次调用结束。当前核心只做同步的状态检查和赋值，持锁时间很短。

### 3. Core 读出上一次留下的状态

[rtc_core.h](../app/src/main/cpp/core/rtc_core.h) 仍然只声明不透明类型 `rtc_engine`，对外增加 `rtc_engine_start()` 和 `rtc_engine_stop()`。打开 [rtc_core.cpp](../app/src/main/cpp/core/rtc_core.cpp)，第三课的空结构体现在有了一个成员：

```cpp
struct rtc_engine {
    bool running = false;
};
```

如果把 `running` 写成启动函数里的普通局部变量，每次进入函数都会重新初始化；如果写成全局变量，两个 Engine 就会共用同一个开关。把它放在对象里，每个 Engine 都能在两次调用之间独立记住自己的状态。

```cpp
int32_t rtc_engine_start(rtc_engine* engine) {
    if (engine == nullptr) {
        return RTC_E_ARGUMENT;
    }

    if (engine->running) {
        return RTC_E_STATE;
    }

    engine->running = true;
    return RTC_OK;
}
```

第一次启动把 `running` 从 `false` 改成了 `true`。第二次进来时，程序在 `if (engine->running)` 里就返回了。JNI 把这个结果原样交回 Java，所以你看到 `startEngine again status=-2`。**这次请求被拒绝后，第一次启动的结果依然有效。** 紧接着的第一次停止能成功，正好验证了这一点。

## 把六次调用还原成一张状态表

`rtc_engine_stop()` 的判断方向相反：如果 `!engine->running` 成立就拒绝停止，否则把它改成 `false`。下面每一行的“操作后”都是下一行的“操作前”。

| 同一个编号上的操作 | 操作前 | 返回值 | 操作后 |
| --- | --- | --- | --- |
| 第一次启动 | 已停止 | `0` | 运行中 |
| 重复启动 | 运行中 | `-2` | 运行中 |
| 第一次停止 | 运行中 | `0` | 已停止 |
| 重复停止 | 已停止 | `-2` | 已停止 |
| 重新启动 | 已停止 | `0` | 运行中 |
| 最后一次停止 | 运行中 | `0` | 已停止 |

这就是本课的**有限状态机**：对象存活期间只有“已停止”和“运行中”两种状态。当前状态和收到的操作一起决定返回值以及下一状态。创建让对象从“已停止”开始，销毁则结束对象的生命周期。

### 下次看到 -2，先判断是哪一层返回的

| 状态码 | 从 Java 调用启停接口时，可能走到的分支 |
| --- | --- |
| `RTC_OK = 0` | Core 完成了状态切换 |
| `RTC_E_ARGUMENT = -1` | JNI 发现编号小于等于零；Core 自身也会拒绝空指针 |
| `RTC_E_STATE = -2` | JNI 查不到这个正数编号，或 Core 拒绝重复启动、重复停止 |
| `RTC_E_INTERNAL = -3` | JNI 入口捕获了内部异常 |

单看 `stopEngine status=-2`，不能断定对象还在。把它和下一行的 `restartEngine status=0` 连起来看：中间没有创建新对象，同一个编号仍能启动成功，说明这次查表成功了，拒绝重复停止的是 Core。反过来，如果已经销毁再传入旧编号，JNI 在 `find()` 之后就会返回 `-2`，根本走不到 Core。这后一种情况是根据源码推演的。

## 点击文字时，为什么还要 destroy

最后一次 `stopEngine()` 返回后，页面上还能看到 **Hello from RTC Core**。这时 `engineHandle` 仍是 `1`，JNI 表里还有对应的 `unique_ptr`，C++ 对象的 `running` 是 `false`。这正是“已停止”和“已销毁”的区别。

页面注册了 `messageView.setOnClickListener(view -> finish());`。点击文字后，`finish()` 请求结束当前 Activity。在这次正常退出中，Android 随后调用 `onDestroy()`，页面才把编号交给 `NativeBridge.destroyEngine(engineHandle)`。

| 操作 | JNI 怎样使用智能指针 | 操作结束后 |
| --- | --- | --- |
| 启动或停止 | `it->second.get()` 借用指针 | 表项保留，下次可以继续使用原编号 |
| 销毁 | 锁内用 `std::move` 取走所有权并 `erase` 表项，锁外用 `owner.release()` 把指针交给 `rtc_engine_destroy()` | 核心执行 `delete engine`，原编号失效 |

`release()` 本身不会删除对象。最后一行日志里的 `handle=1` 是页面打印的原编号，`status=0` 表示销毁成功。页面在打印之后才把成员变量 `engineHandle` 清为 `0`。本次实验先停止再销毁；当前的 `rtc_engine_destroy()` 直接执行 `delete`，没有检查 `running`。

## 下次打开工程，怎样自己复现

1. 在 Android Studio 选择 **app** 和模拟器，点 **Run**。打开 **Logcat**，输入 `tag:RtcEngineLab`。
2. 先别点页面。找到 `createEngine handle=...`，记下正数编号。接下来六次启停的返回值应依次为 **0、-2、0、-2、0、0**。
3. 点击模拟器中央的 **Hello from RTC Core**。确认最后的 `destroyEngine` 与创建时编号一致，且 `status=0`。

> 本课遇到过一次 `Emulator failed to connect within 5 minutes`。当时 `adb devices` 显示模拟器为 `offline`，旧进程仍占着虚拟设备。先让旧实例退出，再从 **Device Manager → 设备右侧 ⋮ → Cold Boot** 跳过旧快照启动。等设备显示为 `device` 并进入 Android 桌面后再运行应用。这个问题发生在部署应用之前，与上面的 `-2` 是两回事。

复习时，试着把“重新启动”前的两次停止都遮住，预测下一次启动的返回值。此时第一次启动留下的 `running = true` 还在，所以再次启动会返回 `-2`。只要恢复其中一次成功的停止，下一次启动就能返回 `0`。整个过程都不需要重新创建对象。

现在页面还要自己保管编号，每次调用都要传入它，退出时还要记得清零。下一课会把这些操作收进 Java 的 `RtcEngine` 类，让页面可以直接写 `engine.start()`、`engine.stop()` 和 `engine.close()`。
