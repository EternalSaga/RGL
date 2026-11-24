# 机器档案：robin-nas（Windows 11 原生 + WSL2）

> 索引与刷新命令 → `docs/机器档案/README.md`。**数字会漂**——怀疑过期就按 README 的现读
> 命令重测。最后一次实测：2026-11-24。
> 默认 shell 是 **cmd.exe**（不是 bash）；档名按仓库习惯用小写（Windows hostname 实际是
> `Robin-Nas`）。访问方式不入库，见运维侧记录。

## 主机 / 系统

| 项 | 值 |
|---|---|
| hostname | `Robin-Nas` |
| 主板 / CPU | ASRock B660M Steel Legend · Intel Core i5-13490F（10C/16T） |
| 内存 | 47.8 GiB |
| OS | Windows 11 专业版 `10.0.26300`（build 26300） |
| 磁盘 | C: 476 GB · E: 932 GB · D:/F: 7.45 TB each · G: 22.4 TB（`TieredData`） |
| 显示器 | 1 台 active（WMI `TSB8801`）；另有 SudoMaker Virtual Display Adapter |

- 机器角色是 NAS（大容量盘 + 常开）；RGL 在这台机器上走 **Windows 原生**（Justfile 有
  Windows 分支），WSL 只当 Linux shell 用——两条路的边界见下面两节。

## GPU

| # | 设备 | 驱动 | 显存 | 备注 |
|---|---|---|---|---|
| 0 | NVIDIA GeForce RTX 5060 Ti（`10de:2d04`，sm_12.0） | NVIDIA **610.88**（Windows） | 16,311 MiB | 无 Linux 原生驱动；只有 Windows 原生 Vulkan |

## Vulkan（Windows 原生）

| 项 | 值 |
|---|---|
| loader | `C:\Windows\System32\vulkaninfo.exe` 可用；SDK 另在 `C:\VulkanSDK\1.4.357.0\Bin\vulkaninfoSDK.exe` |
| 设备 apiVersion / conformance | **1.4.341** / 1.4.3.3 |
| driverID / driverInfo | `DRIVER_ID_NVIDIA_PROPRIETARY` · 610.88 |
| `maxMeshWorkGroupInvocations / maxTask…` | **128 / 128**（NVIDIA mesh 入口墙，与 5090 同） |
| `maxMeshOutputVertices / Primitives` | 256 / 256 |
| descriptor heap `resourceHeapAlignment` | **32 B**（Linux 5090 那台读数是 64 B） |
| descriptor heap `minResourceHeapReservedRange` | **0x17A00（96,768 B）** |
| `maxPerStageDescriptorUpdateAfterBindSampledImages` | 1,048,576 |
| `VK_EXT_descriptor_heap` / `shader_object` / `mesh_shader` / `device_generated_commands` | ✅ / ✅ / ✅ / ✅ |

光追：

| 项 | 值 |
|---|---|
| `VK_KHR_acceleration_structure` / `ray_query` / `ray_tracing_pipeline` | ✅ |
| `VK_KHR_ray_tracing_position_fetch` | ✅ `rayTracingPositionFetch=true` |
| `VK_EXT_opacity_micromap` | ✅ rev 2（`micromap=true`）；**`VK_KHR_opacity_micromap` 不在** ⟹ 610.88 只到 EXT |
| `VK_EXT_ray_tracing_invocation_reorder` | ✅ rev 1，hint=`REORDER` |
| `VK_NV_cluster_acceleration_structure` / `partitioned_acceleration_structure` / `linear_swept_spheres` | ✅ rev 4 / 1 / 1 |

- 与 gentoo-9950x 的 5090（Linux 620.73）相比：Windows 610.88 的 apiVersion 低一档
  （1.4.341 vs 1.4.363），OMM 只到 EXT、invocation reorder 只到 rev1，descriptor heap 对齐 32 B。
  **跨机读数不可互拷。**

## 构建 / 运行（Windows 原生）

Justfile 的 Windows 分支是既定路径（`just config` 落 `clang++ + Ninja + x64-windows-static`，
`just config msvc` 走 Visual Studio generator），本机工具链齐：

| 项 | 值 |
|---|---|
| clang / clang++ | **22.1.8**（`C:\Program Files\LLVM\bin`；**不在 PATH**，Justfile 用 `LLVM_DIR` 拼绝对路径） |
| clang-cl / llvm-rc | ✅（`just config msvc` 用） |
| CMake / Ninja / just | `C:\Program Files\CMake\bin` · WinGet `ninja.exe` · WinGet `just.exe` |
| Python | 3.11（Justfile 的 backtick 求值靠它） |
| vcpkg | `VCPKG_ROOT=E:\program\vcpkg`（已设；也是 Justfile 的默认值） |
| Vulkan SDK | `VULKAN_SDK=C:\VulkanSDK\1.4.357.0`（`slangc.exe` / `vulkaninfoSDK.exe` 在这） |

- 仓库现状：`E:\program\RGL` 是 **2026-08-30 的检出**（commit `afb6645`，"Windows 平台构建支持"），
  目录还是旧结构（`legacy/` / `min_mesh_crash/` / `vulkan_practice/`，没有 `rgl/`），`build/` 是
  同日的半成品。**当前 HEAD 没在这台机器上构建过**——这就是"好久没测"的实际状态。
- 要在这台机器出读数：先 `git pull` 到当前 `master`，**删掉旧 `build/`**（CMakeCache 指向旧源码树，
  不要复用），再 `just config && just build`；运行入口 `just run`（Windows 分支用 `rgl.exe`，
  CWD = `build\rgl`）。HDR / 合成器路径本机未测，先按 README 的冒烟口径走。

## WSL2（Linux 侧）

| 项 | 值 |
|---|---|
| 发行版 | Ubuntu-24.04（`wsl -d Ubuntu-24.04`；WSL 内用户是 `robin`，不是 `yueji`） |
| 内核 | `6.18.33.1-microsoft-standard-WSL2` |
| 内存 | 23 GiB + 6 GiB swap（WSL 默认上限；物理 47.8 GiB） |
| Vulkan loader | `libvulkan1 1.3.275` |
| Vulkan ICD | **只有 `virtio_icd.json` → `libvulkan_virtio.so`（api 1.4.318）**；无 `dzn`/Dozen、无 NVIDIA ICD |
| vulkan-tools | 未安装（无 `vulkaninfo`） |

⟹ WSL **只当 Linux shell 用**：没有实机 GPU 的 Vulkan（virtio/Venus 不是 5060 Ti 的原生路径，
也没有 RT / descriptor_heap / DGC 的可用面），不作为构建环境。RGL 走 Windows 原生。
需要 GPU 读数时用 Windows 原生 `vulkaninfoSDK.exe`。

## 现读命令（Windows 特有）

```bat
:: Windows 原生（cmd.exe，本机直接跑；管道/重定向由 cmd 解释）
vulkaninfo --summary
vulkaninfo | findstr /i "opacity_micromap ray_tracing_position_fetch maxMeshWorkGroupInvocations resourceHeapAlignment"
nvidia-smi --query-gpu=name,memory.total,driver_version,compute_cap --format=csv,noheader

:: WSL 里跑 Linux 命令：整段用单引号包住，别在命令里写 | 或 >（会被 cmd 吃掉）
wsl.exe -d Ubuntu-24.04 -- bash -lc 'uname -r; nproc; free -h'
```

## 现读命令（通用五组）

其余口径统一在 `docs/机器档案/README.md`；本机只把「Linux 命令怎么穿过 cmd」写在了上面。