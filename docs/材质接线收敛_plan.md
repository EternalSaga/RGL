# 材质接线收敛（configs/material_wiring.lua 单一真相源）

> 本文只写**现行契约与判据**。刀次过程日志、逐刀读数、逐次截图锚留在 git 历史
> （`git log --follow -- docs/材质接线收敛_plan.md`）。

## 1 一句话

「数值渲染模式 × 渲染族 → 管线规格 → SPV」是**数据**，住在 `configs/material_wiring.lua`；
把它读进来、校验、按枚举查表、按族护栏回落，是**逻辑**，住在 C++。当前数据档 =
**16 规格 / 14 路由**（通用 deferred 1 + 程序化图案 13 + 透明 2）。

## 2 分层（代码位置就是契约）

| 层 | 位置 | 承重职责 |
|---|---|---|
| 数据档 | `configs/material_wiring.lua` | `fallback`（两族回落）/ `specs`（名 → mesh + frag）/ `routes`（`mode` × `family` → spec）。`mode` 写 canonical 显示名，装载边界一次转 `RenderMode` |
| 装载器（kdxbase，无设备） | `kdx/base/config/material_wiring.cppm` / `_impl.cppm` | schema 强校验 + **文本层重复键守卫** + `resolveSpecName` + `syntheticStyleLua` + `dumpWiring` |
| 装配覆盖 | `kdx/base/config/scene_config_styles.cppm::overlayMaterialWiring` | `loadSceneConfig` 解析后读 **scene.lua 同目录**的 `material_wiring.lua`，整段替换 pipelines / 两张模式表；缺档 = no-op |
| 查询 | `kdx/base/config/scene_config_impl.cppm::resolvePipelineSpecName` | 族判据 → 按数值枚举查表 → 缺格回落该族 fallback |
| 模式通道 | `kdx/base/config/render_mode.cppm` | 19 值 `RenderMode`；唯一显示名映射；派生 `MaterialClass` / `SurfaceModel` |
| 类别（shader 侧） | `kdx/shaders/material_class.slang` + `ObjectDraw.materialClass` | 逐物体运行时类别 + 具名谓词；`deferred_geometry` 写 `emissive.a`，`light` / `transparent` 读 |

数据档另有**两份逐字节副本**：`qa/configs/{bistro_out,bistro_inner}/material_wiring.lua`。
它们是手工副本，没有机器对账（§6 第一条）。

## 3 三条裁决（成立，且已被代码固化）

1. **数据进 Lua，逻辑留 C++**：「blend 永不查 deferred 族」「缺格回落哪一格」是逻辑，住在
   `resolvePipelineSpecName` 的查序里，结构上不可能绕过。搬进数据档就退化成注释。
2. **强检查用运行时 schema，不靠"编不过"**：接线是高频行为（同一建模材质换 SPV 看效果），
   编译期表长护栏税在每次改动上。坏档 = `unexpected(ConfigLoadFailed)` + 点名「第 N 条 + 键名」
   + 拒启动，**不静默回落默认值**。
3. **shader 是纯计算通路**：类别走逐物体 `od.materialClass`，不烘进 SPV（同一份源码覆盖全部类别）。
   唯一例外 = 透明 unlit：它的早退在 4 处屏幕偏导算子之前，跨 draw 的 2×2 quad 里「部分 lane 提前
   return + 其余求偏导」是未定义行为（同 `light.frag` 天空/几何混 quad 的既有事故），所以留独立
   `TransparentUnlit` 特化（`kdx_shader_specialize`，不是 `#define` wrapper）。

## 4 查表契约

- **模式的来源优先级**（在下面两条之前）：资产 sidecar 的显式数值 `render_mode` 最高；没写才按
  glTF **物理事实**回落——`KHR_materials_unlit` → `UnlitEmissive`、`transmission > 0` →
  `TransmissivePbr`、否则 `OpaquePbr`（唯一解析点 `kdx/base/config/render_mode.cppm::resolveRenderMode`）。
  🔴 **物理事实只决定"模式"，不决定"接线内容"**：模式 → 规格这一步只查本节的表，没有自动推导，
  也不读贴图内容（baseColor/roughness/metallic 与本案无关）。
- **族判据先于模式查表**：`blend || transmission > 0` → 透明族，**永不**查 deferred 表。
  5-MRT `deferred_geometry*` 条目画进单附件 pass 是"编译得过、VVL 才炸"的形态；把族判据放在
  查表之前，这条就不可能被"忘了加一条检查"绕过。
- **查表按 `RenderMode` 数值**；不读材质名 / style / `surface_model` 字符串，没有 pattern 兜底
  （源码树护栏见 §5）。`style` 只剩显示标签。
- `OpaquePbr` 不上 routes —— 它就是两族 fallback 本身。
- 透明族只有 `unlit_emissive → transparent_unlit` 一格：veg/lamp 靠运行时 class 并入 base
  `transparent`；玻璃/酒/水/冰等 style 只是标签（默认 `OpaquePbr`，缺格回落等同行为逐位不变）。
- `proc_*`：资产 sidecar `render_mode = proc_*` → deferred 族图案特化 SPV。图案**参数**
  （颜色/粗糙度/金属度）不在接线里，走 `kdx/data/presets/procedural_presets.lua`（懒加载；
  图案硬约束与四处注册同步 → skill `kdx-procedural-texture`）。
- 两族**不再要求同数成对**：deferred 无 style 维度，透明只剩 unlit 一格；这条旧校验已作废。

## 5 判据

| 判据 | 位置 | 阳性锚点 |
|---|---|---|
| 装载器 12 条变异 | `tests/test_material_wiring.cppm` | 文件头逐条列出「变异 → 哪条用例红」（未知键、必填键、重名、族、spec 对账、mode 值域、文本层折叠键 …） |
| 覆盖 / 缺档回落 / 坏档拒启动 | `tests/test_scene_config.cppm`「material wiring 刀2」 | 有档 = 数据档 2 条；删档 = 默认 3 条；坏档 = unexpected |
| 源码树护栏 | `tests/test_render_mode.cppm`「渲染/资产装载代码禁止按材质名/风格字符串/surface_model 匹配」 | 全模块禁用词扫描 + 显示名映射白名单（只有 4 个边界文件允许 `renderModeName`） |
| dump 金标准 | `imgqa wiring` | 数据档自洽 + SPV 存在性；坏档 / 缺 SPV → rc=3；同命令两次逐字节相同 |

历史逐位锚（`tools/smoke.py shot --start-frame 64`）只用于证明各刀**零行为变化**，不是现行基线。

## 6 失效条件与已知盲区

- **副本漂移**：`qa/configs/{bistro_out,bistro_inner}/material_wiring.lua` 是手工副本，改工厂档
  必须同步；漂了不会报错，那两个进程级验收只是静默继续用旧接线。
- **覆盖是替换不是合并**：同目录有接线档时，scene.lua 里自己写的 `pipelines` /
  `deferred_styles` / `transparent_styles` 会被整段清掉。
- **无接线档 = C++ 默认 3 条**（`deferred_geometry` + `transparent` + `transparent_unlit`）。
  这是刻意的逐位不变边界：30 份 qa 配置里只有 bistro_out / bistro_inner 带接线档，其余走默认。
- `imgqa wiring` 只证明「数据档自洽 + SPV 都在」，**不**证明引擎真按它接线。工厂侧由覆盖日志
  （`material wiring: … 生效（N specs / M routes）`）+ 截图锚证明。
- **出厂场景 0 个 BLEND 图元** ⟹ 透明段没有像素覆盖（债-134）；透明接线的正确性目前只有单测
  + 单臂场景（`qa/configs/blend_lit` 等）。
- 类别语义的消费者分散在 `deferred_geometry` / `light` / `transparent` 三处：新增类别时三处与
  `materialClassOf` 必须同批改（穷尽 switch 保证漏一处编不过）。

## 7 历史结论（只留"为什么是现在这样"）

- 类别曾按编译期宏烘进 wrapper SPV；现为 deferred 1 份 + 透明 2 份（base / unlit）+ 13 份图案。
  `ObjectDraw` 尾追加 `MaterialClass`（stride 48 → 52），既有字段偏移 0/4/8/16/32 一个不动。
- 类别**不**做成"每类一份 SPV"：运行时 enum 谓词编译成整数比较、零开销，分支只看
  `od.materialClass`。`-specialize` 只留给必须让死码真的不存在、或图案数学本身不同实现体的场合
  （unlit、`proc_*`）。
- 反射管线新增 enum 支持（`typeToCppType` 的 `case Enum`、schema `enums`、模板生成
  `enum class`）——C++ 与 shader 共用同一份 case 值，不裸写魔数。
