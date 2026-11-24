# 机器档案：strixhalo-gentoo（单卡 UMA）

> 索引与刷新命令 → `docs/机器档案/README.md`。**数字会漂**——怀疑过期就按 README 的现读
> 命令重测，不要从别处抄。最后一次实测：2026-11-24。

## 主机 / 系统 / 工具链

| 项 | 值 |
|---|---|
| hostname | `strixhalo-gentoo` |
| 发行版 / 内核 | Gentoo 2.18 / `7.3.5-lto-sound-fix` |
| CPU | AMD Ryzen AI MAX+ 392（12C/24T，max 5.06 GHz；SSH 下 idle 缩放 22–34%） |
| 内存 | 30 GiB（整机 UMA，CPU/GPU 共享） |
| 工具链 | clang 23.1.6 · CMake 4.3.4 · Ninja 1.13.2 · Release |
| 仓库 | `~/program/RGL`（2026-11-24 在架；开工前先 `git pull` 对齐本机 HEAD） |
| 构建目录 | `build/`（同其它机器，CWD = `build/rgl/`） |

## 单块 GPU

| # | 设备 | PCI | 驱动 | 显存 / 内存堆 | DRI | 显示输出 |
|---|---|---|---|---|---|---|
| 0 | AMD Radeon 8060S（RDNA3.5 / gfx1151，`1002:1586`） | `65:00.0` | RADV · Mesa 26.3.1 · Vulkan **1.4.363**（conformance 1.4.5.3） | heap[1] **31.66 GiB `DEVICE_LOCAL`**；heap[0] 15.83 GiB 非 device-local | `card0` / `renderD128` | **是**：`card0-eDP-1` 已连（DP-1…7、HDMI 全 disconnected） |

- 单卡、无竞争：打分器必选它（iGPU 类型分 +200）。`just run` 与 `just run-igpu`
  （`VK_DRIVER_FILES=radeon_icd.*.json`）落到同一块卡。
- SSH 会话里 `XDG_SESSION_TYPE=tty`，但本机有活跃图形会话（`/run/user/1001/wayland-1`
  存在，`loginctl` 会话 2 在 `tty1`）；**缩放 / HDR 未在 SSH 下测**，要写进读数时按
  README 的 `kscreen-doctor` 在会话内现读。
- UMA 口径：`free` 的 30 GiB 是整机；Vulkan 两个堆是同一份物理内存的两种分配路径，
  **不要把 31.66 + 15.83 当独立显存**。heap 大小是驱动报的上限，不是可用物理内存。

## Headless（离屏）能力

| 设备 | `VK_EXT_headless_surface` | `VK_KHR_display` | 默认（`headless_backend="auto"`） |
|---|---|---|---|
| Radeon 8060S | ✅ instance 扩展可见 | ✅ 扩展在（rev 23） | headless surface（走 WSI） |

- `KHR_display` 的实际输出数**未验证**；本机有 eDP 屏，但 SSH 下没有合成器会话可用。
- 桌面在 eDP 上 ⟹ 不要为了冒烟起可见窗（compositor 时序会混进读数），用 headless。

## 设备能力快照（2026-11-24）

| 项 | 值 |
|---|---|
| `maxMeshWorkGroupInvocations` | **256** |
| `maxTaskWorkGroupInvocations` | 1024 |
| `maxMeshOutputVertices / Primitives` | 256 / 256 |
| `maxPerStageDescriptorUpdateAfterBindSampledImages` | 8,388,606 |
| descriptor heap `resourceHeapAlignment` | **4 B** |
| descriptor heap `minResourceHeapReservedRange` | 0 |
| `VK_EXT_descriptor_heap` / `shader_object` / `mesh_shader` | ✅ / ✅ / ✅ |
| `deviceGeneratedCommands` | ✅ |

- 与 9950x 的 NVIDIA 相比：mesh 入口宽松（256 vs 128）、描述符堆无 reserved range、
  对齐 4 B ⟹ **槽号/对齐不能跨卡互拷**（同 9950x 档案那条注意事项）。

## 光追能力

| 项 | 值 |
|---|---|
| `VK_KHR_acceleration_structure` / `ray_query` / `ray_tracing_pipeline` | ✅（rev 13 / 1 / 1） |
| `VK_KHR_ray_tracing_position_fetch` | ✅ `rayTracingPositionFetch=true` |
| `VK_KHR_opacity_micromap` / `VK_EXT_opacity_micromap` | ❌（两者都不在） |
| `VK_NV_cluster_acceleration_structure` / `partitioned_acceleration_structure` / `linear_swept_spheres` | ❌ |
| `VK_EXT_ray_tracing_invocation_reorder` | ❌ |

⟹ **RDNA3.5 没有 OMM**（与 `docs/vulkan_extensions_2025_调研.md` §14.2 一致）；position fetch
在本机可用，是 §14.3 计划里"三卡一致"的一台。

## 本机注意

- 30 GiB UMA：cottage 257 MB 资产 + 471 MiB BLAS 这类峰值要按"整机共享"看，不按独显口径。
- 无 NVIDIA / Intel ICD：`just run-dgpu` / `just run-intel` 在本机必然失败，别照抄 9950x 的命令。
- `VK_EXT_headless_surface` 在 instance 层可见，headless 截图路径可用；RPC 端口沿用 `8788`。

## 现读命令

统一在 `docs/机器档案/README.md`（含建档五组命令），本档案不复制第二份。