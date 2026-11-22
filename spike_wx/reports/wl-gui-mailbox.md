
---

## 机器读数快照（tag=spike[wl-gui-mailbox]，GDK_BACKEND=(unset)）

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
| `gdk.surface_handle_source` | 顶层窗口的 GdkWindow（Wayland 下只有它被合成器 configure） |
| `gdk.surface_notes` | widget alloc=900x610@0,40 | childWin CHILD 900x610 origin=0,40 | topWin TOPLEVEL 900x650 origin=0,0 | 子控件的 wl_surface 与顶层是同一个对象； |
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
| `render.frames` | 353 |
| `render.run_ms` | 10326.1 |
| `render.fps` | 34.19 |
| `render.swapchain_recreations` | 4 |
| `render.wx_paint_events_on_viewport` | 1 |
| `events.posted` | 4001 |
| `events.handled` | 4000 |
| `events.sentinel_received` | 1 |
| `events.lost` | 1 |
| `events.latency_p50_us` | 10.6 |
| `events.latency_p95_us` | 524898.2 |
| `events.latency_p99_us` | 578068.5 |
| `events.latency_max_us` | 593872.4 |
| `events.latency_min_us` | 1.4 |
| `events.quiet_samples` | 1459 |
| `events.quiet_latency_p50_us` | 9.5 |
| `events.quiet_latency_p99_us` | 90.9 |
| `events.quiet_latency_max_us` | 431.8 |
| `events.stalled_samples` | 2541 |
| `events.stalled_latency_p50_us` | 168124.3 |
| `events.stalled_latency_max_us` | 593872.4 |
| `commands.produced` | 184 |
| `commands.executed_at_frame_boundary` | 184 |
| `commands.lost` | 0 |
| `gtk.header_gdkwayland_h` | yes |
| `gtk.header_gdkx_h` | yes |
| `wx.thread_event_payload` | SetPayload<Clock::time_point>（免自定义事件子类） |
| `spike.chrome_strip` | 有（顶部 40px wx 控件） |
| `gdk.viewport_has_own_gdk_window` | no |
| `gdk.viewport_has_own_gdk_window.note` | 顶层窗口的 GdkWindow（Wayland 下只有它被合成器 configure） |
| `gdk.child_window_type` | CHILD |
| `gdk.toplevel_window_type` | TOPLEVEL |
| `gdk.wl_surface_child_ptr` | 0x564b3992ff30 |
| `gdk.wl_surface_toplevel_ptr` | 0x564b3992ff30 |
| `gdk.child_surface_is_toplevel_surface` | yes（同一个对象） |
| `gdk.viewport_rect_in_surface_px` | 0+80 1800x1220 |
| `gdk.surface_window_px` | 1800x1300 |
| `gdk.suppress_child_redraw` | gtk_widget_set_app_paintable(TRUE) 已调用（set_has_window 在 realize 后会 GTK-CRITICAL，故不用） |
| `vk.swapchain_ready_after_ms` | 27.4 |
| `vk.swapchain_ready_attempts` | 1 |
| `gdk.viewport_rect_in_surface_px.current` | 0+80 1800x1220 |
| `latency.sec00_n` | 1000 |
| `latency.sec00_p50_us` | 11.0 |
| `latency.sec00_max_us` | 593872.4 |
| `latency.sec01_n` | 1000 |
| `latency.sec01_p50_us` | 9.7 |
| `latency.sec01_max_us` | 139943.1 |
| `latency.sec02_n` | 1000 |
| `latency.sec02_p50_us` | 90919.9 |
| `latency.sec02_max_us` | 590336.9 |
| `latency.sec03_n` | 1000 |
| `latency.sec03_p50_us` | 10.9 |
| `latency.sec03_max_us` | 589061.1 |
| `render.draw_fails` | 0 |
| `render.rebuild_fails` | 0 |
| `render.size_events` | 1 |
| `render.size_events_from_child_bubbleup` | 0 |
| `commands.applied_total` | 184 |
| `events.tail_sentinel` | 收到 |
| `threads.model` | GUI=wxTimer(16ms)当帧边界+drain+渲染+present; 投递线程=std::jthread ~1kHz wxQueueEvent; 命令生产者=GUI wxTimer(20ms) |
| `threads.present_on_engine_thread` | no（GUI 线程） |
| `render.draw_calls` | 0 |
| `render.cpu_ms_inside_draw` | 0.0 |
| `render.cpu_ms_inside_draw_per_frame_us` | 0.0 |
| `vk.swapchain_extent_px` | 1800x1300 |
| `vk.swapchain_images` | 4 |
| `vk.surface_format_why` | 命中优先表第 1 项，候选共 90 个 |
| `vk.surface_capabilities` | currentExtent=4294967295x4294967295 min=1x1 max=16384x16384 |
| `vk.extent_source` | 兜底用 GTK 窗口像素尺寸 1800x1300（currentExtent 原值 4294967295x4294967295） |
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
| 1 | 605.5 | baseline-green | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(0,255,0) = mem[0,255,0,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 2 | 2210.9 | after-color-cmd-magenta | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 3 | 3603.6 | steady-state | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 4 | 5415.7 | after-resize-shrink | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 5 | 6715.8 | after-child-resize | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 6 | 7900.4 | after-resize-grow | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 7 | 9204.9 | after-wx-setclientsize | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 8 | 9796.1 | final | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |

### 尺寸变化（请求 / wx 实际 / surface 实际 三列分开报）

| # | t(ms) | 请求(逻辑) | wxSIZE 实际 | surface 像素 | 重建后 extent | 重建 | VVL err/warn | 备注 |
|---|---|---|---|---|---|---|---|---|
| 1 | 4601.3 | 600x450 | 0x0 | 1800x1300 | 1800x1300 | 是 | 0/0 | 改小 | gtk_window_resize(600x450) 已调用 |
| 2 | 6010.9 | 600x400 | 0x0 | 1800x1300 | 1800x1300 | 是 | 0/0 | gdk_window_resize 直接改视口子窗口 |
| 3 | 8502.7 | 900x650 | 0x0 | 1800x1300 | 1800x1300 | 否 | 0/0 | wx SetClientSize（实测在本环境会把尺寸累加，见 REPORT §坑） | 期间没发生重建（尺寸请求未生效或被夹回原值） |

<details><summary>运行日志（21 行）</summary>

```
启动 GDK_BACKEND=(unset) WAYLAND_DISPLAY=wayland-1 DISPLAY=:1
wxSIZE #1 → 窗口 900x650 客户区 900x650 视口=0+0 0x0 t=10.5ms
probe backend=wayland class=GdkWaylandDisplay source=顶层窗口的 GdkWindow（Wayland 下只有它被合成器 configure）
swapchain 就绪 1800x1300（t=27.4ms 尝试 #1）
swapchain 重建完成 (size-event) extent=1800x1300 视口=0+80 1800x1220
anchor#1 「baseline-green」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(0,255,0)
anchor#2 「after-color-cmd-magenta」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
anchor#3 「steady-state」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
gtk_window_resize 600x450 t=4601.3ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=1800x1300 视口=0+80 1800x1220
anchor#4 「after-resize-shrink」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
请求子窗口 600x400 t=6010.9ms → gdk_window_resize(逻辑 600x400, scale=2) + queue_resize 已调用
swapchain 重建完成 (size-event) extent=1800x1300 视口=0+80 1800x1220
anchor#5 「after-child-resize」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
gtk_window_resize 1100x790 t=7312.2ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=1800x1300 视口=0+80 1800x1220
anchor#6 「after-resize-grow」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
wx SetClientSize 900x650 t=8502.7ms → 之前 alloc=900x650@0,0 gdkwin=900x650 / 之后 alloc=900x650@0,0 gdkwin=900x650
anchor#7 「after-wx-setclientsize」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
anchor#8 「final」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
finish reason=duration frames=353 swapchain创建=5 draw失败=0 重建失败=0 wxSIZE=1 paint=1 尾事件=收到

```

</details>

---

## 机器读数快照（tag=spike[wl-gui-mailbox]，GDK_BACKEND=(unset)）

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
| `gdk.surface_handle_source` | 顶层窗口的 GdkWindow（Wayland 下只有它被合成器 configure） |
| `gdk.surface_notes` | widget alloc=900x610@0,40 | childWin CHILD 900x610 origin=0,40 | topWin TOPLEVEL 900x650 origin=0,0 | 子控件的 wl_surface 与顶层是同一个对象； |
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
| `render.frames` | 359 |
| `render.run_ms` | 10301.1 |
| `render.fps` | 34.85 |
| `render.swapchain_recreations` | 4 |
| `render.wx_paint_events_on_viewport` | 1 |
| `events.posted` | 4001 |
| `events.handled` | 4000 |
| `events.sentinel_received` | 1 |
| `events.lost` | 0 |
| `events.latency_p50_us` | 12.0 |
| `events.latency_p95_us` | 514346.8 |
| `events.latency_p99_us` | 568351.2 |
| `events.latency_max_us` | 598455.4 |
| `events.latency_min_us` | 7.6 |
| `events.quiet_samples` | 1476 |
| `events.quiet_latency_p50_us` | 10.3 |
| `events.quiet_latency_p99_us` | 87.0 |
| `events.quiet_latency_max_us` | 395.5 |
| `events.stalled_samples` | 2524 |
| `events.stalled_latency_p50_us` | 160462.0 |
| `events.stalled_latency_max_us` | 598455.4 |
| `commands.produced` | 185 |
| `commands.executed_at_frame_boundary` | 185 |
| `commands.lost` | 0 |
| `gtk.header_gdkwayland_h` | yes |
| `gtk.header_gdkx_h` | yes |
| `wx.thread_event_payload` | SetPayload<Clock::time_point>（免自定义事件子类） |
| `spike.chrome_strip` | 有（顶部 40px wx 控件） |
| `gdk.viewport_has_own_gdk_window` | no |
| `gdk.viewport_has_own_gdk_window.note` | 顶层窗口的 GdkWindow（Wayland 下只有它被合成器 configure） |
| `gdk.child_window_type` | CHILD |
| `gdk.toplevel_window_type` | TOPLEVEL |
| `gdk.wl_surface_child_ptr` | 0x55737fa6ca70 |
| `gdk.wl_surface_toplevel_ptr` | 0x55737fa6ca70 |
| `gdk.child_surface_is_toplevel_surface` | yes（同一个对象） |
| `gdk.viewport_rect_in_surface_px` | 0+80 1800x1220 |
| `gdk.surface_window_px` | 1800x1300 |
| `gdk.suppress_child_redraw` | gtk_widget_set_app_paintable(TRUE) 已调用（set_has_window 在 realize 后会 GTK-CRITICAL，故不用） |
| `vk.swapchain_ready_after_ms` | 30.8 |
| `vk.swapchain_ready_attempts` | 1 |
| `gdk.viewport_rect_in_surface_px.current` | 0+80 1800x1220 |
| `latency.sec00_n` | 1000 |
| `latency.sec00_p50_us` | 28.3 |
| `latency.sec00_max_us` | 598455.4 |
| `latency.sec01_n` | 1000 |
| `latency.sec01_p50_us` | 10.4 |
| `latency.sec01_max_us` | 144526.7 |
| `latency.sec02_n` | 1000 |
| `latency.sec02_p50_us` | 77907.4 |
| `latency.sec02_max_us` | 577344.7 |
| `latency.sec03_n` | 1000 |
| `latency.sec03_p50_us` | 12.8 |
| `latency.sec03_max_us` | 566202.3 |
| `render.draw_fails` | 0 |
| `render.rebuild_fails` | 0 |
| `render.size_events` | 1 |
| `render.size_events_from_child_bubbleup` | 0 |
| `commands.applied_total` | 185 |
| `events.tail_sentinel` | 收到 |
| `threads.model` | GUI=wxTimer(16ms)当帧边界+drain+渲染+present; 投递线程=std::jthread ~1kHz wxQueueEvent; 命令生产者=GUI wxTimer(20ms) |
| `threads.present_on_engine_thread` | no（GUI 线程） |
| `render.draw_calls` | 359 |
| `render.cpu_ms_inside_draw` | 4807.2 |
| `render.cpu_ms_inside_draw_per_frame_us` | 13390.5 |
| `vk.swapchain_extent_px` | 1800x1300 |
| `vk.swapchain_images` | 4 |
| `vk.surface_format_why` | 命中优先表第 1 项，候选共 90 个 |
| `vk.surface_capabilities` | currentExtent=4294967295x4294967295 min=1x1 max=16384x16384 |
| `vk.extent_source` | 兜底用 GTK 窗口像素尺寸 1800x1300（currentExtent 原值 4294967295x4294967295） |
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
| 1 | 604.5 | baseline-green | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(0,255,0) = mem[0,255,0,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 2 | 2214.0 | after-color-cmd-magenta | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 3 | 3609.4 | steady-state | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 4 | 5407.8 | after-resize-shrink | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 5 | 6702.1 | after-child-resize | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 6 | 7900.6 | after-resize-grow | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 7 | 9204.7 | after-wx-setclientsize | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |
| 8 | 9792.4 | final | 1800x1220 | 274500 | 274500 | 1921500 | 0 | rgb(255,0,255) = mem[255,0,255,255] | rgb(0,0,255) = mem[255,0,0,255] | **PASS** |

### 尺寸变化（请求 / wx 实际 / surface 实际 三列分开报）

| # | t(ms) | 请求(逻辑) | wxSIZE 实际 | surface 像素 | 重建后 extent | 重建 | VVL err/warn | 备注 |
|---|---|---|---|---|---|---|---|---|
| 1 | 4615.2 | 600x450 | 0x0 | 1800x1300 | 1800x1300 | 是 | 0/0 | 改小 | gtk_window_resize(600x450) 已调用 |
| 2 | 6000.8 | 600x400 | 0x0 | 1800x1300 | 1800x1300 | 是 | 0/0 | gdk_window_resize 直接改视口子窗口 |
| 3 | 7315.6 | 1100x790 | 0x0 | 1800x1300 | 1800x1300 | 是 | 0/0 | 改大 | gtk_window_resize(1100x790) 已调用 |
| 4 | 8508.3 | 900x650 | 0x0 | 1800x1300 | 1800x1300 | 否 | 0/0 | wx SetClientSize（实测在本环境会把尺寸累加，见 REPORT §坑） | 期间没发生重建（尺寸请求未生效或被夹回原值） |

<details><summary>运行日志（21 行）</summary>

```
启动 GDK_BACKEND=(unset) WAYLAND_DISPLAY=wayland-1 DISPLAY=:1
wxSIZE #1 → 窗口 900x650 客户区 900x650 视口=0+0 0x0 t=13.9ms
probe backend=wayland class=GdkWaylandDisplay source=顶层窗口的 GdkWindow（Wayland 下只有它被合成器 configure）
swapchain 就绪 1800x1300（t=30.8ms 尝试 #1）
swapchain 重建完成 (size-event) extent=1800x1300 视口=0+80 1800x1220
anchor#1 「baseline-green」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(0,255,0)
anchor#2 「after-color-cmd-magenta」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
anchor#3 「steady-state」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
gtk_window_resize 600x450 t=4615.2ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=1800x1300 视口=0+80 1800x1220
anchor#4 「after-resize-shrink」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
请求子窗口 600x400 t=6000.8ms → gdk_window_resize(逻辑 600x400, scale=2) + queue_resize 已调用
swapchain 重建完成 (size-event) extent=1800x1300 视口=0+80 1800x1220
anchor#5 「after-child-resize」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
gtk_window_resize 1100x790 t=7315.6ms → 顶层 alloc=900x650@0,0 gdkwin=900x650
swapchain 重建完成 (size-event) extent=1800x1300 视口=0+80 1800x1220
anchor#6 「after-resize-grow」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
wx SetClientSize 900x650 t=8508.3ms → 之前 alloc=900x650@0,0 gdkwin=900x650 / 之后 alloc=900x650@0,0 gdkwin=900x650
anchor#7 「after-wx-setclientsize」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
anchor#8 「final」 rect=1800x1220 tri=274500 (期望 274500) bg=1921500 other=0 色=rgb(255,0,255)
finish reason=duration frames=359 swapchain创建=5 draw失败=0 重建失败=0 wxSIZE=1 paint=1 尾事件=收到

```

</details>
