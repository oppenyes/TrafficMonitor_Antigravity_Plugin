# TrafficMonitor Antigravity Plugin (`AgyUsage`)

[TrafficMonitor](https://github.com/zhongyang219/TrafficMonitor) 的 Google Antigravity（AGY）额度监控插件，用于在 Windows 任务栏或桌面悬浮窗实时显示 **Gemini** 与 **Claude/GPT** 模型的 5 小时滚动额度与本周剩余额度。

> 灵感致谢：[HCLonely/TrafficMonitor_Codex_Plugin](https://github.com/HCLonely/TrafficMonitor_Codex_Plugin)

---

## 功能特性

- **零额外 Token 消耗**：通过调用官方 `agy usage --json` 子命令查询账号配额状态（`total_tokens = 0`），不触发大模型推理，不碰私有未公开端口。
- **4 项独立显示指标**（可在 TrafficMonitor 显示设置中自由勾选）：
  - `AGY 5h`：Gemini 模型 5 小时剩余额度百分比（支持任务栏资源进度条）
  - `AGY 周`：Gemini 模型每周剩余额度百分比（支持任务栏资源进度条）
  - `3P 5h`：Claude / GPT 模型 5 小时剩余额度百分比
  - `3P 周`：Claude / GPT 模型每周剩余额度百分比
- **本地化悬停详情**：鼠标悬停自动将 UTC 重置时间转换为系统本地时间，并显示剩余倒计时（如 `还剩 1小时43分 | 重置 12-11 02:06`）。
- **后台静默刷新**：独立后台线程每 15 分钟无窗口异步刷新（不阻塞 UI、不弹黑框）；支持**双击任意显示项**或**右键菜单 →「立即刷新 Antigravity 额度」**手动刷新。
- **绿色单文件 DLL**：静态编译，无需额外运行时依赖。

---

## 使用前准备

1. 安装 **TrafficMonitor**（x64 版本，推荐 `V1.84+`）。
2. 安装并登录 **Google Antigravity CLI (`agy` ≥ `v1.5.22`)**：
   ```powershell
   irm https://antigravity.google/cli/install.ps1 | iex
   ```
   安装后若已在本机登录 Antigravity Desktop，通常会自动复用登录态；可在终端运行一次以下指令验证是否正常返回 JSON：
   ```powershell
   & "$env:LOCALAPPDATA\agy\bin\agy.exe" usage --json
   ```

---

## 安装步骤

1. 从 [Releases](../../releases) 下载最新的 `AgyUsage-TrafficMonitor-x64.zip` 并解压（或自行编译得到 `AgyUsage.dll`）。
2. 将 `AgyUsage.dll` 放入 TrafficMonitor 安装目录下的 `plugins` 文件夹（例如 `TrafficMonitor\plugins\AgyUsage.dll`）。
3. 重启 TrafficMonitor：
   - 右键主窗口或任务栏 → **选项设置 → 插件管理**，确认 **Antigravity 额度监控** 已启用；
   - 右键 → **显示设置**，勾选想要显示的 `AGY 5h`、`AGY 周` 等项目即可。

---

## 从源码编译（Windows + MinGW-w64）

```bat
build.bat
```

编译产物位于 `dist\AgyUsage.dll`。

> 本项目仅使用标准 Windows API 与官方 `agy` CLI 公开命令，与 Google / Antigravity 官方无隶属关系。基于 [MIT License](LICENSE) 开源。
