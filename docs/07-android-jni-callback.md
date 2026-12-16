# Android 第七课 · C++ 怎样在 start() 返回前回调 Java

[第六课](06-android-kotlin-activity.md)的 Kotlin 页面里有两行代码。第一行调用 Java SDK，第二行把返回值写进 Logcat：

```kotlin
var status = currentEngine.start()
Log.i(TAG, "start status=$status")
```

这两行没有改，但这次运行时，启动结果前面多出了一条日志：

```text
01:12:55.311  13903-13903  RtcEngineLab  onNativeStarted thread=main
01:12:55.311  13903-13903  RtcEngineLab  start status=0
```

**打印第一条日志时，Kotlin 还在等第一行代码执行完。** 这次 C++ 拿到启动结果后，先调用 Java 对象上的一个方法，等待它执行完，再把状态码返回给 Kotlin。这就是本课的同步回调。

以后 WebRTC 可能在启动请求返回几秒后才收到连接事件。本课先解决其中一个问题：C++ 怎样找到并调用 Java 方法。我们用已有的“启动成功”作为触发条件，在发起调用的线程上完成整个实验。

## 一次 start() 里，哪一层调用了哪一层

从 [KotlinMainActivity.kt](../app/src/main/java/com/example/androidwebrtclab/KotlinMainActivity.kt) 的 `runEngineChecks()` 开始读。下面每次缩进表示进入下一层调用，退回一层表示被调用的函数已经返回。

```text
Kotlin  currentEngine.start()
  Java  RtcEngine.start()
    Java  NativeBridge.startEngine(handle, this)
      JNI  取得回调对象的类，查找 onNativeStarted 方法
      JNI  加锁，按 handle 查找 C++ Engine
        Core  rtc_engine_start() 将 running 改成 true，返回 RTC_OK
      JNI  离开锁的作用域，调用 CallVoidMethod(receiver, method)
        Java  RtcEngine.onNativeStarted() 打印 onNativeStarted thread=main
      JNI  回调已返回，检查 Java 异常，返回 status
  Java  RtcEngine.start() 返回 0
Kotlin  把 0 赋给 status，打印 start status=0
```

这里有两个方向：Java 通过 `native` 方法进入 C++，C++ 通过 JNI 再调用普通的 Java 实例方法。两次调用发生在同一条调用栈上。[rtc_core.cpp](../app/src/main/cpp/core/rtc_core.cpp) 仍然只负责状态机；决定何时通知 Java 的是 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp) 中的 `startEngine` 入口。

## 已经有 handle，为什么还要传 this

[第三课](03-android-engine-lifecycle.md)建了一张表：拿到一个数字编号，就能在 `engine_table` 里找到持有 C++ 对象的 `unique_ptr`。表里没有保存创建它的 Java 包装对象。现在要回调 Java，必须再把接收者交给 JNI。

打开 [RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java)，把发起调用和接收通知的两个方法放在一起看：

```java
public synchronized int start() {
    return NativeBridge.startEngine(requireHandle(), this);
}

private void onNativeStarted() {
    Log.i(TAG, "onNativeStarted thread="
            + Thread.currentThread().getName());
}
```

假设页面持有两个包装对象 `engine1` 和 `engine2`，编号分别是 1 和 2。调用 `engine1.start()` 时，`requireHandle()` 返回 1，`this` 指的就是 `engine1`。JNI 用前者决定**启动哪个 C++ 对象**，用后者决定**通知哪个 Java 对象**。这和 C++ 注册回调时一并传入上下文的思路相似。

[NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java) 里的声明只有两个参数：

```java
public static native int startEngine(long handle, RtcEngine receiver);
```

到了 JNI 入口却有四个：

```cpp
extern "C" JNIEXPORT jint JNICALL
Java_com_example_androidwebrtclab_NativeBridge_startEngine(
        JNIEnv* env, jclass, jlong handle, jobject receiver)
```

| JNI 参数 | 谁提供 | 本课用它做什么 |
| --- | --- | --- |
| `JNIEnv* env` | Android 运行时 | 在当前线程上查找类、查找方法、调用 Java、检查异常 |
| `jclass` | Android 运行时 | 表示声明静态方法的 `NativeBridge` 类。这里没有用到，所以省略了参数名 |
| `jlong handle` | Java 的 `requireHandle()` | 查 JNI 句柄表，得到 C++ 对象 |
| `jobject receiver` | Java 的 `this` | 接收本次通知的 `RtcEngine` 实例 |

第二个参数代表 `NativeBridge`，而 `onNativeStarted()` 写在 `RtcEngine` 里。这就是为什么函数已经收到一个 `jclass`，还要再执行一次 `GetObjectClass(receiver)`。

## 从一个无参方法读懂 JNI 签名

C++ 看见的是 JNI 的不透明对象引用，不能写 `receiver->onNativeStarted()`。就像第六课用 `javaClass` 取得页面的实际类型一样，这里先拿到对象所属的类，再向运行时查询方法。下面是去掉判空分支后的两行：

```cpp
jclass clazz = env->GetObjectClass(receiver);
jmethodID method = env->GetMethodID(clazz, "onNativeStarted", "()V");
```

`clazz` 决定**去哪个类里找**，方法名决定**找谁**，最后的字符串描述**方法接收什么参数、返回什么类型**。例如，同一个类可以同时有 `start()` 和 `start(int mode)`，只给名字不足以区分两个重载。查询结果 `jmethodID` 是交给 JNI 使用的标识符，拿到它还没有执行回调。

### 先写括号，再填类型

本课常说的“JNI 方法签名”，在编译后的类文件中叫方法描述符（descriptor）。格式是 `(参数类型列表)返回值类型`。先把本课的回调拆开：

```text
private void onNativeStarted()
                            ()   没有显式参数
                             V   返回 void
签名：()V
```

`receiver` 是用来调用方法的对象，和 C++ 成员函数的隐式 `this` 类似。它不出现在 `onNativeStarted()` 的参数列表里。真正调用时，JNI 单独接收它：`env->CallVoidMethod(receiver, method)`。

再假设要通知上层发生了错误。下面是帮助理解签名的练习，工程中没有新增这些回调。

| 回调声明 | 参数部分 | 返回值 | 完整签名 |
| --- | --- | --- | --- |
| `void onError(int code)` | `(I)` | `V` | `(I)V` |
| `void onError(int code, long timestamp)` | `(IJ)` | `V` | `(IJ)V` |

只传错误码还不够，想带上一段错误描述，就需要 `void onError(int code, String message)`。现在第一个参数仍然是 `I`，第二个参数要怎样表示？

### 从 String 过渡到自己的 RtcEngine

基本类型数量固定，`int` 用 `I`、`long` 用 `J` 就能区分。可是你可以自己定义任意多个类。如果把 `String` 和 `RtcEngine` 都写成同一个字母，运行时就分不清参数到底是哪种对象。因此描述普通类类型时，**要把类名本身也写进去**。

```text
String                           Java 源码中的简写
java.lang.String                 加上包名
java/lang/String                 把包名分隔符换成斜杠
Ljava/lang/String;               L 表示开始，分号表示类名结束
```

所以 `onError(int code, String message)` 返回 `void` 时，完整描述符是 `(ILjava/lang/String;)V`。分号属于对象类型；多个参数之间没有逗号。

再回到实际工程。打开 `RtcEngine.java`，第一行是 `package com.example.androidwebrtclab;`。把包名和类名连起来，按刚才的规则，就得到 `Lcom/example/androidwebrtclab/RtcEngine;`。**这一串只描述一个参数**，要放进哪个方法的括号，取决于哪个方法显式声明了这个参数。

| 本课实际存在的方法 | 编译后的描述符 |
| --- | --- |
| `int RtcEngine.start()` | `()I` |
| `int NativeBridge.startEngine(long handle, RtcEngine receiver)` | `(JLcom/example/androidwebrtclab/RtcEngine;)I` |
| `void RtcEngine.onNativeStarted()` | `()V` |

只有第二行显式接收了 `RtcEngine receiver`。运行时提供的 `JNIEnv*` 和 `jclass` 也不计入参数列表。回到本课的 `GetMethodID()`，要找的是第三行，所以填 `"()V"`。

### 用课堂练习自查

| 练习 | 答案 | 读法 |
| --- | --- | --- |
| `void onMessage(String message, int length)` | `(Ljava/lang/String;I)V` | 对象名以分号结束，下一个参数是 `I`，最后写 `V`，不能写单词 `void` |
| `boolean onEngineError(RtcEngine engine, int code, String message)` | `(Lcom/example/androidwebrtclab/RtcEngine;ILjava/lang/String;)Z` | 两个对象之间有一个整数，返回 `boolean` 用 `Z` |
| `void onVideoFrame(byte[] data, int width, int height, long timestamp)` | `([BIIJ)V` | 数组用 `[` 加元素类型，`byte[]` 是 `[B`，后接两个 `I` 和一个 `J` |

查表时可以记住：`boolean → Z`、`byte → B`、`char → C`、`short → S`、`int → I`、`long → J`、`float → F`、`double → D`。只有返回值可以是 `V`。

如果不确定签名，可以让 JDK 读取实际编译结果。下面是这次在工程根目录用 PowerShell 复查的命令，路径对应本机 Android Studio 和本次 Debug 构建产物：

```powershell
& 'D:\Android\Android Studio\jbr\bin\javap.exe' -p -s -classpath 'app/build/intermediates/javac/debug/compileDebugJavaWithJavac/classes' com.example.androidwebrtclab.RtcEngine com.example.androidwebrtclab.NativeBridge
```

`-p` 会列出私有方法，`-s` 会显示类型描述符。下面两条分别摘自 `RtcEngine` 和 `NativeBridge` 的输出：

```text
private void onNativeStarted();
  descriptor: ()V

public static native int startEngine(long, com.example.androidwebrtclab.RtcEngine);
  descriptor: (JLcom/example/androidwebrtclab/RtcEngine;)I
```

## 方法找到了，为什么要等离开 try 块再调用

第六课的 JNI 入口直接写 `return rtc_engine_start(it->second.get());`。这样一返回，JNI 就没有机会通知 Java。第七课用局部变量保存结果，把查表、启动和回调分成两段：

```cpp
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

if (status == RTC_OK) {
    env->CallVoidMethod(receiver, method);

    if (env->ExceptionCheck()) {
        return RTC_E_INTERNAL;
    }
}

return status;
```

第一段需要保证用指针时对象还在。锁内查表，通过 `get()` 借用指针，调用核心更新状态。正常离开 `try` 块时，局部变量 `lock` 析构，释放 `engine_table_mutex`。离开后只使用状态码和 JNI 引用，不再解引用 C++ Engine 指针。

第二段只在 `status == RTC_OK` 时执行。回调方法返回 `void`，所以使用 `CallVoidMethod`。如果换成练习中返回 `boolean` 的方法，就要使用 `CallBooleanMethod` 并传齐它的三个参数。**方法名、描述符、调用接口和实际参数必须对应。**

锁的范围为什么重要？假设以后 Java 回调里又调用了 `stop()`，线程就会再次进入 JNI 的 `stopEngine()`，尝试获取同一把 `engine_table_mutex`。如果第一次调用仍持有这把非递归互斥锁，就有自己等自己的风险。当前写法在进入 Java 前已经释放它。

此时还有一把锁：[第五课](05-android-java-rtc-engine.md)的 `RtcEngine.start()` 是 Java 的 `synchronized` 实例方法，整个方法返回前仍持有当前对象的监视器锁。回调里只打印日志，很快就会返回。这里不能推断在回调里执行任意耗时操作都安全。

## 回调在哪条线程上，引用能用多久

本次是 Kotlin 在 Android 主线程调用 `start()`，JNI 的 `CallVoidMethod()` 就在同一线程上执行 Java 代码。它不会自动把调用切到主线程。以后若从后台线程发起调用，不能仅凭“回到了 Java”就认为可以直接更新页面。

| 变量 | 本次调用期间的用途和有效范围 |
| --- | --- |
| `env` | 当前线程的 JNI 环境。不能把这个指针交给其他线程使用 |
| `receiver` | 传入的局部引用。当前 JNI 调用返回后，不能再凭这个局部引用访问对象 |
| `clazz` | `GetObjectClass()` 产生的局部引用，随本次原生方法返回自动释放 |
| `method` | 方法标识符，在所属类卸载前有效。它不是 Java 对象引用，不对它调用 `DeleteLocalRef()` |

本课只在同步调用中使用这些局部引用，没有将它们保存在句柄表里。将来要让后台工作线程在 `start()` 返回后发事件，必须另外处理接收对象的存活时间，以及工作线程如何取得自己的 `JNIEnv*`。

### Java 抛出异常时，Kotlin 还会收到状态码吗

如果把 `"()V"` 写错，`GetMethodID()` 可能返回空并留下 `NoSuchMethodError`。如果方法已经找到，但 Java 回调内部抛了异常，`CallVoidMethod()` 返回后可以通过 `ExceptionCheck()` 发现它。C++ 的 `catch (...)` 处理 C++ 异常，不能代替 JNI 的 Java 异常检查。

当前代码保留待处理的 Java 异常并立即从 JNI 返回。这种情况下，即使 C++ 写了 `return RTC_E_INTERNAL;`，Java 调用方也会沿异常路径退出，不能把这次调用当成收到了普通的 `-3`。还要看异常发生的位置：查找方法失败发生在启动前；回调抛异常时，核心已经启动成功，代码不会自动回滚 `running`。这两条是读源码得到的结论，本次正常运行没有触发异常。

## 12 月 17 日实测：三次启动，为什么只有两次回调

在 Android Studio 里运行 **app**，打开 Logcat，输入 `tag:RtcEngineLab`。先观察启动阶段的日志，再点击页面中央的 **Hello from RTC Core** 正常退出。下面保留了本次运行的时间、进程号与线程号、标签和消息。

```text
01:12:55.125  13903-13903  RtcEngineLab  onCreate: KotlinMainActivity
01:12:55.311  13903-13903  RtcEngineLab  Engine created
01:12:55.311  13903-13903  RtcEngineLab  onNativeStarted thread=main
01:12:55.311  13903-13903  RtcEngineLab  start status=0
01:12:55.311  13903-13903  RtcEngineLab  start again status=-2
01:12:55.311  13903-13903  RtcEngineLab  stop status=0
01:12:55.311  13903-13903  RtcEngineLab  stop again status=-2
01:12:55.311  13903-13903  RtcEngineLab  onNativeStarted thread=main
01:12:55.311  13903-13903  RtcEngineLab  restart status=0
01:12:55.311  13903-13903  RtcEngineLab  stop status=0
01:14:03.962  13903-13903  RtcEngineLab  Engine closed
```

| Kotlin 中的三次启动 | [第四课状态机](04-android-engine-state.md)的判断 | 本次观察 |
| --- | --- | --- |
| 首次启动 | 已停止 → 运行中，返回 `0` | 先打印 Java 回调，再打印 Kotlin 的 `start status=0` |
| 重复启动 | 已在运行，返回 `-2` | 直接打印 `start again status=-2`，没有新增回调 |
| 停止后再启动 | 已停止 → 运行中，返回 `0` | 又一次先打印 Java 回调，再打印 Kotlin 的 `restart status=0` |

这几条记录精确到毫秒时显示同一个时间。判断先后要结合日志顺序和代码：`CallVoidMethod()` 等 Java 返回后，JNI 才执行 `return status`，随后 Kotlin 才能打印结果。两条回调都写着 `thread=main`，线程号也和页面日志一致。最后的 `Engine closed` 来自点击退出后的资源释放，和启动回调是两件事。

下次复习时，可以先遮住 JNI 代码，试着用一句话解释三项信息：**用 `handle` 找到要启动的 C++ 对象，用 `receiver` 找到要通知的 Java 对象，用 `method` 指定要执行的实例方法。**

目前通知只到达 Java SDK 内部的 `onNativeStarted()`，Kotlin 页面读到的仍是同步返回值。下一课我们会让 Kotlin 注册监听器，让页面也能收到 SDK 发出的事件。
