# Intel B50 Wayland 窗口卡死排查（2026-12-20）

机位：`gentoo-9950x`，Arc Pro B50（`xe` + ANV）渲染，AMD 核显接显示器，KWin 6.8.4 Wayland。

## 结论：两层问题叠加

1. **Knodax `FrameSession::beginFrame()` 在 acquire 前 reset fence**（潜在死锁，已修）。
   首轮 swapchain 图像占满时 `acquireNextImage` 100ms 超时返回 `skipped`，本帧不提交、无人
   signal 已 reset 的 fence；下一帧等同一 slot 永久卡死（`drm_syncobj_array_wait_timeout`）。
   修法：只在 `acquire` 成功（确认本帧会 submit）后 `resetFences`。
2. **真正让画面“冻住”的是 KWin 的 Vulkan multi-GPU copy**。
   Knodax 进程仍在跑帧，但 KWin 每帧日志：
   `kwin_vulkan: 'Allocating' memory for dmabuf failed: ErrorDeviceLost`
   `kwin_vulkan: Vulkan device lost!`
   KWin 在 B50 的 Vulkan device 上导入 B50 dmabuf（`MultiGpuSwapchain` →
   `VulkanMultiGpuCopy` → `VulkanDevice::importDmabuf/importDmabufAsBuffer`）失败，
   反复重建设备；合成器拿不到新画面，所以窗口看起来卡死。

## 证据

- 仅 B50 Wayland 窗口触发 `kwin_vulkan` 报错并伴随 acquire 50–70ms 停顿；AMD 核显 Wayland
  报错数 0。
- `vkgears` 同样跑在 B50 Wayland 也复现相同 `kwin_vulkan` 报错、约 12fps；不是 Knodax 独有。
- B50 Knodax 运行期间 KWin 截图接口卡住 >20s；AMD 核显运行 Knodax 时截图正常。
- X11（XWayland）B50 窗口正常；headless B50 正常。

## 处理

- Knodax 侧保留最小修复：`kdx/frame/renderer/frame_session.cppm`、
  `kdx/frame/renderer/frame_session_impl.cppm`，`resetFences` 移到 acquire 成功之后。
- KWin 侧规避（本机）：`~/.config/environment.d/99-kwin-no-vulkan-mgpu.conf`

  ```ini
  KWIN_ALLOW_VULKAN_MGPU_COPIES=0
  ```

  需重启 KWin/重新登录生效（只在 KWin 启动时读取），让 multi-GPU copy 回退 EGL。
- 重启后复测：`kwin_vulkan` 报错 0；夜间 DI 配置帧时间约 **22.7ms/帧（≈44fps）**
  （KWin 缩放 1.75，实际 2800×1575）。

## 排查命令

```bash
# Knodax 帧是否在推进（window 配置 diagnostics.frame_stats=5）
grep -a "frame stats" <run.log> | tail

# 同时看 KWin 是否在报错
journalctl --user --since "5 min ago" --no-pager | grep -a kwin_vulkan

# 确认规避环境变量已进入 KWin 会话
systemctl --user show-environment | grep KWIN_ALLOW_VULKAN_MGPU_COPIES
```

注意：不要只看 Knodax 是否“卡在 fence”就宣告修复；若日志有 `frame stats` 而窗口画面不动，
优先查合成器侧（`kwin_vulkan` / dmabuf import）。
