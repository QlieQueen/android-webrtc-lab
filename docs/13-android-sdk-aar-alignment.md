# Android 第十三课 · 实验 A 收官：拆库、`:sdk` AAR 交付、`DirectByteBuffer` 与真机 16 KB 验收

[第十二课](12-android-java-callback-queue-ui.md)跑通了三线程流水线和可交互调试页。到这里为止，C ABI 异步桥接的逻辑已经完整，但工程还停留在单模块 `:app` 和单个 `librtc_jni.so` 的教学形态。

本课完成 **实验 A（里程碑 1）** 的工程化收官，使产物达到可以直接交付给接入方并安装到真机验证的标准：

1. 将 SDK 代码与 C++ 工程抽离为独立的 Android Library 模块 `:sdk`，产出 **`sdk-release.aar`**，`:app` 改为 `implementation(project(":sdk"))`；
2. 在 CMake 中把原生库拆分为 **`librtc_core.so`** 与 **`librtc_jni.so`**，开启 `CXX_VISIBILITY_PRESET hidden` 并统一使用共享标准库 `c++_shared`；
3. 补齐 `DirectByteBuffer` 大块连续内存传递边界与防溢出切片校验；
4. 开启全量 R8 压缩混淆，验证 `sdk/consumer-rules.pro` 生效；
5. 用 `jar`、`llvm-nm`、`llvm-readelf`、`zipalign -P 16` 完成导出符号、动态依赖与 **16 KB 页对齐**检查，并在 **x86_64 模拟器**与 **OnePlus 8T (`arm64-v8a`) 真机**双端跑通。

## 一、双模块架构：为什么让 `:app` 直接依赖 `:sdk`

重构后的目录分工清晰，后续可直接对应迁入跨端 `xrtc-sdk` 工程：

```text
android-webrtc-lab/
├── settings.gradle.kts / build.gradle.kts / gradle/libs.versions.toml
├── sdk/                                      ← Android Library 模块，产出 sdk-release.aar
│   ├── .gitignore                            ← 忽略 /build，避免构建产物进 Git
│   ├── build.gradle.kts                      ← AGP 9 library、arm64-v8a/x86_64、c++_shared
│   ├── consumer-rules.pro                    ← 随 AAR 自动合并进接入方的 R8 保留规则
│   └── src/main/
│       ├── AndroidManifest.xml
│       ├── cpp/
│       │   ├── CMakeLists.txt                ← 拆分 librtc_core.so + librtc_jni.so
│       │   ├── native_bridge.cpp             ← 新增 SendDirectBuffer（共 8 条动态注册）
│       │   └── core/rtc_core.{h,cpp}
│       └── java/com/example/androidwebrtclab/
│           ├── NativeBridge.java
│           ├── RtcEngine.java
│           └── RtcEngineListener.java
└── app/                                      ← 纯 Demo 应用，通过 implementation(project(":sdk")) 消费
    ├── build.gradle.kts                      ← 移除 CMake/NDK 配置，开启 Release 全量 R8
    └── src/main/java/com/example/androidwebrtclab/
        ├── KotlinMainActivity.kt
        └── MainActivity.java
```

这里有三个实用配置要点：
- **命名空间与 Java 包名分离**：`sdk/build.gradle.kts` 使用 `namespace = "com.example.androidwebrtclab.sdk"` 避免与 `:app` 的 `R` 类冲突，而 Java 源码仍保持 `package com.example.androidwebrtclab`，因此 `JNI_OnLoad` 的 `FindClass` 和页面 `import` 零改动。
- **多 `.so` 必须配 `-DANDROID_STL=c++_shared`**：拆出 `librtc_core.so` 与 `librtc_jni.so` 后，两个库都依赖 C++ 标准库；共享 `libc++_shared.so` 能避免多份静态 STL 运行时状态冲突。
- **独立 `sdk/.gitignore`**：根目录 `.gitignore` 中的 `/build` 只忽略根级目录；新增子模块时必须像 [app/.gitignore](../app/.gitignore) 一样补上 [sdk/.gitignore](../sdk/.gitignore)（`/build`），否则 `sdk/build/` 下的大量中间产物会被误纳入版本控制。

## 二、CMake 拆库与符号可见性控制

打开 [sdk/src/main/cpp/CMakeLists.txt](../sdk/src/main/cpp/CMakeLists.txt)：

```cmake
add_library(rtc_core SHARED
        core/rtc_core.cpp
)
set_target_properties(rtc_core PROPERTIES
        CXX_VISIBILITY_PRESET hidden
)

add_library(rtc_jni SHARED
        native_bridge.cpp
)
target_link_libraries(rtc_jni PRIVATE rtc_core log)
set_target_properties(rtc_jni PROPERTIES
        CXX_VISIBILITY_PRESET hidden
)
```

开启 `CXX_VISIBILITY_PRESET hidden` 后，编译器默认隐藏所有未显式声明可见性的 C++ 符号：
- `librtc_core.so` 只导出在 [rtc_core.h](../sdk/src/main/cpp/core/rtc_core.h) 中标记了 `RTC_API` 的 6 个纯 C 函数；
- `librtc_jni.so` 只导出标记了 `JNIEXPORT` 的 `JNI_OnLoad`（动态注册的 8 个函数都在匿名命名空间中，不对外暴露符号）。

同时，`librtc_core.so` 不链接 `log`，也不包含 `<jni.h>`，成为真正零 Android 平台依赖的可复用核心库。在 Android API 29+ 上，Java 侧只需 `System.loadLibrary("rtc_jni")`，系统动态链接器会自动按 `DT_NEEDED` 加载同目录的 `librtc_core.so` 和 `libc++_shared.so`。

## 三、`DirectByteBuffer` 大块内存传递与防溢出校验

对于大块连续数据，相比 `byte[]`（经 `GetByteArrayRegion` 从 Java 堆拷贝），`DirectByteBuffer` 允许 JNI 直接取得堆外内存首地址与容量。

> **注意**：JNI 不会自动读取 Java `ByteBuffer` 的 `position()` / `limit()`，必须由调用方显式传入 `offset` 和 `size`，并在 C++ 侧做严格边界校验。

在 [sdk/src/main/cpp/native_bridge.cpp](../sdk/src/main/cpp/native_bridge.cpp) 新增 `SendDirectBuffer` 并注册到 `kNativeMethods`（签名 `"(JLjava/nio/ByteBuffer;II)I"`，总计 8 条）：

```cpp
void* base = env->GetDirectBufferAddress(buffer);
const jlong capacity = env->GetDirectBufferCapacity(buffer);
if (base == nullptr || capacity < 0 ||
    static_cast<jlong>(offset) > capacity ||
    static_cast<jlong>(size) > capacity - static_cast<jlong>(offset)) {
    return RTC_E_ARGUMENT;
}

const auto* data = static_cast<const uint8_t*>(base) + offset;
return rtc_engine_send(entry->core, data, static_cast<size_t>(size));
```

这里用 `size > capacity - offset` 而不是 `offset + size > capacity`，防止两个大 `int` 相加溢出绕过校验。当前教学核心 `rtc_engine_send` 仍会拷贝数据进命令队列，因此本例减少的是 Java 堆数组封送开销，并非全程零拷贝；若底层要异步借用 direct 内存，则必须同时持有 `ByteBuffer` 的全局引用并在消费完成后释放。

## 四、R8 严苛模式与 `consumer-rules.pro`

AGP 9 默认模板在 [app/build.gradle.kts](../app/build.gradle.kts) 中带了 `packageScope = setOf("androidx.**", "kotlin.**", "kotlinx.**")`，会跳过对应用自身包名的混淆。本课去掉 `packageScope`，仅保留 `optimization { enable = true }`，让 R8 对 `com.example.androidwebrtclab` 执行完整压缩与混淆，以此实测 [sdk/consumer-rules.pro](../sdk/consumer-rules.pro)：

```proguard
# RegisterNatives uses FindClass and binds all native methods by exact name/signature.
-keep class com.example.androidwebrtclab.NativeBridge { *; }

# JNI references RtcEngine in method descriptors and looks up onNativeEvent via GetMethodID.
-keep class com.example.androidwebrtclab.RtcEngine {
    private void onNativeEvent(int, byte[]);
}
```

规则中不写任何全局优化选项（符合 AGP 9 禁止 Library consumer 规则注入全局选项的约束），只精准保住被 `FindClass` / `RegisterNatives` / `GetMethodID` 反射依赖的类与成员签名。

## 五、全套构建与 7 项硬核验收记录（2027 年 1 月 2 日）

### 1. 一键构建 AAR 与 Debug / Release APK

```powershell
$env:JAVA_HOME='D:\Android\Android Studio\jbr'
$env:Path="$env:JAVA_HOME\bin;$env:Path"
.\gradlew.bat :sdk:assembleRelease :app:assembleDebug :app:assembleRelease --stacktrace
```

`BUILD SUCCESSFUL in 1m 22s`，产出三个产物：
- `sdk\build\outputs\aar\sdk-release.aar`
- `app\build\outputs\apk\debug\app-debug.apk`（33,478,162 字节）
- `app\build\outputs\apk\release\app-release-unsigned.apk`（20,900,814 字节）

### 2. 产物诊断实测结果

| 检查项 | 执行工具 | 实测结论 |
| --- | --- | --- |
| AAR 内容 | `jar tf sdk-release.aar` | 包含 `classes.jar`、`proguard.txt`、`AndroidManifest.xml`，以及 `arm64-v8a` / `x86_64` 下完整的 `librtc_core.so`、`librtc_jni.so`、`libc++_shared.so` |
| `librtc_core.so` 导出符号 | `llvm-nm -D --defined-only` | 仅导出 **6 个 `RTC_API` C 符号**：`rtc_core_greeting`、`rtc_engine_create`、`rtc_engine_start`、`rtc_engine_send`、`rtc_engine_stop`、`rtc_engine_destroy` |
| `librtc_jni.so` 导出符号 | `llvm-nm -D --defined-only` | 仅导出 **1 个符号**：`JNI_OnLoad` |
| 动态依赖（`DT_NEEDED`） | `llvm-readelf -d` | `librtc_jni.so` 依赖 `librtc_core.so` + `liblog.so` + `libc++_shared.so`；`librtc_core.so` 仅依赖 `libc++_shared.so` / 系统 C 库，**零 `liblog` / JNI 依赖** |
| ELF 16 KB 段对齐 | `llvm-readelf -lW`（`arm64-v8a`） | `librtc_core.so`、`librtc_jni.so`、`libc++_shared.so` 全部 `LOAD` 段对齐值均为 **`0x4000`（16 KB）** |
| APK ZIP 16 KB 对齐 | `build-tools\36.0.0\zipalign -c -P 16 -v 4` | Debug APK 与 Release APK 全部 6 个 `.so` 均为 `(OK)`，结论 **`Verification successful`** |
| R8 混淆规则生效 | 检查 `app\build\outputs\mapping\release\mapping.txt` | `RtcEngineListener` 已混淆为 `ii`（`onStarted -> d`, `onData -> e`, `onStopped -> h`），`RtcEngine.send -> b`、`sendDirect -> c`；但 `NativeBridge` 及 `RtcEngine.onNativeEvent(int,byte[])` **原名完整保留** |

### 3. 模拟器与真机双端运行实测

**① `x86_64` 模拟器（`emulator-5554`，`PAGE_SIZE=4096`）**
- 拆库版 `app-debug.apk` 安装启动后，自动加载 `librtc_jni.so` → `librtc_core.so` → `libc++_shared.so`，打印 `[native] JNI_OnLoad RegisterNatives ok (count=8)`；
- 点击按钮 1 实测：`sendDirect(offset=1,size=4) queued=0` → `onData signed=[-34, -83, -66, -17] hex=[DE AD BE EF]`；越界调用 `sendDirect(direct, 4, 4)` 准确返回 `-1`。

**② `arm64-v8a` 安卓真机（OnePlus 8T / `KB2000` / Android 14 / API 34 / `PAGE_SIZE=4096`）**
同时连着模拟器和真机时，用 `adb -d` 指定 USB 真机安装并启动：

```powershell
& 'D:\Android\Sdk\platform-tools\adb.exe' -d install -r .\app\build\outputs\apk\debug\app-debug.apk
& 'D:\Android\Sdk\platform-tools\adb.exe' -d shell am start -n com.example.androidwebrtclab/.KotlinMainActivity
& 'D:\Android\Sdk\platform-tools\adb.exe' -d logcat -s RtcEngineLab:I
```

真机点击按钮 1 实测日志（进程 `20822`，主线程 `20822`、核心工作线程 `20915`、Java 回调线程 `20916`）：

```text
01-14 05:59:15.057 20822 20915 I RtcEngineLab: [native] OnCoreEvent event=1, size=0
01-14 05:59:15.059 20822 20916 I RtcEngineLab: onStarted thread=rtc-callback
01-14 05:59:15.060 20822 20915 I RtcEngineLab: onNativeEvent event=3 data=[0, -1, 1, -128] thread=Thread-10
01-14 05:59:15.063 20822 20916 I RtcEngineLab: onData signed=[0, -1, 1, -128] hex=[00 FF 01 80] thread=rtc-callback
01-14 05:59:15.064 20822 20916 I RtcEngineLab: onData signed=[] hex=[] thread=rtc-callback
01-14 05:59:15.066 20822 20822 I RtcEngineLab: sendDirect(offset=1,size=4) queued=0
01-14 05:59:15.069 20822 20916 I RtcEngineLab: onData signed=[-34, -83, -66, -17] hex=[DE AD BE EF] thread=rtc-callback
01-14 05:59:15.069 20822 20822 I RtcEngineLab: sendDirect(out-of-bounds) status=-1
01-14 05:59:15.071 20822 20916 I RtcEngineLab: onStopped thread=rtc-callback
```

## 六、本课踩过的坑与排障笔记

| 现象 | 原因 | 修正 |
| --- | --- | --- |
| 启动后刚打印 `onCreate` 进程立刻闪退，且 `tag:RtcEngineLab` 看不到异常 | `kNativeMethods` 中把 `ByteBuffer` 拼成了 `ButeBuffer` 且漏写函数指针，触发 `RegisterNatives` 加载期 Fail-Fast 失败；`tag:RtcEngineLab` 过滤掉了 `AndroidRuntime` 堆栈 | 修正签名并补全 `reinterpret_cast<void*>(SendDirectBuffer)`；排查崩溃改用 `package:mine level:error` |
| `adb install` 报错 `more than one device/emulator` | 模拟器 `emulator-5554` 与 USB 真机同时在线 | 用 `adb -d` 指定 USB 真机（`-e` 指定模拟器，或 `-s <serial>`） |
| 新增 `:sdk` 模块后 `git status` 出现大量 `sdk/build/` 文件 | 根 `.gitignore` 的 `/build` 只匹配根目录 | 新增 [sdk/.gitignore](../sdk/.gitignore) 写入 `/build` |

## 七、复习检查

1. 拆成 `librtc_core.so` 和 `librtc_jni.so` 后，为什么必须把 `ANDROID_STL` 设为 `c++_shared` 而不是 `c++_static`？
2. 开启 `CXX_VISIBILITY_PRESET hidden` 后，为什么 `librtc_core.so` 还能导出 6 个函数、`librtc_jni.so` 还能导出 `JNI_OnLoad`？
3. `SendDirectBuffer` 里为什么用 `size > capacity - offset` 而不是 `offset + size > capacity`？
4. 在 `mapping.txt` 中看到 `RtcEngineListener` 被混淆成了 `ii`，为什么 Release 版回调仍然不会崩溃？

至此，**实验 A（C ABI 桥接与 AAR 交付）全部完结**。下一阶段（第十四课起）我们进入 **实验 B：Android 系统硬件视频编解码与 EGL/Surface 低拷贝闭环**，直接在刚连上的 OnePlus 8T 真机上实测高通硬件 `MediaCodec`！
