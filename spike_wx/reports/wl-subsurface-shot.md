
---

## 机器读数快照（tag=spike[wl-subsurface-shot]，GDK_BACKEND=(unset)）

| 读数 | 值 |
|---|---|
| `wx.version` | 3.3.3 (wxWidgets Library (wxGTK port)
Version 3.3.3 (Unicode: wchar_t, debug level: 0),
compiled at Nov 22 2026 11:50:41

Runtime version of toolkit used is 3.24.52.
Compile-time GTK+ version is 3.24.52.
) |
| `gtk.version` | 3.24.52 |
| `env.GDK_BACKEND` | (unset) |
| `env.XDG_SESSION_TYPE` | wayland |
| `env.WAYLAND_DISPLAY` | wayland-1 |
| `env.DISPLAY` | :1 |
| `env.XDG_RUNTIME_DIR` | /run/user/1001 |
| `desktop` | KDE / KDE |
| `gdk.backend` | wayland |
| `gdk.display_class` | GdkWaylandDisplay |
| `gdk.scale_factor` | 2 |
| `gdk.surface_handle_source` | 自建 wl_surface + wl_subsurface（父=顶层） |
| `gdk.surface_notes` | 自建 wl_surface=0x55c731f0eca0（subsurface=0x55c731b77e50，父=0x55c731c603d0），pos=0,40 逻辑 900x610 scale=2，输入区域=空（事件穿透到父） |
| `vk.surface_extension` | VK_KHR_wayland_surface |
| `vk.surface_format` | B8G8R8A8_UNORM + 线性/UNORM |
| `vk.gpu.deviceName` | AMD Radeon 8060S Graphics (RADV STRIX_HALO) |
| `vk.gpu.deviceType` | INTEGRATED_GPU |
| `vk.gpu.apiVersion` | 1.4.354 |
| `vk.gpu.driver` | driverVersion=26.2.7 |
| `vk.present_mode` | MAILBOX (supported: MAILBOX,FIFO,IMMEDIATE) |
| `vk.validation.enabled` | yes |
| `vk.vvl.errors` | 0 |
| `vk.vvl.warnings` | 0 |
| `vk.vvl.infos` | 0 |
| `render.frames` | 747 |
| `render.run_ms` | 11935.1 |
| `render.fps` | 62.59 |
| `render.swapchain_recreations` | 0 |
| `render.wx_paint_events_on_viewport` | 8 |
| `events.posted` | 4001 |
| `events.handled` | 4000 |
| `events.sentinel_received` | 1 |
| `events.lost` | 0 |
| `events.latency_p50_us` | 6.1 |
| `events.latency_p95_us` | 26.0 |
| `events.latency_p99_us` | 30.5 |
| `events.latency_max_us` | 3052.7 |
| `events.latency_min_us` | 2.7 |
| `events.quiet_samples` | 4000 |
| `events.quiet_latency_p50_us` | 6.1 |
| `events.quiet_latency_p99_us` | 30.5 |
| `events.quiet_latency_max_us` | 3052.7 |
| `events.stalled_samples` | 0 |
| `events.stalled_latency_p50_us` | 0.0 |
| `events.stalled_latency_max_us` | 0.0 |
| `commands.produced` | 300 |
| `commands.executed_at_frame_boundary` | 300 |
| `commands.lost` | 0 |
| `gtk.header_gdkwayland_h` | yes |
| `gtk.header_gdkx_h` | yes |
| `wx.thread_event_payload` | SetPayload<Clock::time_point>（免自定义事件子类） |
| `spike.chrome_strip` | 有（顶部 40px wx 控件） |
| `gdk.subsurface_init` | ok |
| `gdk.subsurface_init_note` | InitWlGlobals: compositor=true subcompositor=true |
| `gdk.subsurface` | yes |
| `gdk.subsurface_notes` | 自建 wl_surface=0x55c731f0eca0（subsurface=0x55c731b77e50，父=0x55c731c603d0），pos=0,40 逻辑 900x610 scale=2，输入区域=空（事件穿透到父） |
| `gdk.toplevel_origin_global` | 0,0 逻辑 900x650 scale=2 像素 1800x1300 |
| `vk.swapchain_ready_after_ms` | 30.3 |
| `vk.swapchain_ready_attempts` | 1 |
| `latency.sec00_n` | 1000 |
| `latency.sec00_p50_us` | 7.7 |
| `latency.sec00_max_us` | 3052.7 |
| `latency.sec01_n` | 1000 |
| `latency.sec01_p50_us` | 5.4 |
| `latency.sec01_max_us` | 77.3 |
| `latency.sec02_n` | 1000 |
| `latency.sec02_p50_us` | 4.7 |
| `latency.sec02_max_us` | 150.2 |
| `latency.sec03_n` | 1000 |
| `latency.sec03_p50_us` | 7.0 |
| `latency.sec03_max_us` | 97.1 |
| `render.draw_fails` | 0 |
| `render.rebuild_fails` | 0 |
| `render.size_events` | 1 |
| `render.size_events_from_child_bubbleup` | 0 |
| `commands.applied_total` | 300 |
| `events.tail_sentinel` | 收到 |
| `threads.model` | GUI=wx 主循环 + wxTimer(16ms) drain 命令; 引擎线程=独立渲染+present; 投递线程=std::jthread ~1kHz wxQueueEvent; 命令生产者=GUI wxTimer(20ms) |
| `threads.present_on_engine_thread` | yes |
| `render.draw_calls` | 747 |
| `render.cpu_ms_inside_draw` | 3928.8 |
| `render.cpu_ms_inside_draw_per_frame_us` | 5259.4 |
| `vk.swapchain_extent_px` | 1800x1000 |
| `vk.swapchain_images` | 4 |
| `vk.surface_format_why` | 命中优先表第 1 项，候选共 90 个 |
| `vk.surface_capabilities` | currentExtent=4294967295x4294967295 min=1x1 max=16384x16384 |
| `vk.extent_source` | 兜底用 GTK 窗口像素尺寸 1800x1000（currentExtent 原值 4294967295x4294967295） |
| `vk.pre_transform` | used=IDENTITY (currentTransform=IDENTITY supported=0x1) |
| `vk.composite_alpha` | OPAQUE (supported=0x3) |
| `vk.anchor_byte_exact` | yes |
| `vk.validation_layer` | VK_LAYER_KHRONOS_validation |
| `vk.swapchain_creations_total` | 0 |
| `vk.physdev[0]` | AMD Radeon 8060S Graphics (RADV STRIX_HALO) [INTEGRATED_GPU] api=1.4.354 swapchain=yes gfx_qfamily=0 present_qfamily=0 |

### 读回锚点（present 前 `vkCmdCopyImageToBuffer` 把视口矩形读回 CPU）

闭式期望 = 矩形面积 / 8（顶点表见 `shaders/tri.vert`）；容差 = 面积的 1% + 64px；无 MSAA、无混合 ⟹ `other_pixels` 期望恰为 0。

| # | t(ms) | 标签 | 读回矩形 | 三角形像素 | 闭式期望 | 背景像素 | 其它像素 | 期望三角形色(内存序) | 期望背景色 | 判定 |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 1164.7 | baseline-green | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[0,255,0,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 2 | 2761.9 | after-color-cmd-magenta | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 3 | 4153.4 | steady-state | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 4 | 5734.9 | after-resize-shrink | 1800x800 | 180000 | 180000 | 1260000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 5 | 7821.8 | after-resize-grow | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 6 | 9756.5 | after-resize-third | 1800x1000 | 225000 | 225000 | 1575000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 7 | 10247.5 | final | 1800x1000 | 225000 | 225000 | 1575000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |

### 尺寸变化（请求 / wx 实际 / surface 实际 三列分开报）

| # | t(ms) | 请求(逻辑) | wxSIZE 实际 | surface 像素 | 重建后 extent | 重建 | VVL err/warn | 备注 |
|---|---|---|---|---|---|---|---|---|
| 1 | 4603.8 | 600x400 | 900x400 | 1800x800 | 1800x800 | 是 | 0/0 | 改视口尺寸（经相邻控件 + Layout） | 期间没发生重建（尺寸请求未生效或被夹回原值） |
| 2 | 6404.7 | 900x610 | 900x610 | 1800x1220 | 1800x1220 | 是 | 0/0 | 改视口尺寸（经相邻控件 + Layout） | 期间没发生重建（尺寸请求未生效或被夹回原值） |
| 3 | 8508.3 | 700x500 | 900x500 | 1800x1000 | 1800x1000 | 是 | 0/0 | 改视口尺寸（经相邻控件 + Layout） | 期间没发生重建（尺寸请求未生效或被夹回原值） |

<details><summary>运行日志（22 行）</summary>

```
启动 GDK_BACKEND=(unset) WAYLAND_DISPLAY=wayland-1 DISPLAY=:1
wxSIZE #1 → 窗口 900x650 客户区 900x650 视口=0+0 0x0 t=13.2ms
子 surface 建好: 自建 wl_surface=0x55c731f0eca0（subsurface=0x55c731b77e50，父=0x55c731c603d0），pos=0,40 逻辑 900x610 scale=2，输入区域=空（事件穿透到父）
swapchain 就绪 1800x1220（t=30.3ms 尝试 #1）
渲染线程重建 swapchain extent=1800x1220
anchor#1 「baseline-green」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
anchor#2 「after-color-cmd-magenta」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
anchor#3 「steady-state」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
请求视口 600x400 t=4603.8ms（顶层不变）→ wx 给的 900x400 原生 0+0 1800x1220
渲染线程重建 swapchain extent=1800x1220
渲染线程重建 swapchain extent=1800x800
anchor#4 「after-resize-shrink」 rect=1800x800 tri=180000 (期望 180000) bg=1260000 other=0 色=rgb(255,0,255)
请求视口 900x610 t=6404.7ms（顶层不变）→ wx 给的 900x610 原生 0+0 1800x800
渲染线程重建 swapchain extent=1800x800
渲染线程重建 swapchain extent=1800x1220
anchor#5 「after-resize-grow」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
请求视口 700x500 t=8508.3ms（顶层不变）→ wx 给的 900x500 原生 0+0 1800x1220
渲染线程重建 swapchain extent=1800x1220
渲染线程重建 swapchain extent=1800x1000
anchor#6 「after-resize-third」 rect=1800x1000 tri=225000 (期望 225000) bg=1575000 other=0 色=rgb(255,0,255)
anchor#7 「final」 rect=1800x1000 tri=225000 (期望 225000) bg=1575000 other=0 色=rgb(255,0,255)
finish reason=duration frames=747 swapchain创建=8 draw失败=0 重建失败=0 wxSIZE=1 paint=8 尾事件=收到

```

</details>
