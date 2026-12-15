# Android 第六课 · 用 Kotlin 页面调用第五课的 Java SDK

打开应用，屏幕中央还是 **Hello from RTC Core**。点一下文字，页面照常退出。单看屏幕，怎么知道运行的已经是 Kotlin 页面？这次最有用的线索是 Logcat 的第一行：

```text
23:45:39.284  10346-10346  RtcEngineLab  onCreate: KotlinMainActivity
```

[第五课](05-android-java-rtc-engine.md)把原生句柄藏进了 Java 的 `RtcEngine` 对象。这次换掉调用它的页面，仍能使用同一套 `start()`、`stop()`、`close()`。复习时可以把 [原来的 MainActivity.java](../app/src/main/java/com/example/androidwebrtclab/MainActivity.java) 和 [本课的 KotlinMainActivity.kt](../app/src/main/java/com/example/androidwebrtclab/KotlinMainActivity.kt) 并排打开，沿着这条路线看：

```text
点击应用图标
  → Android 根据清单启动 KotlinMainActivity
  → onCreate() 加载布局、显示问候语、创建 Engine、执行六次启停
  → 注册点击监听器，等待用户操作
  → 点击文字，调用 finish()
  → onDestroy() 关闭 Engine
```

## 第一个断点：谁选中了 Kotlin 页面

两个 Activity 都在 `com.example.androidwebrtclab` 包中，也都使用同一份布局。新建一个 `.kt` 文件不会改变桌面入口。我们在两个 XML 文件里都改了类名，但它们管的是两件不同的事。

| 文件 | 本课的配置 | 谁使用它 |
| --- | --- | --- |
| [AndroidManifest.xml](../app/src/main/AndroidManifest.xml) | `android:name=".KotlinMainActivity"` | Android 根据这个组件声明和它的 `MAIN`、`LAUNCHER` 过滤器确定桌面入口 |
| [activity_main.xml](../app/src/main/res/layout/activity_main.xml) | `tools:context=".KotlinMainActivity"` | Android Studio 用它辅助布局预览，不影响实际启动 |

如果打开布局只看见白色手机和蓝色线框，那是同一份布局的设计图和蓝图。选编辑器右上角的 **Code** 看 XML 源码，或选 **Split** 同时看代码和预览。

页面类名可以简写为 `.KotlinMainActivity`，因为 [app/build.gradle.kts](../app/build.gradle.kts) 已声明命名空间。这里的 `.kts` 是 Gradle 使用的 Kotlin 脚本，页面源码则是 `.kt`。本工程使用的 [Android Gradle Plugin 9.5.3](../gradle/libs.versions.toml) 已内置 Kotlin 支持，所以能把 Kotlin 页面和 Java SDK 放在同一个源码目录里一起编译。

## 从 onCreate() 读懂第一段 Kotlin

下面摘出文件开头的关键几行，省略了包名、导入和后续初始化逻辑：

```kotlin
private const val TAG = "RtcEngineLab"

class KotlinMainActivity : AppCompatActivity() {
    private var engine: RtcEngine? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        Log.i(TAG, "onCreate: ${javaClass.simpleName}")
        // 接着加载布局、创建 Engine
    }
}
```

从 C++ 的角度看，冒号后面的 `AppCompatActivity()` 表示继承父类并调用它的无参构造函数。`override` 说明这个函数重写父类方法，`fun` 声明函数。参数类型写在名字后面；这里没有返回值需要交给调用者，省略了 `: Unit`。

两个问号出现的原因不同。首次打开页面时可能没有可恢复的状态，所以参数是 `Bundle?`。而页面刚创建时还没拿到 Engine，退出时又要清空引用，所以成员是 `var engine: RtcEngine? = null`。`var` 表示以后可以重新赋值，`?` 表示允许赋成 `null`。

`TAG` 写在类外，`private` 把这个顶层常量的可见范围限定在当前文件。`${javaClass.simpleName}` 是字符串模板，等价于把 Java 的 `getClass().getSimpleName()` 结果插入日志。**第一行打印的是实际对象的类名**，即使两个页面长得一样，也能据此区分。

## 为什么 XML 里写的是 Hello World，运行时却显示 C++ 的文字

```kotlin
WindowCompat.enableEdgeToEdge(window)
setContentView(R.layout.activity_main)

val messageView = checkNotNull(
    findViewById<TextView>(R.id.message_text)
)

val messageFromCpp = NativeBridge.helloFromCpp()
messageView.text = messageFromCpp
```

`setContentView()` 先把布局里的 `ConstraintLayout` 和 `TextView` 创建出来，`findViewById<TextView>()` 才能按编号找到文字控件。布局给它的初始值是 `Hello World!`。如果当前布局里找不到这个必需控件，`checkNotNull()` 会当场抛出 `IllegalStateException`，便于定位布局与代码不匹配的问题。

下一行直接调用 [NativeBridge.java](../app/src/main/java/com/example/androidwebrtclab/NativeBridge.java) 声明的静态方法。JNI 调用 `rtc_core_greeting()` 取得英文字符串，再通过 `NewStringUTF()` 返回给页面。最后的赋值覆盖了 XML 里的初始文字。这条问候语路径没有经过 `RtcEngine`，此时页面还没有创建 Engine。

| Java 写法 | Kotlin 页面中的写法 | 理解方式 |
| --- | --- | --- |
| `getWindow()` | `window` | 用属性语法读取 Java Getter |
| `messageView.setText(messageFromCpp)` | `messageView.text = messageFromCpp` | 写属性时调用 Java Setter |
| `final TextView messageView = ...;` | `val messageView = ...` | 引用不能重新赋值，控件本身仍可修改 |
| `engine = new RtcEngine();` | `engine = RtcEngine()` | 直接调用 Java 构造函数，省去 `new` |

用 C++ 指针作类比，`val messageView` 的限制更接近 `TextView* const`：不能换成另一个控件，但可以修改当前控件的文字。

## 从 Kotlin 的一次 start() 追到 C++ 的 running

在 `onCreate()` 的 `try` 里，`engine = RtcEngine()` 调用 [RtcEngine.java](../app/src/main/java/com/example/androidwebrtclab/RtcEngine.java) 的构造函数。构造成功后，页面保存 Java 对象引用，Java 对象保存原生编号。若构造抛出 `IllegalStateException`，页面记录异常，调用 `finish()` 请求退出，再用 `return` 结束当前函数，避免继续测试。

构造成功后，页面调用自己定义的 `runEngineChecks()`。读前三行就能看见 Kotlin、Java 和 C++ 的分工：

```kotlin
val currentEngine = engine ?: return

var status = currentEngine.start()
Log.i(TAG, "start status=$status")
```

为什么不像 Java 那样直接写 `engine.start()`？`engine` 是可空、可变的成员属性。Kotlin 不能把以后每次读取都当成非空。`?:` 在这里的意思是：先读一次成员，如果值为空，就退出 **runEngineChecks()**；否则把同一个对象的引用保存在非空局部变量 `currentEngine` 中。这里没有创建第二个 Engine。

```text
KotlinMainActivity.runEngineChecks()
  → currentEngine.start()                          Kotlin 调用 Java 实例方法
  → RtcEngine.start() → requireHandle()            Java 检查并取出编号
  → NativeBridge.startEngine(handle)               Java 声明的 native 方法
  → JNI 查 engine_table，调用 it->second.get()     从智能指针借用 rtc_engine*
  → rtc_engine_start(engine)                       C++ 判断并更新 running
  ← 状态码经 JNI、Java 返回给 Kotlin 的 status
```

可以顺着 [native_bridge.cpp](../app/src/main/cpp/native_bridge.cpp) 和 [rtc_core.cpp](../app/src/main/cpp/core/rtc_core.cpp) 找到最后两步。JNI 入口绑定的是声明原生方法的 `NativeBridge`，所以把调用方从 Java 页面换成 Kotlin 页面，无需改 JNI 函数名。

同一个 `currentEngine` 被反复使用，引用可以声明为 `val`；每次操作都要覆盖上一次的返回值，所以 `status` 用 `var`。字符串模板里的 `$status` 只负责把结果写进日志。

| 调用顺序 | 操作前 | 返回值 | 操作后 |
| --- | --- | --- | --- |
| 第一次 `start()` | 已停止 | `0` | 运行中 |
| 再次 `start()` | 运行中 | `-2` | 运行中 |
| 第一次 `stop()` | 运行中 | `0` | 已停止 |
| 再次 `stop()` | 已停止 | `-2` | 已停止 |
| 重新 `start()` | 已停止 | `0` | 运行中 |
| 最后一次 `stop()` | 运行中 | `0` | 已停止 |

这一组结果与[第四课的状态机](04-android-engine-state.md)一致。两个 `-2` 都是有意触发的重复操作。复习时可以特别看 `restart status` 的上一行：真正发起重新启动的是 `currentEngine.start()`，日志标签只是文字。当前核心的启停只切换布尔值，还没有建立 WebRTC 连接。

## onCreate() 返回后，谁还会执行花括号里的代码

页面在完成启停实验后注册了两个监听器。它们的写法都用到了 Kotlin 的尾随 Lambda：最后一个实参是 Lambda 时，可以把花括号写在函数调用的圆括号外。

**点击监听器。** Java 里的 `messageView.setOnClickListener(view -> finish());` 变成了：

```kotlin
messageView.setOnClickListener {
    finish()
}
```

执行到这里时，页面只是把回调交给 `TextView`。用户点击文字时，Android 才调用它。回调有一个参数，代表被点击的控件；如果要读它的 ID，可以写 `it.id`。本课只需要请求结束页面，所以直接调用 `finish()`。

**系统栏监听器。** 前面的 `enableEdgeToEdge(window)` 允许布局延伸到系统栏区域。页面按 `R.id.main` 找到根布局，在系统分发窗口边衬时给它设置内边距：

```kotlin
ViewCompat.setOnApplyWindowInsetsListener(rootView) { view, insets ->
    val systemBars = insets.getInsets(WindowInsetsCompat.Type.systemBars())
    view.setPadding(systemBars.left, systemBars.top, systemBars.right, systemBars.bottom)
    insets
}
```

这里有两个参数，`view` 是根布局，`insets` 是本次收到的窗口边衬。最后单独写的 `insets` 是 Lambda 的返回值，对应 Java 的 `return insets;`。监听器返回原来的信息，子控件仍有机会继续处理它。

## 最后一次 stop() 已经成功，为什么退出还要 close()

在最后一次 `stop()` 和点击文字之间，C++ 对象处于已停止状态，JNI 表仍然持有它，Java 包装对象里的编号也仍然有效。点击文字触发 `finish()`，本次正常退出时 Android 随后调用了页面的 `onDestroy()`：

```kotlin
override fun onDestroy() {
    try {
        engine?.let { currentEngine ->
            currentEngine.close()
            engine = null

            Log.i(TAG, "Engine closed")
        }
    } catch (e: IllegalStateException) {
        Log.e(TAG, "Failed to close engine", e)
    } finally {
        super.onDestroy()
    }
}
```

这里要把两个“清空”分开。先由 Java 的 `close()` 通知 JNI 移除表项，核心释放 C++ 对象，Java 再将自己的 `nativeHandle` 置为 `0`。方法成功返回之后，Kotlin 的 `engine = null` 才解除页面对 Java 对象的引用。如果关闭抛出异常，页面会记录失败；父类的 `onDestroy()` 放在 `finally` 中，保证这条收尾路径也会执行。

把本课接触的空安全语法放回这个场景里，选择起来就容易了：

| 写法 | 当 `engine` 为空时 | 适用场景 |
| --- | --- | --- |
| `val currentEngine = engine ?: return` | 退出当前函数 | 后面六次操作都依赖这个对象 |
| `engine?.close()` | 跳过这次调用 | 只需要尝试关闭 |
| `engine?.let { currentEngine -> ... }` | 跳过整段 Lambda | 只在有对象时才关闭、置空并打印成功日志 |
| `engine!!.start()` | 抛出 `NullPointerException` | 这是非空断言，本课没有使用 |

**Kotlin 的非空检查只能确认 Java 引用存在。** 如果还持有已经关闭的 Java 对象，`engine?.start()` 仍会进入 Java，最终由 `requireHandle()` 抛出 `IllegalStateException`。这正是第五课“关闭后再次启动”实验验证的情况。

## 12 月 15 日实测与下次复习

在 Android Studio 中选择 **app** 和模拟器，点击 **Run**，在 Logcat 输入 `tag:RtcEngineLab`。先等页面显示，再点击中央的 **Hello from RTC Core**。下面是本课实际运行的九条日志，保留了时间、进程号与线程号、标签和消息。

```text
23:45:39.284  10346-10346  RtcEngineLab  onCreate: KotlinMainActivity
23:45:39.460  10346-10346  RtcEngineLab  Engine created
23:45:39.460  10346-10346  RtcEngineLab  start status=0
23:45:39.460  10346-10346  RtcEngineLab  start again status=-2
23:45:39.460  10346-10346  RtcEngineLab  stop status=0
23:45:39.460  10346-10346  RtcEngineLab  stop again status=-2
23:45:39.460  10346-10346  RtcEngineLab  restart status=0
23:45:39.460  10346-10346  RtcEngineLab  stop status=0
23:46:07.590  10346-10346  RtcEngineLab  Engine closed
```

复习时按三个位置读日志：

1. **第一行看页面。** 两个页面都能显示相同的问候语，类名才能确认这次进入了 `KotlinMainActivity`。如果仍进入旧页面，先看清单里哪个 Activity 带有 `MAIN` 和 `LAUNCHER`。
2. **中间看六次返回值。** 创建成功后应依次看到 `0、-2、0、-2、0、0`。如果对不上，先核对每条日志上方实际调用了 `start()` 还是 `stop()`。
3. **最后一行看释放。** 这次从最后一次停止到关闭相隔约 28 秒，期间页面在等用户点击。下次运行的进程号和时间间隔可以不同。

这次 `currentEngine.start()` 返回时，Kotlin 已经拿到了结果。假如以后网络状态在函数返回几秒后才改变，页面又怎么知道？下一课就从这个问题开始，学习让 C++ 通过 JNI 主动回调 Java。
