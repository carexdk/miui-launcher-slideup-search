# MIUI 桌面上滑搜索恢复（LSPosed 模块）

恢复新版小米系统桌面（国内版）被移除的「桌面上滑全局搜索」。
同时支持两代桌面，模块运行时自动判断：

## Java 版桌面（如 RELEASE-7.50.06.2610）

对比旧版 `RELEASE-4.39.9.6369` 反编译：手势引擎完整保留
（`Workspace.onVerticalFling` → `GlobalSearchGestureMonitor` →
`openSearch("home_up")`，由 `launcher_slideup_gesture=global_search`
决定），国内版只在三处摘掉功能：启动时强制把 `global_search`
改回 `no_action`、两个设置页去掉「全局搜索」选项及映射。

模块拦掉强制改写、把选项加回去（顺序同旧版），首次运行把上滑
手势设回 `global_search` 一次，之后尊重用户在设置里的选择。

## Flutter/Rust 版桌面（如 RELEASE-8.01.03.1036）

包里无 dex，逻辑在 `libapp.so`（Dart）+ `libapp_launcher.so`（Rust）。
上滑搜索代码仍在（`openBySlideUp`、`initSlideUp gates: region=`），
读同一个设置键，但地区门控对 CN 直接禁用：实测把设置值钉为
`global_search` 并重启桌面，上滑仍无反应，而全局搜索 Intent 本身
可用。

模块因此在桌面进程内：把该设置键钉在 `global_search`（防写回），
并在桌面 Activity 上按旧版 `GlobalSearchGestureMonitor` 的判定
（快速上滑、距离 ≥100dp、速度 ≥1600px/s、主要垂直方向、避开
状态栏与底部系统手势区）识别上滑手势，发出旧版同款 Intent：
`ACTION_SEARCH` + `qsb://query?ref=home_up` →
`com.android.quicksearchbox`。

注意：抽屉模式下上滑是应用抽屉，与本模块手势冲突，请在经典
桌面模式下使用；文件夹/小部件内快速上滑滚动也可能触发，属已知
取舍。

## 使用

1. 安装 APK，在 LSPosed 里启用模块，作用域勾选「系统桌面」
   （`com.miui.home`）。
2. 重启系统桌面（或重启手机）。
3. 经典桌面模式下在桌面上滑打开全局搜索。

## 构建

GitHub Actions 云端构建（`.github/workflows/build.yml`），
release 签名密钥在仓库 Secrets 中注入，备份在家服务器 `.secrets`。
