# Android 第八课 · Kotlin 怎样收到 Java SDK 转发的启停事件

[第七课](07-android-jni-callback.md)结束时，C++ 已经能回调 Java。可是启动成功后，只有 `RtcEngine.java` 自己打印了一条日志。如果直播页面想切换按钮，会议页面想更新连接提示，SDK 怎么知道该做哪件事？

本课让 SDK 只约定“启动成功”和“停止成功”两种通知。页面把自己写的处理逻辑交给 SDK，这个接收通知的对象就叫**监听器（Listener）**。我们先用日志代替界面变化，这样能看清每一步由谁执行。

最后一次实验里，两次成功的 `stop()` 都返回了 `0`。对照下面两组日志，你能看出第二组少了哪一行吗？

```text
第一次停止，监听器已注册
onNativeStopped thread=main
Kotlin onStopped thread=main
stop status=0

最后一次停止，监听器已取消
onNativeStopped thread=main
stop status=0
```

消失的是 Kotlin 监听器的通知。**取消注册只切断了 Java SDK 向应用层转发事件的那一步。** 下面沿着代码看，这条通知从哪里来，又在哪里停下来。

## handle、receiver 和 listener 各自指向谁

从 [RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java) 的 `stop()` 入手，先看 Java 传给 JNI 的两个参数。

```java
public synchronized int stop() {
    return NativeBridge.stopEngine(requireHandle(), this);
}
```

参数里没有监听器，为什么 Kotlin 还能收到通知？关键在第二个参数 `this`。它指向当前的 Java Engine，这个对象同时保存着原生句柄和监听器引用。

```text
Kotlin 页面持有的 Java RtcEngine 对象（this）
  ├─ nativeHandle  → 数字编号 → JNI 句柄表 → C++ rtc_engine 对象
  └─ listener      → Kotlin 创建的监听器对象，或 null
```

| 名字 | 在哪里出现 | 它解决的问题 |
| --- | --- | --- |
| `handle` | JNI 的 `jlong handle` | C++ 应当操作句柄表中的哪一个 Engine？ |
| `receiver` | JNI 的 `jobject receiver`，来自 Java 的 `this` | 启停成功后，JNI 应当回调哪一个 Java 包装对象？ |
| `listener` | Java 的 `RtcEngine.listener` 字段 | 这个包装对象还要把事件转发给谁？ |

JNI 每次收到的 `receiver` 都是本次调用的 Java 对象引用。它不用知道页面叫什么，也不用查找 Kotlin 的方法。即使页面把 `listener` 清空，下次调用 `stop()` 时 Java 仍会把 `this` 传入 JNI。

## 先约定方法，再交给页面实现

### Java 的 interface 对应 C++ 的哪种写法

[RtcEngineListener.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngineListener.java) 只约定了两个方法，分别对应启动成功和停止成功。

```java
public interface RtcEngineListener {
    void onStarted();
    void onStopped();
}
```

从 C++ 的角度看，这像一个有两个纯虚函数的接口。你不能直接实例化抽象基类，却能声明一个基类指针，运行时让它指向具体实现。Java 里的 `private RtcEngineListener listener;` 也只声明了一个引用字段，初始值为 `null`。真正决定两个方法做什么的是下面这个 Kotlin 对象。

### Kotlin 在哪里创建接收者

在 [KotlinMainActivity.kt](../app/src/main/java/com/example/androidwebrtclab/KotlinMainActivity.kt) 的 `onCreate()` 里，页面创建 Engine 后，接着创建并注册监听器，最后运行启停实验。

```kotlin
val listener = object : RtcEngineListener {
    override fun onStarted() {
        Log.i(TAG, "Kotlin onStarted thread=${Thread.currentThread().name}")
    }

    override fun onStopped() {
        Log.i(TAG, "Kotlin onStopped thread=${Thread.currentThread().name}")
    }
}

engine?.setListener(listener)
runEngineChecks()
```

`object : RtcEngineListener { ... }` 是 Kotlin 的**对象表达式**。它把“写一个实现类”和“创建这个类的一个实例”合在一起。两个 `override` 对应接口的两个约定。执行到对象创建这一行时，只是准备好了处理方法，还没有发生启动或停止。

[第六课](06-android-kotlin-activity.md)的点击事件可以直接用 Lambda，因为点击接口只有一个抽象方法。这次的 Java 接口有两个抽象方法，需要分别提供对应的实现。匿名对象很适合把这两种处理逻辑写在一起。

`runEngineChecks()` 一开始就会调用 `start()`，成功时通知在 `start()` 返回之前就已经发出。**所以先注册，再运行实验。** 把注册移到实验后面，之前的事件不会补发。

### 为什么 onCreate() 的局部变量可以交给 SDK

```java
public synchronized void setListener(RtcEngineListener listener) {
    requireHandle();
    this.listener = listener;
}
```

等号右边是调用者传入的参数，左边是当前 Java Engine 的成员。注册时，它们引用同一个对象。Java 字段保存的是强引用。只要这个 Engine 仍然可达且字段仍指向监听器，即使 `onCreate()` 返回、局部变量离开作用域，监听器也不会被垃圾回收。这里与 C++ 保存一个栈对象的裸指针有区别。

一个 Engine 只有一个监听器字段。传入新对象会替换旧对象，传入 `null` 会解除注册。[第五课](05-android-java-rtc-engine.md)的 `requireHandle()` 在赋值前执行，因此要在 `close()` **之前**主动取消注册。成功关闭时，`close()` 自己也会将 `nativeHandle` 清零，并将 `listener` 置空。

## 跟着自己补上的 stop() 走一遍

启动事件沿用了第七课的 JNI 回调。本课独立练习把停止事件也接通，最值得对照的是第一次停止时连续出现的三条日志。

### 1. Kotlin 请求停止，JNI 找到正确的 Java 方法

```kotlin
status = currentEngine.stop()
Log.i(TAG, "stop status=$status")
```

第一行进入 Java 的 `RtcEngine.stop()`，再到 [NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java)。之前的 `stopEngine(long handle)` 足够操作 C++ 对象。现在 JNI 还要通知 Java，所以方法多接收了一个 `RtcEngine receiver` 参数。

```java
public static native int stopEngine(long handle, RtcEngine receiver);
```

打开 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp)，找到以 `NativeBridge_stopEngine` 结尾的函数。它要调用的是 Java 包装对象上的 `private void onNativeStopped()`。这个方法不接收显式参数，返回 `void`，所以方法描述符仍然是 `()V`。

```cpp
if (handle <= 0 || receiver == nullptr) {
    return RTC_E_ARGUMENT;
}

jclass clazz = env->GetObjectClass(receiver);
if (clazz == nullptr) {
    return RTC_E_INTERNAL;
}

jmethodID method = env->GetMethodID(clazz, "onNativeStopped", "()V");
if (method == nullptr) {
    return RTC_E_INTERNAL;
}
```

本课还补上了两处判空。调用 `GetObjectClass()` 前要检查 `receiver`，查找方法后要检查 `method`。正常的停止流程传入了有效的接收者，方法名也正确，所以单看成功日志看不出这两处遗漏。

### 2. C++ 检查状态，成功才回调 Java

JNI 持有 `engine_table_mutex` 查找对象，调用 [rtc_engine_stop()](../app/src/main/cpp/core/rtc_core.cpp)。如果对象正在运行，核心把 `running` 改成 `false` 并返回 `RTC_OK`。如果已经停止，就返回 `RTC_E_STATE`（`-2`）。这就是[第四课的状态机](04-android-engine-state.md)。

离开 `try` 块时，C++ 的 `lock_guard` 析构并释放句柄表的锁。接下来 JNI 根据 `status` 决定是否调用 Java。

```cpp
if (status == RTC_OK) {
    env->CallVoidMethod(receiver, method);

    if (env->ExceptionCheck()) {
        return RTC_E_INTERNAL;
    }
}

return status;
```

重复停止时，连 Java 的 `onNativeStopped()` 都不会进入。停止成功时，JNI 会等 Java 方法执行完再继续。如果 Java 回调抛出异常，代码检查后保留了待处理异常，调用者会收到这个异常，不能把它当成正常返回了一个错误码。

### 3. Java 先记日志，再决定要不要通知 Kotlin

```java
private void onNativeStopped() {
    Log.i(TAG, "onNativeStopped thread="
            + Thread.currentThread().getName());
    RtcEngineListener currentListener = listener;

    if (currentListener != null) {
        currentListener.onStopped();
    }
}
```

这一段解释了开头消失的那行日志。Java 在判空**之前**就打印了 `onNativeStopped`。局部变量 `currentListener` 保存本次读取的引用，判空和调用使用同一份引用。若它指向 Kotlin 的匿名对象，普通的接口方法调用就会执行 Kotlin 写的 `override fun onStopped()`。这里用的是多态，不需要再过一次 JNI。

```text
Kotlin  currentEngine.stop()                  等待返回
  Java  RtcEngine.stop()
    JNI  rtc_engine_stop() 成功，释放句柄表锁
    JNI  CallVoidMethod(receiver, method)
      Java  onNativeStopped()                 打印第 1 行
        Kotlin  listener.onStopped()          打印第 2 行，仅在已注册时
    JNI  检查异常，返回 0
  Java  stop() 返回 0
Kotlin  Log.i(TAG, "stop status=$status")     打印第 3 行
```

**两次进入 Kotlin，原因不同。** 第一次执行的是监听器方法，此时最外层的 `stop()` 还在等待。第二次才是 `stop()` 返回后，页面接着执行下一条语句。这就是为什么取消监听后，页面依然能打印 `stop status=0`。

### 线程和锁的范围

这两个事件都在发起 `start()` 或 `stop()` 的线程上同步执行。实验由页面的 `onCreate()` 发起，所以 Java 和 Kotlin 都打印了 `thread=main`。监听器没有自动切换线程。

回调时 C++ 的句柄表锁已经释放，但 Java 的 `start()` 和 `stop()` 是 `synchronized` 实例方法，仍持有当前 Engine 的对象锁。监听器执行多久，外层调用就多等多久，所以本课只在监听器中打印日志。这组实验验证了同线程的转发和取消注册，尚未涉及跨线程排队的事件。

## 12 月 18 日的三次对照实验

三次实验都先启动、重复启动、停止、重复停止，再重新启动并再次停止。每次都有两次启动成功、两次停止成功。区别在于什么时候把监听器交给 Engine。

下面每一格的数字是对应方法在**整次运行**中出现的次数。进程号用于对照当时的 Logcat，下次运行会变化。

| 注册方式 | 进程号 | Java onNativeStarted | Kotlin onStarted | Java onNativeStopped | Kotlin onStopped |
| --- | --- | ---: | ---: | ---: | ---: |
| 两轮都已注册 | 4820 | 2 | 2 | 2 | 2 |
| 从未注册 | 5155 | 2 | 0 | 2 | 0 |
| 第一轮已注册，第二轮前取消 | 5388 | 2 | 1 | 2 | 1 |

第二次实验注释掉了注册语句。虽然 Kotlin 创建了匿名对象，Java 的 `listener` 字段却一直是 `null`。这证明不注册也能正常启停，但无法说明 `setListener(null)` 能否清掉原来的对象引用。

**仓库当前保留的是第三次实验。** 页面在 `onCreate()` 中先注册监听器。等到 `runEngineChecks()` 执行完重复停止，页面用下面两行代码取消注册并标记第二轮的起点。

```kotlin
currentEngine.setListener(null)
Log.i(TAG, "Listener removed")
```

两轮用的是同一个 Engine、同一个页面和相同的启停方法。读下面 16 条实测日志时，留意 `Listener removed` 之后还有哪些方法在打印。

```text
02:14:05.015  5388-5388  RtcEngineLab  onCreate: KotlinMainActivity
02:14:05.137  5388-5388  RtcEngineLab  Engine created
02:14:05.138  5388-5388  RtcEngineLab  onNativeStarted thread=main
02:14:05.138  5388-5388  RtcEngineLab  Kotlin onStarted thread=main
02:14:05.138  5388-5388  RtcEngineLab  start status=0
02:14:05.138  5388-5388  RtcEngineLab  start again status=-2
02:14:05.139  5388-5388  RtcEngineLab  onNativeStopped thread=main
02:14:05.139  5388-5388  RtcEngineLab  Kotlin onStopped thread=main
02:14:05.139  5388-5388  RtcEngineLab  stop status=0
02:14:05.139  5388-5388  RtcEngineLab  stop again status=-2
02:14:05.139  5388-5388  RtcEngineLab  Listener removed
02:14:05.139  5388-5388  RtcEngineLab  onNativeStarted thread=main
02:14:05.139  5388-5388  RtcEngineLab  restart status=0
02:14:05.139  5388-5388  RtcEngineLab  onNativeStopped thread=main
02:14:05.139  5388-5388  RtcEngineLab  stop status=0
02:14:08.866  5388-5388  RtcEngineLab  Engine closed
```

## 下次复习，先找最后还在打印的那一层

在 Android Studio 选择 **app** 和模拟器，点 **Run**，在 Logcat 里输入 `tag:RtcEngineLab`。先找到 `Listener removed`，对比它前后两轮成功操作，再点击屏幕中央的 **Hello from RTC Core** 正常退出。

| 看到的现象 | 优先检查哪里 |
| --- | --- |
| 只有 `stop again status=-2` | Core 拒绝重复停止，JNI 不发送成功通知 |
| 有 `onNativeStopped` 和 `stop status=0`，中间缺 Kotlin 回调 | JNI 已经通知 Java。看注册是否在启停之前、是否已经传入 `null` |
| 有 `Kotlin onStopped`，随后才看到 `stop status=0` | 监听器已收到事件，随后同步调用正常返回 |
| 点击文字后出现 `Engine closed` | 页面进入正常退出流程，SDK 已成功释放当前 Engine |

如果想再做一次对照，保留注册语句，临时注释掉取消注册及其日志两行，就能复现第一组。在此基础上也注释掉注册语句，就能复现第二组。做完后恢复这三行。

为什么取消注册后依然能成功重启？`stop()` 改变运行状态，`setListener(null)` 停止向页面转发后续事件，原生对象仍然存在。直到页面退出、`onDestroy()` 调用 `close()`，SDK 才释放原生对象并清空监听器字段。

如果 C++ 工作线程在 `start()` 已经返回之后才发出通知，之前的 `JNIEnv*` 和 `receiver` 局部引用还能直接用吗？下一课再带着这个问题回到第七课讲过的线程归属和引用有效期。
