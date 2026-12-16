# RGL

现代 Vulkan 渲染与游戏引擎探索项目。渲染内核、渲染图、编辑器与控制入口已各自收敛为单一路线：渲染侧以延迟管线 + mesh shader + GPU 剔除/间接绘制 + 硬件光追 ReSTIR 实时全局光照为主；渲染图特性层全部迁到 plan/ops，Lua 类型化 plan 前端落地；编辑器（专属 wx CellMap 编辑器，经进程内类型化协议/快照通道驱动无状态内核）与脚本边界（Lua 承载配置档、玩法/物理控制器与渲染图 plan）继续塑造内核接口。目标仍是**最小游戏引擎内核 + 插拔模块**（渲染内核、物理插拔、脚本插拔）。

探索项目：API 会变，不承诺稳定。`docs/` 下的设计与取证文档是项目的一部分。

## 技术要点

- **Mesh shader 管线**（task/mesh）为主路径，全程 **ShaderObject + DescriptorHeap + DynamicState**（不使用旧的描述符集/管线布局模型）
- MDI（multi-draw indirect）、DGC（device generated commands，三路：NVIDIA execute / RADV 静态 execute / CPU 读回重放）、GPU 剔除（meshlet cull）、级联阴影（含 PCSS / EVSSM / IZB）
- 实时光照与动画：硬件光追 ReSTIR 全局光照（ReSTIR GI 生产段）与 ReSTIR 直接光（DI，时域/空域复用），自研时域/à-trous 降噪尾；骨骼动画（CPU 采样 → GPU 蒙皮）、previous TLAS 与逐物体/蒙皮运动矢量；离线参考路径追踪器作画质对照；vendor FSR 3.1.4
- **渲染图**：特性层全量 plan/ops 化（旧装饰器清零），buffer / AS / DI 灯 buffer 入图 + 资源期望账本；Lua 对象 builder 前端 + apigen 生成绑定/词表/契约 stub，水面生产 plan 已用 Lua 编写；运行期图编辑服务（S5）与参数面可用
- **C++20 modules** 全代码库：内核四层（rlbase / rlgfx / rlscene / rlframe）+ 游戏领域层（rlgame）+ 编辑器层（rleditor）+ 入口装配（app）；依赖方向、越层 import 与内核不链 wx/ImGui 可机器验证
- **Slang** 着色器语言 + 构建期反射管线：C++ ↔ shader 布局事实由生成物单一来源承载；Lua FFI / 图 plan 绑定与 stub 由工具生成并逐字节对账
- **编辑器与控制**：wx CellMap 编辑器（格子地图/地形与建筑摆放/拖动/三向箭头/资产组/撤销重做/保存），自包含 Lua doc（地形归 doc、规范化字节、原子写、FNV-1a 哈希判脏）单向投影进无状态内核；SDL3 唯一设备输入入口 + Lua 动作映射（键鼠/手柄、跟随相机）→ 类型化控制裁决器 / 模式栈 / 试玩门控；编辑器层 rleditor 与游戏领域层 rlgame 分离
- **脚本与时间**：Lua 类型化 FFI 承载玩法控制器（村庄试玩、格子推箱规则）与物理演示，配置档统一走 lua_cpp；确定性时间层（`configs/sim.lua` 固定步/暂停/单步/倍速、`stepIndex`、`simHash`、每帧调度环）
- 测试与工具链：doctest 单测（无 GPU 无窗口毫秒级）、headless 冒烟/截图回归（逐位 raw 对拍、SSIM、区域归因）、imgqa 量具与闭式解像素探针、样式/Doxygen/分层/依赖机器检查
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

前置：支持 modules 的 clang、CMake + Ninja、Vulkan loader、vcpkg（依赖）、Slang 工具链；wx 编辑器另需 wxWidgets、GTK3 与 Wayland 客户端（当前仅 Linux）。细节见 `docs/构建.md` 与 `.opencode/skills/rgl-build/SKILL.md`。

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
| `rgl/` | 引擎核心（C++20 modules）、Slang 着色器、游戏领域层（rlgame）与编辑器层（rleditor） |
| `tools/` | 构建/反射/检查工具、imgqa 量具、QA 与测量工具链 |
| `tests/` | doctest 单测与设备原语 |
| `qa/` | 进程级集成（冻结配置 + 追加式台账） |
| `configs/` | 出厂 Lua 配置档与输入动作映射 |
| `assets/` | 运行时资产与 sidecar 元数据 |
| `docs/` | 设计、技术概念、还债台账与调试取证 |
| `third_party/` | vendor 组件（各自原许可证） |

## 许可证

GPL-3.0（见 `LICENSE`）；`third_party/` 下组件随各自原许可证。
