# Android 第一课 · 屏幕上的 Hello from C++ 是怎么来的

## 这节课解决了什么问题

以后做 xrtc 的 Android 客户端，“开始拉流”按钮在页面上，实际拉流由你熟悉的 C++ SDK 执行。用户点一次按钮，页面要能把请求交给 SDK，还要能拿到结果。**页面里的 Java 代码，怎样调用我们自己编译的 C++ 函数？** 这就是第一课要解决的问题。

我们先让 C++ 只做一件事，返回 `Hello from C++`。只要屏幕上出现这句写在 `.cpp` 文件里的文字，就能亲眼看到一次跨语言调用的结果。你熟悉的 Electron 工程也有类似分工，TypeScript 调用 `.node` 插件提供的接口。在这个 Android 工程里，页面用 Java 写，C++ 编译为 `.so` 动态库。**JNI（Java Native Interface）** 规定了 Java 怎样调用原生函数，以及两边怎样传递参数和返回值。

> 点 **Run** 时，电脑先把 C++ 编成库，连同 Java 页面一起打包、安装到模拟器。首页创建时，Java 加载这份库，向 C++ 要一句话。C++ 负责生成文字，Java 负责把它显示在页面上。

## 为什么先后看到了三句不同的文字

**第一次是 `Hello World!`。** 刚用 **Empty Views Activity** 建好工程时，模板已经在 `activity_main.xml` 里放了一个 `TextView`，也就是用来显示文字的控件。它的初始属性写着 `android:text="Hello World!"`。第一次在模拟器上看到这句话，确认了工程能够编译、安装，Android 也能打开这个页面。 [页面布局 activity_main.xml](../app/src/main/res/layout/activity_main.xml)

**第二次是 `Hello from Java`。** 页面创建以后，自己的 Java 代码能不能改动它？我们给同一个控件加上名字 `message_text`，在 Java 里找到它，再调用 `setText(...)`。屏幕上的文字随之改变。你当时还把固定文案提取到了 `strings.xml`。Android 构建时会给这些资源生成编号，Java 通过 `R` 类引用它们。`R.id.message_text` 告诉 Java **改哪个控件**，`R.string.hello_from_java` 告诉它 **取哪条文字**。 [文字资源 strings.xml](../app/src/main/res/values/strings.xml)

**第三次是 `Hello from C++`。** 上一步已经知道 Java 能更新这个控件。现在把传给 `setText(...)` 的值换成 `NativeBridge.helloFromCpp()` 的返回值。屏幕上出现了 C++ 源文件里的那句话，说明这次调用的结果已经回到了 Java。三句话分别来自三次练习，当前版本启动时显示第三句。

## 点 Run 以后，电脑先做什么

此时工程里有 Java、布局 XML 和 `native_bridge.cpp`。模拟器需要一份能安装、包含可执行代码的文件，这就是 **APK**。点击 Android Studio 的 **▶ Run**，会先由 **Gradle** 按需构建这个应用。Java 代码和页面资源本来就在 `app` 模块的构建流程里，我们新加的 C++ 文件则通过下面两处配置接进来。

**第一处告诉 Gradle 去哪里找原生工程。** 打开标着 **Module: app** 的 `build.gradle.kts`。`ndkVersion` 选定编译 Android C++ 的工具链版本。`externalNativeBuild` 里的路径从 `app` 目录算起，落到写在 `native_bridge.cpp` 旁边的 `CMakeLists.txt`。 [app 模块的 Gradle 配置](../app/build.gradle.kts)

```kotlin
ndkVersion = "29.0.13113456"

externalNativeBuild {
    cmake {
        path = file("src/main/cpp/CMakeLists.txt")
        version = "3.22.1"
    }
}
```

**第二处告诉 CMake 要生成什么。** 你熟悉的 C++ 构建从这里开始。`add_library(rtc_jni SHARED native_bridge.cpp)` 的意思是，用这个源文件构建一个叫 `rtc_jni` 的动态库。CMake 描述构建目标，Android NDK 提供 Clang 等工具完成编译和链接，Android 构建流程再把生成的库放进 APK。我们在这次的 APK 里实际找到了 **`lib/x86_64/librtc_jni.so`**，其中 `x86_64` 是这次模拟器使用的 CPU 架构。 [CMakeLists.txt](../app/src/main/cpp/CMakeLists.txt)

Android Studio 随后把 APK 安装到模拟器并启动应用。这就把库文件送到了设备上。下面轮到页面代码使用它，Java 会用刚才 CMake 里起的短名字 **`rtc_jni`** 加载这份库。

## 应用启动后，谁先调用谁

### Android 先创建页面，把控制交给 onCreate

读 C++ 桌面程序时，你习惯从入口函数往下找。读这个 Android 工程，可以从 `MainActivity.onCreate()` 往下找。`Activity` 是 Android 管理应用页面的组件，工程清单把 `MainActivity` 标成了启动入口（`MAIN` 和 `LAUNCHER`）。用户启动应用后，Android 创建这个页面对象，随后调用你重写的 `onCreate()`。这就是你写的首页代码开始执行的时机。 [AndroidManifest.xml](../app/src/main/AndroidManifest.xml)

从 `onCreate()` 里抽出跟实验有关的四行，前两行准备页面，后两行取值并显示。 [MainActivity.java](../app/src/main/java/com/example/androidwebrtclab/MainActivity.java)

```java
setContentView(R.layout.activity_main);
TextView messageView = findViewById(R.id.message_text);

String messageFromCpp = NativeBridge.helloFromCpp();
messageView.setText(messageFromCpp);
```

第一行把 XML 描述的布局加载成页面上的一组控件。控件有了，第二行才能用 ID 找到其中那个 `TextView`。为什么打开 XML 还能看到 `Hello World!`，运行时屏幕却显示 `Hello from C++`？XML 给的是初始文字，第四行在页面创建过程中又给这个控件设置了一次文字。要知道新文字来自哪里，就顺着第三行往里走。

### Java 怎样从 helloFromCpp 找到原生函数

点进 `NativeBridge.helloFromCpp()`，会看到一个以分号结尾的 Java 方法声明。和 C++ 头文件里的函数声明一样，它告诉调用方方法叫什么、接收哪些参数、返回什么类型。要从声明走到实现，运行时得先知道**加载哪个库**，再知道**在库里找哪个函数**。 [NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java)

```java
public class NativeBridge {
    static {
        System.loadLibrary("rtc_jni");
    }

    public static native String helloFromCpp();
}
```

**找库靠 `loadLibrary`。** 第一次调用这个静态方法时，Java 会先初始化 `NativeBridge` 类，执行上面的 `static { ... }`。`System.loadLibrary("rtc_jni")` 用的是 CMake 目标的短名字，Android 加载的是前面打包进去的 `librtc_jni.so`。这样 C++ 代码就进入了当前应用进程。

**找函数靠这个实验采用的 JNI 命名约定。** 方法上的 `static` 让页面能直接用类名调用它，`native` 告诉运行时去找原生实现。看看 C++ 导出的名字，`Java_` 后面依次是包名 `com.example.androidwebrtclab`（用下划线连接各段）、类名 `NativeBridge`、方法名 `helloFromCpp`。这就是 Java 的那行声明与下面这段 C++ 代码相遇的地方。 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp)

```cpp
extern "C" JNIEXPORT jstring JNICALL
Java_com_example_androidwebrtclab_NativeBridge_helloFromCpp(JNIEnv* env, jclass) {
    return env->NewStringUTF("Hello from C++");
}
```

`extern "C"` 告诉 C++ 编译器使用 C 链接名，`JNIEXPORT` 让这个名字对库外可见。本次编译生成的 `.so` 确实导出了上面这个完整的函数名。下次读到类似的 JNI 函数，可以从名字末尾的类名和方法名找回 Java 调用方。

### C++ 的返回值怎样成为屏幕上的字

注意两边的参数看起来不一样。Java 写的是 `helloFromCpp()`，页面调用时没有传业务参数。进入 C++ 时，运行时会额外传入 `JNIEnv* env` 和 `jclass`。`env` 让当前线程可以调用 JNI 提供的函数。这个 Java 方法是静态方法，所以第二个参数代表 `NativeBridge` 这个类。

我们手里原本只有 C++ 字符串字面量 `"Hello from C++"`，而 Java 声明要返回 `String`。真正完成这次转换的是 **`env->NewStringUTF(...)`**。它用这段英文创建一个 Java 字符串，交给 C++ 一个 `jstring` 引用。函数把引用返回后，Java 用 `String messageFromCpp` 接住它，再继续执行 `messageView.setText(messageFromCpp)`。这一次是同一应用进程、同一主线程上的同步调用，读代码时可以直接把目光从 C++ 的 `return` 移回 Java 的下一行。

## 回头看，当时的提示各自说明什么

**Java 字符串的黄线说的是界面文案。** 直接写 `setText("Hello from Java")`，手机换了语言，这句英文也会照样显示。Android Lint 因此提示 `SetTextI18n`。当时用 **Alt + Enter → Extract string resource** 把它放进 `strings.xml`，Java 改为通过 `R.string.hello_from_java` 引用它。将来提供同名翻译资源，Android 就能按系统语言选取文字。

**C++ 的红线需要结合构建配置判断。** 当时编辑器提示 `Incorrect return type JNICALL, which should have been jstring`。我们用本机 NDK 核对过，Android 的 `JNICALL` 是展开为空的调用约定宏，Clang 看到的返回类型就是 `jstring`，语法检查也通过了。当时工程还没有给这个文件配置 CMake，编辑器缺少 NDK 头文件路径和编译参数。配置好 app 模块后，用 **File → Sync Project with Gradle Files** 或顶部的 **Sync Now**，Android Studio 才能按工程设置理解这份源码。**Sync** 更新构建配置，**Run** 则按需构建、安装并启动应用。

另一次确实需要改源码。手写函数签名时输入了全角括号 `（ ）`，要改成 C++ 能解析的半角 `(JNIEnv* env, jclass)`。回顾这两次经历时，可以看编译器究竟读到了什么，再决定改配置还是改字符。

## 下次打开工程，从哪里继续

| 打开或核对的项目 | 本次练习的实际设置 |
| --- | --- |
| 学习工程 | `E:\workspace\lesson\android\android-webrtc-lab`，在 Android Studio 里选 **Open** 打开这一层 |
| 开发环境 | Android Studio 在 `D:\Android\Android Studio`，Android SDK 在 `D:\Android\Sdk` |
| 工程与设备 | **Empty Views Activity** 模板，页面用 Java。Gradle 脚本用 Kotlin DSL。运行配置选 **app**，设备选 **Medium Phone API 37.0** |
| 平台和工具链 | `compileSdk = 37` 用于编译，`targetSdk = 37` 声明应用适配的系统行为，`minSdk = 29` 声明最低系统版本。编译 C++ 另选 NDK `29.0.13113456`、CMake `3.22.1`，目标要求 C++17 |

复习时可以倒着找一次。**如果想把屏幕上的话换成 `Hello from xrtc`，该改哪儿？** 从 `MainActivity` 的 `setText(messageFromCpp)` 看见变量的来源，点进 `NativeBridge.helloFromCpp()`，再找到 `native_bridge.cpp` 里创建字符串的那一行。要是想改文字在屏幕上的位置，则回到布局 XML 里的 `TextView`。能从同一个画面出发，按需求找到这两个不同的文件，这节课就串起来了。

下次从 `NewStringUTF(...)` 这一行往里走一步。让一个普通 C++ 函数生成问候语，再让 JNI 函数把结果转交给 Java。到那时，同一段生成文字的 C++ 逻辑就可以供其他平台调用，Android 这一侧的 JNI 函数专门负责 Java 需要的类型转换。
