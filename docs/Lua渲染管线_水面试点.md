# Lua 渲染管线：水面试点 v0

> 状态：**提议（2026-12-09），未开工。** 目的不是先造 Lua 框架，而是用“水面”这个
> 游戏风格特性当第一个真实消费者，验证三件事：
> ① Lua plan 能把新特性接进图；② Slang 反射能把 UBO 参数安全暴露给 Lua/编辑器；
> ③ 加/调特性不需要改引擎内核。
> 上位约束与实验阶梯 → `docs/Lua渲染图_提议.md` §12/§13。

## 0. 非目标（先写死）

- **不生成 shader**：water 着色器（计划名 water.slang） 是唯一真相源；Lua/编辑器不产 shader 文本、entry、
  binding 或 permutation。
- 不碰 Vulkan 句柄、资源生命周期、命令录制；Lua 只产 plan/参数。
- 不做通用节点图/材质图；v0 只做一条水的特性。
- 不先做平面反射/SSR/交互泡沫；先把“plan + 反射参数 + 编辑器”闭环跑通。
- 不为水面改 `render_graph.cppm` 主接口；只走 catalog + plan + 节点体注册。

## 1. 分层

```text
water.slang（Slang source of truth）
   │ just reflect
   ├─ C++ water_types_generated / push/UBO 契约
   └─ Lua 参数 schema / typed setter（同一份反射 manifest）

planWater（C++ 或 Lua plan）
   │ RgEditOp：插 pass + 附件 + 消费者边
   ▼
applyFeaturePlan → compileRenderGraph → 执行器
   ▲
编辑器：开关 + 调反射参数 + trial/commit；不生成 shader
```

- 图拓扑：`planWater` 只发 `RgEditOp`。
- 参数：water 着色器（计划名 water.slang） 的 UBO struct 走现有反射，生成 C++/Lua 两侧；Lua 写 CPU 侧 shadow，
  C++ 批量上传。
- 节点体：C++ 模块（或既有 fullscreen 节点体模板）录制 `water` pass；Lua 不录命令。

## 2. 水面 v0 的渲染范围

先做**全屏/屏幕空间风格水**，不依赖新的场景几何：

- 输入：depth（重建世界位置/水面高度）、scene color（折射/吸收的源）、可选 normal。
- 输出：`water_out`；plan 把 tonemap 的色输入 redirect 到 `water_out`，或让 water pass
  直接写一个中间附件再让 tonemap 读。
- 效果：水位平面、两层程序化法线（波速/波幅）、Fresnel、深度吸收、折射偏移、简单的
  浅/深水色；泡沫先不做或用简单深度阈值。
- 为什么先全屏：不需要新的 mesh/场景摆放/透明排序，能把复杂度集中在 plan + 参数 +
  编辑器闭环；如果 v0 效果好，再讨论 mesh 水面/平面反射。

## 3. 参数块（反射驱动）

water 着色器（计划名 water.slang） 里定义一个 UBO（名字暂定 `WaterParams`）：

| 字段 | 类型 | 含义 |
|---|---|---|
| `waterLevel` | float | 世界空间水位 |
| `waveScale` / `waveSpeed` | float | 程序化法线尺度/速度 |
| `normalStrength` | float | 法线扰动强度 |
| `absorption` | float3 | 水体吸收系数 |
| `refraction` | float | 屏幕空间折射强度 |
| `shallowColor` / `deepColor` | float3 | 风格色 |
| `foamDepth` / `foamStrength` | float | 泡沫（可选） |

- 字段/offset/stride 只来自 `just reflect`；Lua 侧生成 typed setter，不手抄偏移。
- Lua 写 CPU shadow；C++ 每帧一次上传（不逐像素/逐实体跨界）。
- 参数 schema 进 `just lua-stub-check`；改字段不改 stub 必须红。

## 4. 图接线

- catalog：`water` feature，`providesPasses = {"water"}`，`providesAttachments = {"water_out"}`；
  前置/次序按实际依赖写 `after/before`，不手写安装顺序。
- plan：`planWater` 检查 depth/色消费者锚点；发
  `appendAttachment(water_out)` + `insertPassBefore(tonemap)` + `redirectInput` 或
  `appendInput`；拒绝码用 `missingAnchor` / `missingRole`。
- pass：全屏 `drawLight` 或 compute 二选一；先按现有 fullscreen 节点体模板选一个，
  不新造 pass kind。
- 如果 water 需要多 pass（法线/反射/合成），再拆 plan 里的 op，不要一开始造第二套图。

## 5. 编辑器

- 加 `water` 开关 + 参数面板（反射 schema 自动生成字段列表）。
- 走 `RgGraphEditorService` 的 `trial` / `commit`；帧边界安全点应用，不在录制中改图。
- 改 shader 仍走 SPV/pipeline reload；编辑器不假装热重载。
- 编辑器不持有 Vulkan 资源，不写第二份参数 offset。

## 6. 里程碑

| 步 | 做什么 | 判据 |
|---|---|---|
| W0 | 只做 `WaterParams` 反射 + Lua typed setter，C++ 侧一个空 UBO 上传 | offset/stride 与 C++ 生成物逐字段一致；`lua-stub-check` 绿 |
| W1 | water 着色器（计划名 water.slang） + 全屏 water pass 的图接线（先固定参数） | `just reflect`；图可编译；默认 smoke errors=0 |
| W2 | planWater + catalog 登记；参数从 Lua/config 注入 | plan vs golden；开/关 A→B→A；截图 |
| W3 | 编辑器参数面板 + trial/commit | 改参数不重编内核；trial 拒绝不改图；截图差分符合预期 |
| W4 | 视觉迭代（泡沫/平面反射/交互） | 单独任务书；不阻塞 v0 |

## 7. 验收 / 门禁

- `just reflect` + 提交生成物；`just lua-stub-check`；`just test`；`just checks --strict`。
- 默认档 smoke + `--config-base` 水档 smoke，errors=0；至少一张水档截图。
- 图和像素判据分开：图形态用 plan golden；画面对比用截图统计，不用“看起来像水”。
- 没有读数不宣称“Lua 更快/更灵活”；先证明闭环。

## 8. 开放问题（开工前拍板）

1. v0 用全屏 `drawLight` 还是 compute？先按现有 fullscreen 模板选，避免新 pass kind。
2. 水位是常量还是从场景/编辑器拾取？v0 允许常量 + 参数面板，后续再接场景。
3. 水面颜色/吸收用哪套色彩空间？跟现有 tonemap 前的线性 HDR 口径对齐。
4. 参数块放 UBO 还是 push constant？按现有 bindless 规则，场景级参数进 descriptor heap，
   不新增 push 大块。
5. 节点体住哪个模块：`rlgfx` 还是新建 `water` 模块？先按“不扩内核主接口”选最小宿主。
6. v0 要不要进 catalog 的默认图？建议默认关，只有水档/编辑器显式开，保证出厂逐位不变。
