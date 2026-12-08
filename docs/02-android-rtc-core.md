# Android 第二课 · 从 JNI 里分出可复用的 C++ 核心

第一课跑通后，Java 已经能调用 C++。当时的 JNI 函数只有一句 `return env->NewStringUTF("Hello from C++");`。这一行既决定返回哪句话，又把它变成了 Java 能接收的字符串。假设以后 Android 和 Windows 都要显示 xrtc 的版本号，**版本号应该由同一份核心代码提供，各端再决定怎样把它显示出来。** 这就是第二课要练的分工。 [回顾第一课](01-android-jni.md)

本课用一句新问候语验证这个想法。运行后，模拟器中央从 **Hello from C++** 变成了 **Hello from RTC Core**。显示文字的还是那个 `TextView`，我们改的是它取得文字的路径。

## 从屏幕上的文字倒着找

打开 `MainActivity.onCreate()`，能看到页面仍是这样取值的。第一行让 Java 向原生库要一个 `String`，第二行负责显示它。Java 调用方只需要知道 `helloFromCpp()` 的返回类型。 [MainActivity.java](../app/src/main/java/com/example/androidwebrtclab/MainActivity.java) · [NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java)

```java
String messageFromCpp = NativeBridge.helloFromCpp();
messageView.setText(messageFromCpp);
```

进入这个方法对应的 JNI 函数，就能看到本课的变化。以前问候语直接写在这里，现在第一行去核心取文字，第二行才用到 JNI。 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp)

```cpp
const char* greeting = rtc_core_greeting();
return env->NewStringUTF(greeting);
```

继续点进 `rtc_core_greeting()`，才找到屏幕上那句话的源头。这是一个普通 C++ 函数，实现只依赖自己的核心头文件。同一份源码以后也可以编进 Windows 客户端，由 Windows 界面决定怎样显示它。 [rtc_core.cpp](../app/src/main/cpp/core/rtc_core.cpp)

```cpp
const char* rtc_core_greeting(void) {
    return "Hello from RTC Core";
}
```

## 一句话在两层代码里，分别由谁管理

核心头文件对外声明 `const char* rtc_core_greeting(void);`。C++ 编译时，头文件里的 `extern "C"` 让这个函数使用 C 链接名。`#ifdef __cplusplus` 使同一份声明也能被 C 代码包含。调用方通过这份头文件知道怎样调用函数，还要通过声明旁的注释知道返回值能用多久。 [rtc_core.h](../app/src/main/cpp/core/rtc_core.h)

这里的 `const char*` 是**借用的指针**。它指向字符串字面量，后者具有静态存储期，因此函数返回以后，只要核心库还加载着，JNI 就能读取这段文字。调用方按只读方式使用这块内存，由核心负责其生命周期。

随后 `NewStringUTF(greeting)` 按这段英文的内容创建一个 Java 字符串。C++ 侧拿到的是 `jstring` 引用，回到页面后由 `String messageFromCpp` 接住，Java 运行时管理这个对象。**核心把可读的字符借给 JNI，JNI 把新建的 Java 字符串交给页面。**

## 为什么多了一个 cpp，Java 还是加载同一份库

把头文件包含进来，编译器就知道 `rtc_core_greeting()` 怎样调用。要让链接器找到函数体，还要把提供实现的源文件写进构建目标。两个路径都相对于这个 `CMakeLists.txt` 所在的目录。 [CMakeLists.txt](../app/src/main/cpp/CMakeLists.txt)

```cmake
add_library(rtc_jni SHARED
    native_bridge.cpp
    core/rtc_core.cpp
)
```

这条规则把两个源文件分别编译，再链接成同一个 `librtc_jni.so`。因此 Java 执行 `System.loadLibrary("rtc_jni")` 时，JNI 入口和核心实现都已经在这份库里。**源码按职责拆成两层，Android 这次交付的动态库仍然只有一份。**

## 当时绿色运行按钮为什么要等

增加 `core/rtc_core.cpp` 后，Android Studio 重新读取了原生工程的构建配置。我们在日志里看到，那次 Gradle 同步用了约 **1 分 9 秒**。同步完成后，新文件进入了 C++ 编译列表，你运行应用并在模拟器上看到了 **Hello from RTC Core**。

| 下次做什么改动 | 在 Android Studio 里怎么做 |
| --- | --- |
| 改已有函数里的文字或逻辑 | 保存后直接点 **Run**，构建工具会重新编译受影响的文件 |
| 新增一个需要编进库的 `.cpp` | 把路径加入对应的 CMake 目标再运行。若 Studio 已启动同步，等这次同步结束即可 |
| 在 app 模块的 Gradle 脚本里改 NDK 版本、CMake 路径或依赖 | 按提示点 **Sync Now**，也可以用 **File → Sync Project with Gradle Files** |

下次复习时，假设你想把文案换成 `Hello from xrtc`，会打开哪个文件？顺着 `setText`、`helloFromCpp`、`rtc_core_greeting` 倒着找，最后改的是核心里的字符串。若要改变屏幕上的位置，则去布局里找 `TextView`。这两个动作分别落在哪一层，就是本课的收获。
