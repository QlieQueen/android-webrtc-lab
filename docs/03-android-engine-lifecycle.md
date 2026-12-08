# Android 第三课 · 用同一个编号找回并释放 C++ Engine

第二课里的问候语一次调用就取回来了。使用 xrtc 时，页面打开就可能需要创建一个 Engine，等用户退出时才释放它。第一次 JNI 调用早已返回，**第二次调用凭什么能找到当初的那个对象？** 在这次实验里，你打开页面会创建一个 Engine，点击文字关闭页面时会释放它。用这两个动作，可以观察对象怎样存活、最后又由谁释放。 [回顾第二课](02-android-rtc-core.md)

下面是你第二次运行时的两条 Logcat 记录，保留了时间、进程与线程号、标签和消息。第一行的 `1` 是 Java 拿到的编号。约 4.9 秒后，页面交回同一个编号，第二行的 `status=0` 表示释放成功。

```text
01:12:46.555  4267-4267  RtcEngineLab  createEngine handle=1
01:12:51.469  4267-4267  RtcEngineLab  destroyEngine handle=1 status=0
```

## 这几秒钟里，对象到底存在哪里

| 位置 | 这层保存什么 | 下一次调用怎样用它 |
| --- | --- | --- |
| Java 页面 | 成员变量 `long engineHandle`，例如 `1` | 页面对象在 `onCreate()` 结束后继续存在，`onDestroy()` 可以读回这个字段 |
| JNI 层 | 进程内的 `engine_table`，把 `jlong` 编号映射到 `EngineOwner` | 传回编号即可查找表项。`EngineOwner` 是带核心销毁函数的 `unique_ptr`，负责持有对象 |
| C++ 核心 | 在堆上创建的 `rtc_engine` 实例 | 核心用 `rtc_engine*` 指向它，最后通过 `rtc_engine_destroy()` 释放它 |

因此，“句柄”在代码中有两个具体含义。**Java 手里的句柄是查表用的整数，核心 C 接口的句柄是一个不透明指针。** JNI 的表记录了二者的对应关系。

## 创建时，从页面一路走到核心

页面在 `onCreate()` 中执行 `engineHandle = NativeBridge.createEngine();`。把结果放在成员变量里，是因为另一个页面回调还要用到它。Java 的声明是 `public static native long createEngine();`，因此 JNI 创建入口最终要给页面一个 `jlong`。 [MainActivity.java](../app/src/main/java/com/example/androidwebrtclab/MainActivity.java) · [NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java)

**先在 C++ 核心创建实例。** 头文件公开了下面三行。调用方只知道类型名，就足够保存和传递 `rtc_engine*`。完整类型定义在 `.cpp` 中，这一课的 `struct rtc_engine {};` 即使还没有字段，也可以创建有独立生命周期的对象。 [rtc_core.h](../app/src/main/cpp/core/rtc_core.h) · [rtc_core.cpp](../app/src/main/cpp/core/rtc_core.cpp)

```c
typedef struct rtc_engine rtc_engine;
int32_t rtc_engine_create(rtc_engine** out_engine);
int32_t rtc_engine_destroy(rtc_engine* engine);
```

JNI 先准备局部变量 `rtc_engine* raw_engine = nullptr;`，再调用 `rtc_engine_create(&raw_engine)`。这里传入的是指针变量自身的地址，所以核心可以通过 `*out_engine = new (std::nothrow) rtc_engine{};` 把新对象的地址写回这个变量。`rtc_engine**` 这个输出参数解决了怎样交付对象的问题，函数返回值则用来报告操作状态。核心返回 `0` 时，地址已经在 `raw_engine` 里。

**再给实例登记编号。** JNI 用 `EngineOwner owner(raw_engine, &rtc_engine_destroy);` 接管对象，随后持有 `engine_table_mutex` 完成下面几行。计数从 `0` 开始，因此第一次分配 `1`。同一把锁保护编号和句柄表，两个线程同时创建时会依次领到各自的编号。 [JNI 创建与销毁入口](../app/src/main/cpp/native_bridge.cpp)

```cpp
const jlong id = last_engine_id + 1;
engine_table.emplace(id, std::move(owner));
last_engine_id = id;
return id;
```

这里的 `std::move` 把所有权从局部变量移进表项。JNI 函数返回时，局部变量结束，表项继续持有 Engine。再读第一行日志就能分清两个数的来历。**内层 C 函数返回状态码 `0` 表示创建成功，外层 Java 方法拿到正数 `1` 表示“这就是你的 Engine 编号”。** 创建失败时，Java 的 `createEngine()` 返回 `0`，表示没有取得有效编号。

## 点击文字以后，谁真正执行了 delete

页面把中央的问候语设成了点击目标。点击它会调用 `finish()`，请求 Android 正常结束当前 Activity。Android 随后调用同一个页面对象的 `onDestroy()`。此时 `engineHandle` 里还保存着 `1`，于是页面调用 `NativeBridge.destroyEngine(engineHandle)`。

JNI 持有锁，按编号找到表项，接着取走其中的对象。

```cpp
owner = std::move(it->second);
engine_table.erase(it);
```

第一行把对象的所有权移回局部变量 `owner`，第二行擦掉表里已移空的记录。此时编号已失效，对象仍由 `owner` 持有。离开锁的作用域后才执行 `return rtc_engine_destroy(owner.release());`。其中 `release()` 交出裸指针，接着由核心的 `delete engine;` 结束对象的生命周期。这样的顺序既让后来的调用查不到旧编号，也让对象的销毁在锁外完成。

Java 收到状态码，先把原编号和状态写进日志，成功后再将 `engineHandle` 清为 `0`。因此第二行日志能同时告诉你“释放的是哪一个对象”和“释放是否成功”。

| 读哪个接口的返回值 | 成功 | 其他结果在本课源码中的含义 |
| --- | --- | --- |
| 核心 `rtc_engine_create(&raw_engine)` | `0`，对象地址写入输出参数 | `-1` 表示 `out_engine` 为空指针，`-3` 表示分配失败 |
| Java `NativeBridge.createEngine()` | 正数，表示已登记的编号 | `0` 表示未取得有效编号 |
| Java `NativeBridge.destroyEngine(handle)` | `0`，核心已释放对象 | `-1` 表示传入非正数，`-2` 表示查不到这个正数编号，`-3` 表示 JNI 捕获了内部异常 |

举个推演的例子。第一次把已登记的 `1` 交回去，正常会得到 `0`。如果再次把 `1` 传给 JNI，查表就会返回 `-2`。上面的实测日志记录的是第一次成功释放。

## 下次怎样自己验证

1. 在 Android Studio 选 **app** 和模拟器，点 **Run**。打开 **View → Tool Windows → Logcat**，在搜索框输入 `tag:RtcEngineLab`。
2. 页面显示 `Hello from RTC Core` 时，读第一行 `createEngine handle=...`，记住这个正数。
3. **点击模拟器中央的这句话**，让实验按 `finish() → onDestroy()` 的路径关闭页面。再看 `destroyEngine` 的编号是否相同、`status` 是否为 `0`。

两次实测中，第一次的进程号是 `2303`，第二次是 `4267`，两次创建都得到 `handle=1`。每个应用进程加载原生库时，都会建立自己的表并把 `last_engine_id` 初始化为 `0`。如果在同一进程内释放第一个 Engine 后再创建，按现有代码，编号会继续到 `2`。所以跨两次 Java 调用可以保存编号，换了进程则要重新创建对象。

复习时，从第二行日志找到 `onDestroy()`，再追到 JNI 的 `erase` 和核心的 `delete`。你会沿途找到三个问题的答案。**谁记住编号？页面。谁在两次调用之间持有对象？JNI 的句柄表。谁真正释放内存？创建对象的 C++ 核心。**
