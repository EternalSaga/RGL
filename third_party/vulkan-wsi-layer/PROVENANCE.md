# Vulkan WSI Layer（vendored）

上游：<https://gitlab.freedesktop.org/mesa/vulkan-wsi-layer>
固定 commit：`56e7a91f04f4e922a7869119b256770a07524518`（2026-11-24 取）
许可证：**MIT**（原文见同目录 `LICENSE`，版权归 Arm Limited 等；本目录为原样 vendored，未改源码）

## 为什么在本仓

NVIDIA Linux 驱动不 advertise `VK_EXT_headless_surface`（本机 620.73.04 实测；NVIDIA 论坛
明确该扩展只经 Vulkan Layer 实现）。本层可在 NVIDIA 上伪造 headless surface + swapchain，
让 `headless_backend = "surface"` 在 NVIDIA 上与 AMD/Intel 走同一条 WSI/acquire/present
路径（性能与时序测量的统一口径）。不需要 WSI 的纯离屏路径仍由引擎自己的 surface-less
后端承担（`headless_backend = "offscreen"`）。

## 构建 / 启用

```bash
just wsi-layer
# 仅对 NVIDIA headless 运行注入（不要全局装成 implicit layer）：
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/nvidia_icd.json \
VK_ADD_LAYER_PATH=<repo>/build/wsi-layer \
VK_INSTANCE_LAYERS=VK_LAYER_window_system_integration \
  just smoke --set 'headless_backend="surface"'
```

- 本仓只启用 **headless** 后端（`BUILD_WSI_HEADLESS=ON`；Wayland/display 后端不编）。
- 层名 = `VK_LAYER_window_system_integration`；JSON 的 `library_path` 是相对路径，
  `VK_LAYER_PATH` 必须指向 `build/wsi-layer`（含 `.so` 与 `.json`）。
- 不要装进 `/usr/share/vulkan/implicit_layer.d`：implicit 层会对全系统 Vulkan 应用生效。
- 许可证义务：再分发二进制时一并保留 `LICENSE` 与本说明。