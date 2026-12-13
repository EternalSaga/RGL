# RGL

现代 Vulkan 渲染与游戏引擎探索项目。当前处于**渲染内核与编辑边界的摩擦阶段**：渲染内核（延迟管线、mesh shader、GPU 剔除与间接绘制、实时全局光照）已基本收敛为单一路线，与此同时，编辑器（专属 wx 编辑器，经进程内快照通道驱动无状态内核）与脚本边界（Lua 类型化接口承载玩法控制器与渲染图计划）正在反过来塑造内核接口。目标仍是**最小游戏引擎内核 + 插拔模块**（渲染内核、物理插拔、脚本插拔）。

探索项目：API 会变，不承诺稳定。`docs/` 下的设计与取证文档是项目的一部分。

## 技术要点

- **Mesh shader 管线**（task/mesh）为主路径，全程 **ShaderObject + DescriptorHeap + DynamicState**（不使用旧的描述符集/管线布局模型）
- MDI（multi-draw indirect）、DGC（device generated commands，三路：NVIDIA execute / RADV 静态 execute / CPU 读回重放）、GPU 剔除（meshlet cull）、级联阴影（含 PCSS / EVSSM / IZB）
- 实时全局光照：硬件光追 RTGI + ReSTIR 直接光照（时域/空域复用），探针网格与表面探针，reference 路径追踪器作画质对照；vendor FSR 3.1.4
- **C++20 modules** 全代码库，四层库（rlbase / rlgfx / rlscene / rlframe）加游戏侧层（rlgame），设备依赖分层可机器验证
- **Slang** 着色器语言 + 构建期反射管线：C++ ↔ shader 布局事实由生成物单一来源承载
- 专属编辑器：wx CellMap 编辑器（格子地图/建筑摆放/地形导入/撤销重做），文档单向投影进无状态内核；Lua 脚本经类型化 FFI 承载玩法控制器（村庄试玩）与物理演示，渲染图计划正在用同一套 Lua 接口重写
- 测试与工具链：doctest 单测（无 GPU 无窗口毫秒级）、headless 冒烟/逐位截图回归、imgqa 区域归因判据、闭式解像素探针、样式/Doxygen/分层机器检查
- Linux / Windows 双平台，`just` 驱动

## 快速开始

```bash
just config      # CMake 配置（默认 clang + Release）
just build       # 增量编译
just run         # 运行
just wx-editor   # 打开 CellMap 编辑器（wx + Vulkan 视口）
just test        # 单测（不需要 GPU/窗口）
just gates       # 一条命令跑完编译 + 测试 + 严格检查
```

前置：支持 modules 的 clang、CMake + Ninja、Vulkan loader、vcpkg（依赖）、Slang 工具链（细节见 `.opencode/skills/rgl-build/SKILL.md` 与 `docs/技术概念.md`）。

## 已知平台问题 / Known Platform Issues

- **gfx1151（Radeon 8060S / Strix Halo）— mesh shader MDI GPU hang: fixed upstream.**
  Mesa issue #16670（`vkCmdDrawMeshTasksIndirectMultiEXT` × 真取数 mesh shader 在
  RADV 上概率性 GPU 挂死）已结案：修复 MR !46471 已合入 Mesa main，issue 已关闭；
  预期回移植到 Mesa 26.2.9 / 26.3.2（大概率，以发行版实际为准）。上游已在 main 与
  26.2.5 回移植构建上验证 0/14（含本复现工作负载）。本机独立复现器已随结案删除
  （见 git 历史与 `docs/债140_跨驱动与上游取证.md` §35）。修复版驱动到达前，引擎对
  该 PCI 的自动绕过仍保留：`meshlet.mdi_shadow_direct = "auto"`
  （直派模拟，输出与 MDI 版逐位一致）。

- **gfx1151 (Radeon 8060S / Strix Halo) — mesh-shader MDI GPU hang: fixed upstream.**
  Mesa issue #16670 is closed: fix MR !46471 has merged into Mesa main, with
  backports expected in 26.2.9 / 26.3.2 (likely, subject to release).
  The standalone reproducer was removed after closure (see git history and
  `docs/债140_跨驱动与上游取证.md` §35). Until fixed drivers ship, the auto
  workaround for this PCI id stays: `meshlet.mdi_shadow_direct = "auto"`
  (direct-dispatch emulation, bit-identical output).

## 仓库结构

| 目录 | 内容 |
|---|---|
| `rgl/` | 引擎核心（C++20 modules）、Slang 着色器与游戏侧编辑器/试玩层（rlgame） |
| `tools/` | 检查、QA、复现工具链 |
| `tests/` | doctest 单测与设备原语 |
| `qa/` | 进程级集成（冻结配置 + 追加式台账） |
| `docs/` | 设计、技术概念、还债台账与调试取证 |
| `third_party/` | vendor 组件（各自原许可证） |

## 许可证

GPL-3.0（见 `LICENSE`）；`third_party/` 下组件随各自原许可证。
