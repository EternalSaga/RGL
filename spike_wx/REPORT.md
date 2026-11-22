# wxWidgets 进程内 + Vulkan 视口 spike 报告

> **状态**：一次性 spike（2026-11-22），代码在本目录，**不进引擎构建**。
> **目的**：验证「进程内 wxWidgets + Vulkan 视口」在本机（KDE Wayland 会话）是否可行，
> 为编辑器 UI 选型提供读数。计划背景见 `docs/网格回合编辑器_plan.md` §6。
> **结论（先说）**：**可行；但 Wayland 会话下编辑器须走 XWayland（`GDK_BACKEND=x11`）**。
> 原生 Wayland 下 wx 子控件与顶层共用同一个 `wl_surface` ⟹ 「同窗 wx 面板 + Vulkan 视口」不成立。
> 线程模型（GUI = wx 主循环；引擎线程 = 渲染 + present；`wxQueueEvent` + 命令队列）实测健康。

---

## 1. 环境与构建

| 项 | 值 |
|---|---|
| GPU / 驱动 | AMD Radeon 8060S Graphics (RADV STRIX_HALO)，driver 26.2.7，Vulkan 1.4.354 |
| 会话 | KDE Wayland（`wayland-1`，XWayland `:1`） |
| wx | 3.3.3（wxGTK，GTK 3.24.52） |
| 编译器 | clang 22.1.8 + Ninja |
| vcpkg triplet | `x64-linux-native`（静态库、`-march=native`） |
| 首次构建 | 约 16–18 分钟（wx + GTK3 依赖树；`logs/01_configure.log` 11:34 → 首个二进制 11:50） |

**风格死命令执行情况**（用户 2026-11-22）：零事件表 / 零 `wxIMPLEMENT_APP` / 零 `wxDEFINE_EVENT`
——入口 = 显式 `main` + `wxApp::SetInstance` + `wxEntry`；事件全部 `Bind` + lambda；定时器用
`wxTimer` 子类覆写 `Notify()`。内部只用 `std::` 类型，`wxString` 仅在 API 边界出现
（`wxFrame` 标题、`ToUtf8` 转换）。版本号用函数版 `wxGetLibraryVersionInfo()`，不用
`wxVERSION_STRING` 宏。
**唯一无法完全绕开的宏形态**：`wxEVT_*` 事件类型常量（由 `wxDECLARE_EVENT` 宏声明的全局
常量，`Bind` 必须引用它）——点名登记，不是事件表宏。

---

## 2. 决策矩阵（核心读数）

`engine-present` = 渲染 + present 在独立引擎线程（真实架构）；`gui-present` = 在 wx 定时器里画（对照）。
事件延迟 = `wxQueueEvent` post → GUI handler 的时延；`quiet` = 处理前 300ms 内没有 swapchain 重建/读回。
所有档位均为 10 秒自动退出。

| 配置 | 后端 | 帧数 | fps | 事件 quiet p50 | quiet p99 | Draw 内 CPU/帧 | VVL | 锚点 |
|---|---|---|---|---|---|---|---|---|
| X11 + engine-present + MAILBOX | XWayland | 622 | 62.6 | 9.8 µs | 63.3 µs | 1.80 ms | 0 | 8/8 |
| X11 + GUI-present + MAILBOX | XWayland | 571 | 57.5 | 5.0 µs | 166.6 µs | 1.93 ms | 0 | 8/8 |
| X11 + engine-present + FIFO | XWayland | 573 | 57.6 | 5.5 µs | 47.4 µs | 16.26 ms | 0 | 8/8 |
| Wayland 原生 + engine-present + MAILBOX | Wayland | 574 | 55.5 | 9.9 µs | 28.1 µs | 8.65 ms | 0 | 8/8 |
| **Wayland 原生 + 自建 subsurface + engine-present + MAILBOX** | Wayland | **747** | **62.6** | **6.1 µs** | **30.5 µs** | **5.26 ms** | **0** | **7/7** |
| Wayland 原生 + GUI-present + MAILBOX | Wayland | 359 | 34.9 | 10.3 µs | 87.0 µs | 13.39 ms | 0 | 8/8 |

- **Draw 内 CPU/帧**包含 acquire/present 阻塞：MAILBOX 在 X11 约 1.8ms；FIFO 约 16ms（等 vblank）；
  Wayland MAILBOX 约 8.65ms（帧回调节流）。**全部发生在引擎线程，不拖 GUI 事件处理**。
- 事件对账：4001 posted = 4000 handled + 1 收口哨兵，**lost = 0**（`events.lost` 字段已改为
  扣除哨兵；6/6 稳定性轮跑在该标签修正之前，计数器本体未变）。
- 命令队列：251–300 produced = applied，**lost = 0**。

---

## 3. 验收判据逐条

1. **GDK 后端判定**：两种都跑通。X11：`GdkX11Display` + `VK_KHR_xlib_surface`；
   Wayland：`GdkWaylandDisplay` + `VK_KHR_wayland_surface`。
2. **Vulkan surface**：两种后端都成功建 surface/swapchain，**VVL 错误 0、警告 0**（全部档位）。
3. **阳性锚点**：每轮 7/7 或 8/8 PASS。读回在 present 前 `vkCmdCopyImageToBuffer`，三角形像素数与闭式
   期望（面积/8）在容差内、`other_pixels` 恒 0、颜色逐字节相符；900x610 与 1800x1220（scale=2）
   两种尺寸都覆盖；自建 subsurface 下 1800x800 / 1800x1000 的 resize 后 extent 也逐轮 PASS。
4. **双线程通知**：见矩阵；`wxQueueEvent` 在 GUI 线程不碰 GPU 时 p50 **5–10 µs**、p99 **< 63 µs**。
   界面→引擎命令在 60fps 定时器「帧边界」drain，零丢失。
5. **resize / swapchain 重建**：X11 下直接改承载 surface 的子窗口尺寸：surface 900x610→600x400，
   **渲染线程重建 swapchain（重建=是）**，锚点仍 PASS、VVL 0。顶层程序化 resize 在两种后端都被
   WM/合成器忽略（合法行为）；`wxSetClientSize` 在本环境会把尺寸**累加**（1800x1349）——spike
   脚手架用 sizer 的副作用，真实编辑器应按容器布局给视口尺寸。
6. **自动退出**：所有档位 ~10s 干净退出，exit 0。
7. **ASAN**：无内存错误。LeakSanitizer 只报 **fontconfig 一次性缓存**
   （X11 576B/4 处；Wayland 1.6MB/37.8k 处），调用栈全部在 `FcPatternObject*` / `FcValueSave`
   ——第三方库，不是本 spike 代码。CI 需 `ASAN_OPTIONS=detect_leaks=0` 或 suppression。

---

## 4. 关键发现

### 4.1 Wayland 原生：普通 wx 子控件没有独立 `wl_surface`（已测）

> **重要边界**：这只否定「普通子窗口」路径，**不等于原生 Wayland 不能同窗嵌入**。
> Wayland 的官方嵌入机制 = `wl_subsurface`；详见 §4.1.1。

| 读数 | X11/XWayland | Wayland 原生 |
|---|---|---|
| `gdk.viewport_has_own_gdk_window` | **yes**（视口有自己的 X window） | **no**（只有顶层被合成器 configure） |
| `gdk.child_surface_is_toplevel_surface` | no | **yes（同一个 `wl_surface` 对象）** |
| surface 句柄来源 | 视口自己的 GdkWindow | 顶层窗口的 GdkWindow |
| 视口矩形 | 0+0 900x610 | 0+80 1800x1220（surface 1800x1300，scale=2） |

**含义**：原生 Wayland 下，「wx 停靠面板 + Vulkan 视口在同一窗口」**不能靠普通子窗口实现**——Vulkan
present 覆盖整个顶层 surface，GTK 只拿到初始 1 次 paint（`render.wx_paint_events_on_viewport=1`），
chrome 区域会被后续 present 覆盖（这是普通子窗口路径的固有限制；自建 subsurface 路径下
chrome 由 GTK 正常绘制，见 §4.1.2）。

### 4.1.1 Wayland 的解法：`wl_subsurface`（wx 自己已经用了）

- `wl_subsurface` 是 Wayland 标准的子 surface 机制：子 surface 有自己的 buffer，位置/层序由
  `wl_subsurface_set_position` 控制；`set_desync` 后子 surface 的提交立即生效，但**位置/层序
  变更仍随父 surface 的 commit 应用**（Wayland 协议语义）。
- **wx 3.3.3 的 `wxGLCanvas` 在 Wayland 下就是这条路线**（源码 `src/unix/glegl.cpp`）：
  自建 `wl_surface`（`wl_compositor_create_surface`）→ 空输入区域 → `wl_egl_window` →
  在 map-event 时 `wl_subcompositor_get_subsurface(自身 surface, 顶层 surface)` →
  `set_desync` → 按 canvas 与顶层原点差 `set_position` → 监听父 surface 的 frame callback。
  尺寸/缩放变化时 `wl_egl_window_resize` + 重设位置 + `set_buffer_scale`。
- **GTK3 本身不给普通子控件 surface**：`GtkGLArea` 只建 INPUT_ONLY 的 `GDK_WINDOW_CHILD`
  事件窗，GL 上下文直接建在顶层；GTK3 里 `GDK_WINDOW_SUBSURFACE` 只用于 popover 和
  `gtk_window_set_use_subsurface`，两者都挂在 root window 上，**不是**编辑器窗口内的嵌入。
- ⟹ **原生 Wayland 同窗是可行的**：把 wxGLCanvas 的 Wayland 段落照搬到「视口控件」上，
  把 EGL 换成 `VkSurfaceKHR`（`VK_KHR_wayland_surface` 直接吃自建 `wl_surface`）。
  Mesa 的 Wayland WSI 使用独立事件队列（`wl_display` 手册以 EGL 的 Wayland 实现为例），
  与 GTK 共用 `wl_display` 是设计内的用法；已知的 GTK4 + Vulkan subsurface 示例也走这条路。
- **已 spike（2026-11-22，`--subsurface` 模式）**：见 §4.1.2。

### 4.1.2 原生 Wayland 同窗实测（`--subsurface`）

实现：视口控件不建普通子窗口，而是自建 `wl_surface` + `wl_subsurface`（父 = 顶层窗口），
空输入区域、`set_desync`、按 `gtk_widget_translate_coordinates` 定位、`set_buffer_scale`；
Vulkan surface 建在自建 `wl_surface` 上，渲染线程独立 present。

| 读数 | 值 |
|---|---|
| 帧数 / fps | 747 / 62.59（12s 轮）；3 轮 10s：576/580/581 帧，55.2–55.7fps |
| 事件 quiet p50 / p99 | 6.1–12.4µs / 26.6–71.3µs |
| VVL | 0（全部轮次） |
| 锚点 | 7/7 PASS（三角形像素逐轮 = 面积/8） |
| 协议错误 | 3/3 轮 **0** |
| resize | extent 1800x1220 → 1800x800 → 1800x1220 → 1800x1000，锚点仍 PASS，VVL 0 |
| 截图 | 全屏捕获里数到 **210,117 个洋红像素**，bbox 1445x1006；wx 标题栏在上方，Vulkan 视口在下方 |
| ASAN | 无内存错误；仅 fontconfig 一次性缓存泄漏（第三方） |

- 自建 surface 位置 `0,40`（逻辑），尺寸 `900x610`，`scale=2`。GDK 报整数 scale=2，
  合成器实际输出可能是分数缩放（截图 bbox 与 buffer 尺寸的差异即来源于此）——显示正确，
  但分数缩放下的像素精确对齐仍需单独验。
- 输入区域空：指针事件穿透到父 surface，由 GDK 按坐标路由回 wx 控件（机制上成立；真实点击未自动验）。
- **结论：原生 Wayland 同窗 + Vulkan 视口已验证，XWayland 不再是必需**；HDR/色彩管理路径保留
  （本 spike 未实现 HDR，仍未验）。

### 4.2 663ms 事件延迟的归因（已解决）

旧代码把**渲染 + present 放在 GUI 线程**：`quiet_samples=0`，1kHz 投递把队列压出 **663ms 中位数**，
fps 12.9，并偶发 `Gdk-Message: Error 71 (Protocol error)`（`logs/06_run_wayland.log`）。根因 =
GUI 线程阻塞在 present + GTK/Vulkan 抢同一 surface。

改成**引擎线程渲染 + `gtk_widget_set_app_paintable(TRUE)`（GTK 不再重绘视口）**后：
Wayland 原生 **6/6** 轮跑 exit 0、**零协议错误**、574–575 帧 / 55.1–55.6 fps、VVL 0、锚点 8/8，
quiet p50 5.5–9.7 µs。**`wxQueueEvent` 本身不是瓶颈，wx 不是瓶颈。**

### 4.3 MAILBOX vs FIFO

两者都支持。FIFO 把渲染线程按 vblank 节流（Draw 内 16.3ms/帧，57.6fps）；MAILBOX 在 X11
Draw 内仅 1.8ms、62.6fps，Wayland 8.65ms、55.5fps。**编辑器视口默认 MAILBOX**（低延迟、
不因合成器帧回调饿死 GUI）。

### 4.4 稳定性

Wayland 原生 + engine-present + MAILBOX，chrome / nochrome 各 3 轮：**6/6 全绿**，零协议错误。
旧代码的 `Error 71` 在修复后未再复现。

### 4.5 wx/GTK 踩到的坑（已写入代码注释）

- 子控件 `wxEVT_SIZE` 会**冒泡到顶层**，必须按 `GetEventObject()` 分流，否则把视口尺寸当成顶层尺寸。
- 子控件直接 `SetSize()` 不生效（wxGTK 由容器分配）；拖分割条类交互要用 sizer 最小尺寸 + `Layout()`。
- `wxSetClientSize` 在本环境会累加尺寸（见上）。
- 顶层程序化 resize 在 Wayland/XWayland 都只是「请求」，合成器可否决；resize 判据必须分
  「请求 / wx 实际 / surface 实际」三列，不能从请求值推。

---

## 5. 结论与建议

1. **UI 外壳候选保留 wxWidgets（进程内）**；同窗视口两条路都已验：
   **原生 Wayland 自建 `wl_subsurface`（747 帧/62.6fps、VVL 0、7/7 锚点、截图确认）** 优先，
   **XWayland（571–622 帧/57–63fps）** 作为兜底。视口独立顶层窗口是第三条退路（未 spike）。
2. **线程模型定案（供编辑器计划 §6.3）**：GUI 线程 = wx 主循环 + 定时器 drain 命令；引擎线程 =
   渲染 + present；引擎→界面 `wxQueueEvent`；界面→引擎带锁命令队列。**v1 不需要编辑器总线**。
3. **present mode 默认 MAILBOX**；FIFO 仅作对照。
4. **XWayland 仅作兜底**：它丢失 HDR/色彩管理，且 HiDPI 下 `scale=1`（需 `GDK_SCALE`）、
   中文 IME 走 XIM——这些代价只在被迫回退时才需要面对。
5. **原生 Wayland 已是推荐路径**：自建 `wl_subsurface` 已验证（§4.1.2）。剩余待验 =
   输入穿透的真实点击/键盘、分数缩放的像素精确对齐、HDR/色彩管理的实际实现。

## 6. 未验到（如实登记）

- 中文 IME 输入（需人工交互；headless 测不了）。
- HiDPI / 分数缩放（XWayland `scale=1` vs Wayland `scale=2`；`GDK_SCALE` 行为）。
- 多显示器、长时间运行（内存/句柄增长；本 spike 只跑 10 秒）。
- 真实引擎集成（用 `rlgfx` 的 device/swapchain 替换 spike 的独立 Vulkan 代码）。
- 用户拖拽窗口触发的合成器 configure（程序化 resize 被忽略）。
- 原生 Wayland 下「视口独立顶层窗口」形态（自建 subsurface 路径已验，不再需要它）。
- 输入穿透的真实点击/键盘事件（空输入区域机制已建，自动点击未验）。
- 分数缩放（GDK 报 scale=2，合成器实际可能是分数缩放；截图 bbox 与 buffer 尺寸有差异，
  显示正确但像素精确对齐需单独验）。
- HDR / 色彩管理（原生 Wayland 路径保留，本 spike 未实现）。
- Wayland 原生 chrome 区域像素（结构上已被 Vulkan 覆盖，但未单独读回）。

## 7. 复现

```bash
cd spike_wx
cmake -S . -B build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_MANIFEST_MODE=ON -DVCPKG_OVERLAY_TRIPLETS=../custom-triplets \
  -DVCPKG_TARGET_TRIPLET=x64-linux-native \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++

# XWayland，真实架构
GDK_BACKEND=x11 ./build/spike_wx --tag=x11 --report=reports/x11.md \
  --threads=engine-present --present=mailbox

# 原生 Wayland（顶层 surface，对照）
env -u GDK_BACKEND ./build/spike_wx --tag=wl --report=reports/wl.md \
  --threads=engine-present --present=mailbox

# 原生 Wayland 同窗（自建 wl_surface + wl_subsurface 视口）
env -u GDK_BACKEND ./build/spike_wx --tag=wl-subsurface --report=reports/wl-subsurface.md \
  --threads=engine-present --present=mailbox --subsurface

# 截图验证（运行中另开终端；全屏捕获后 ffmpeg 转 PPM 数洋红像素）
spectacle -f -b -n -o reports/shot-wl-subsurface.png

# 稳定性 3+3（Wayland 原生）
./repro_wayland.sh 3
```

**证据位置**：原始逐轮 Markdown 快照 = `reports/*.md`；stdout 日志 = `logs/*.log`；
本报告汇总的五个规范档 = `logs/24_*.log` 与 `logs/25_*.log`。
