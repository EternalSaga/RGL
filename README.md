# Knodax Engine

**Knodax Engine**（Cnodax，κνώδαξ）——轴销，一个点辐射出来多个子系统。现代 Vulkan 渲染与游戏引擎探索项目。目标是**最小核心运行时 + 插拔子系统**（渲染内核、物理、脚本、音频等子系统由核心运行时按需装配；专属游戏编辑器经进程内类型化协议提交意图与文档，由核心运行时在唯一引擎线程做单向投影；RPC 只作 QA/调试面）。核心代码在 `kdx/`。

历史名已统一迁移为 kdx / Knodax。

## 愿景

**一切工作都是为了在「核心运行时」上，能根据游戏特性，方便地产出第一个、第二个、第三个专属游戏类型编辑器。**

核心运行时随游戏成品一起交付给用户，掌控进程/设备、控制权、帧号与时间、场景生命周期，并加载或跳过渲染、资产、物理、音频、玩法脚本、渲染图扩展等子系统；渲染内核只是其中一个子系统。编辑器只服务特定游戏类别甚至单个游戏，不做通用 DCC；样板 demo 游戏与专属样板编辑器用来验证内核接口。编辑器产出的 doc、配置、玩法/物理 Lua 脚本、渲染图扩展、资产 sidecar 也会和核心运行时一起打包送到用户手里。

项目处于持续探索阶段，API 会随迭代调整，不承诺稳定；架构、设计与实现取证文档见 [`docs/`](docs/)。

## 渲染展示

以下均为引擎实时渲染画面（2560×1440）：

![奇幻村庄 · 日间](docs/images/village_day.png)

**日间村庄**：TAA、EVSSM 软阴影、SSR、实时 ReSTIR GI 与 RTAO。

![奇幻村庄 · 夜间](docs/images/village_night.png)

**夜间村庄**：11 盏带阴影路灯点光源全部由 ReSTIR DI 独立灯表驱动（不受前向点光槽位数量限制）；点光阴影支持多 SSP 光追与点光 EVSSM 双后端，可按策略分层混合，配合 ReSTIR GI、时域累积、水面与 Bloom。

![室内场景](docs/images/interior.png)

**室内场景**：窗玻璃透射、TAA、EVSSM / 接触阴影 / 点光阴影、实时 GI 与 RTAO。

## 技术要点

- **Mesh shader 管线**（task/mesh）为主路径，全程 **ShaderObject + DescriptorHeap + DynamicState**（不使用旧的描述符集/管线布局模型）
- MDI（multi-draw indirect）、DGC（device generated commands，三路：NVIDIA execute / RADV 静态 execute / CPU 读回重放）、级联阴影（CSM + EVSSM 软阴影；PCSS / IZB / 逐簇 GPU 剔除为可选档，出厂未开、未进基线）
- 实时光照与动画：硬件光追 ReSTIR 全局光照（ReSTIR GI 生产段）与 ReSTIR 直接光（DI，时域/空域复用、同表面重投影时域累积），自研时域/à-trous 降噪尾；点光阴影双后端——多 SSP 光追软影与点光立方体面 EVSSM（深度图集 → 透视线性距离矩 mip 链 → 共享采样器），支持 `off` / `rt` / `rt_ssp` / `evssm` / `hybrid` 五档与编辑器可覆盖的阈值、SSP、灯预算和逐灯策略；骨骼动画（CPU 采样 → GPU 蒙皮）、previous TLAS 与逐物体/蒙皮运动矢量；离线参考路径追踪器作画质对照；vendor FSR 3.1.4
- **渲染图**：特性层全量 plan/ops 化（旧装饰器清零），buffer / AS / DI 灯 buffer 入图 + 资源期望账本；Lua 对象 builder 前端 + apigen 生成绑定/词表/契约 stub，水面生产 plan 已用 Lua 编写；运行期图编辑服务（S5）与参数面可用
- **C++20 modules** 全代码库：内核四层（kdxbase / kdxgfx / kdxscene / kdxframe）+ 游戏领域层（kdxgame）+ 编辑器层（kdxeditor）+ 核心运行时组合根（app）；依赖方向、越层 import 与内核不链 wx/ImGui 可机器验证
- **Slang** 着色器语言 + 构建期反射管线：C++ ↔ shader 布局事实由生成物单一来源承载；Lua FFI / 图 plan 绑定与 stub 由工具生成并逐字节对账
- **编辑器与控制**：wx CellMap 编辑器（格子地图/地形与建筑摆放/拖动/三向箭头/资产组/撤销重做/保存），自包含 Lua doc（地形归 doc、规范化字节、原子写、FNV-1a 哈希判脏）由唯一引擎线程单向投影进核心运行时；支持多场景切换、每实体 Lua 脚本、实体转 Placement 与跟随相机；内置 `village_exterior` / `interior_ground` / `interior_upper` / `interior_walk` 演示配置。SDL3 唯一设备输入入口 + Lua 动作映射（键鼠/手柄）→ 类型化控制裁决器 / 模式栈 / 试玩门控；编辑器层 kdxeditor 依赖游戏领域层 kdxgame，渲染器内核不 import 编辑器层或游戏领域层
- **脚本与时间**：Lua 类型化 FFI 承载玩法控制器（村庄试玩、格子推箱规则）与物理演示，配置档统一走 lua_cpp；确定性时间层（`configs/sim.lua` 固定步/暂停/单步/倍速、`stepIndex`、`simHash`、每帧调度环）
- 测试与工具链：doctest 单测（无 GPU 无窗口毫秒级）、headless 冒烟/截图回归（逐位 raw 对拍、区域归因）、imgqa 量具（含动态 `motion-noise` 噪点与火点指标）与闭式解像素探针、样式/Doxygen/分层/依赖机器检查
- Linux / Windows 双平台，`just` 驱动

## 快速开始

```bash
just config      # CMake 配置（默认 clang + Release）
just build       # 增量编译
just run         # 运行
just wx-editor   # 打开 CellMap 编辑器（Linux；wxWidgets + GTK3 + Wayland 视口）
just reflect     # 改 shader 契约/schema/模板后重生成反射产物
just test        # 单测（不需要 GPU/窗口）
just gates       # 六步门禁：build → test → tools-check → checks --strict → rtgi-gate-on → velocity-check（后两步需真设备）
```

前置：支持 modules 的 clang、CMake + Ninja、Vulkan loader、vcpkg（依赖）、Slang 工具链；wx 编辑器另需 wxWidgets、GTK3 与 Wayland 客户端（当前仅 Linux）。细节见 [`docs/构建.md`](docs/构建.md)。

## 已知平台问题 / Known Platform Issues

- **gfx1151（Radeon 8060S / Strix Halo）— mesh shader MDI GPU hang: fixed upstream.**
  Mesa issue #16670（`vkCmdDrawMeshTasksIndirectMultiEXT` × 真取数 mesh shader 在
  RADV 上概率性 GPU 挂死）已结案：修复 MR !46471 已合入 Mesa main，issue 已关闭；
  预期回移植到 Mesa 26.2.9 / 26.3.2（大概率，以发行版实际为准）。上游已在 main 与
  26.2.5 回移植构建上验证 0/14（含本复现工作负载）。本机独立复现器已随结案删除
  （取证与归因原文只在 git 历史：`git:docs/债140_跨驱动与上游取证.md` §35）。修复版驱动到达前，引擎对
  该 PCI 的自动绕过仍保留：`meshlet.mdi_shadow_direct = "auto"`
  （直派模拟，输出与 MDI 版逐位一致）。

- **gfx1151 (Radeon 8060S / Strix Halo) — mesh-shader MDI GPU hang: fixed upstream.**
  Mesa issue #16670 is closed: fix MR !46471 has merged into Mesa main, with
  backports expected in 26.2.9 / 26.3.2 (likely, subject to release).
  The standalone reproducer was removed after closure (evidence and attribution
  live only in git history: `git:docs/债140_跨驱动与上游取证.md` §35). Until fixed drivers ship, the auto
  workaround for this PCI id stays: `meshlet.mdi_shadow_direct = "auto"`
  (direct-dispatch emulation, bit-identical output).

## 仓库结构

> 目录级职责与架构图 → `docs/架构.md`。

| 目录 | 内容 |
|---|---|
| `kdx/` | 核心运行时组合根（`app/`）、内核四层（`base/` `gfx/` `scene/` `frame/`）、游戏领域层（`game/mesh_editor/`）与编辑器层（`game/editor/`）、着色器、反射生成物、内置 Lua 数据（`data/{presets,plans,scripts}/`） |
| `tools/` | 构建/反射/检查工具、imgqa 量具、QA 与测量工具链、Lua stub 生成 |
| `tests/` | doctest 单测与设备原语 |
| `qa/` | 进程级集成（冻结配置目录 + 追加式台账） |
| `configs/` | 出厂 Lua 配置档、输入动作映射与 `scenes/` 场景档 |
| `assets/` | 运行时资产（glb/环境/音频）与 `*.kdx.lua` sidecar |
| `plugins/` | 可选动态库插件（如音频后端） |
| `docs/` | 架构图、设计、技术概念、还债台账与调试取证 |
| `third_party/` | vendor 组件（各自原许可证） |

## 许可证

GPL-3.0（见 `LICENSE`）；`third_party/` 下组件随各自原许可证。
