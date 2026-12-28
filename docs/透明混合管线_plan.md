# 透明混合管线（deferred 单路线下的 BLEND 落地）

## 0. 立项事实（2026-10-18 实测，不是推断）

删 forward 的副作用**不是**「透明排序质量下降」，是 **BLEND 图元整条不落地，且不出声**：

| 事实 | 位置 |
|---|---|
| 分桶与远→近稳定排序照旧在跑 | `render_list_impl.cppm`（`mat.alphaModeBlend ? transparent : opaque` + `stable_sort(distanceSq >)`） |
| 段边界字段照旧写 | `FrameDrawList::transparentStart` |
| 词表两档条目照旧在 | `pass_vocabulary.cppm`：`{"transparent", meshPass}` + `{"transparent", exact}` |
| **没有任何 pass 的 `drawSource = "transparent"`** | `render_graph_builtin.cppm::deferredRenderGraphDesc` 四段：geometry / light / ao / tonemap |
| ⟹ `segmentSpan("transparent", …)` 那段序列无人取用 | `frame_draw_list.cppm::segmentSpan` |

出厂场景看不出来的原因：`bistro_exterior` 的 alphaMode 分布 = 122 OPAQUE + 10 MASK + **0 BLEND**
（MASK 走 opaque 的 shader 内 discard）。而 `assets/grass_variations.glb`（4 primitive **全 BLEND**）
与 `assets/transparent.glb`（2 OPAQUE + 2 BLEND α=0.25）今天**一个像素都不出**。

## 1. 四枚裁决（2026-10-18 用户拍板）

1. **透明 pass 插在内建 deferred 图里**：`geometry → light → transparent → ao → tonemap`。
   不走「先写 `render_graph.lua` 自定义图试验」——刀②.2 §9-6 已实测自定义图起跑路通，试验不产出新信息；
   而内建图这一段就是最终形状。自定义图侧的可用性由词表条目 + `isKnownDrawSource` 天然保住。
   ⚠ **插在 `ao` 之前**这条不是审美：`ao` 把 `depth` 转成 ShaderReadOnly，透明段要 depth 做深度测试
   （只测不写），排在 ao 之后就得 SRO→DSAO→SRO 走两趟无谓转换；排在 ao 之前是
   `DSAO → DSAO → SRO` 一条链。装饰器链（taa / ao_apply / ssr / velocity）吃的是
   `swapchainColorConsumerIndex`（「写 swapchain 且 sampleRead 色附件」= tonemap），插透明段不影响它。
2. **着色核 = 抽 `shaders/pbr.slang` 共享模块**，`light.frag` 与透明 frag 同吃那一份。
   被删的 forward `model_pbr_ibl.frag` 与 `light.frag` 的关系历来是「两份实现 + 严格同源注释」
   （注释原话「逐式相同」），那正是本项目哲学第 1 条点名的形态。**先做逐位探针**（刀0）再谈别的：
   slang 对源码位置差异做 fp 重排是实测过的（2026-10-02 的 105401 像素漂移教训），
   探针判据 = `just regress ab` 逐位相同；**红了就停下来重拍，不许顺手重立基线**。
   已实测的技术前提：Slang **允许资源类型作函数参数**（`TextureCube` / `SamplerState` 传进去，
   调用方各自的 `[[vk::binding]]` 号原样保留，SPIR-V 反查确认）⟹ env 采样可以进共享模块，
   而 `light.frag`（binding 9/10）与透明 frag（binding 4/5，走 `env.slang`）不必共用绑定号。
   ⚠ **IZB 那块不搬**（`izbMask` 的 `ByteAddressBuffer` 声明 + `izbShadowFactor`）：R7 护栏对
   「新增 ByteAddressBuffer 声明」是 ERROR 级，搬家会去动那条基线；且它是 light pass 专属消费形态。
   共享模块收的是**已经算好的 shadowFactor 标量**，各调用方自己决定怎么得到它。
3. **类别变体 = 四支全做**（PBR / vegetation / light / unlit），机制照 `deferred_geometry` 那一族
   （本体 + 三个 wrapper 先 `#define MATERIAL_CLASS` 再 `#include`）。
   命名 = **transparent 族**（transparent.frag.slang 本体 + _vegetation / _light / _unlit 三个 wrapper），
   与 pass/state/段名 `transparent` 同名同义；**不叫 deferred_transparent 那种名字**——它是前向着色，
   名字里挂 deferred 会指错方向（"deferred_geometry" 那族的 deferred 指的是它写 G-buffer，本族不写）。
   🔴 **硬约束**（不是选择题）：透明 pass 只挂 `scene_hdr` 一张色附件，而 blend 图元只可能落在透明段
   ⟹ blend 图元的管线条目**必须**是单色附件的前向 frag。若某个 blend 材质被 `material_styles` /
   `deferred_styles` 连连接走 5-MRT 的 `deferred_geometry*`，那是「编译得过、VVL 才炸」的形态。
   堵法 = 风格→规格名派生里 blend 分支**排在** material_rules 连连看**之前**（顺序即护栏），
   且该派生函数从 `main`（不可单测：FILE_SET 只有可执行文件能 import）搬进 `scene_config`
   （kdxbase，`just test` 可测）——把「blend 永远拿不到 G-buffer 规格」写成断言。
   代价：`grass_variations`（材质名 `Foliage` 且全 BLEND）走的是**透明侧植被变体**，
   不是 opaque 那支——所以四支全做不是贪多，是让 blend 与类别两个维度**各自独立成立**。
   风格→透明规格名新增一张 `transparent_styles` 配置表（与 `deferred_styles` 对称，
   同一批风格键），而不是给规格名加命名约定——约定 = 靠字符串猜的第二个真相源。
4. **顺带两把小刀**（同批提交，各自独立可回退）：
   - **修 highlight 锚点**：`planHighlightDecoration` 用的是 `firstColorConsumerIndex`
     （「首个 sampleRead 色附件」，**不要求写 swapchain**）。deferred 图里第一个命中的是 `light`
     ——`gbuffer_albedo` 是 `offscreen`，`isColorAttachment` 判 true ⟹ 高亮被插到 `light` 之前、
     把边缘光 alpha 混合进 **albedo G-buffer**（还发生在光照之前）。
     修法 = 改吃与 taa / ao_apply / ssr / velocity 同一条共享判据 `swapchainColorConsumerIndex`。
     **为什么以前没红**：`tests/test_render_graph.cppm` 那四条 highlight 用例喂的全是合成图
     （`opaque` 写 `scene`、`tonemap` 采 `scene` = forward 形状），**真 deferred 图一次都没喂进这个装饰器**。
     ⚠ 历史记录：`planHighlightDecoration` / `applyHighlightPlan` / `graphDecoratedTooLate` 已随
     长程计划 §7 T9c（2026-12-08）删除，今天的语义 = `planDiagnosticsHighlight` +
     `compileFeatures` 派生的 `RgHighlightPlan`。
   - **加「有 BLEND 却无人消费」启动出声**：场景里有 blend 图元、而图里没有任何 pass 的
     `drawSource = "transparent"` ⟹ 启动 warn（自定义图漏写那一段就出声）。这条是本次静默丢能力的直接补票。

## 2. 为什么透明只能前向着色（负知识，带失效条件）

- **作用域**：本引擎的 G-buffer 形态（一像素一套 `gbuffer_*`）+ 需要多层混合。
- **论证**：deferred 的透明只能表达「每像素最近的那一层」——第二层没有地方存它的 albedo/normal/alpha。
  而透明这件事的可见价值恰恰在多层叠加（玻璃后面的玻璃、草叶叠草叶）。
- **仍然要做的部分**：单层 deferred 透明（写 G-buffer + 第二次 light pass 混合）在「只有一层」的资产上
  比前向便宜（光照面积小），本文**不**否决它，只是不在这一刀。
- **什么实验会推翻它**：若出现「blend 图元覆盖率高、且单层占绝对多数」的真实资产，
  且前向透明在 `just cpu` 上量出可感成本，就该重开这条对照。

## 3. 施工序（四刀，逐刀可验收）

| 刀 | 内容 | 验收 |
|---|---|---|
| **0** | 抽 `pbr.slang`，`light.frag` 改 import（**搬字不改式**） | `just regress ab` **逐位相同**；红了停 |
| **1** | 透明 frag 本体 + 四支类别变体 + CMake/spec 注册 + blend 优先路由 + 内建图 transparent 段 + selfCheck 断言 + 测试手术 | `just gates` 绿；`just smoke` 出厂图逐位不变（bistro 0 BLEND ⟹ 空 pass）；`transparent.glb` 出图 |
| **2** | 两把小刀（highlight 锚点 + BLEND 无人消费出声） | 各带正例 + 反向用例；highlight 用例改喂**真 deferred 图** |
| **3** | 排序正确性判据：造一个双层 unlit 透明的合成场景，期望像素写成闭式混合式 （**已落地**：合成场景 `blend_sort` + 常驻检查 `just imgqa blend-sort`，债-132 结案） | 变异对照：`stable_sort` 比较子 `>` → `<` **必须红**（实测已红，且只有 `blend-sort-order` 一条红，见 §5 刀3） |

## 4. 已知边界（第一版不做，逐条带触发条件）

| 边界 | 现状出处 | 触发重开的条件 |
|---|---|---|
| 透明不入 GPU culling 候选 | `render_list_impl.cppm`（`candidate = !mat.alphaModeBlend`）+ `main_scene.cppm` C3 同守卫 | 透明图元数量大到 CPU 逐条录制成为 `just cpu` 可见项 |
| 透明不是阴影投影体 | `collectShadowCasters` 排 blend | 需要「玻璃投影」这类语义时（物理上多半该半透，不是不投） |
| picking / object_id 不含透明 ⟹ **透明物体点不中、选中也高亮不出来**。这不是"调试工具有偏差"，是功能缺失：picking pass 的段名写死 `opaque`，克隆重放也只取 opaque 段 ⟹ blend 图元在该段里一条都没有，高亮对透明材质**静默零 draw** | `planDiagnosticsPicking` 的 `drawSource = "opaque"`（旧入口 `decoratePickingPass` 已随长程计划 §7 T8 退场） + `Renderer::replayClonedPass` 的 `segmentSpan("opaque", …)` | 任何人要点选/高亮一个透明物体（含 imgqa 可见集判据在带透明场景上归属错）。两条同一个修法：给透明段配一条克隆条目 + picking 的段名可选 |
| 透明面在**时域滤波下借的是背景的位移**：`taa.frag` 的重投影读 `depthTex`，而透明段不写深度 ⟹ 透明像素的历史按"它背后那面不透明墙"的深度与位移取。**静止玻璃 + 纯平移机位同样错**，不需要透明体自己动 | `taa.frag` 的 `depthTex.Load` 重投影 + `state_kit` 的 `transparentState.depthWrite = false`；`velocity.frag` 同源（也走深度重建） | 带 BLEND 资产开 `aa = taa`（出厂场景 0 BLEND ⟹ 从未观察到）。重开时**先测静止透明体 + 平移机位**的拖影量，别只测运动透明体——后者只是前者的特例 |
| 透明面对 SSR 是**两件事**，别并成一句：① 射线行进走深度图 ⟹ 透明面**既不产生也不遮挡反射**（射线穿过去）；② 命中点的颜色里已混进透明层（透明段排在 `light` 后、写同一张 `scene_hdr`）⟹ 反射颜色被污染。AO 与②同形：拿背后不透明面的 AO 乘透明像素 | `ssr_trace.frag` 的 `depthTex.Load`；段序见 §1-1 | 交付场景出现 BLEND 资产（今天 0 个）。①②修法不同，别一起还。②的现成抓手 = `scene_hdr` 的 alpha 通道：blend 的 alpha 方程是 `ONE/ZERO`（`applyDynamicState`）⟹ 它存的正是"最近那层透明的 alpha"，而 `ao_apply` 原样透传、`tonemap` 只取 `.rgb` ⟹ **一路传到屏幕没人吃** |
| 软阴影变体（PCSS / EVSSM / IZB）不覆盖透明 frag ⟹ 透明体只有 CSM 1-tap。**它只是"形态不同源"这一类里的一个实例**：刀0 抽 `pbr.slang` 只解决了**算式**重复，没解决**消费形态**重复（材质来源 = per-object 表 vs G-buffer、类别传递 = 编译期宏 vs `emissive.a` 通道、湿面调制不参与、阴影档数）⟹ 以后每给 `light.frag` 加一档，都要人**想起来**问"透明侧跟不跟"，而没有任何工具会问 | `softShadowVariantSpec` 只认 `light.frag*` 前缀；差异清单在 `transparent.frag.slang` 头注释（**是一份清单，不是一道检查**） | 交付开 PCSS/EVSSM 且场景有 BLEND 时重开。"想起来"这件事本身 → **债-136** |
| 透明 frag 的 `isLamp ? 0.25` 是**照抄现役延迟行为**，不是独立判断（该 0.25 本身口径存疑：它当年补偿的 pack 强度早在 2026-09-29 被归位成 1.0） | `transparent.frag.slang` 的 `isLamp` 分支 + `light.frag.slang` 同族项 | **债-131 裁决落地时**——两处必须一起改，只改一处 = 透明/不透明玻璃差 4 倍。⚠ "两处一起"目前**没有断言守着** |
| 与不透明面**严格共面**的透明面会被整块剔掉：透明段只改 depthWrite / colorBlend / cullMode，深度比较吃 `RenderState` 的默认 `eLess` ⟹ 共面 = 相等 = 拒。水面对齐地形、玻璃贴平墙 = 看不见 | `state_kit` ctor（未设 `depthCompareOp`）+ `shader.cppm::RenderState` 默认值；picking / highlight 当年正是踩了这条才显式写 `eLessOrEqual` | 真实资产出现共面透明。⚠ **照 picking 那样换比较子不是正解**（`eLessOrEqual` 会让透明层与它自己混合），正解是 depth bias——`applyDynamicState` 已把 `setDepthBias` 做成动态状态，机制上通，缺的是"给谁开、开多少"的实测 |
| 「剔背面 ⟹ 每像素单层」只对**单面封闭网格**成立。loader 是用**复制背面三角形**实现 `doubleSided` 的 ⟹ 一个 `doubleSided=true` 的封闭盒子，除近墙外还留一份远墙的正面副本 = 混两层，正是剔背面要防的那个症状；而 cull 是**按段**的全局状态，按材质调不了 | `state_kit` 的 `transparentState.cullMode = eBack` + `gltf_loader_impl.cppm::duplicateForDoubleSided` | 资产里出现 doubleSided 的 BLEND 封闭网格。修法有先例：`Renderer::executeMeshletOverlay` 已示范"在一小段 draw 前后 set / restore 动态状态"，而 `setCullMode` 本就是动态状态 |
| 场景含 BLEND 图元**必须有 `environment` 段**，否则装配期抛（刀2 的 `validateBlendSupport`）。这条约束是**装配层的不对称**，不是渲染需要：`addLightEntry` 在 env 缺失时给 binding 9/10 填**占位槽 0**（shader 端 `mipRange=0` 不采样 = 黑天回落），而 `addModelEntry` 在 env 缺失时**干脆不登记** binding 4/5，`transparent.frag` 经 `env.slang` 无条件声明 binding 4 ⟹ 建 shader 失败 | `shader_registry_impl.cppm` 的 `addModelEntry` / `addLightEntry` 两处 env 分支；`main_assets.cppm::validateBlendSupport` | 想在不挂 env 的场景里画透明。修法 = 照 `addLightEntry` 给模型条目补占位槽（几行），补完**同时删掉** `validateBlendSupport` 的 env 那条——留着 = 供一条本可以不存在的前置检查 |
| 透明段的**常驻像素覆盖**：出厂场景 0 BLEND ⟹ 每天跑的 `just smoke` / `just regress` 里透明段是一个**空 pass**；而 `blend-sort` 三层全 unlit（早退不采光照）⟹ pbr / vegetation / light 三支类别变体原本零像素覆盖，刀1 那次"透明资产真出图"是一次性手工读数。**✅ 已补常驻可重放仪器（2026-10-24 收账批）= `just imgqa blend-lit`**，六条判据（BLEND 臂条数 = 3 / OPAQUE 反向臂恰 0 / footprint 内确有不同 / footprint 外逐位相同 / 同臂 pane 众数 ≠ 背景板众数 / `[error]` = 0），输入 = `qa/configs/blend_lit/` + `tools/qa_scenes.py::scene_blend_lit(blend=)` 的**双臂同源**资产（只差 alphaMode，仪器跑前逐字段对账）。⚠ **仍是弱判据**：不预测任何像素值，证「透明段对交付图有贡献」，**不证「透明画对了」**（后者归 `blend-sort` 的闭式）；且它是设备级，**不在 `just gates` 里**（gates 四步今天全不要设备，改这条要用户拍板） | 六条容差理由与全部变异读数 = `tools/imgqa/data/judgments.lua`；仪器 = `tools/imgqa/blend_lit.cpp` + `blend_lit_metric.{h,cpp}`；读数口 = `GET /state` 的 `render.transparentDraws`（口径 = `segmentSpan("transparent")`，与执行器同源，不在 RPC 侧重算） | 强判据（预测像素值）等本表上面哪条边界真被触发再补 → **债-134 先决已结案** |

## 5. 施工读数

### 刀0（2026-10-18 已落地）：抽 `pbr.slang`，逐位探针四档全绿

搬进 `kdx/shaders/pbr.slang` 的四段（**搬字不改式**，表达式与累加次序逐字保留）：
`EnvParamsL` + `readEnvParamsL`、`shadeLight`、`shadeLightVeg`、环境光项（原 main 内 ambient 块）、
直接光多灯循环（原 main 内 `shadowFactor` 之后那段）。`light.frag` 剩下 G-buffer 读取、
材质类别分支、天穹合成、IZB 消费。

**两条实测出来的技术前提**（写下来省后来者重查）：

1. **Slang 支持资源类型作函数参数**：`shadeAmbient(TextureCube<float4>, SamplerState, …)` 成立，
   且 `spirv-dis` 反查确认调用方自己的 `[[vk::binding]]` 号原样进 SPV（试验体：binding 9/10 的
   cube 与 11/12 的 2D 同时在场）。⟹ 共享着色核**一个绑定都不声明**，env 资源由调用方传入，
   `light.frag` 的 9/10 与透明 frag 的 4/5 不必统一。
2. **累加次序必须保住**：`shadeLights` 收 ambient 作初值逐灯 `color +=`，而不是「返回直接光贡献
   由调用方相加」——后者是 `(d0+d1)+d2)+ambient` 对 `((ambient+d0)+d1)+d2`，浮点结合律不成立。
   探针四档全绿说明「同序」这条做到了。

**逐位探针读数**（`just regress ab --aa off`，A = 工作树 / B = `1f01b0b`，各 3 跑）：

| 档 | 注入 | A 哈希 | B 哈希 | 判定 |
|---|---|---|---|---|
| 出厂（csm） | — | `95edc8cc` | `95edc8cc` | 逐位相同 ✅ |
| PCSS | `shadow:mode="pcss"` | `2d6ff776` | `2d6ff776` | 逐位相同 ✅ |
| EVSSM | `shadow:mode="evssm"` | `865fd1aa` | `865fd1aa` | 逐位相同 ✅ |
| IZB | `shadow:izb={on=true}` | `2316b566` | `2316b566` | 逐位相同 ✅ |

四档 = `light.frag` 的四个消费 `pbr.slang` 的 SPV 变体族（IZB×PCSS / IZB×EVSSM 组合共用同一份
`pbr` 代码路径，未单列）。同构建地板三档均 0 像素漂移。

**踩到的一条工具坑**（记一笔，别再撞）：`regress ab` 起跑前 `pgrep -x kdx` 有残留即拒跑，
而它**自己**就是 kdx 的父进程——两次 ab 叠着跑（前一次还没收口就起后一次）会让后一次
静默拿到「已有 kdx 进程在跑」的失败，而失败信息混在自检噪声里不显眼。判据 =
`pgrep -af "regress.py|[r]gl$"` 为空再起跑。

### 刀1（2026-10-18 已落地）：透明段进内建图，出厂图逐位不变 + 透明资产出图
**落地面**：`transparent.frag.slang` 本体 + `_vegetation` / `_light` / `_unlit` 三个 wrapper
（`#define MATERIAL_CLASS` + `#include`，照 deferred_geometry 那一族）；`deferredRenderGraphDesc`
插入 `transparent` 段（scene_hdr `load+store`、depth `load+store` 借来只测不写、drawSource 吃
透明段）；`findSpecBase` 的模型 frag 回落从 4 条 if 链改成 **8 条表** `kMeshFragSpecs`
（两族各 4，表长写错 = 编译期红）；新增 `transparent_styles` 配置表 + `SceneConfig::transparentStyleMap`；
风格派生本体从 main 搬进 `scene_config::resolvePipelineSpecName`（**为了写得出手上的测试**：
main 的 FILE_SET 只有可执行文件能 import）；`env.slang` 收缩成只剩 binding 4/5 声明
（`EnvParams` / `readEnvParams` 移入 `pbr.slang`，刀0 那份额外的本地副本 `EnvParamsL` 顺势消失）。

**验收读数**：

| 判据 | 结果 |
|---|---|
| `just gates`（build → test → checks --strict） | 全绿（测试 575 例 / 96360 断言） |
| 出厂图逐位（`regress ab --aa off`，A=刀1 / B=刀0） | **逐位相同** ✅ 两侧均 `95edc8cc`（出厂默认锚），地板 0 漂移 |
| 五种图形态 VVL 冒烟（`aa=off/taa/fsr` + `ssr` + `diagnostics.picking`） | 5/5 PASS，errors=0 warnings=0 |
| 透明资产真出图 | `transparent.glb`（2 OPAQUE + 2 BLEND α=0.25）+ Phase 5 排序机位 `position={1.69,2.5,-19.46} target={0,0,0} mode="trackball"` ⟹ 混合可见、不透明盒正确遮挡混合盒、VVL 零报错 |

**变异对照实测**（改坏被测码必须让测试变红；六条全 RED，每条还原后重跑基线复绿；
harness = 四条「陈旧二进制」防呆逐条落实）：
A 族判据恒走 deferred / B 回落写死 deferred 本体 / C 族判据反向 / D 透明段 scene_hdr 由 Load 改 Clear /
E 透明段挪到 ao 之后 / F 透明段多挂一张色附件。

**三条实测发现**（都是"照记忆写会写错"的那类）：

1. **`SceneConfig` 的默认构造 ≠ 交付形态**。它的 `materialRules` / 两张风格表**没有类内初始化器**，
   默认值住 `defaultSceneConfig()`；而 `DiagnosticsConfig` / `ShadowConfig` 是"结构体默认 = 交付形态"
   （gate_lint 的总锚就靠那条）。同一个仓库里两种惯例并存，按 `const DiagnosticsConfig d;` 的手感
   写 `const SceneConfig d;` 会得到三张空表 + 全部断言走回落。
   `TEST: tests/test_scene_config.cppm`（用例内已就地记这条 ⚠）。
2. **`renderGraphSelfCheck` 此前只在启动期跑**（唯一调用点 = `main_impl`）⟹「内建图应该是几段、
   透明段挂几张色附件、load 是不是 Clear」这批断言**只有有人真的把引擎跑起来才会执行**，
   `just test` 完全听不到。刀1 补一条 `CHECK(renderGraphSelfCheck().empty())` 把整批图形态断言
   搬进每次提交的必经之路（纯 CPU、毫秒级）。
   `GUARD:` 无 —— 这条只能靠"测试里调用它"，没有机制保证下一个 selfCheck 断言也被跑到。
3. **selfCheck 的样本名会撒谎**：那行 `expectOk("deferred 3-pass", …)` 在图加 ao 时没人改，
   到刀1 之前一直是"3-pass = 四段"。计数属于 `selfCheckStructure` 的断言，不属于样本名 ⟹
   改名 `expectOk("deferred 内建图", …)`（**名字里不带计数**，下次加段就无从可漂）。

**刀1 留下的一条实测症状**（刀2 已接，读数见下）：场景含 BLEND 图元**且 `scene.lua` 没有
`environment` 段** ⟹ 启动硬失败，症状是 VVL `VUID-VkShaderCreateInfoEXT-flags-11292`
（透明 frag 声明的 binding 4 没有 mapping，因为 `Environment::get()` 为空时 `addModelEntry`
不置 `hasEnv`）。方向是对的（响亮、起不来），但那条消息对不知情人等于天书。

### 刀2（2026-10-18 已落地）：修 highlight 锚点 + 两条装配期对账

**① highlight 锚点**：`planHighlightDecoration` / `applyHighlightPlan` 改吃链上共享判据
`swapchainColorConsumerIndex`（「写 swapchain 且 sampleRead 色附件」），`firstColorConsumerIndex`
随之**删除**（无剩余问者 = 不留死码）；并补上 `graphDecoratedTooLate` 早退（与 taa / velocity
同一条次序契约：高亮若插到 taa 之后，它写 scene_hdr 而 tonemap 读 taa_out ⟹ 静默白画）。
（历史记录：这三枚函数已随 §7 T9c 删除，今天的语义 = `planDiagnosticsHighlight` + 派生配方。）

**② 装配期对账**（`main_scene::validateBlendSupport`，两条任一不过 = 抛）：有 BLEND 图元而
图里没人画透明段 / 没有 env cubemap。新增图事实谓词 `graphDrawsTransparentSegment`
（判据 = `pass.drawSource`，**不是** `state`——要问的是"有没有人画那一段"）。

**三条实测教训**：

1. **对账放错时点 = 判据从未跑过**。第一版放在 `assembleBackEnd`（C3），端到端实测**没响**：
   env 缺失的真实崩溃点在 C1 `bakePipelineEntries` 的 `vkCreateShadersEXT`。挪到
   `uploadEnvironment` 之后、C1 之前才生效。
   ⟹ 这类"启动前置检查"的时序不是排版问题，**必须端到端跑一遍确认它会响**（单测打不到 main）。
2. **判据源受时点约束**：`AssetTable` 的材质记录要到 C2 `registerScene` 才进表，所以 C1 之前的
   对账只能读 `UploadedAssets` 里的 `GltfPrimitive.alphaModeBlend`（两处字段同源，但只有后者
   在本函数时点可见）。为此先写的 `AssetTable::hasBlendMaterial()` 连同其用例一并**删掉**——
   留一个没有问者的 API 就是留一条"同一件事两种问法"的债。
3. **旧用例拦不住这个破口，是量出来的**：把锚点退化回「首个采色 pass」（= 复现线上行为）之后跑
   `--test-case="*highlight*"`：**8 条里 7 条全绿**，只有新加的那条红
   （`insertBefore` 变 `light`、写的附件变 `gbuffer_albedo`、位置错一格——三条同时中）。
   ⟹ "四条 highlight 用例喂的全是 forward 形状合成图"从推断升级为实测。

**变异对照实测**（每条只跑相关用例以便归因；还原后重跑全量基线复绿）：
G 锚点退化回「首个采色 pass」→ RED（旧 7 条同时全绿，见上）/ H 谓词读 `state` 而非 `drawSource`
→ RED / I 删「装饰太晚」早退 → RED。
⚠ G 的第一版变异（把 `writesSwapchain` 从条件里摘掉）拿到的是**编译失败**而不是判据红
（`-Wunused-variable`）——正是 skill `kdx-test-discipline` 那条「谓词类变异要保留参数使用」；
改成 `true || any_of(...)` 才量到判据本身。

**端到端三档读数**（`just smoke`，配置临时改、跑完逐字节还原核对）：
① BLEND + 无 environment 段 → 退出码 1，消息点名「没有 environment 段」✅
② BLEND + 自定义图无透明段 → 退出码 1，消息点名 `draws = "transparent"` ✅
③ 合法 BLEND 场景（transparent.glb + env + 内建图）→ PASS errors=0（**不误伤**）✅
另：`diagnostics.picking=true`（高亮真落图）VVL 冒烟 PASS errors=0；`just gates` 全绿（577 例）。

### 刀3（2026-10-18 已落地）：排序合成场景 `blend_sort`，闭式四区逐字节零误差

**先记一条差点让这份输入白造的事实**（量出来的，不是推断）：透明排序键现在是 **世界包围球心
（相对渲染原点）到相机的距离²**（`render_list_impl.cppm` 的 `transparentSortDistanceSq(wc,
camera.position, origin.position)`，`wc` = `cull.center` 经 `modelMatrix` 变换；债-135 起不再用
节点原点平移列 `tf.world[3]`）。但本合成场景的几何**以节点原点为中心**，所以在本场景里节点平移
仍等于球心 = 排序锚；loader 把 `node.translation` 合成进 `prim.nodeWorld`（`gltf_loader_impl.cppm`
的 `nodeLocalTRS`）⟹ **这份输入的落位仍必须靠 node 平移**。`tools/qa_scenes.py` 既有七个场景
一律「几何烘世界坐标 + node identity」，照那个写法造双层场景
会得到**所有图元 distanceSq 相等**的序列，而 `stable_sort` 对相等键视为已序 ⟹ 比较子 `>` 与 `<`
给出**同一个序列**，变异根本不红，而画面还可能因作者顺序恰好正确 = 一条假绿的判据。
为此 `Piece` 加了 `translation`（默认 `None` = 不写键），并让 harness 在算判据**之前**先断言
各半透层 distanceSq 互异（退化即拒跑，不靠图去猜）。

**三条设计裁决各自的理由**（都在堵"这份输入其实立不起来、却没有任何东西喊"）：

1. **三层全 unlit**：`transparent.frag` / `light.frag` 的 unlit 分支都是**早退**（不采光照/
   阴影/env、不加自发光）⟹ 闭式只剩「baseColor + 混合 + 显示链」，不必复刻 BRDF/IBL/阴影，
   也**绕开债-131** 那个未决的自发光电平（生成器另加一条闸门：BLEND + emissive 直接拒绝生成）。
2. **颜色只取纯 0/1**：透明段写 RGBA16F，0/1 与 α∈{0.5,0.25} 的混合结果全是 2 的幂的有限和
   ⟹ half 精度**逐位精确**；不透明侧 albedo 要过 G-buffer 8bit sRGB 往返，而 0/1 是那条往返的
   **不动点** ⟹ 背景值不必模型化量化。（选 0.5 这类中间值会把量化往返混进判据，红时分不清是谁。）
3. **四个判据区由几何解析算出**（不在图里找边界）：far-only / overlap / near-only / bg-only。
   前三个各锚住「显示链 + 单个 α」，于是 overlap 区新增的**唯一未知就是合成次序**。

**怎么重跑**（债-132 结案后的常驻入口，一条命令跑完「复制冻结配置 → 起引擎 → 取四区像素 → 闭式对拍」）：

```bash
just imgqa blend-sort    # 四区逐字节对拍，任一不符 rc=1；无 flag（阈值是量具的组成部分，可调 = 能调绿）
just imgqa selftest      # 闭式算式本体的自检：不启引擎、不读文件，无 GPU 的机器上照样断言那四个数
```

缺 `build/kdx/models/blend_sort.glb` 时命令**直接 FAIL 不 SKIP**，并把生成命令打在错误消息里
（`python3 tools/qa_scenes.py --out build/kdx/models --only blend_sort`）。
`just gates` 第四步 `tools-check` 会编 imgqa 并跑它的自检（债-133 已结案：本任务接线时实测
刀1 那次提交起 `imgqa selftest` 就已异常退出、其后测试一条不跑，而当时三道门禁连编三次全绿）。
但**跑这条命令本身要 GPU**，gates 只保证它编得过、算式自检过，不保证它跑过。

**闭式对拍读数**（1280×720，采样行 y=360）：

| 区 | x | 覆盖层 | 线性 HDR | 闭式字节 | 实测字节 |
|---|---|---|---|---|---|
| far_only | 509 | layer_far | (0, 0.25, 0.75) | (0,113,187) | (0,113,187) ✅ |
| overlap | 633 | far→near | (0.5, 0.125, 0.375) | (162,73,141) | (162,73,141) ✅ |
| near_only | 778 | layer_near | (0.5, 0, 0.5) | (158,0,159) | (158,0,159) ✅ |
| bg_only | 1061 | — | (0, 0, 1.0) | (0,0,204) | (0,0,204) ✅ |

**四区全部零误差**（不是 ±1 LSB 容差命中）。显示链吃 `tools/imgqa/analytic.cpp` 的 `toBytes`
（曝光 → Narkowicz ACES → sRGB 编码）——它是 shader 那条链的**独立第二实现**，不是引擎代码；
独立实现在不在这里红不靠注释：三个单层区各锚一次，而 `imgqa selftest` 把「`toBytes` 吃这四个
线性值必须给出这四组字节」钉成了断言（有人改 ACES 常数会先在 selftest 红，那时 GPU 都不用跑）。

**变异对照**（`render_list_impl.cppm` 的 `a.distanceSq > b.distanceSq` → `<`，还原后复绿）：
overlap 实测变 **(142,115,142)** = **正好等于**反序闭式预测，其余三区照旧逐字节命中，且
`imgqa blend-sort` 的 rc=1 里**只有 `blend-sort-order` 一条红**。
⟹ 判据不只"会红"，而是**两种次序都预测得中**——这是能拿来当验收的判据，不是一台差分噪声计。

**判别力自检**（命令先于对拍跑；备选模型与正确模型的最大字节差，阈值 8 LSB，不足即拒跑）：
反序 = **42**、预乘混合（把非预乘的 SRC_ALPHA 读成 ONE）= **95**。
⟹ 顺带证了一句：混合方程本身也在这个判据看得见的范围内（95 出在 far_only：非预乘给 (0,0.25,0.75)、
预乘给 (0,1,0.75)；near_only 的预乘差是 58），不必另外造一份输入去验"混合是不是非预乘"。

**生成器侧三条对账的变异读数**（各改一处 `build_scene` 的 manifest 落笔，全 RED）：
JSON 写了 `alphaMode="BLEND"` 而 manifest 未申报 → 红 / 写了 `KHR_materials_unlit` 而 manifest
未申报 → 红 / manifest 的 translation 与 node 实际值差 0.5 → 红（第三条措辞点名"node 原点 =
排序代理"，错一位就是判据量错层）。

**已知边界**：这份输入**只**裁合成次序。它不覆盖透明体的光照/阴影/自发光（全 unlit）、MASK discard、
velocity、picking、GPU culling 候选（§4 那几条边界一条没被这份输入碰到）。

**判据本体写在哪**（债-132 结案，2026-10-18）：仪器 = `tools/imgqa/blend_sort.cpp`（复制冻结配置
到 `build/kdx/imgqa_blend_sort_profile` → 跑引擎 → 取四区像素 → 比字节 → 落台账），闭式算式 =
`tools/imgqa/blend_sort_metric.h`(+`.cpp`)（投影 / 合成 / 判别力 / 三条拒跑，**不启引擎、不读文件、
不碰 OpenCV**），契约表 = `tools/imgqa/data/judgments.lua`（四条，族 = Foundation，阈值同
1 LSB），自检 = `tools/imgqa/selftest_blend_sort.cpp`。三条前置自检**不做成 PASS/FAIL，做成立即抛**
（rc=3）：它们的含义是"这次测量没有意义"，输出一条 PASS 是在撒谎。
⚠ 刀3 当时那份写在仓库外（/tmp）的一次性 Python 脚本自本次起作废，不再是任何读数的出处。

### 收账批（2026-10-24）：透明段常驻覆盖 = `just imgqa blend-lit`（债-134 先决结案）

**为什么是"双臂 + 六条"而不是一条"图变了"**：债-134 记的是"透明段整段删掉也不会让任何检查红"。
要让它红，五条独立的门缺一不可（第六条管过程干净）：条数非 0（画了）· 反向臂条数**恰** 0（那条数
不是恒真）· footprint 内两臂变了（真写进像素）· footprint 外两臂逐位不变（写的就是它该写的那块）·
同臂内 footprint 众数 ≠ 背景板众数（写的东西看得见）。

**读数口走 RPC 而不是数像素**：`GET /state` → `render.transparentDraws`，口径 =
`segmentSpan("transparent", …)` = 执行器画那一段用的同一个 span（在 RPC 侧重算一遍
`calls.size() − transparentStart` 就是第二份口径，会漂）。⚠ 时序是实测出来的：RPC 的 poll 挂在
system 链**之前** ⟹ 第 1 次 drain 读到的是装配期 emplace 的默认空列表（恒 0，**不是**"场景没有
透明图元"），消费方必须要求 `frame ≥ 2`。`delay_frames` 从 blend_sort 的 8 提到 **2000**：窗口
宽度 ≈ delay_frames / 帧率，8 帧只给约 20 ms（实测 8/8 各读到 3–6 条，但余量只有一档机器速度），
2000 帧实测读到 187–256 次；像素侧无代价（`spin=false` + `aa=off`，同配置两跑 PNG sha256 相同）。

**基线读数**（本机 AMD Radeon 8060S / RADV STRIX_HALO / Mesa 26.2.4，`just imgqa blend-lit` 全程
5.8 s）：BLEND 臂 `transparentDraws=3`、OPAQUE 臂 `=0`；footprint(+1px) 内 changed =
185008 / 921600 = 20.07%，max 165 LSB；footprint 外 changed = **0**；同臂 pane 众数与背景板众数
最小差 119 LSB；`[error]` = 0 + 0。

**三条只有跑出来才知道的事**：

1. **"两臂不同"担不起"透明段画了"**（worker 变异）：删掉 `render_list_impl.cppm` 里"透明段 append
   进 calls"那个循环（= 正是债-134 记的那个状态），条数判据红，但"footprint 内两臂不同"**照旧绿**
   ——BLEND 臂露出背景板、OPAQUE 臂在那儿是不透明 pane，两臂还是不同（changed 仍是 185008，只是
   max 165→226）。⟹ 第六条"同臂众数 ≠ 背景板"是这条洞的补丁，不是想到的，是跑出来的。
2. **主 agent 复核变异换了形态，又挖出一个洞**：把 BLEND 臂三支 pane 的 α 从 0.25/0.5 压到
   **0.002**（透明段照旧 3 条 draw、两臂照旧差 185008 像素）⟹ 只有"同臂众数"红（Δ = 0/2/4 LSB），
   条数与"两臂不同"全绿。⟹ 第六条同时咬住"没画"与"画了但没贡献"两种错，前两条各咬一种。
   顺带一条事实：`tools/qa_scenes.py` 的 Piece 守卫直接拒 α = 0（`alpha 0.0 不在 (0,1]`）⟹ 这个
   错形只能以"极小 α"存在，而它恰好落在 8 LSB 判别力下限之下。
3. **`shadow.mode=none` 是承重的，而且是实验结论不是断言**（worker 变异）：把冻结配置**副本**里的
   shadow mode 改成 pcss ⟹ footprint **之外** changed = 49371 像素 / 119 LSB，而其余五条全绿。
   根因 = `collectShadowCasters` 排除 blend 图元（`main_meshlet_tables.cppm`）⟹ 开着阴影时 OPAQUE
   臂的 pane 会投影、BLEND 臂的不投，**透明段一条没画两臂也照样不同**。处置 = 结构性摘掉旁路
   （钉 `mode="none"`），不是给"之外逐位相同"加容差。
   主 agent 复核的另一条变异：把读数口从 `segmentSpan("transparent")` 指到
   `segmentSpan("opaque")`（一个"看着像对"的错量）⟹ 条数与反向两条同时红，而回显的 1 / 4 恰好
   互证段划分正确（BLEND 臂 opaque 1 + transparent 3 = OPAQUE 臂 opaque 4）。

**这份输入不覆盖什么**：不预测像素值（弱判据，"闭式成本 > 收益"是台账裁的）；不覆盖阴影遮挡
（`mode=none` 是刻意的，代价 = `transparent.frag` 的 `sampleShadow1Tap` 只走因子恒 1.0 那一支）、
MASK discard、velocity/TAA、picking / object_id、GPU culling 候选、多层叠加与排序（pane 共面
不重叠，次序归 `blend-sort` 管）、自发光电平（pane 的 `emissive` 恒 None，债-131 的 ×1/4 不进
算式）、法线贴图 / ORM / 湿面。

**顺带的两处共用改动**（不是本批的意图，但别当成误改）：`parseLuaVec3` 从 `blend_sort.cpp` 的匿名
namespace 提到 `engine_lua_edit.{h,cpp}`（两条仪器要做同一条 camera.lua ↔ manifest 对账）；
`buildKdxDir()` 从 `engine.cpp` 提到 `imgqa.h`（自己再拼一遍 `projectRoot()+"/build/kdx"` 会丢掉
`KDX_ROOT` 运行期覆盖那条性质）。
