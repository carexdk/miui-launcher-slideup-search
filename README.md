# MIUI 桌面上滑搜索恢复（LSPosed 模块）

恢复新版小米系统桌面（国内版）被移除的「桌面上滑全局搜索」。

## 背景

对比旧版系统桌面 `RELEASE-4.39.9.6369`（有上滑搜索）与新版
`RELEASE-7.50.06.2610`（无上滑搜索）反编译结果：手势引擎在新版里
完整保留（`Workspace.onVerticalFling` → `GlobalSearchGestureMonitor`
→ `openSearch("home_up")`，由 `launcher_slideup_gesture=global_search`
决定是否启用），新版国内版只在三处把功能摘掉：

1. `GlobalSearchUtil.updateslideUpGestureGlobalSearch()` 启动时把已存的
   `global_search` 上滑手势强制改写为 `no_action`。
2. `MiuiHomeSettings` 国内版上滑手势选项去掉「全局搜索」及其映射。
3. `BaseAllAppsSettingsFragment` 国内版同上。

## 模块做的事

- Hook 掉上面第 1 处强制改写。
- 在两个设置页把「全局搜索」选项和映射加回去（顺序同旧版：
  全局搜索 / 内容中心 / 无操作）。
- 首次运行把上滑手势设回 `global_search` 一次（带标记，之后尊重用户
  在设置里的选择，不再强改）。

## 使用

1. 安装 APK，在 LSPosed 里启用模块，作用域勾选「系统桌面」
   （`com.miui.home`）。
2. 重启系统桌面（或重启手机）。
3. 经典桌面模式下在桌面上滑即可打开全局搜索；也可在
   桌面设置 → 上滑手势里改回内容中心/无操作。

注意：抽屉模式下上滑是应用抽屉，桌面本身就不走这条手势；
折叠屏/翻盖机型的上滑设置被桌面移除，不在本模块范围内。

## 构建

GitHub Actions 云端构建（`.github/workflows/build.yml`），
release 签名密钥在仓库 Secrets 中注入。
