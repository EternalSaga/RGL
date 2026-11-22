
---

## 机器读数快照（tag=spike[x11-gui-mailbox]，GDK_BACKEND=x11）

| 读数 | 值 |
|---|---|
| `wx.version` | 3.3.3 (wxWidgets Library (wxGTK port)
Version 3.3.3 (Unicode: wchar_t, debug level: 0),
compiled at Nov 22 2026 11:50:41

Runtime version of toolkit used is 3.24.52.
Compile-time GTK+ version is 3.24.52.
) |
| `gtk.version` | 3.24.52 |
| `env.GDK_BACKEND` | x11 |
| `env.XDG_SESSION_TYPE` | wayland |
| `env.WAYLAND_DISPLAY` | wayland-1 |
| `env.DISPLAY` | :1 |
| `env.XDG_RUNTIME_DIR` | /run/user/1001 |
| `desktop` | KDE / KDE |
| `gdk.backend` | x11 |
| `gdk.display_class` | GdkX11Display |
| `gdk.scale_factor` | 1 |
| `gdk.surface_handle_source` | 视口自己的 GdkWindow（wx 子控件有独立原生窗口） |
| `gdk.surface_notes` | widget alloc=900x610@0,40 | childWin CHILD 900x610 origin=830,500 | topWin TOPLEVEL 900x650 origin=830,460 |  |
| `vk.surface_extension` | VK_KHR_xlib_surface |
| `vk.surface_format` | B8G8R8A8_UNORM + 线性/UNORM |
| `vk.gpu.deviceName` | AMD Radeon 8060S Graphics (RADV STRIX_HALO) |
| `vk.gpu.deviceType` | INTEGRATED_GPU |
| `vk.gpu.apiVersion` | 1.4.354 |
| `vk.gpu.driver` | driverVersion=26.2.7 |
| `vk.present_mode` | MAILBOX (supported: IMMEDIATE,MAILBOX,FIFO,FIFO_RELAXED) |
| `vk.validation.enabled` | yes |
| `vk.vvl.errors` | 0 |
| `vk.vvl.warnings` | 0 |
| `vk.vvl.infos` | 0 |
| `render.frames` | 0 |
| `render.run_ms` | 9929.4 |
| `render.fps` | 0.00 |
| `render.swapchain_recreations` | 5 |
| `render.wx_paint_events_on_viewport` | 0 |
| `events.posted` | 4001 |
| `events.handled` | 4000 |
| `events.sentinel_received` | 1 |
| `events.lost` | 1 |
| `events.latency_p50_us` | 5.5 |
| `events.latency_p95_us` | 83563.5 |
| `events.latency_p99_us` | 136666.7 |
| `events.latency_max_us` | 151119.5 |
| `events.latency_min_us` | 3.0 |
| `events.quiet_samples` | 2349 |
| `events.quiet_latency_p50_us` | 5.2 |
| `events.quiet_latency_p99_us` | 111.4 |
| `events.quiet_latency_max_us` | 973.0 |
| `events.stalled_samples` | 1651 |
| `events.stalled_latency_p50_us` | 8.8 |
| `events.stalled_latency_max_us` | 151119.5 |
| `commands.produced` | 272 |
| `commands.executed_at_frame_boundary` | 272 |
| `commands.lost` | 0 |
| `gtk.header_gdkwayland_h` | yes |
| `gtk.header_gdkx_h` | yes |
| `wx.thread_event_payload` | SetPayload<Clock::time_point>（免自定义事件子类） |
| `spike.chrome_strip` | 有（顶部 40px wx 控件） |
| `gdk.viewport_has_own_gdk_window` | yes |
| `gdk.viewport_has_own_gdk_window.note` | 视口自己的 GdkWindow（wx 子控件有独立原生窗口） |
| `gdk.child_window_type` | CHILD |
| `gdk.toplevel_window_type` | TOPLEVEL |
| `gdk.wl_surface_child_ptr` | 0x0 |
| `gdk.wl_surface_toplevel_ptr` | 0x0 |
| `gdk.child_surface_is_toplevel_surface` | no |
| `gdk.viewport_rect_in_surface_px` | 0+0 900x610 |
| `gdk.surface_window_px` | 900x610 |
| `gdk.suppress_child_redraw` | gtk_widget_set_app_paintable(TRUE) 已调用（set_has_window 在 realize 后会 GTK-CRITICAL，故不用） |
| `vk.swapchain_ready_after_ms` | 42.0 |
| `vk.swapchain_ready_attempts` | 1 |
| `gdk.viewport_rect_in_surface_px.current` | 0+0 900x610 |
| `latency.sec00_n` | 1000 |
| `latency.sec00_p50_us` | 10.0 |
| `latency.sec00_max_us` | 151119.5 |
| `latency.sec01_n` | 1000 |
| `latency.sec01_p50_us` | 5.3 |
| `latency.sec01_max_us` | 973.0 |
| `latency.sec02_n` | 1000 |
| `latency.sec02_p50_us` | 5.2 |
| `latency.sec02_max_us` | 148546.9 |
| `latency.sec03_n` | 1000 |
| `latency.sec03_p50_us` | 5.3 |
| `latency.sec03_max_us` | 149659.5 |
| `render.draw_fails` | 0 |
| `render.rebuild_fails` | 0 |
| `render.size_events` | 2 |
| `render.size_events_from_child_bubbleup` | 0 |
| `commands.applied_total` | 272 |
| `events.tail_sentinel` | 收到 |
| `threads.model` | GUI=wxTimer(16ms)当帧边界+drain+渲染+present; 投递线程=std::jthread ~1kHz wxQueueEvent; 命令生产者=GUI wxTimer(20ms) |
| `threads.present_on_engine_thread` | no（GUI 线程） |
| `render.draw_calls` | 0 |
| `render.cpu_ms_inside_draw` | 0.0 |
| `render.cpu_ms_inside_draw_per_frame_us` | n/a |
| `vk.swapchain_extent_px` | 600x400 |
| `vk.swapchain_images` | 4 |
| `vk.surface_format_why` | 命中优先表第 1 项，候选共 2 个 |
| `vk.surface_capabilities` | currentExtent=600x400 min=600x400 max=600x400 |
| `vk.extent_source` | surface 的 currentExtent（合成器已 configure） |
| `vk.pre_transform` | used=IDENTITY (currentTransform=IDENTITY supported=0x1) |
| `vk.composite_alpha` | OPAQUE (supported=0x9) |
| `vk.anchor_byte_exact` | yes |
| `vk.validation_layer` | VK_LAYER_KHRONOS_validation |
| `vk.swapchain_creations_total` | 0 |
| `vk.physdev[0]` | AMD Radeon 8060S Graphics (RADV STRIX_HALO) [INTEGRATED_GPU] api=1.4.354 swapchain=yes gfx_qfamily=0 present_qfamily=0 |

### 读回锚点（present 前 `vkCmdCopyImageToBuffer` 把视口矩形读回 CPU）

闭式期望 = 矩形面积 / 8（顶点表见 `shaders/tri.vert`）；容差 = 面积的 1% + 64px；无 MSAA、无混合 ⟹ `other_pixels` 期望恰为 0。

| # | t(ms) | 标签 | 读回矩形 | 三角形像素 | 闭式期望 | 背景像素 | 其它像素 | 期望三角形色(内存序) | 期望背景色 | 判定 |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 605.9 | baseline-green | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(0,255,0) = mem[0,255,0,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 2 | 2201.1 | after-color-cmd-magenta | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 3 | 3601.4 | steady-state | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 4 | 5413.3 | after-resize-shrink | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 5 | 6715.3 | after-child-resize | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 6 | 7906.1 | after-resize-grow | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 7 | 9208.7 | after-wx-setclientsize | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 8 | 9309.2 | final | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |

### 尺寸变化（请求 / wx 实际 / surface 实际 三列分开报）

| # | t(ms) | 请求(逻辑) | wxSIZE 实际 | surface 像素 | 重建后 extent | 重建 | VVL err/warn | 备注 |
|---|---|---|---|---|---|---|---|---|
| 1 | 4607.6 | 600x450 | 0x0 | 900x610 | 900x610 | 是 | 0/0 | 改小 | gtk_window_resize(600x450) 已调用 |
| 2 | 5900.9 | 600x400 | 0x0 | 600x400 | 600x400 | 是 | 0/0 | gdk_window_resize 直接改视口子窗口 |
| 3 | 7303.6 | 1100x790 | 0x0 | 600x400 | 600x400 | 是 | 0/0 | 改大 | gtk_window_resize(1100x790) 已调用 |
| 4 | 8513.9 | 900x650 | 0x0 | 600x400 | 600x400 | 是 | 0/0 | wx SetClientSize（实测在本环境会把尺寸累加，见 REPORT §坑） | wxSIZE#2 距请求 0ms 客户区=0x0 |

<details><summary>运行日志（23 行）</summary>

```
启动 GDK_BACKEND=x11 WAYLAND_DISPLAY=wayland-1 DISPLAY=:1
wxSIZE #1 → 窗口 900x650 客户区 900x650 视口=0+0 0x0 t=25.2ms
probe backend=x11 class=GdkX11Display source=视口自己的 GdkWindow（wx 子控件有独立原生窗口）
swapchain 就绪 900x610（t=42.0ms 尝试 #1）
swapchain 重建完成 (size-event) extent=900x610 视口=0+0 900x610
anchor#1 「baseline-green」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(0,255,0)
anchor#2 「after-color-cmd-magenta」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
anchor#3 「steady-state」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
gtk_window_resize 600x450 t=4607.6ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=900x610 视口=0+0 900x610
anchor#4 「after-resize-shrink」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
请求子窗口 600x400 t=5900.9ms → gdk_window_resize(逻辑 600x400, scale=1) + queue_resize 已调用
swapchain 重建完成 (size-event) extent=600x400 视口=0+0 900x610
anchor#5 「after-child-resize」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
gtk_window_resize 1100x790 t=7303.6ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=600x400 视口=0+0 900x610
anchor#6 「after-resize-grow」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
wxSIZE #2 → 窗口 1800x1349 客户区 0x0 视口=0+0 900x610 t=8513.9ms
wx SetClientSize 900x650 t=8513.9ms → 之前 alloc=900x650@0,0 gdkwin=900x650 / 之后 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=600x400 视口=0+0 900x610
anchor#7 「after-wx-setclientsize」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
anchor#8 「final」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
finish reason=duration frames=0 swapchain创建=6 draw失败=0 重建失败=0 wxSIZE=2 paint=0 尾事件=收到

```

</details>

---

## 机器读数快照（tag=spike[x11-gui-mailbox]，GDK_BACKEND=x11）

| 读数 | 值 |
|---|---|
| `wx.version` | 3.3.3 (wxWidgets Library (wxGTK port)
Version 3.3.3 (Unicode: wchar_t, debug level: 0),
compiled at Nov 22 2026 11:50:41

Runtime version of toolkit used is 3.24.52.
Compile-time GTK+ version is 3.24.52.
) |
| `gtk.version` | 3.24.52 |
| `env.GDK_BACKEND` | x11 |
| `env.XDG_SESSION_TYPE` | wayland |
| `env.WAYLAND_DISPLAY` | wayland-1 |
| `env.DISPLAY` | :1 |
| `env.XDG_RUNTIME_DIR` | /run/user/1001 |
| `desktop` | KDE / KDE |
| `gdk.backend` | x11 |
| `gdk.display_class` | GdkX11Display |
| `gdk.scale_factor` | 1 |
| `gdk.surface_handle_source` | 视口自己的 GdkWindow（wx 子控件有独立原生窗口） |
| `gdk.surface_notes` | widget alloc=900x610@0,40 | childWin CHILD 900x610 origin=830,500 | topWin TOPLEVEL 900x650 origin=830,460 |  |
| `vk.surface_extension` | VK_KHR_xlib_surface |
| `vk.surface_format` | B8G8R8A8_UNORM + 线性/UNORM |
| `vk.gpu.deviceName` | AMD Radeon 8060S Graphics (RADV STRIX_HALO) |
| `vk.gpu.deviceType` | INTEGRATED_GPU |
| `vk.gpu.apiVersion` | 1.4.354 |
| `vk.gpu.driver` | driverVersion=26.2.7 |
| `vk.present_mode` | MAILBOX (supported: IMMEDIATE,MAILBOX,FIFO,FIFO_RELAXED) |
| `vk.validation.enabled` | yes |
| `vk.vvl.errors` | 0 |
| `vk.vvl.warnings` | 0 |
| `vk.vvl.infos` | 0 |
| `render.frames` | 572 |
| `render.run_ms` | 9950.1 |
| `render.fps` | 57.49 |
| `render.swapchain_recreations` | 5 |
| `render.wx_paint_events_on_viewport` | 0 |
| `events.posted` | 4001 |
| `events.handled` | 4000 |
| `events.sentinel_received` | 1 |
| `events.lost` | 1 |
| `events.latency_p50_us` | 9.3 |
| `events.latency_p95_us` | 82034.7 |
| `events.latency_p99_us` | 135135.7 |
| `events.latency_max_us` | 148462.9 |
| `events.latency_min_us` | 3.9 |
| `events.quiet_samples` | 2357 |
| `events.quiet_latency_p50_us` | 9.1 |
| `events.quiet_latency_p99_us` | 176.3 |
| `events.quiet_latency_max_us` | 2692.2 |
| `events.stalled_samples` | 1643 |
| `events.stalled_latency_p50_us` | 9.6 |
| `events.stalled_latency_max_us` | 148462.9 |
| `commands.produced` | 272 |
| `commands.executed_at_frame_boundary` | 272 |
| `commands.lost` | 0 |
| `gtk.header_gdkwayland_h` | yes |
| `gtk.header_gdkx_h` | yes |
| `wx.thread_event_payload` | SetPayload<Clock::time_point>（免自定义事件子类） |
| `spike.chrome_strip` | 有（顶部 40px wx 控件） |
| `gdk.viewport_has_own_gdk_window` | yes |
| `gdk.viewport_has_own_gdk_window.note` | 视口自己的 GdkWindow（wx 子控件有独立原生窗口） |
| `gdk.child_window_type` | CHILD |
| `gdk.toplevel_window_type` | TOPLEVEL |
| `gdk.wl_surface_child_ptr` | 0x0 |
| `gdk.wl_surface_toplevel_ptr` | 0x0 |
| `gdk.child_surface_is_toplevel_surface` | no |
| `gdk.viewport_rect_in_surface_px` | 0+0 900x610 |
| `gdk.surface_window_px` | 900x610 |
| `gdk.suppress_child_redraw` | gtk_widget_set_app_paintable(TRUE) 已调用（set_has_window 在 realize 后会 GTK-CRITICAL，故不用） |
| `vk.swapchain_ready_after_ms` | 35.6 |
| `vk.swapchain_ready_attempts` | 1 |
| `gdk.viewport_rect_in_surface_px.current` | 0+0 900x610 |
| `latency.sec00_n` | 1000 |
| `latency.sec00_p50_us` | 9.1 |
| `latency.sec00_max_us` | 148128.1 |
| `latency.sec01_n` | 1000 |
| `latency.sec01_p50_us` | 9.1 |
| `latency.sec01_max_us` | 442.9 |
| `latency.sec02_n` | 1000 |
| `latency.sec02_p50_us` | 9.3 |
| `latency.sec02_max_us` | 148017.2 |
| `latency.sec03_n` | 1000 |
| `latency.sec03_p50_us` | 9.6 |
| `latency.sec03_max_us` | 148462.9 |
| `render.draw_fails` | 0 |
| `render.rebuild_fails` | 0 |
| `render.size_events` | 2 |
| `render.size_events_from_child_bubbleup` | 0 |
| `commands.applied_total` | 272 |
| `events.tail_sentinel` | 收到 |
| `threads.model` | GUI=wxTimer(16ms)当帧边界+drain+渲染+present; 投递线程=std::jthread ~1kHz wxQueueEvent; 命令生产者=GUI wxTimer(20ms) |
| `threads.present_on_engine_thread` | no（GUI 线程） |
| `render.draw_calls` | 0 |
| `render.cpu_ms_inside_draw` | 0.0 |
| `render.cpu_ms_inside_draw_per_frame_us` | 0.0 |
| `vk.swapchain_extent_px` | 600x400 |
| `vk.swapchain_images` | 4 |
| `vk.surface_format_why` | 命中优先表第 1 项，候选共 2 个 |
| `vk.surface_capabilities` | currentExtent=600x400 min=600x400 max=600x400 |
| `vk.extent_source` | surface 的 currentExtent（合成器已 configure） |
| `vk.pre_transform` | used=IDENTITY (currentTransform=IDENTITY supported=0x1) |
| `vk.composite_alpha` | OPAQUE (supported=0x9) |
| `vk.anchor_byte_exact` | yes |
| `vk.validation_layer` | VK_LAYER_KHRONOS_validation |
| `vk.swapchain_creations_total` | 0 |
| `vk.physdev[0]` | AMD Radeon 8060S Graphics (RADV STRIX_HALO) [INTEGRATED_GPU] api=1.4.354 swapchain=yes gfx_qfamily=0 present_qfamily=0 |

### 读回锚点（present 前 `vkCmdCopyImageToBuffer` 把视口矩形读回 CPU）

闭式期望 = 矩形面积 / 8（顶点表见 `shaders/tri.vert`）；容差 = 面积的 1% + 64px；无 MSAA、无混合 ⟹ `other_pixels` 期望恰为 0。

| # | t(ms) | 标签 | 读回矩形 | 三角形像素 | 闭式期望 | 背景像素 | 其它像素 | 期望三角形色(内存序) | 期望背景色 | 判定 |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 608.1 | baseline-green | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(0,255,0) = mem[0,255,0,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 2 | 2200.3 | after-color-cmd-magenta | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 3 | 3615.7 | steady-state | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 4 | 5410.5 | after-resize-shrink | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 5 | 6703.7 | after-child-resize | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 6 | 7905.2 | after-resize-grow | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 7 | 9214.4 | after-wx-setclientsize | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 8 | 9314.5 | final | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |

### 尺寸变化（请求 / wx 实际 / surface 实际 三列分开报）

| # | t(ms) | 请求(逻辑) | wxSIZE 实际 | surface 像素 | 重建后 extent | 重建 | VVL err/warn | 备注 |
|---|---|---|---|---|---|---|---|---|
| 1 | 4602.9 | 600x450 | 0x0 | 900x610 | 900x610 | 是 | 0/0 | 改小 | gtk_window_resize(600x450) 已调用 |
| 2 | 5902.6 | 600x400 | 0x0 | 600x400 | 600x400 | 是 | 0/0 | gdk_window_resize 直接改视口子窗口 |
| 3 | 7307.7 | 1100x790 | 0x0 | 600x400 | 600x400 | 是 | 0/0 | 改大 | gtk_window_resize(1100x790) 已调用 |
| 4 | 8504.3 | 900x650 | 0x0 | 600x400 | 600x400 | 是 | 0/0 | wx SetClientSize（实测在本环境会把尺寸累加，见 REPORT §坑） | wxSIZE#2 距请求 0ms 客户区=0x0 |

<details><summary>运行日志（23 行）</summary>

```
启动 GDK_BACKEND=x11 WAYLAND_DISPLAY=wayland-1 DISPLAY=:1
wxSIZE #1 → 窗口 900x650 客户区 900x650 视口=0+0 0x0 t=18.6ms
probe backend=x11 class=GdkX11Display source=视口自己的 GdkWindow（wx 子控件有独立原生窗口）
swapchain 就绪 900x610（t=35.6ms 尝试 #1）
swapchain 重建完成 (size-event) extent=900x610 视口=0+0 900x610
anchor#1 「baseline-green」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(0,255,0)
anchor#2 「after-color-cmd-magenta」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
anchor#3 「steady-state」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
gtk_window_resize 600x450 t=4602.9ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=900x610 视口=0+0 900x610
anchor#4 「after-resize-shrink」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
请求子窗口 600x400 t=5902.6ms → gdk_window_resize(逻辑 600x400, scale=1) + queue_resize 已调用
swapchain 重建完成 (size-event) extent=600x400 视口=0+0 900x610
anchor#5 「after-child-resize」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
gtk_window_resize 1100x790 t=7307.7ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=600x400 视口=0+0 900x610
anchor#6 「after-resize-grow」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
wxSIZE #2 → 窗口 1800x1349 客户区 0x0 视口=0+0 900x610 t=8504.4ms
wx SetClientSize 900x650 t=8504.3ms → 之前 alloc=900x650@0,0 gdkwin=900x650 / 之后 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=600x400 视口=0+0 900x610
anchor#7 「after-wx-setclientsize」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
anchor#8 「final」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
finish reason=duration frames=572 swapchain创建=6 draw失败=0 重建失败=0 wxSIZE=2 paint=0 尾事件=收到

```

</details>

---

## 机器读数快照（tag=spike[x11-gui-mailbox]，GDK_BACKEND=x11）

| 读数 | 值 |
|---|---|
| `wx.version` | 3.3.3 (wxWidgets Library (wxGTK port)
Version 3.3.3 (Unicode: wchar_t, debug level: 0),
compiled at Nov 22 2026 11:50:41

Runtime version of toolkit used is 3.24.52.
Compile-time GTK+ version is 3.24.52.
) |
| `gtk.version` | 3.24.52 |
| `env.GDK_BACKEND` | x11 |
| `env.XDG_SESSION_TYPE` | wayland |
| `env.WAYLAND_DISPLAY` | wayland-1 |
| `env.DISPLAY` | :1 |
| `env.XDG_RUNTIME_DIR` | /run/user/1001 |
| `desktop` | KDE / KDE |
| `gdk.backend` | x11 |
| `gdk.display_class` | GdkX11Display |
| `gdk.scale_factor` | 1 |
| `gdk.surface_handle_source` | 视口自己的 GdkWindow（wx 子控件有独立原生窗口） |
| `gdk.surface_notes` | widget alloc=900x610@0,40 | childWin CHILD 900x610 origin=830,500 | topWin TOPLEVEL 900x650 origin=830,460 |  |
| `vk.surface_extension` | VK_KHR_xlib_surface |
| `vk.surface_format` | B8G8R8A8_UNORM + 线性/UNORM |
| `vk.gpu.deviceName` | AMD Radeon 8060S Graphics (RADV STRIX_HALO) |
| `vk.gpu.deviceType` | INTEGRATED_GPU |
| `vk.gpu.apiVersion` | 1.4.354 |
| `vk.gpu.driver` | driverVersion=26.2.7 |
| `vk.present_mode` | MAILBOX (supported: IMMEDIATE,MAILBOX,FIFO,FIFO_RELAXED) |
| `vk.validation.enabled` | yes |
| `vk.vvl.errors` | 0 |
| `vk.vvl.warnings` | 0 |
| `vk.vvl.infos` | 0 |
| `render.frames` | 571 |
| `render.run_ms` | 9936.1 |
| `render.fps` | 57.47 |
| `render.swapchain_recreations` | 5 |
| `render.wx_paint_events_on_viewport` | 0 |
| `events.posted` | 4001 |
| `events.handled` | 4000 |
| `events.sentinel_received` | 1 |
| `events.lost` | 0 |
| `events.latency_p50_us` | 5.3 |
| `events.latency_p95_us` | 83186.3 |
| `events.latency_p99_us` | 136250.4 |
| `events.latency_max_us` | 150870.4 |
| `events.latency_min_us` | 1.7 |
| `events.quiet_samples` | 2351 |
| `events.quiet_latency_p50_us` | 5.0 |
| `events.quiet_latency_p99_us` | 166.6 |
| `events.quiet_latency_max_us` | 638.0 |
| `events.stalled_samples` | 1649 |
| `events.stalled_latency_p50_us` | 9.3 |
| `events.stalled_latency_max_us` | 150870.4 |
| `commands.produced` | 271 |
| `commands.executed_at_frame_boundary` | 271 |
| `commands.lost` | 0 |
| `gtk.header_gdkwayland_h` | yes |
| `gtk.header_gdkx_h` | yes |
| `wx.thread_event_payload` | SetPayload<Clock::time_point>（免自定义事件子类） |
| `spike.chrome_strip` | 有（顶部 40px wx 控件） |
| `gdk.viewport_has_own_gdk_window` | yes |
| `gdk.viewport_has_own_gdk_window.note` | 视口自己的 GdkWindow（wx 子控件有独立原生窗口） |
| `gdk.child_window_type` | CHILD |
| `gdk.toplevel_window_type` | TOPLEVEL |
| `gdk.wl_surface_child_ptr` | 0x0 |
| `gdk.wl_surface_toplevel_ptr` | 0x0 |
| `gdk.child_surface_is_toplevel_surface` | no |
| `gdk.viewport_rect_in_surface_px` | 0+0 900x610 |
| `gdk.surface_window_px` | 900x610 |
| `gdk.suppress_child_redraw` | gtk_widget_set_app_paintable(TRUE) 已调用（set_has_window 在 realize 后会 GTK-CRITICAL，故不用） |
| `vk.swapchain_ready_after_ms` | 40.5 |
| `vk.swapchain_ready_attempts` | 1 |
| `gdk.viewport_rect_in_surface_px.current` | 0+0 900x610 |
| `latency.sec00_n` | 1000 |
| `latency.sec00_p50_us` | 9.6 |
| `latency.sec00_max_us` | 149238.2 |
| `latency.sec01_n` | 1000 |
| `latency.sec01_p50_us` | 4.9 |
| `latency.sec01_max_us` | 357.2 |
| `latency.sec02_n` | 1000 |
| `latency.sec02_p50_us` | 5.2 |
| `latency.sec02_max_us` | 148171.5 |
| `latency.sec03_n` | 1000 |
| `latency.sec03_p50_us` | 5.0 |
| `latency.sec03_max_us` | 150870.4 |
| `render.draw_fails` | 0 |
| `render.rebuild_fails` | 0 |
| `render.size_events` | 2 |
| `render.size_events_from_child_bubbleup` | 0 |
| `commands.applied_total` | 271 |
| `events.tail_sentinel` | 收到 |
| `threads.model` | GUI=wxTimer(16ms)当帧边界+drain+渲染+present; 投递线程=std::jthread ~1kHz wxQueueEvent; 命令生产者=GUI wxTimer(20ms) |
| `threads.present_on_engine_thread` | no（GUI 线程） |
| `render.draw_calls` | 571 |
| `render.cpu_ms_inside_draw` | 1103.9 |
| `render.cpu_ms_inside_draw_per_frame_us` | 1933.3 |
| `vk.swapchain_extent_px` | 600x400 |
| `vk.swapchain_images` | 4 |
| `vk.surface_format_why` | 命中优先表第 1 项，候选共 2 个 |
| `vk.surface_capabilities` | currentExtent=600x400 min=600x400 max=600x400 |
| `vk.extent_source` | surface 的 currentExtent（合成器已 configure） |
| `vk.pre_transform` | used=IDENTITY (currentTransform=IDENTITY supported=0x1) |
| `vk.composite_alpha` | OPAQUE (supported=0x9) |
| `vk.anchor_byte_exact` | yes |
| `vk.validation_layer` | VK_LAYER_KHRONOS_validation |
| `vk.swapchain_creations_total` | 0 |
| `vk.physdev[0]` | AMD Radeon 8060S Graphics (RADV STRIX_HALO) [INTEGRATED_GPU] api=1.4.354 swapchain=yes gfx_qfamily=0 present_qfamily=0 |

### 读回锚点（present 前 `vkCmdCopyImageToBuffer` 把视口矩形读回 CPU）

闭式期望 = 矩形面积 / 8（顶点表见 `shaders/tri.vert`）；容差 = 面积的 1% + 64px；无 MSAA、无混合 ⟹ `other_pixels` 期望恰为 0。

| # | t(ms) | 标签 | 读回矩形 | 三角形像素 | 闭式期望 | 背景像素 | 其它像素 | 期望三角形色(内存序) | 期望背景色 | 判定 |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 600.4 | baseline-green | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(0,255,0) = mem[0,255,0,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 2 | 2209.9 | after-color-cmd-magenta | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 3 | 3609.4 | steady-state | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 4 | 5405.4 | after-resize-shrink | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 5 | 6704.2 | after-child-resize | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 6 | 7910.0 | after-resize-grow | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 7 | 9214.3 | after-wx-setclientsize | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 8 | 9313.9 | final | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |

### 尺寸变化（请求 / wx 实际 / surface 实际 三列分开报）

| # | t(ms) | 请求(逻辑) | wxSIZE 实际 | surface 像素 | 重建后 extent | 重建 | VVL err/warn | 备注 |
|---|---|---|---|---|---|---|---|---|
| 1 | 4615.4 | 600x450 | 0x0 | 900x610 | 900x610 | 是 | 0/0 | 改小 | gtk_window_resize(600x450) 已调用 |
| 2 | 5911.1 | 600x400 | 0x0 | 600x400 | 600x400 | 是 | 0/0 | gdk_window_resize 直接改视口子窗口 |
| 3 | 7307.2 | 1100x790 | 0x0 | 600x400 | 600x400 | 是 | 0/0 | 改大 | gtk_window_resize(1100x790) 已调用 |
| 4 | 8515.6 | 900x650 | 0x0 | 600x400 | 600x400 | 是 | 0/0 | wx SetClientSize（实测在本环境会把尺寸累加，见 REPORT §坑） | wxSIZE#2 距请求 0ms 客户区=0x0 |

<details><summary>运行日志（23 行）</summary>

```
启动 GDK_BACKEND=x11 WAYLAND_DISPLAY=wayland-1 DISPLAY=:1
wxSIZE #1 → 窗口 900x650 客户区 900x650 视口=0+0 0x0 t=23.7ms
probe backend=x11 class=GdkX11Display source=视口自己的 GdkWindow（wx 子控件有独立原生窗口）
swapchain 就绪 900x610（t=40.5ms 尝试 #1）
swapchain 重建完成 (size-event) extent=900x610 视口=0+0 900x610
anchor#1 「baseline-green」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(0,255,0)
anchor#2 「after-color-cmd-magenta」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
anchor#3 「steady-state」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
gtk_window_resize 600x450 t=4615.4ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=900x610 视口=0+0 900x610
anchor#4 「after-resize-shrink」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
请求子窗口 600x400 t=5911.1ms → gdk_window_resize(逻辑 600x400, scale=1) + queue_resize 已调用
swapchain 重建完成 (size-event) extent=600x400 视口=0+0 900x610
anchor#5 「after-child-resize」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
gtk_window_resize 1100x790 t=7307.2ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=600x400 视口=0+0 900x610
anchor#6 「after-resize-grow」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
wxSIZE #2 → 窗口 1800x1349 客户区 0x0 视口=0+0 900x610 t=8515.7ms
wx SetClientSize 900x650 t=8515.6ms → 之前 alloc=900x650@0,0 gdkwin=900x650 / 之后 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=600x400 视口=0+0 900x610
anchor#7 「after-wx-setclientsize」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
anchor#8 「final」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
finish reason=duration frames=571 swapchain创建=6 draw失败=0 重建失败=0 wxSIZE=2 paint=0 尾事件=收到

```

</details>
