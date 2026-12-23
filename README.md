# MIUI 桌面上滑搜索恢复（LSPosed 模块）

恢复 HyperOS 4 新版小米系统桌面（`RELEASE-8.01.03.1036`，Flutter/Dart + Rust，
国内版）被移除的「桌面上滑全局搜索」。

**仅支持系统桌面 8.01**（`com.miui.home` versionCode `801031036`，arm64-v8a）。
需要 LSPosed v2.2.0 及以上（支持 HyperOS Runtime 注入）。

## 为什么必须走 native

8.01 桌面是 `hyos_spawner` fork 出来的 HyperOS Runtime 进程，没有 ART Activity，
Flutter 界面由 `libapp.so`（Dart AOT）+ `libapp_launcher.so`（Rust）驱动。
传统 Java Xposed hook 在这个进程里无从下手，必须由 native 模块直接修改
`libapp.so` 里的 Dart 代码。

## 工作原理（v1.0.1）

1. 模块是 libxposed API 102 模块：`META-INF/xposed/module.prop`、`java_init.list`、
   `native_init.list`、`scope.list`（作用域固定为 `com.miui.home`）。
2. LSPosed 把 Java 入口 `ModuleEntry` 加载进桌面进程后，入口调用
   `System.loadLibrary("SlideUpSearch")`；LSPosed 触发 `native_init`，把
   `libSlideUpSearch.so` 载入同一个进程（`libSlideUpSearch.so` 只依赖
   libc/libdl/liblog，不能依赖 libc++_shared，HYOS 的 linker namespace 里没有它）。
3. native 线程轮询 `/proc/self/maps`，通过 APK 内 `lib/arm64-v8a/libapp.so` 条目的
   文件偏移（`0x18d8000`）定位内存里的 Dart 镜像，校验 ELF 头后对 5 处
   `isChineseRom` 地区门控做指令改写（原始字不匹配则整组拒绝，fail-closed）：

   | 位置（libapp.so vaddr） | 原指令 | 改为 | 作用 |
   |---|---|---|---|
   | `0x166ee58` | `tbnz w0,#4,0x166ef14` | `nop` | `OverlayGetxController.initInternationalCenterController` 不再提前返回，国内版也注册 `InternationalContentCenterSwipeController` |
   | `0x16de83c` | `tbz w0,#4,0x16de850` | `b 0x16de850` | `InternationalContentCenterSwipeController._canShowEffect` 跳过地区门控，上滑可以拦截 |
   | `0x166d9a8` | `tbnz w0,#4,0x166d9fc` | `nop` | `_LauncherOverlayWidgetState._buildContent` 国内版也构造上滑动作对象 |
   | `0x1e24624` | `tbz w0,#4,0x1e24630` | `b 0x1e24630` | `InternationalContentCenter.openBySlideUp` 跳过地区门控 |
   | `0x1e24808` | `tbz w0,#4,0x1e24814` | `b 0x1e24814` | `InternationalContentCenter.openSearchBySlideUp` 跳过地区门控 |

4. 上滑松手后，Rust 侧的 overlay 服务握手在国内版不会真正打开内容中心，
   所以模块通过 LSPosed 的 `hook_func` 在
   `InternationalContentCenterSwipeController.onTouchEvent`（`0x1117144`）入口
   装了一个 Dart ABI 跳板：调用原函数后，若事件是 `PointerUpEvent`
   （Dart class id `0x19b4`/`0x1cb1`），直接调用桌面的上滑入口闭包
   `0x166daa0`（`openBySlideUp(context, mode)`），由桌面自己的
   `OpenSearchUtil` 解析并拉起全局搜索。

   实测链路（logcat）：
   ```
   SlideUpSearchNative: slide-up triggered: closure returned (count=1)
   flutter: [Info]InternationalContentCenter, openBySlideUp(globalSearchWithFallback): pkg=0
   flutter: [Info]InternationalContentCenter, openSearchBySlideUp: com.android.quicksearchbox/com.android.quicksearchbox.SearchActivityTransparent
   ```

> 首次触发时系统可能弹出「用哪个应用打开」选择器（Google App 与系统搜索都声明了
> `android.search.action.GLOBAL_SEARCH`），选择「系统搜索 / 小米搜索」并设为默认后
> 即可直接打开。`launcher_slideup_gesture` 设置值不影响本模块（实测 `no_action`
> 与 `content_center` 均可触发）。

### 补丁为什么需要巡检（v1.0.1 起）

桌面进程把 `libapp.so` 以**私有可执行映射**直接从 APK 读入。模块对这 5 处指令和
`onTouchEvent` 入口（hook prologue）的改写落在该映射的 COW 私有页上；进程运行期间
这些页可能被内存回收丢弃，内核随后从 APK 重新 page-in，指令便恢复成原始字节，
表现为「过一段时间上滑搜索失效，重启桌面又好了」。

v1.0.1 起，worker 在打补丁后常驻为巡检线程（每 2 秒）：发现任一补丁字或 hook 入口
回到 APK 原始字节，立即重写并重新 `mlock` 该页。可用下面的日志确认：

```
SlideUpSearchNative: watchdog re-applied 2 reverted site(s) (round=1)
```

调试开关（系统属性，每个进程启动时读取一次）：

```
debug.slideup.mode=0     只校验不修改
debug.slideup.mode=31    五处补丁 + 跳板全开（缺省）
debug.slideup.mode=<N>   按位选择补丁，bit i 对应第 i 条补丁
```

改完属性后重启桌面（`killall com.miui.home`）生效。

## 构建

```bash
# 1. 编译 native 库（只需要 Android NDK，脚本自动定位）
bash scripts/build_native.sh

# 2. 编译 APK（Gradle 9.9.4 + JDK 17）
gradle :app:assembleRelease
```

GitHub Actions 云端构建见 `.github/workflows/build.yml`，release 签名密钥在仓库
Secrets 中注入，备份在家服务器 `.secrets`。

## 安装

1. 安装 APK，在 LSPosed 里启用模块并确认作用域勾选「系统桌面」（`com.miui.home`）。
2. 重启系统桌面（或重启手机）。
3. 经典桌面模式下在桌面上滑即可打开全局搜索。

> 注意：如果重装过模块（卸载再装），LSPosed 会清掉启用状态和作用域，需要重新勾选；
> 覆盖安装（同签名）不受影响。
