# Android 第五课 · 从一个 long 句柄到 Java 的 RtcEngine 对象

[第四课](04-android-engine-state.md)结束时，页面每次启动都要写 `NativeBridge.startEngine(engineHandle)`。如果再写一个页面，它也得知道如何申请编号、保存编号、检查编号、销毁对象。两个页面只要有一个忘了释放，JNI 表就会一直持有那个 C++ 对象。

第五课把这套规则集中到了 [RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java)。**页面决定什么时候使用和关闭 Engine，Java 封装类负责管理编号，C++ 核心负责判断能否启停。** 复习时，先看页面上同一个操作的两种写法：

| 页面要做的事 | 第四课 | 第五课 |
| --- | --- | --- |
| 保存跨越两个页面回调的成员 | `private long engineHandle;` | `private RtcEngine engine;` |
| 在 `onCreate()` 中创建 | `engineHandle = NativeBridge.createEngine();` | `engine = new RtcEngine();` |
| 启动和停止 | `NativeBridge.startEngine(engineHandle)`、`NativeBridge.stopEngine(engineHandle)` | `engine.start()`、`engine.stop()` |
| 在 `onDestroy()` 中释放 | `NativeBridge.destroyEngine(engineHandle)` | `engine.close()` |

## 从 new RtcEngine() 开始，数一数有几个对象

打开 [MainActivity.java](../app/src/main/java/com/example/androidwebrtclab/MainActivity.java)。类里的 `private RtcEngine engine;` 只声明了一个引用字段，初始值是 `null`。熟悉 C++ 的话，注意它和直接声明一个按值存放的 C++ 成员对象不同。真正执行构造函数的是 `onCreate()` 中的这句：

```java
engine = new RtcEngine();
```

Java 创建了一个 `RtcEngine` 包装对象。它的构造函数调用 [NativeBridge.createEngine()](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java)，沿用第三课的 JNI 代码，创建另一个对象：C++ 的 `rtc_engine`。假设这次登记的编号是 1，构造完成后的关系如下：

```text
MainActivity.engine                 页面保存 Java 对象引用
    ↓
RtcEngine.nativeHandle = 1          Java 包装对象保存编号
    ↓ 用 1 查表
engine_table[1] → EngineOwner       JNI 的 unique_ptr 持有 C++ 对象
    ↓
rtc_engine { running = false }      C++ 对象保存运行状态
```

`nativeHandle` 是私有字段，里面的数字用来查表。页面拿不到这个字段，也不必把它当作 C++ 地址来处理。页面中仍然能看到 `NativeBridge.helloFromCpp()`，那是给 `TextView` 取问候语的旧实验，与 Engine 的生命周期无关。

如果创建失败，JNI 返回 `0`，构造函数就抛出 `IllegalStateException`。此时右侧的 `new RtcEngine()` 没有正常完成，赋值也没有发生。页面在 `catch` 中记录异常，调用 `finish()` 请求关闭，再用 `return` 结束当前的 `onCreate()`，避免继续执行后面的启停测试。

## 同样是 start()，为什么有时返回 -2，有时却抛异常

看 [RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java) 的这两个方法。要理解它们，先从括号里的 `requireHandle()` 读起：

```java
private long requireHandle() {
    if (nativeHandle == 0) {
        throw new IllegalStateException("RTC engine is closed");
    }

    return nativeHandle;
}

public synchronized int start() {
    return NativeBridge.startEngine(requireHandle());
}
```

**第一次启动成功后，再启动一次。** 这时编号还在，`requireHandle()` 把编号交给 `NativeBridge.startEngine()`。[JNI](../app/src/main/cpp/native_bridge.cpp) 查到对象，用 `it->second.get()` 借用指针，调用 [rtc_engine_start()](../app/src/main/cpp/core/rtc_core.cpp)。核心发现 `running` 已经是 `true`，返回 `RTC_E_STATE`。这个 `-2` 一路返回给页面的 `int status`，原有的运行状态保留下来。

**成功关闭后，再启动一次。** 这时 Java 对象仍然可以存在，但内部编号已清零。Java 要先算出实参，才能调用 `NativeBridge.startEngine()`。现在 `requireHandle()` 直接抛异常，调用在进入 JNI 之前就中断了，页面要到 `catch` 中才能看到原因。`stop()` 也经过同一道检查。

### 有了 JNI 的 mutex，为什么 Java 还要 synchronized

假设线程 A 刚读取编号，线程 B 就调用了同一对象的 `close()`。如果只锁住读取编号的几行，A 真正调用 JNI 时，这个编号可能已经失效。代码把 `synchronized` 写在 `start()`、`stop()` 和 `close()` 三个实例方法上，让它们共用当前 Java 对象的锁。从检查编号到原生方法返回，另一个线程都无法在同一对象上同时执行这三个方法。

不同的 Java 对象各自有锁，却共用进程里的 `engine_table`。所以 JNI 仍然需要 `engine_table_mutex` 保护这张表。两把锁保护的范围不同。下面的实测来自同一线程，验证的是调用顺序和返回结果；并发时的行为是从源码推导的。

## 点击文字退出时，close() 和置空分别做了什么

页面在 `onCreate()` 创建 Engine，约 20 秒后，你点击 **Hello from RTC Core**，触发 `finish()`。在这次正常退出中，Android 随后调用 `onDestroy()`。页面在这里做了两件事：

```java
engine.close();
engine = null;
```

**第一句负责释放原生资源。** `close()` 发现编号非零，就调用 `NativeBridge.destroyEngine(nativeHandle)`。JNI 在锁内从表中取走所有权、移除编号，再在锁外把指针交给核心执行 `delete`。只有销毁返回 `0` 后，Java 包装对象才把 `nativeHandle` 清零。再次调用 `close()` 会在入口直接返回。这种“成功关闭一次之后，继续关闭也不再释放资源”的行为叫作**幂等**。

如果销毁返回非零，`close()` 会抛出带状态码的异常，页面在 `catch` 中记录错误。无论是否走进 `catch`，`finally` 都会调用 `super.onDestroy()`，让父类完成自己的收尾工作。

**第二句解除页面对 Java 对象的引用。** 若没有其他强引用，Java 对象就可以被垃圾回收。单独写 `engine = null` 不会替你调用 `close()`，JNI 表里的智能指针也不会因为 Java 字段置空就自动消失。

| 操作完成后 | 页面里的 `engine` | Java 对象里的 `nativeHandle` | 底层 C++ 对象 |
| --- | --- | --- | --- |
| `engine.stop()` 成功 | 指向包装对象 | 仍为正数 | 存在，已停止，可以重新启动 |
| `engine.close()` 成功，尚未置空 | 仍指向包装对象 | `0` | 已释放 |
| `engine = null` | `null` | 页面无法通过该字段访问 | 已在上一步释放 |

### Java 的 AutoCloseable 和 C++ 的析构函数

`public final class RtcEngine implements AutoCloseable` 中，`final` 表示这个类不能被继承，`implements` 表示它实现了接口，`@Override` 让编译器检查 `close()` 是否正确实现了接口方法。

C++ 的局部对象离开作用域时会执行析构函数。Java 的普通局部引用离开作用域时，不会自动调用 `close()`。实现 `AutoCloseable` 后，可以利用 Java 的 `try-with-resources` 在代码块结束时关闭资源，例如：

```java
// 只适合在这个代码块内用完的 Engine，供对照阅读。
try (RtcEngine localEngine = new RtcEngine()) {
    localEngine.start();
    localEngine.stop();
}
```

如果把这段代码直接放进 `onCreate()`，执行到右花括号时 Engine 就会关闭，页面却还在显示。本课需要让对象跨越两个页面回调，所以把它保存在成员字段中，正常退出页面时再显式关闭。

## 还原 12 月 14 日的实验

当时我们特意把 `engine = null` 推迟，在第一次 `close()` 成功后多做了两件事：再关闭一次，然后尝试启动同一个 Java 对象。以下是当时的十条 Logcat 消息，保留时间、进程号与线程号、标签和原始消息。

```text
03:26:02.865  6779-6779  RtcEngineLab  Engine created
03:26:02.865  6779-6779  RtcEngineLab  start status=0
03:26:02.865  6779-6779  RtcEngineLab  start again status=-2
03:26:02.865  6779-6779  RtcEngineLab  stop status=0
03:26:02.865  6779-6779  RtcEngineLab  stop again status=-2
03:26:02.865  6779-6779  RtcEngineLab  restart status=0
03:26:02.865  6779-6779  RtcEngineLab  stop status=0
03:26:22.649  6779-6779  RtcEngineLab  Engine closed
03:26:22.650  6779-6779  RtcEngineLab  Engine closed again
03:26:22.650  6779-6779  RtcEngineLab  Expected exception: RTC engine is closed
```

前七行来自 `onCreate()`，六次启停仍返回 **0、-2、0、-2、0、0**。这说明页面改用 Java 对象后，第四课验证的启停规则仍然成立。退出时的 `Engine closed again` 是页面在第二次调用返回后打印的。结合 `close()` 的提前返回分支，可以看出 JNI 销毁函数只需要执行一次。

最后一行最能说明 Java 引用和原生句柄的区别。实验保留了 Java 引用，因而能进入 `start()`，并捕获 `requireHandle()` 抛出的 `IllegalStateException`。如果先写 `engine = null`，再调用 `engine.start()`，就会在页面解引用时抛出 `NullPointerException`，连 `start()` 的方法体都进不去。

### 下次运行时，为什么只看到八条

提交的代码已经恢复正常的退出流程。打开 Android Studio，运行 **app**，在 Logcat 输入 `tag:RtcEngineLab`。页面出现时看前七条；点击中央文字后，看到第八条 `Engine closed` 就完成了本次验证。

若想复习最后两条日志的来历，下面是当时的临时实验片段。它放在第一次 `engine.close()` 成功并打印 `Engine closed` 之后、`engine = null` 之前：

```java
engine.close();
Log.i(TAG, "Engine closed again");

try {
    int status = engine.start();
    Log.e(TAG, "Unexpected start status=" + status);
} catch (IllegalStateException e) {
    Log.i(TAG, "Expected exception: " + e.getMessage());
}
```

下节课从 [MainActivity.java](../app/src/main/java/com/example/androidwebrtclab/MainActivity.java) 继续，把应用页面改为 Kotlin。届时可以直接对照本课的 `new RtcEngine()`、`start()`、`stop()` 和 `close()`，看看 Kotlin 怎样调用同一个 Java SDK。
