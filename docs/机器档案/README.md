# 机器档案索引

> AGENTS：「性能数字**绑机器**（三台轮换）」——本目录每台机器一份档案，文件名 = `hostname`。
> **开工第一步：`hostname`，然后读对应档案。** 没有档案的机器先建档再跑读数。

| hostname | 档案 | 一句话 |
|---|---|---|
| `gentoo-9950x` | `gentoo-9950x.md` | 三卡：RTX 5090 + Arc Pro B50 + Raphael iGPU；显示接 iGPU；HDR 开 |
| `strixhalo-gentoo` | `strixhalo-gentoo.md` | 单卡 Strix Halo（Radeon 8060S / RDNA3.5）；BIOS 切 32 GiB 作专属 VRAM、Linux 只见 ~31 GiB；eDP 带屏；**无 OMM**，position fetch 可用 |
| `Robin-Nas` | `robin-nas.md` | Windows 11 原生：RTX 5060 Ti 16 GB（clang 22.1.8 + vcpkg 齐；2026-11-27 已同步 `f9a5f47f` 并构建通过，移植改动在 `windows_test` 分支）；WSL 无实机 Vulkan |

## 跑 just 前可设的环境变量

机器相关参数走环境变量（债-29，三机轮换）——**未设 = 原硬编码默认，不设也不走错路**：

| 变量 | 作用 | 未设时的默认 |
|---|---|---|
| `VCPKG_ROOT` | vcpkg 根目录（toolchain / overlay / 自带 ninja） | Windows `E:/program/vcpkg`；Linux PATH 上的 vcpkg |
| `LLVM_DIR` | Windows clang / llvm-rc 根目录 | Windows `C:/Program Files/LLVM`；Linux 空（用 PATH） |
| `RGL_DGPU_PROVIDER` | NVIDIA prime offload 的 provider 编号 | `3`（本机 dGPU） |

改默认值不属于调参：验收 = `just --evaluate` 的输出与旧值逐字节对拍（同债-29 当时的做法）。

## 新机器 / 换卡后建档

复制一份现有档案，按下面五组命令重测并覆盖表中数值。**只抄「怎么测」，不抄「测得多少」**。

```bash
# ① 主机 / 系统 / 工具链
hostname; uname -r; grep -E "^(NAME|VERSION)=" /etc/os-release
clang++ --version | head -1; cmake --version | head -1; ninja --version

# ② GPU / 驱动 / 显存 / Vulkan 设备属性
vulkaninfo --summary
nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>/dev/null
# 单卡隔离看扩展与上限（换 ICD 路径即可）：
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/nvidia_icd.json vulkaninfo \
  | grep -E "VK_EXT_headless_surface|VK_KHR_display|maxMeshWorkGroupInvocations|maxTaskWorkGroupInvocations|maxPerStageDescriptorUpdateAfterBindSampledImages|resourceHeapAlignment|minResourceHeapReservedRange|deviceGeneratedCommands|graphicsPipelineLibrary"

# ③ DRI 节点 → 驱动 → 显示输出（哪块卡在带屏）
for d in /dev/dri/renderD*; do echo -n "$d -> "; readlink -f /sys/class/drm/$(basename "$d")/device/driver; done
for c in /sys/class/drm/card*-*; do [ -e "$c/status" ] && echo "$(basename "$c") $(cat "$c/status")"; done

# ④ 桌面 / 缩放 / HDR / 显示器
echo "WAYLAND_DISPLAY=$WAYLAND_DISPLAY DISPLAY=$DISPLAY XDG_SESSION_TYPE=$XDG_SESSION_TYPE"
kwin_wayland --version 2>/dev/null | head -1
kscreen-doctor -o | grep -E "Output:|Geometry:|Scale:|HDR|SDR brightness|Peak brightness"

# ⑤ 引擎实际选中的设备 + mesh 能力（需本机无残留 rgl）
(cd build/rgl && ./rgl 2>&1 | grep -E "Selected rendering GPU|Mesh/task device caps")
```

建档时至少要写：**设备→DRI/驱动的对应关系、谁带显示器、默认打分选中谁（及领先多少）、
每块卡怎么跑（`just run-*`）、headless 能力矩阵、mesh/descriptor-heap 的本机硬墙、HDR 状态**。
这些是换机后最容易让读数不可比、又最难从代码看出来的部分。