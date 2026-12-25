# 机器档案：robin-nas（Windows 11 原生 + WSL2）

> 索引与刷新命令 → `docs/机器档案/README.md`。**数字会漂**——怀疑过期就按 README 的现读
> 命令重测。最后一次实测：2026-11-27（Windows 构建 + 测试 / imgqa 冒烟）。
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

- 机器角色是 NAS（大容量盘 + 常开）；Knodax 在这台机器上走 **Windows 原生**（Justfile 有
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

`just config` 的 Windows 分支（`tools/configure.py`）是既定路径（落 `clang++ + Ninja +
x64-windows-static`，`just config msvc` 走 Visual Studio generator），本机工具链齐：

| 项 | 值 |
|---|---|
| clang / clang++ | **23.1.4**（2026-11-27 从 22.1.8 升级；`C:\Program Files\LLVM\bin`，**不在 PATH**，`tools/configure.py` 用 `LLVM_DIR` 拼绝对路径；`lib\clang` 下 22/23 两个 resource dir 并存） |
| clang-cl / llvm-rc | ✅（`just config msvc` 用） |
| CMake / Ninja / just | `C:\Program Files\CMake\bin` · WinGet `ninja.exe` · WinGet `just.exe` |
| Python | 3.11（历史：旧 Justfile 的 backtick 求值；2026-12-07 起变量改用 just 内建函数）+ **3.14**（`tools/checks` 要求 ≥3.14；`build/CMakeCache.txt` 的 `Python3_EXECUTABLE` 已指 Python314） |
| vcpkg | `VCPKG_ROOT=E:\program\vcpkg`（已设；也是 `tools/configure.py` 的默认值） |
| Vulkan SDK | `VULKAN_SDK=C:\VulkanSDK\1.4.357.0`（`slangc.exe` / `vulkaninfoSDK.exe` 在这） |

- 仓库现状（2026-11-27 实测）：已同步到 `f9a5f47f`（render_graph S5，`rgl/` 新布局），
  `just config` + `just build` 全绿，产物 `build/rgl/rgl.exe`（24 MB）。Windows 移植改动在
  分支 `windows_test`（父仓 + 子模块 `third_party/lua_cpp` 同名分支，待 Linux 侧合并）。
- 本机 Windows 构建的两条环境前提（缺一会红；均已在 `windows_test` 落码/落配置）：
  - **`core.eol=lf`**：`rgl/generated/reflection_manifest.txt` 的 SHA1 按 LF 算，Windows 默认
    `core.eol=native` 会检出成 CRLF ⟹ `reflection_check` 全红。
  - **`PYTHONUTF8=1`**：控制台默认 GBK（cp936），构建期 Python 判据打印 U+2212 等字符会
    `UnicodeEncodeError`；Justfile 已 export（Linux 上 no-op）。
- `just` 的 shell：Git Bash 里 `C:\Program Files\Git\usr\bin` 恰好在 PATH，PowerShell 里通常不在
  ⟹ backtick/配方报 `could not find the shell: program not found`（Git Bash 里一直没暴露）。
  Justfile 现在用 `set windows-shell := ['C:/Program Files/Git/usr/bin/sh.exe', '-cu']`
  绝对路径钉住，两个终端都不依赖 PATH；Linux 侧仍 `set shell := ['sh', '-cu']`。
- `VCPKG_ROOT` 带反斜杠（本机 `E:\program\vcpkg`）时旧 Justfile 会把 `\v`/`\t` 当 Python 转义；
  `windows_test` + 2026-12-07 治理：`Justfile` 的 `WORKSPACE` 用
  `replace(justfile_directory(), ...)`，`tools/configure.py` 的 vcpkg/LLVM/ninja 路径统一 `fwd()`
  转正斜杠。
- 运行入口 `just run`（Windows 分支用 `rgl.exe`，CWD = `build\rgl`；`tools/run_engine.py` 用
  **绝对路径 + `cwd=`**，并把引擎退出码透传——原先的 `./rgl.exe` + 不透传会让 Windows 上启动失败或引擎崩了
  还报 0）。HDR / 合成器路径本机未测，先按 README 的冒烟口径走。

## 测试 / 运行时读数（2026-11-27，f9a5f47f + `windows_test`）

| 项 | 结果 |
|---|---|
| `just test`（CPU，无设备） | **1589/1589** 用例、365633 断言全绿 |
| `just test-gpu`（真设备 + VVL） | 72/80 用例通过；8 个红全是本机设备事实与参考机 RADV 不同（见下）。按 owner 裁决只记录、不改测试 |
| `just smoke --set diagnostics:profiler=16 --frames 20` | **PASS**，errors=0；`profiles/stats_*.json` 81 个 zone（GPU zone 13 帧采样，`gpu.frame` mean 4.596 ms） |
| `imgqa selftest` / `check` / `wiring` | selftest **127/127、0 条失败**；后两条 rc=0 |
| `just analytic`（imgqa 闭式探针，起引擎） | **PASS**：三锚 Δ0 / Δ1 / Δ0（阈值 1 / 1 / 2） |

`test-gpu` 的 4 类设备事实（本机 NVIDIA 610.88 vs 参考机 RADV，**跨机不可互拷**）：

- `maxExtraPrimitiveOverestimationSize = 0.75`（RADV 0；测试把 0 钉成 golden）。
- descriptor heap：`UNIFORM_BUFFER=8B / STORAGE_BUFFER=16B / SAMPLED_IMAGE=32B`，buffer/image/sampler 属性 16/32/32B、对齐 8/32/32B、heap 步长 32B、reserved 96768B（RADV UBO/SSBO 同为 16B；测试断言相等）。
- UNORM clear 0.5 回读 **127**（RADV 128）：Vulkan 规范对 127.5 只要求取最近值（127/128 均合法），测试钉了 RADV 的 tie-break。
- RT 共享对角线上的 `primitiveIndex = 1`（RADV 0）：命中点/距离/重心逐位一致，只有「共享边归哪个三角形」是实现定义。

自研 GPU profiler 的 Windows 坑（已修在 `windows_test`）：原实现把校准 host 域写死
`CLOCK_MONOTONIC`，本机 NVIDIA Windows 驱动不 advertise 它 ⟹ 每帧 VVL 报
`vkGetCalibratedTimestampsEXT` 的 `timeDomain` 非法、GPU 数据全丢。改为构造期探测
host 域（Windows → QPC，用 `QueryPerformanceFrequency` 换算 ns；Linux 仍 CLOCK_MONOTONIC）。

imgqa 的引擎会话层原本是 fork/exec（POSIX-only）：`windows_test` 用 CreateProcess +
STARTF_USESTDHANDLES（stdout/stderr → `build/rgl/imgqa_run.log`，cwd = `build/rgl`，
`RGL_CONFIG_DIR` 临时写进环境块）接上，闭式探针三锚全过。selftest 的 stdout 捕获走
`_dup2` + CRLF 归一，台账 env 覆写用 `_putenv_s(name, "")`（传 `nullptr` 触发 fast-fail）。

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
也没有 RT / descriptor_heap / DGC 的可用面），不作为构建环境。Knodax 走 Windows 原生。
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