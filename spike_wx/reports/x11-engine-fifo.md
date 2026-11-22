
---

## 机器读数快照（tag=spike[x11-engine-fifo]，GDK_BACKEND=x11）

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
| `vk.present_mode` | FIFO (supported: IMMEDIATE,MAILBOX,FIFO,FIFO_RELAXED) |
| `vk.validation.enabled` | yes |
| `vk.vvl.errors` | 0 |
| `vk.vvl.warnings` | 0 |
| `vk.vvl.infos` | 0 |
| `render.frames` | 571 |
| `render.run_ms` | 9935.8 |
| `render.fps` | 57.47 |
| `render.swapchain_recreations` | 0 |
| `render.wx_paint_events_on_viewport` | 0 |
| `events.posted` | 4001 |
| `events.handled` | 4000 |
| `events.sentinel_received` | 1 |
| `events.lost` | 1 |
| `events.latency_p50_us` | 5.2 |
| `events.latency_p95_us` | 25.6 |
| `events.latency_p99_us` | 123.7 |
| `events.latency_max_us` | 1106.2 |
| `events.latency_min_us` | 1.6 |
| `events.quiet_samples` | 4000 |
| `events.quiet_latency_p50_us` | 5.2 |
| `events.quiet_latency_p99_us` | 123.7 |
| `events.quiet_latency_max_us` | 1106.2 |
| `events.stalled_samples` | 0 |
| `events.stalled_latency_p50_us` | 0.0 |
| `events.stalled_latency_max_us` | 0.0 |
| `commands.produced` | 299 |
| `commands.executed_at_frame_boundary` | 299 |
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
| `vk.swapchain_ready_after_ms` | 40.8 |
| `vk.swapchain_ready_attempts` | 1 |
| `latency.sec00_n` | 1000 |
| `latency.sec00_p50_us` | 5.5 |
| `latency.sec00_max_us` | 412.3 |
| `latency.sec01_n` | 1000 |
| `latency.sec01_p50_us` | 5.2 |
| `latency.sec01_max_us` | 1106.2 |
| `latency.sec02_n` | 1000 |
| `latency.sec02_p50_us` | 5.1 |
| `latency.sec02_max_us` | 132.4 |
| `latency.sec03_n` | 1000 |
| `latency.sec03_p50_us` | 5.2 |
| `latency.sec03_max_us` | 153.4 |
| `render.draw_fails` | 0 |
| `render.rebuild_fails` | 0 |
| `render.size_events` | 2 |
| `render.size_events_from_child_bubbleup` | 0 |
| `commands.applied_total` | 299 |
| `events.tail_sentinel` | 收到 |
| `threads.model` | GUI=wx 主循环 + wxTimer(16ms) drain 命令; 引擎线程=独立渲染+present; 投递线程=std::jthread ~1kHz wxQueueEvent; 命令生产者=GUI wxTimer(20ms) |
| `threads.present_on_engine_thread` | yes |
| `render.draw_calls` | 571 |
| `render.cpu_ms_inside_draw` | 9311.3 |
| `render.cpu_ms_inside_draw_per_frame_us` | 16307.1 |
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
| 1 | 711.0 | baseline-green | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(0,255,0) = mem[0,255,0,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 2 | 2312.9 | after-color-cmd-magenta | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 3 | 3721.9 | steady-state | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 4 | 5505.9 | after-resize-shrink | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 5 | 6723.5 | after-child-resize | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 6 | 7931.6 | after-resize-grow | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 7 | 9231.6 | after-wx-setclientsize | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 8 | 9334.2 | final | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |

### 尺寸变化（请求 / wx 实际 / surface 实际 三列分开报）

| # | t(ms) | 请求(逻辑) | wxSIZE 实际 | surface 像素 | 重建后 extent | 重建 | VVL err/warn | 备注 |
|---|---|---|---|---|---|---|---|---|
| 1 | 4613.7 | 600x450 | 0x0 | 900x610 | 900x610 | 否 | 0/0 | 改小 | gtk_window_resize(600x450) 已调用 | 期间没发生重建（尺寸请求未生效或被夹回原值） |
| 2 | 5910.6 | 600x400 | 0x0 | 600x400 | 600x400 | 否 | 0/0 | gdk_window_resize 直接改视口子窗口 | 期间没发生重建（尺寸请求未生效或被夹回原值） |
| 3 | 7311.9 | 1100x790 | 0x0 | 600x400 | 600x400 | 否 | 0/0 | 改大 | gtk_window_resize(1100x790) 已调用 | 期间没发生重建（尺寸请求未生效或被夹回原值） |
| 4 | 8501.2 | 900x650 | 0x0 | 600x400 | 600x400 | 否 | 0/0 | wx SetClientSize（实测在本环境会把尺寸累加，见 REPORT §坑） | wxSIZE#2 距请求 0ms 客户区=0x0 | 期间没发生重建（尺寸请求未生效或被夹回原值） |

<details><summary>运行日志（23 行）</summary>

```
启动 GDK_BACKEND=x11 WAYLAND_DISPLAY=wayland-1 DISPLAY=:1
wxSIZE #1 → 窗口 900x650 客户区 900x650 视口=0+0 0x0 t=24.0ms
probe backend=x11 class=GdkX11Display source=视口自己的 GdkWindow（wx 子控件有独立原生窗口）
swapchain 就绪 900x610（t=40.8ms 尝试 #1）
渲染线程重建 swapchain extent=900x610
anchor#1 「baseline-green」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(0,255,0)
anchor#2 「after-color-cmd-magenta」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
anchor#3 「steady-state」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
gtk_window_resize 600x450 t=4613.7ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
渲染线程重建 swapchain extent=900x610
anchor#4 「after-resize-shrink」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
请求子窗口 600x400 t=5910.6ms → gdk_window_resize(逻辑 600x400, scale=1) + queue_resize 已调用
渲染线程重建 swapchain extent=600x400
anchor#5 「after-child-resize」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
gtk_window_resize 1100x790 t=7311.9ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
渲染线程重建 swapchain extent=600x400
anchor#6 「after-resize-grow」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
wxSIZE #2 → 窗口 1800x1349 客户区 0x0 视口=0+0 900x610 t=8501.2ms
wx SetClientSize 900x650 t=8501.2ms → 之前 alloc=900x650@0,0 gdkwin=900x650 / 之后 alloc=900x650@0,0 gdkwin=900x650
渲染线程重建 swapchain extent=600x400
anchor#7 「after-wx-setclientsize」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
anchor#8 「final」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
finish reason=duration frames=571 swapchain创建=6 draw失败=0 重建失败=0 wxSIZE=2 paint=0 尾事件=收到

```

</details>

---

## 机器读数快照（tag=spike[x11-engine-fifo]，GDK_BACKEND=x11）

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
| `vk.present_mode` | FIFO (supported: IMMEDIATE,MAILBOX,FIFO,FIFO_RELAXED) |
| `vk.validation.enabled` | yes |
| `vk.vvl.errors` | 0 |
| `vk.vvl.warnings` | 0 |
| `vk.vvl.infos` | 0 |
| `render.frames` | 573 |
| `render.run_ms` | 9952.0 |
| `render.fps` | 57.58 |
| `render.swapchain_recreations` | 0 |
| `render.wx_paint_events_on_viewport` | 0 |
| `events.posted` | 4001 |
| `events.handled` | 4000 |
| `events.sentinel_received` | 1 |
| `events.lost` | 0 |
| `events.latency_p50_us` | 5.5 |
| `events.latency_p95_us` | 17.5 |
| `events.latency_p99_us` | 47.4 |
| `events.latency_max_us` | 177.7 |
| `events.latency_min_us` | 1.0 |
| `events.quiet_samples` | 4000 |
| `events.quiet_latency_p50_us` | 5.5 |
| `events.quiet_latency_p99_us` | 47.4 |
| `events.quiet_latency_max_us` | 177.7 |
| `events.stalled_samples` | 0 |
| `events.stalled_latency_p50_us` | 0.0 |
| `events.stalled_latency_max_us` | 0.0 |
| `commands.produced` | 299 |
| `commands.executed_at_frame_boundary` | 299 |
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
| `vk.swapchain_ready_after_ms` | 41.6 |
| `vk.swapchain_ready_attempts` | 1 |
| `latency.sec00_n` | 1000 |
| `latency.sec00_p50_us` | 9.9 |
| `latency.sec00_max_us` | 177.7 |
| `latency.sec01_n` | 1000 |
| `latency.sec01_p50_us` | 5.3 |
| `latency.sec01_max_us` | 117.8 |
| `latency.sec02_n` | 1000 |
| `latency.sec02_p50_us` | 5.3 |
| `latency.sec02_max_us` | 70.1 |
| `latency.sec03_n` | 1000 |
| `latency.sec03_p50_us` | 5.2 |
| `latency.sec03_max_us` | 66.3 |
| `render.draw_fails` | 0 |
| `render.rebuild_fails` | 0 |
| `render.size_events` | 2 |
| `render.size_events_from_child_bubbleup` | 0 |
| `commands.applied_total` | 299 |
| `events.tail_sentinel` | 收到 |
| `threads.model` | GUI=wx 主循环 + wxTimer(16ms) drain 命令; 引擎线程=独立渲染+present; 投递线程=std::jthread ~1kHz wxQueueEvent; 命令生产者=GUI wxTimer(20ms) |
| `threads.present_on_engine_thread` | yes |
| `render.draw_calls` | 573 |
| `render.cpu_ms_inside_draw` | 9316.3 |
| `render.cpu_ms_inside_draw_per_frame_us` | 16258.8 |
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
| 1 | 710.0 | baseline-green | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(0,255,0) = mem[0,255,0,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 2 | 2309.6 | after-color-cmd-magenta | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 3 | 3719.6 | steady-state | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 4 | 5513.6 | after-resize-shrink | 900x610 | 68850 | 68625 | 480150 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 5 | 6724.7 | after-child-resize | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 6 | 7920.9 | after-resize-grow | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 7 | 9226.4 | after-wx-setclientsize | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 8 | 9330.8 | final | 600x400 | 30000 | 30000 | 210000 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |

### 尺寸变化（请求 / wx 实际 / surface 实际 三列分开报）

| # | t(ms) | 请求(逻辑) | wxSIZE 实际 | surface 像素 | 重建后 extent | 重建 | VVL err/warn | 备注 |
|---|---|---|---|---|---|---|---|---|
| 1 | 4600.1 | 600x450 | 0x0 | 900x610 | 900x610 | 否 | 0/0 | 改小 | gtk_window_resize(600x450) 已调用 | 期间没发生重建（尺寸请求未生效或被夹回原值） |
| 2 | 5911.7 | 600x400 | 0x0 | 600x400 | 600x400 | 否 | 0/0 | gdk_window_resize 直接改视口子窗口 | 期间没发生重建（尺寸请求未生效或被夹回原值） |
| 3 | 7305.6 | 1100x790 | 0x0 | 600x400 | 600x400 | 否 | 0/0 | 改大 | gtk_window_resize(1100x790) 已调用 | 期间没发生重建（尺寸请求未生效或被夹回原值） |
| 4 | 8507.7 | 900x650 | 0x0 | 600x400 | 600x400 | 否 | 0/0 | wx SetClientSize（实测在本环境会把尺寸累加，见 REPORT §坑） | wxSIZE#2 距请求 0ms 客户区=0x0 | 期间没发生重建（尺寸请求未生效或被夹回原值） |

<details><summary>运行日志（23 行）</summary>

```
启动 GDK_BACKEND=x11 WAYLAND_DISPLAY=wayland-1 DISPLAY=:1
wxSIZE #1 → 窗口 900x650 客户区 900x650 视口=0+0 0x0 t=24.4ms
probe backend=x11 class=GdkX11Display source=视口自己的 GdkWindow（wx 子控件有独立原生窗口）
swapchain 就绪 900x610（t=41.6ms 尝试 #1）
渲染线程重建 swapchain extent=900x610
anchor#1 「baseline-green」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(0,255,0)
anchor#2 「after-color-cmd-magenta」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
anchor#3 「steady-state」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
gtk_window_resize 600x450 t=4600.1ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
渲染线程重建 swapchain extent=900x610
anchor#4 「after-resize-shrink」 rect=900x610 tri=68850 (期望 68625) bg=480150 other=0 色=rgb(255,0,255)
请求子窗口 600x400 t=5911.7ms → gdk_window_resize(逻辑 600x400, scale=1) + queue_resize 已调用
渲染线程重建 swapchain extent=600x400
anchor#5 「after-child-resize」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
gtk_window_resize 1100x790 t=7305.6ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
渲染线程重建 swapchain extent=600x400
anchor#6 「after-resize-grow」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
wxSIZE #2 → 窗口 1800x1349 客户区 0x0 视口=0+0 900x610 t=8507.8ms
wx SetClientSize 900x650 t=8507.7ms → 之前 alloc=900x650@0,0 gdkwin=900x650 / 之后 alloc=900x650@0,0 gdkwin=900x650
渲染线程重建 swapchain extent=600x400
anchor#7 「after-wx-setclientsize」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
anchor#8 「final」 rect=600x400 tri=30000 (期望 30000) bg=210000 other=0 色=rgb(255,0,255)
finish reason=duration frames=573 swapchain创建=6 draw失败=0 重建失败=0 wxSIZE=2 paint=0 尾事件=收到

```

</details>
