# 材质接线收敛（configs/material_wiring.lua 单一真相源）

> **状态**：`现行`（2026-11-21 立，活文档：每刀落地就地更新状态与读数）
> 问题：材质 → shader 变体 → 渲染路径的接线数据散在 C++ 默认集（`scene_config_impl`）、
> `configs/scene.lua`、imgqa 合成 profile 硬编码三处，加一类材质/换一个 shader 改哪几格
> 只靠人记。本计划把它收敛到一份 Lua 数据档 + 共享装载器，并保留编译期强检查的等价物。

## 裁决（用户 2026-11-21 拍板）

- **数据进 Lua，逻辑留 C++**：`blend 永不查 deferred 族`、缺格回落到哪，是**逻辑**，留在
  `scene_config::resolvePipelineSpecName` 的查序里（结构上不可能绕过）。搬进数据档就退化成注释。
- **强检查用运行时 schema，不靠"编不过"**：接线是高频行为（同一建模材质换 shader 看效果），
  编译期表长护栏税在每次改动上；运行时强校验 + 拒启动等价且免重编译。
- **shader 是纯计算通路**：`MATERIAL_CLASS` 这类语义不该编译期烘进 8 个 SPV（后续刀）。

## 刀 1（2026-11-21，本刀已落地）

**目标**：建唯一数据档 + 共享装载器 + dump 金标准，**不动渲染行为**。

| 产物 | 文件 |
|---|---|
| 唯一数据档 | `configs/material_wiring.lua`（fallback / specs×8 / routes×6 / patterns） |
| rlbase 装载器 | `rgl/base/material_wiring.cppm` 与 `rgl/base/material_wiring_impl.cppm` — schema 强校验 + `resolveSpecName` + `syntheticStyleLua` + `dumpWiring` |
| dump 面 | `imgqa wiring`（`tools/imgqa/wiring.cpp`）——逐字节、起引擎无关、SPV 存在性检查 |
| 单测 | `tests/test_material_wiring.cppm`（11 种坏形态各拒 + 合成段同源 + dump 确定性） |
| imgqa 去硬编码 | `engine_profile.cpp` 合成 profile 的 styles 段改从数据档派生（原表已退役） |

**强校验清单**（坏档 = `unexpected(ConfigLoadFailed)` 点名「第 N 条 + 键名」，拒启动）：
未知顶层/条目键 · 必填键缺/非串/空串 · spec 名重 · route 指向不存在的 spec · 非法族、
点名合法值 · route 的 style×family 重 · 两族不同数 · 两族不逐 style 成对。

**验收读数**（本机 RADV STRIX_HALO / d904d5c7）：
- `just build` / `just test`（1346 用例全绿）/ `just tools-check` / `just checks --strict`：全绿。
- `imgqa wiring` 两次运行逐字节相同（`diff -u` 空），16 条 SPV 路径全 OK，RESULT=OK。
- 基线 dump 存 `/tmp/opencode/wiring_run1.txt`；搬迁前后以它为金标准 diff。

**本刀不改**：引擎侧默认集与 `configs/scene.lua` 的四段仍在（刀 2 切）；`MATERIAL_CLASS`
wrapper 族不动。**不是半吊子的证据**：dump 面 + 装载器 + 数据档三者已同源，imgqa 合成
profile 已从数据档派生，渲染行为零变化由工厂档 headless 截图逐位锚证明（详见 §刀 2.1）。

## 刀 2（2026-11-21，部分落地：2.1 已做，2.2/2.3 待做）

**2.1 已落地：工厂档从数据档覆盖，逐位不变。**
- `loadSceneConfig` 在 parse* 之后从 scene.lua **同目录**的 `material_wiring.lua` 覆盖
  pipelines / 两族风格表 / pattern（`overlayMaterialWiring`）。**缺接线档 = no-op**，所以
  `defaultSceneConfig()`（纯函数，15+ 单测钉死）和 qa 合成档（自带 scene.lua、无接线档）
  逐位不变；只有工厂 `configs/` 那份旁边有接线档，故工厂真相收敛到数据档。
- `configs/scene.lua` 删掉 pipelines / deferred_styles / transparent_styles 三段（留指针注释）。
- 单测新增「有同目录接线档则覆盖四段 / 无则回落默认 / 坏档拒启动」三条（`test_scene_config.cppm`）。
- 验收：工厂档 headless 截图 sha256 `2391da2be1c796c54c…` 前后逐位同；`material wiring: … 生效
  （8 specs / 6 routes / 0 patterns）` 日志行证明确实走了覆盖（不是靠 C++ 回落蒙对）；
  qa 档（`qa/configs/di_point`）无覆盖日志、保留自己的表。`just test` 1347 用例全绿。

**2.2 已落地：删掉 `kMeshFragSpecs` 硬编码回落表。** 它是那 9 条规格的第三份副本（另两份 =
数据档 + `defaultSceneConfig()`）。删除前先让所有路径都能从 `cfg.pipelines` 拿到全 9 条：
工厂档已由 overlay 覆盖；4 份 qa 冻结档（`di_point` / `rtgi_night` / `gi_ab` / `gi_gt_bistro`）
删掉自己的 4 条 pipelines + 3+3 styles 段（值与 `defaultSceneConfig()` 逐字相同），回落默认
9 条；合成/测试路径本就用 `defaultSceneConfig()`。之后 `findSpecBase` 里的
`std::array<PipelineSpec,8> kMeshFragSpecs` 整段删除，留指针注释。
两族同数同形的校验现在在装载器（文本+schema 双闸），不再靠编译期表长。
验收：工厂出厂锚 `649ede97…` 与 qa 档 `23432704…` 均**改动前后逐位相同**（pinned start_frame=64，
且临时还原 kMeshFragSpecs+qa 四段后同命令重拍确认）。

## 刀 3（2026-11-21，独立 worktree 进行中）：去 `MATERIAL_CLASS` 编译期宏

文本层重复键守卫已落地（刀 2 同批，抓 Lua 折叠同名键）。本刀把材质类别 0/1/2/3 从编译期宏
（烘进 8 个 SPV）改成**逐物体运行时数据**，wrapper 文件全删——回应"shader 写成十年前 GLSL"
的诉求：shader 回归纯计算通路，语义住在建模材质侧。

**定案形态（用户 2026-11-21 拍板：语义明确优先，动反射管线是好事不是成本）**。推翻两版旧案：
① `docs/archive/phase8_plan.md` §11 "ObjectDraw stride 48 不动、零 heap 契约"——那次是"类别只靠
map 就够"，这次类别要**所有人读**，不变性来自 class=Pbr ⟹ 三谓词全 false，不是靠没人读；
② 上一版调研"float 魔数 + uint 存储够用、enum 进契约不值"——用户否决：**要的就是用 Slang
类型系统（enum + 具名谓词）把语义说明白**，死磕 `>0.5/<1.5` 魔数是十年前 GLSL 写法。

**实测确立的技术事实**（本刀探针，`/tmp/opencode/refl_probe2.cpp` + slangc 2026.16）：
- Slang enum 字段在 C API 反射里 `getKind()==SLANG_TYPE_KIND_ENUM(20)`、`getScalarType()==NONE`、
  **`getName()=="MaterialClass"`**——类型名拿得到，能生成真正的 C++ `enum class`，两侧类型安全。
- enum 默认 tag = int（4B，scalar layout 下与 float/uint 同尺寸同对齐）⟹ ObjectDraw 尾追加
  `MaterialClass materialClass` → stride 48→**52**，既有字段偏移 0/4/8/16/32 一个不动。
- enum 可用 `static const uint` 作初始化器（编译实测通过）⟹ 借 schema constants + 反射面 3
  把 case 值与 shader 侧常量对账（不裸写魔数）。
- Slang enum extension 可挂具名谓词（`isVegetation()/isLight()/isUnlit()/forcesDielectric()`），
  消除全部开区间判据；SPIR-V 侧 enum 降级成整数，运行时零开销。

**反射管线要加 enum 支持**（四处，用户明确支持）——这是"地基加强"不是绕路：
`tools/slang_reflect.cppm::typeToCppType` 加 `case Enum: return getName()`；`schema_loader.cppm::
vertexAttrCppType` + `checks/config.py` 的 `REFLECTION_SCHEMA_TO_CPP_TYPE` 认识 enum 名；
`tools/templates/types_cppm.inja` + generator 从 schema 的 enum 声明生成 `enum class`。

分刀，每刀独立验收（出厂锚 `649ede97…` pinned start_frame=64 逐位不变）。**A / A′ / B 已落地并逐刀提交**（A=287e1d31 / A′=0ebd03ea / B=本刀；commit 号以实际为准）：C / D 待做。Status 表：
  - **A（类型+容量，零行为变化）**：新建 `rgl/shaders/material_class.slang`（enum MaterialClass +
    具名谓词 extension + `static const uint kMaterialClass*` case 锚点）；`ObjectDraw` 尾追加
    `MaterialClass materialClass`（·slang 字段 + schema 的 enum 声明，反射工具四处加 enum 分支 →
    `just reflect` 生成 C++ `enum class`）；scene_data 偏移字面量 + CPU 写端（`MaterialAsset.
    materialClass` + `render_list_impl` 写，值来自风格键派生的纯函数）+ 哨兵/测试镜像。
    shader 着色逻辑一字不改 ⟹ 构造性逐位不变。
  - **A′（消魔数，仍 8 SPV）**：`pbr.slang` 的 `bool isVeg` 形参 → `MaterialClass mc`；
    `light.frag.slang` / `transparent.frag.slang` 的开区间判据 → `mc.isVegetation()/isLight()/
    isUnlit()/forcesDielectric()`。`MATERIAL_CLASS` 宏与 `>0.5/<1.5` 归零，每处判断有名字。
    class=Pbr 路径算术逐 bit 不动，重拍锚确认。
  - **B（不透明 4→1，✅ 已落地）**：`deferred_geometry.frag` 从 `od.materialClass` 读类别写 emissive.a；
    删 3 个 wrapper + CMake 3 条；data 档 deferred specs 4→1（5 specs）、deferred routes 清空（仅透明 3
    条）；`defaultSceneConfig` 9→6、deferred 风格表空；装载器 `checkPaired` 作废（两族不再成对）。
    验收：出厂锚 `649ede97…` 逐位不变，且 sidecar 22 条 light/vegetation 登记在默认机位可见 ⟹
    class≠Pbr 的像素同图逐位一致证明运行时 class 路由正确；`just test` 1352 全绿。
  - **C（透明 4→2，保守，✅ 已落地）**：`transparent.frag` 的 veg/lamp 改运行时 `od.materialClass`；
    unlit **留单独 SPV**（`RGL_TRANSPARENT_UNLIT` 编译期 `#if` 折叠早退，把后面的 orm/normal Sample
    + normalFiltering 的 ddx/ddy + emissive Sample 变成死码——否则跨 draw 的 quad 有"部分 lane
    return + 其余求偏导"的未定义行为，同 light.frag 天空/几何混 quad 的既有事故）。删
    transparent_{vegetation,light} wrapper + CMake；data 档透明 specs 4→2（3 specs）、routes 3→1；
    defaultSceneConfig 6→4、透明风格表 3→1。验收：出厂锚 `649ede97…` 逐位不变（出厂 0 BLEND，
    unlit SPV 1.9KB vs base 53KB 证明确实无光照代码）；`just test` 1352 全绿。
    ⚠ 出厂图 0 BLEND ⟹ 透明段改动无像素覆盖；透明 A/B 真判据需带 BLEND 资产的测试场景（债-134 弱判据边界）。
  - **D（路由收尾，实质已由 B/C 完成，剩余为可选清理）**：routes 已简化到只剩 unlit 一格（风格维度
    从两族退到无）、checkPaired 已作废、defaultSceneConfig 9→4（当时的 cube + deferred + transparent +
    unlit；cube 那条后随内建几何子系统删除，现为 3 条）。`resolvePipelineSpecName` 的风格查表现在近乎空（deferred 空表恒回落、透明仅 unlit 一
    格），仍是可用扩展点，**不再削**——再删只剩几行字符串逻辑，却要重跑全部路由测试、有破坏逐位
    锚的风险，收益不抵风险（AGENTS「换路径信号」）。若将来要收，正解是把 class 派生改成消费
    resolvePipelineSpecName 的已解析风格（消除 classFromStyle 内的 pattern 字符串与配置层的第二来源），
    那要动 C1→C2 数据流，单独立项。
  - **不做**：Slang 泛型 `-specialize`（A′ 的运行时 enum 谓词已够；泛型收益是"一份源码+折叠分支"，
    成本是新 cmake 函数 + 先实测 `-specialize` 能否喂 enum case；运行时版逐位达标就可不做）。

**最终验收（A/A′/B/C 全部落地后）**：`just build` / `just test`（1352 全绿）/ `just tools-check` /
`just checks --strict` 全绿；出厂锚 `649ede97…` 连拍两次逐位命中。Spv 数 8→3（deferred 1 +
transparent base + unlit），6 个 `#define MATERIAL_CLASS` wrapper 文件全删，开区间魔数 `>0.5/<1.5`
在类别判断处归零，每处判断都是具名 enum 谓词。C++ 侧与 shader 侧共用反射生成的同一个
`MaterialClass` enum（case 值 schema 单一真相 + 反射面 3 对 shader 锚点）。

基线锚（本 worktree，改动前）：`649ede97…`（`tools/smoke.py shot --start-frame 64`）。

## 失败模式与失效条件

- 数据档读不到 / 坏 schema → 装载器抛，`imgqa wiring` rc=3，合成 profile 生成期抛，工厂
  `loadSceneConfig` 抛（拒绝在默认值上下判据）。**不会**静默拿 C++ 默认集当表用。
- ⚠ 覆盖只对"同目录有 material_wiring.lua"的 scene.lua 生效：qa 合成档 / 测试临时档没有这份
  档，仍走 C++ 默认集（`defaultSceneConfig`）。这是**刻意的逐位不变边界**，不是漏洞；代价是
  这些路径改接线仍需改 C++，且没有机器判据把它和数据档绑在一起（属 2.2 待做）。
- `imgqa wiring` 只 dump 数据档内容，不验证"引擎真按它接线"——工厂路径的接线正确性由
  「覆盖日志 + 截图逐位锚」证明，不是 `imgqa wiring` 本身。当前它证明的是"数据档自洽 +
  SPV 都在"。
