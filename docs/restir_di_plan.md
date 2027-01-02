# ReSTIR DI 接入计划（对账 / 分阶段）

> **2026-12-19 P2-I I1 更新**：灯数据容量已从固定槽位解耦——前向灯数组与 DI 灯 buffer 都改为
> 按场景灯数运行期分配的 `StructuredBuffer<GpuLight>`（DI 不再固定 16 槽，前向不再固定 8 槽，
> scene data 尾区旧灯数组已删）。下文 §2.4 / Stage 2 中 `kMaxLights = 8`、`kDiLightMaxLights = 16`
> 与「前向不动」的句子是 2026-11-12 立项时口径，保留作历史记录；当前契约见 `docs/画质提升_plan.md`
> §4.I / §7 与 `kdx/gfx/resources/vkresources_lights.cppm` / `vkresources_di_lights.cppm`。

## 0. 规格固定

| 内容 | 规格章节 |
|---|---|
| DI 默认参数 / buffer 乒乓 | §5.1（默认参数 DI）、§6.2（pass 顺序与乒乓） |
| DI reservoir 字段与位打包 | §2.4 |
| 初始采样 / MIS | §4.1 |
| 点光 / 方向光采样 | §2.6（灯数据）、§4.1 |
| 灯样本 target pdf | §2.8（BRDF 与材质）、§4.4（final 着色） |
| 灯数据的打包形态 | §2.6 |

本仓灯模型：`kdx/shaders/lights.slang`（`GpuLight` / `kMaxLights = 8`）、
`kdx/shaders/pbr.slang`（直接光多灯循环、点光线性衰减）、
`kdx/scene/scene_runtime/render_list_impl.cppm` 的 `fillLightData`（灯 entity → `GpuLight`）。

## 1. 标准默认值（逐条读自规格 §5.1）

### 1.1 初始采样

| 参数 | 值 |
|---|---|
| `numLocalLightSamples` | 8 |
| `numInfiniteLightSamples` | 1 |
| `numEnvironmentSamples` | 1 |
| `numBrdfSamples` | 1 |
| `brdfCutoff` | 0.0001 |
| `brdfRayMinT` | 0.001 |
| `enableInitialVisibility` | true |
| `environmentMapImportanceSampling` | 1 |
| `localLightSamplingMode` | `Uniform` |

### 1.2 temporal

| 参数 | 值 |
|---|---|
| `maxHistoryLength` | 20 |
| `biasCorrectionMode` | `Basic` |
| `depthThreshold` | 0.1 |
| `normalThreshold` | 0.5 |
| 样本年龄上限 `kMaxSampleAge` | 32（**本仓自定**；参考实现没有这条，它用可见性年龄） |
| `enablePermutationSampling` | true（**本仓不消费**：置换采样已删除，见 §3 偏差表与规格 §9；push 字段也已于 2026-11-14 删除） |
| `uniformRandomNumber` | 由 `JenkinsHash(frameIndex)` 逐帧给（**本仓不消费**，同上） |

### 1.3 spatial

| 参数 | 值 |
|---|---|
| `numSamples` | 1 |
| `samplingRadius` | 32 |
| `depthThreshold` | 0.1 |
| `normalThreshold` | 0.5 |
| `enableMaterialSimilarityTest` | true |

> 参考实现的 spatial 默认值组里还有 `numDisocclusionBoostSamples` / `discountNaiveSamples` /
> `targetHistoryLength` 三项。**本仓不消费、不装配**（2026-11-13 删除，判决 = 参考实现在画质
> 问题之后补的启发式、论文没有；规格 §9 第 26 行）。邻居只按表面/材质/有效性筛选。

### 1.4 shading

| 参数 | 值 |
|---|---|
| `enableFinalVisibility` | true（**每帧追恰好一根**） |
| `enableDenoiserInputPacking` | false |

> 参考实现的 shading 组还有 `finalVisibilityMaxAge = 4` / `finalVisibilityMaxDistance = 16` /
> `reuseFinalVisibility = true` / `enableVisibilityShortcut = false` 四项。**本仓不消费、不装配**
> （2026-11-13 删除，判决 = scope cut：可见性复用不在公开论文里；规格 §9 第 31 行）。final 每帧
> 对被选中的样本无条件追一根射线，reservoir 不携带可见性。

### 1.5 buffer indices / 历史乒乓

- 静态默认（初始化态）= 六个索引**全 0**。
- reservoir buffer 数 **3**（§6.2 的乒乓序列消费三个）。
- `TemporalAndSpatial` 档的索引序列（§6.2）：
  ```
  initialOut      = (lastFrameOutput + 1) % 3
  temporalIn      = lastFrameOutput
  temporalOut     = (temporalIn + 1) % 3
  spatialIn       = temporalOut
  spatialOut      = (spatialIn + 1) % 3
  shadingIn       = spatialOut
  currentOut      = shadingIn        // 下一帧的 lastFrameOutput
  ```
- 本仓 Stage 1 只记录这条序列；Stage 2/3 再决定映射到纹理历史还是 structured buffer。

## 2. 数据契约

### 2.1 DI 灯 buffer（Stage 1 文本契约）

| 字段 | 类型 | 语义 |
|---|---|---|
| `type` | uint | 0 = directional，1 = point |
| `position` | float3 | point 的世界位置（相对渲染原点；directional 未用） |
| `direction` | float3 | directional 的**照射向**（单位向量；point 未用） |
| `radiance` | float3 | `color × intensity`（CPU 已预乘；与 `GpuLight.color` 同语义） |
| `range` | float | point 的线性衰减半径（directional = 0） |

🔴 **本仓灯模型的偏离（必须保留）**：`pbr.slang` 与 `lights.slang` 的点光是

```
atten = saturate(1 − dist / range)      // range > 0；range = 0 时 atten = 0
L_direct = color·intensity · atten · BRDF·cos
```

不是常见实现里的 `flux / dist²`（规格 §2.6 明确写着这两种模型刻意不同）。DI 的采样函数
（`rtgi_di_light.slang::diSamplePointLight`）**必须**跟本仓线性衰减同一式，否则 DI 一开画面
就换一套直接光，diff 里分不清“DI 算法”与“灯模型换了”。`solidAnglePdf = 1.0` 是规格 §2.6 的
delta 光极限口径（点光把 `1/d²` 折进 `sampleValue`，即本仓的 `radiance`）。

### 2.2 DI reservoir（文本契约，Stage 2 再选存储）

| 字段 | 语义 |
|---|---|
| `lightIndex` | 灯 buffer 下标（纯下标；**没有有效位**，有效性解码后现算，见规格 §2.4） |
| `sampleUV` | 灯面/方向的采样 UV（16-bit 定点；点光/方向光在本仓 Stage 1 可恒 0） |
| `weightSum` | RIS 权重和；Finalize 后 = 1/p̂ |
| `M` | 参与样本数（pairwise MIS 时是 float） |
| `targetPdf` | 被选中样本的 target PDF |
| `age` | **样本年龄**：样本被首次选中起过了几帧（initial 0、temporal +1；本仓自定上限 32） |

规格里 pairwise MIS（§2.4）还带一份过权记账（那边叫 `canonicalWeight`）；本仓**不把它做成 `DiReservoir` 字段**，它只活在 pass 内的 `DiReservoirStream.canonicalCredit`，不进两张 rgba32_uint 通道（净室 W2 之后 `DiReservoir` 仍是四字段）。
参考实现的 `visibility` / `spatialDistance`（可见性复用）已删除（2026-11-13，规格 §9 第 31 行）。

### 2.3 pass 顺序与乒乓

```
initial sampling → temporal（**无**沸腾过滤：合并产物直接写盘，2026-11-13 删除）→ spatial（Basic bias correction）→ shading
```

`TemporalAndSpatial` 档的 buffer 序列见 §1.5（规格 §6.2）。本仓 Stage 2 起按同一序落图；Stage 1
只钉文本契约与纯函数。

### 2.4 灯 buffer 容量

- 本仓前向灯数组 `kMaxLights = 8`（`lights.slang`），标准场景（bistro）有 **12** 盏
  （`docs/restir_standard_adoption.md` §0.5 第 5 条、规格 §4.1 的"12 盏 + 4 空槽"）。
- 🔴 DI 必须用**独立 buffer**（容量 ≥12，建议 16 取整），不能把前向数组扩到 12：前向数组的
  布局是反射生成物 + 出厂截图锚的输入，扩容会改出厂路径的字节。
- DI 灯 buffer 的生命周期与上传时机已在 Stage 2 落地（见 §4）：独立 buffer、`rtgi.di` 门、
  每帧更新；Stage 1 本身不新增 buffer / binding / 配置键。

## 3. 偏差表

| 特性 | 标准行为 | 本仓当前 | 判决 | 证据 | 状态 |
|---|---|---|---|---|---|
| 点光能量模型 | `flux / dist²`（常见实现，规格 §2.6 的对照面） | `color·intensity·saturate(1−dist/range)`（`pbr.slang:160-172`、`rtgi_di_light.slang` Stage 1） | **刻意不同（本仓灯模型）** | `lights.slang` / `pbr.slang` / `fillLightData`；DI 采样函数与线性衰减同一式 | Stage 1 已有纯函数与测试 |
| 灯 buffer 容量 | 标准场景 12 盏（bistro） | 前向 `kMaxLights = 8`；DI 独立 `kDiLightMaxLights = 16` | **架构/容量 scope 已处置**（DI 用独立 buffer 16） | `lights_schema.lua` / `frame_draw_list.cppm` / `vkresources_di_lights.cppm` | 已落地（2026-11-12） |
| 初始采样 | local 8 + infinite 1 + env 1 + BRDF 1，含 MIS（§4.1） | DI 灯 buffer 的 16 槽 Uniform RIS（无 env/BRDF MIS）；GI 仍是 K=4 余弦候选 | **部分对齐（Stage 3a 起，4a 未变）** | `rtgi_di_initial.comp.slang`、`docs/restir_standard_adoption.md` §2 | Stage 4b/后续接 MIS/更多采样类 |
| 可见性 | `enableInitialVisibility=true`（样本有效性）+ final 每帧追一根（**无复用窗口**） | DI：initial 追一根**样本有效性**射线（命中 ⟹ **保住候选数 `M`、只清样本**，不存可见性；2026-11-14 之前是"连 `M` 一起写 0"，规格 §4.1）；temporal/spatial 0 射线；final 对选中样本**无条件追恰好一根**。参考实现的可见性复用（reservoir 存可见性/屏幕距离/可见性年龄 + `maxAge 4`/`maxDistance 16` + `enableVisibilityShortcut`）**已删除（2026-11-13，规格 §9 第 31 行）**。**ray-traced bias correction 仍 blocked by previous TLAS** | **论文口径（已删除复用）** | `rtgi_di_initial.comp.slang`、`rtgi_di_final.comp.slang`、`rtgi_di_reservoir.slang`、`kdx/base/config/runtime_config*.cppm` | ray-traced 受 previous TLAS 约束 |
| temporal 默认值 | 20 / Basic / 0.1 / 0.5 / permutation on / boiling on（0.2 ⟹ 41×） | 窗长 20、阈值 0.5 / 0.1、**单像素重投影**（论文口径：`prevPos` 是唯一候选，不做 9 邻域搜索）、**M 钳制**、**basic bias correction**。**无 boiling filter**（2026-11-13 删除；论文没有这条机制，规格 §9 第 30 行）、**无 permutation sampling**（随单像素重投影删除，规格 §9 第 29 行）、**无 pairwise MIS 于 temporal**（非默认 mode 在 spatial）、无 ray-traced 纠正（previous TLAS 约束）。 | **论文口径（与参考实现的 9 邻域/置换/沸腾不同 = scope cut）** | `rtgi_di_temporal.comp.slang`、`rtgi_di_reservoir.slang` | pairwise MIS 已在 4c-3b 作为 spatial 的非默认 mode 接上；ray-traced 仍 blocked by previous TLAS；要接回 firefly 抑制需先有本仓读数 + 能红的判据 |
| spatial 默认值 | 1 样本 / 半径 32 / 0.1 / 0.5 / 材质相似 on / **biasCorrectionMode = Basic** | DI 4c-3b：1 样本 / 半径 32 / 0.5 / 0.1 / 完整材质相似；**biasCorrectionMode 默认 Basic**（两轮 `pi/piSum`），**Pairwise 作为可选 mode 已接**（`rtgi.di_pairwise=false` 默认，规格 §4.3 的两步 MIS 流 + 一份 pass 内过权记账）。**disocclusion boost / `discountNaiveSamples` 已删除（2026-11-13）**：邻居数恒 = `numSamples`，邻居只按表面/材质/有效性筛选；**`spatialDistance` 累加也已删除**（随可见性复用，规格 §9 第 31 行）。仍无 Jacobian（DI 不需要测度比）。GI spatial 是另一档 | **论文口径（邻居只按有效性筛选）+ 非默认 mode 可选（4c-3b）** | `rtgi_di_spatial.comp.slang`、`rtgi_di_reservoir.slang` | boost/discount 要接回需先有本仓读数 + 能红的判据 |
| 历史 buffer 形态 | structured buffer 乒乓（3 个 reservoir buffer） | DI 4c-2：**五对** full-res **`rgba32_uint`** 纹理（initial / tmp / spatial / **shade 写回** / hist；UINT 是格式契约 —— 浮点图的 blit 不承诺位保持）+ 帧末 4 条 commit blit（reservoir 源 = **shade**）；两张图的通道布局 = 规格 §2.4（本仓自定：`res0` = 权重/身份、`res1 = (M, age, 0, 0)`、**无有效位**）。**不是** 3 缓冲下标轮转 | **架构等价，形态不同** | `render_graph_contracts.cppm`、`render_graph.cppm`（`kRtgiDiCommits`） | 保持 |
| 灯索引跨帧映射 | 灯索引翻译表（灯集合/顺序可变；规格 §9 第 13 行） | DI 4c-2：仍是 **identity**（沿用下标），兜底 = `diLightIdentityHash`（纯函数：`count` + 每灯 `color` + `params.x` 范围 + `params.y` 类型，**不含 position/direction**），**身份变 ⟹ temporal 丢一帧历史**（`historyValid=0`）。🔴 位置随 `RenderOrigin` snap 变但灯没换，不该误触发（4c-2 初版整块 1024B hash 实测一次抓图误重置 4 次，已改）。覆盖「少一盏/换一盏」，但**不做索引翻译**；残余风险 = 同槽换「类型/颜色/范围全同、位置不同」的灯不会触发（错几帧权重，不崩） | **已知偏离（hash 兜底）** | `vkresources_di_lights.cppm`、`rtgi_di_impl.cppm` | 4c-3/后续若要灯集合顺序稳定下的连续复用，才需要翻译表 |
| 支持光源范围 | 面光 / 环境光 / IES / shaping（完整光源类型集；规格 §4.1 只列本地灯 / 无限远 / 环境 / BRDF 四类源） | Stage 1 只 point + directional | **scope cut**（面光/环境光留到后续阶段） | `rtgi_di_light.slang` 的 `type` 只有 0/1 | Stage 1 明示 |
| previous TLAS / Raytraced bias correction | 有（可选 ray-traced 纠正） | 没有 previous TLAS ⟹ Basic bias correction | **架构约束** | `docs/restir_standard_adoption.md` §2 | 记债 |
| initial sample 来源（GI） | DI 对次级面着色（规格 §9 第 1 行） | K=4 余弦候选 | **scope cut**（Stage 5 替换/补充） | `restir_init.comp.slang` | Stage 5 |

## 4. 分阶段计划

> **名字对照（2026-11-13 净室 W2）**：下面各 Stage 里出现的 `diReservoirStream` /
> `diReservoirCombine` / `diReservoirFinalize` / `diReservoirFinalizeBiasCorrected` /
> `diReservoirFinalizePairwise` / `diMFactor` / `diPairwiseMisWeight` / `canonicalWeight`
> 是**当时**的名字。现在这些代数收在 `DiReservoirStream` 的 `MergeRaw` / `MergeUpstream` /
> `MergePairwiseNeighbor` / `ReweightCenter` / `Close` / `CloseBiasCorrected` / `ClosePairwise`
> 与两个纯函数 `diCandidateShrink` / `diBalanceShare` 里，记账字段叫 `canonicalCredit`；
> 逐条对照与新形态的理由 → `git:docs/restir_cleanroom_plan.md` §9.7。

### Stage 1（已落地 2026-11-12）：灯采样纯函数契约 + 测试

- 交付 `kdx/shaders/rtgi_di_light.slang`（零绑定 leaf）：`DiLight` / `DiLightSample`、
  `diSamplePointLight` / `diSampleDirectionalLight` / `diLightTargetPdf`；点光用本仓线性衰减，
  方向光用 `P + toLight·1e7`，两路 `solidAnglePdf = 1.0`。
- **不接图、不改输出**；零渲染影响。
- 验收：`just test` 的 GPU op 对拍（点光内外/边界、方向光位置与法向、target 正面/背面、
  距离线性变化）+ `just test` 的源树契约；`just gates` 全绿。

### Stage 2：DI 灯 buffer builder + upload（已落地 2026-11-12）

- **CPU 收集**：`FrameDrawList::SceneFrameData` 加 `diLightCount` +
  `diLightArray[kDiLightMaxLights = 16]`（常量来自 `lights_schema.lua` 生成物，与 `kMaxLights`
  同一真相源）。`fillLightData` 在同一趟 `rg.view<Light>()` 里按 `Light.index` 落 DI 槽，
  再把 `GpuLight` 换上；**每帧先清零** `diLightArray`（不留上帧残值）。字段换算与前向共用
  `writeGpuLight` 一个点（含 `toRelative` 与 direction 归一化）。
- **前向不动**：`kMaxLights = 8`、`lightArray`、scene data 布局一个字节都不改；DI 是
  **独立 buffer**。
- **buffer 的实现位置**：分区 `kdx/gfx/resources/vkresources_di_lights.cppm`（`module vk_resources:di_lights;`）：
  · `Resources::ensureDiLightSlot()`：领 `SlotSegment::Runtime` 槽，分配
    `16 × sizeof(GpuLight) = 1024B` 的 `CPU_TO_GPU + mapped` storage buffer
    （`eStorageBuffer | eShaderDeviceAddress`），写 `eStorageBuffer` 地址区间描述符，初始清零；
    幂等（二次返回同槽）。门开时启动日志打容量 / stride / 槽号。
  · `Resources::updateDiLightBuffer(span, count)`：清零 16 槽 → memcpy `min(count,16,span)`
    → `vmaFlushAllocation`。每帧在 `Renderer::writeSceneStaging` 里调用（门开才走）。
  · `Resources::diLightSlot()` 给 Stage 3 烘 mapping；本刀**没有**任何 shader/pass/图消费者。
- **门控**：`configs/runtime.lua` / `RuntimeConfig` 的 `rtgi.di` 默认 **false**；不蕴含
  `rtgi.restir` / `denoise`。门关 = `ensureDiLightSlot` 根本不调 ⟹ **零分配、零槽、零 descriptor
  写**（构造性保证）。count 不走 buffer：Stage 3 必须自己用 push/uniform 传。
- 验收：`just test` 覆盖 12 盏全收 / 17 盏截断 16 / 复用 `FrameDrawList` 尾部清零 /
  `kDiLightMaxLights=16` / `sizeof(GpuLight)=64` / 配置默认与解析；`just gates` 全绿；
  **零渲染影响**（无 shader 消费者）。

### Stage 3a：第一条 DI initial sampling pass（已落地 2026-11-12）

- 门 `rtgi.di` 开时，`rtgi_di_initial`（full-res compute，8×8）在 deferred `light` **之前**
  插一条；输入 = depth / gbuffer_normal / albedo / metalrough（sampleRead）+ TLAS + Stage 2 的
  DI 灯 buffer；输出 = **全分辨率** `rtgi_di_out`（RGBA16F）。
- 每像素对 `maxLights = 16` 个槽做 RIS：空槽（color 亮度 0）跳过，选择概率均匀 `1/16`
  （空槽也占一格），`risWeight = target / selectionPdf`；对选中灯追一根初始可见性射线
  （点光到灯位置、方向光沿 toLight）；输出
  `O = BRDF·cos · L · visibility · weightSum / (selectedTarget·M)`。
  🔴 **`M` 必须数全部 16 槽（含空槽）**，不是有效灯数：选择概率的分母是 16，只数有效灯会让
  bistro 12 灯 + 4 空槽偏亮 `16/12 = 1.33×`；这一条已在 `rtgi_di_initial.comp.slang` 的循环里
  用 `++M` 在 color 判据之前钉住。
- 🔴 **没有 reservoir / temporal / spatial / pairwise MIS**（Stage 3b）；`rtgi_di_out` 本刀
  **没有任何消费者**，不写 `rtgi_fixed` / GI 附件。
- 依赖与拒绝：`rtgi.di=true` 必须 RT 能力齐备（恒前置，TLAS 恒在）且图里有 deferred light +
  完整 G-buffer 契约；不满足 = 拒启动并点名（`computeFeatureActivation`），不静默回落。
- 门关 = 装饰器不调 ⟹ 附件/pass 不落图；节点体构造首行早退 ⟹ 零分配/零 shader object。
- 验收：`just test` 的图声明用例（插入位置/输入 4 条/格式/scale/跳过条件两态、`expectCompileOk`）
  + 源树契约（灯采样契约/RIS/TLAS/直出，反向禁止 reservoir/GI 附件）+ 门开 shot 非全零 +
  门关日志无 `rtgi: di initial`；`just gates` 全绿。
- 已知偏离：`rtgi_di_out` 无消费者（Stage 3b 才接）；初始样本没有 MIS/permutation sampling；
  灯选择概率是均匀 1/16（标准默认 local 8 + infinite 1 + env 1 + BRDF 1 的多类 MIS 未接）；
  方向光没有面光源 shaping（Stage 1 scope cut）。
- 读数（只记录，不设画质阈值）：wetground 机位、门 `rtgi.di` 开，采集 `rtgi_di_out` 的
  `dyi000.png`：1280×720，非零像素 **5.77%**（线性 DI 数据图，不是交付 tonemap 图）。
  ⚠ `imgqa rtgi-dolly` 的 G5 会报压黑比 94.2%——这是**预期**：G5 按交付后缓冲的 tonemap
  形态判"整幅削顶/压黑"，而 `rtgi_di_out` 是稀疏线性数据；该读数的用途只是"pass 真的在写
  非零值"，不是画质/成片判据。Stage 3b 接消费者后再用成片读数。

### Stage 3b：DI reservoir 存储 + 独立 final shading（已落地 2026-11-12）

- **reservoir 契约**（两张 full-res RGBA32F）：
  · `rtgi_di_res0 = (lightIndex, sampleU, sampleV, weightSum)`
  · `rtgi_di_res1 = (M, targetPdf, visibility, age)`
  `sampleU/V` 本刀恒 0（点光/方向光是 delta，面光后续才用）；`age` 恒 0（Stage 4）。
  🔴 **本刀只分配一对**；Stage 4 才加 3 缓冲乒乓。
- **pass 序**（都插在 deferred `light` 之前）：
  `rtgi_di_initial`（读 G-buffer + TLAS + DI 灯 buffer → 写 res0/res1；RIS 的 M 数**全部 16 槽**，
  空槽也占一格；对选中灯追一根初始可见性）→ `rtgi_di_final`（读 res0/res1 + G-buffer + DI 灯
  buffer → 重算 BRDF/样本 → 写 `rtgi_di_out`；**不追任何射线**）。
- **估计量**：`O = BRDF·cos · sample.radiance · visibility · weightSum / (targetPdf·M)`；
  final 从 reservoir 重建同一套灯样本，不存已算好的 O。
- **不做**（Stage 4）：temporal/spatial reuse、final visibility reuse、MIS。`rtgi_di_out` 仍无
  消费者（Stage 4/5 才接）。
- 门关 = 三张附件（res0/res1/out）与两条 pass 都不落图；两个节点体构造首行早退。
- 验收：图声明用例（三张附件规格、initial→final→light 序、输入/输出条数、门关三张+两条都不在、
  坏图两条跳过）；源树契约（initial 写 res0/res1 且 M 自增在 color 判据前、final 读 reservoir/
  调 Stage 1 采样/写 out、final 0 次 `TraceRayInline`）；`just test`/`test-gpu`/`gates` 全绿；
  门开 smoke `errors=0`、`rtgi_di_out` 非全零；门关 smoke 0 条 DI 行。
- 已知偏离：无 reuse/MIS；reservoir 单 buffer（不是标准 3 缓冲乒乓）；final 不重追可见性；
  `rtgi_di_out` 无消费者。

## Stage 4a（已落地 2026-11-12）：reservoir finalization + temporal reuse + 全分辨率表面历史

- **reservoir 语义改成标准形态**（这一层先改）：`weightSum` 在 initial 的 RIS 期间是**原始权重和**，
  `diReservoirFinalize` 之后变成 **inverse PDF**（`raw / (targetPdf · M)`）；final shading 因此直接
  `O = BRDF·cos · radiance · visibility · weightSum`（不再除）。Combine 按规格 §1.2 的合并式：
  `risWeight = targetNew · incoming.weightSum · incoming.M`、
  `M += incoming.M`、`weightSum += risWeight`、选中时整组拷样本属性。
  代数唯一来源 = `kdx/shaders/rtgi_di_reservoir.slang`（零绑定 leaf）；GPU op21 对拍 pack/unpack/
  combine/finalize（含零分母）。
- **三条 pass**（都插在 deferred `light` 之前）：
  `rtgi_di_initial`（RIS + 初始可见性 + `diReservoirFinalize` → 写 res0/res1；同时写 surf0/1）
  → `rtgi_di_temporal`（重投影 + 表面历史遮挡校验 + 标准 combine/finalize → 写 tmp0/1）
  → `rtgi_di_final`（读 tmp0/1，重建样本，直接乘 finalized weightSum → 写 `rtgi_di_out`）。
- **表面历史**（全分辨率）：`rtgi_di_surf0 = (viewDepth,0,0,0)`（`sceneViewDepth`）、
  `rtgi_di_surf1 = (N.xyz, valid)`（**4c-1 起改成** `surf0=(P,valid)` / `surf1=(N,viewDepth)`，
  见下一节）；上一帧 = `rtgi_di_surf_hist0/1`（`history = true`）。
  reservoir 的历史 = `rtgi_di_hist_res0/1`（**4a 时**源 = temporal 输出；4b 起改成 spatial
  输出，见下一节）。帧末 4 条 commit blit：tmp→hist、surf→surf_hist。
- **跨帧形态与规格的差别（刻意）**：规格是 3 个 structured buffer 下标轮转；本仓走渲染图的
  `history = true` 附件 + 帧末 commit blit（与 GI 链同一机制）。两者表达同一件事（本帧结果
  成为下一帧历史），差别只在"轮转靠下标还是靠图的重命名"。**不要**为了"对齐 3 缓冲"再加一套
  buffer 机制：那会让历史同时有两份真相源。
- **temporal 的已知偏离**（4a 时）：① 灯索引映射是 **identity**（固定 16 槽、灯集合不变才
  成立；条件一变旧索引会指到别的灯，不崩不报错）；② 单次重投影、无 9 邻域搜索；③ 无 permutation
  sampling（②③ 在 4c-1~4c-3b 期间不成立，**4c-3c 起重新成立**：换回论文口径的单像素重投影）；④ 无 bias correction（朴素 Finalize）；⑤ 历史窗长写死 20（装配层常量，不走配置）；
  ⑥ `maxHistoryLength` 当时写成"按 **age** 拒绝历史"（`age >= maxHistoryLength → 丢历史`）。
     🔴 **这条是偏离写法，4c-2 已删除**：按规格（§4.2）`age` 是**可见性信息是几帧前生成的**
     （`StoreVisibility` 归零），不是 reservoir 寿命；历史长度只由
     `historyLimit = maxHistoryLength · cur.M` 的 **M 钳制**承担。见 Stage 4c-2。
     ⚠ 2026-11-13 起 `age` 改为**样本年龄**，并新增本仓自定的 `kMaxSampleAge = 32` 上限
     （规格 §4.2 / §9 第 31 行）——那与这里当年那条"按 maxHistoryLength 拒绝"不是一回事。
- **遮挡那一档：保 `M`、清样本（2026-11-14 改，规格 §2.4 / §4.1 / §4.2 / §7 / §10.2）**。
  上面「做」那一段原来的写法是"选中样本被遮住 ⟹ 两张图写 `uint4(0,0,0,0)`"，也就是把候选数
  和样本一起清零。这两件事其实不同轴：`M` 说的是"这块面积本帧数过几条候选"，样本说的是
  "本帧有没有一条可用的"。合并的代价落在 temporal：它的 `historyLimit = 窗长 · cur.M` 与
  bias correction 的 `t̂·cur.M` 都吃 `M`，于是一个"选中灯被遮住"的像素会把整条历史链每帧从头
  重建（旧写法下 `historyLimit` 恒 0）。改后：initial 的遮挡分支编码一条"只有 `M`"的 reservoir
  （`diReservoirCountOnly`，样本四格与 `age` 全 0），temporal 的入口判据相应从四条有效性换成
  一条候选数判据（`diReservoirHasCandidates`）。**没有**放宽 `diReservoirIsValid`：spatial 与
  final 仍然按四条拒这一档（拿 `lightIndex = 0` 去取一条不存在的灯 = 错画），而它进合并时权重
  增量恰为 0、按严格小于的选中判据永远选不中自己 ⟹ 只有候选数流得过去。
  ⚠ 一条连带后果：spatial Basic 第二轮的 `piSum += ps · 邻居.M` 现在会带上被遮挡邻居的 16
  （旧口径恒 0）—— 那里"无效邻居也进分母"本来就是规定（规格 §7），变的只是那条邻居的 `M`。
  判据：`tests/test_restir_gi.cppm` 的 DI 源树契约（initial 遮挡分支不许再写 `uint4(0,0,0,0)`、
  temporal 只准问候选数、spatial/final 连 `diReservoirHasCandidates` 都不许出现）+
  `tests/test_restir_gi_algebra.cppm` 的 op21 **sub 15**（"只有候选数"那条流唯一能吃真模块代数
  的地方：它接到历史 / 首条随机数换值同解 / 两边都没选中时输出仍过不了 `diReservoirIsValid`）。
- **首帧 / 换代保护**：temporal 每帧读四张历史图的 generation（与 `restir_temporal` 同一机制），
  首帧或任一代变 ⟹ push `historyValid = 0` ⟹ shader 原样写 cur。⚠ 不挡的话新分配 RT 的
  **未定义内容**会被当成合法历史（不崩、不报错，偶发一个垃圾样本）。
- **逐位等价自证**：`historyValid = 0` / 出画 / 表面不匹配三支**原样写 cur**（不重新归一化）
  ⟹ 该档下 temporal 的输出与 Stage 3b 的 initial reservoir 逐位相同，final 的 `rtgi_di_out`
  因此与 Stage 3b 同口径。
- 门关 = 11 张附件 / 三条 pass / 四条 commit 全不落图；三个节点体构造首行早退。
- 验收：`just test`（图声明用例：11 附件规格、initial→temporal→final→light 序、输入/输出条数、
  commit 源=tmp 且配对、门关全不在、坏图两条跳过、`expectCompileOk`；源树契约：finalize 在
  写 reservoir 之前、temporal 调 combine/finalize/`readTaaPrevViewProj`/表面历史且 **0 次**
  `TraceRayInline`、final 不除 target·M）+ `test-gpu` op21 + `just gates` + 门开/门关 smoke。
- 读数（只记录，无画质阈值）：`rtgi_di_out` 非零像素 / 均值 → 任务报告。

## Stage 4b（已落地 2026-11-12）：spatial reuse + 一根 final visibility

- **四条 pass**（都插在 deferred `light` 之前）：
  `rtgi_di_initial`（RIS + 初始可见性 + finalize → res0/1 + surf0/1）
  → `rtgi_di_temporal`（重投影 + 表面历史校验 + combine/finalize → tmp0/1）
  → `rtgi_di_spatial`（**1 邻居**空间复用 → spatial_res0/1）
  → `rtgi_di_final`（读 spatial_res0/1，重建样本，**对最终样本追一根 final visibility**，
  乘 finalized weightSum → `rtgi_di_out`）。
- **spatial 的口径**（规格 §5.1 的 DI spatial 默认档）：
  1 样本 / 半径 32 个**全分辨率**像素 / 法向 `dot >= 0.5` / 线性视深相对差 `<= 0.1` /
  完整材质相似（`restirGiSameSurfaceKey`）。邻居下标 = 8192 项归一化圆盘表（与 GI spatial
  **同一份表**、同一个 `makeRestirNeighborOffsets`）× 半径，再**反射夹回**
  （反射夹回，与 `restir_spatial.comp.slang` 同一条式子；规格 §2.7 / §3.3）。
  合并代数 = 与 temporal 同一个 leaf（`empty → combine(center,0.5) → combine(nb,random) → finalize`）。
  🔴 与 GI spatial 的三处**刻意不同**：无 Jacobian（DI 的 reservoir 是灯索引 + UV，没有次级面
  方向密度）、无 bias correction（四条 DI pass 统一朴素 Finalize）、半径单位是全分辨率像素。
- **final visibility**：final 对最终被选中的样本追**一根**射线（点光到灯位置、方向光沿
  `toLight`；`TMin = 0.001`），乘进 O。reservoir 里的 `visibility` 字段**保留**（合并时被拷），
  但 final **不读也不写回**它 —— 本刀没有 final visibility reuse（Stage 4c）。
- **附件 13 张**：initial / tmp / spatial reservoir 各 ×2（moment 档、storage、无历史）+
  当前表面 ×2（signal）+ 上一帧 reservoir ×2 / 表面历史 ×2（`history = true`、无 storage）+
  `rtgi_di_out`（signal）。
- **帧末 4 条 commit**：reservoir 的源 = **spatial 输出**（本帧最终），surface 的源 = 本帧表面。
  与规格 §6.2 的 `TemporalAndSpatial` 档"下一帧 temporal 读上一帧 spatial 输出"同构，也与 GI 链
  `kRestirCommitsSpatial` 同一条裁决。⚠ 提交 tmp 会让 spatial 的贡献永远进不了下一帧；
  提交 initial 会把时域累积每帧重置 —— 两者都不报错，只有图声明用例那条断言分得开。
- 门关 = 13 张附件 / 四条 pass / 四条 commit 全不落图；四个节点体构造首行早退
  （spatial 连邻居偏移表都不建）。
- 验收：`just test`（图声明用例：13 附件规格、initial→temporal→spatial→final→light 序、
  spatial 输入 6 / 输出 2、final 读 spatial 且不读 tmp、commit 源=spatial、门关全不在、
  坏图两条跳过、`expectCompileOk`；源树契约：spatial 用邻居表 + 反射夹回 + 两条标准判据 +
  combine/finalize 且 **0 射线**，final **恰好 1 条** `TraceRayInline` 且不读 `r.visibility`）
  + `test-gpu` + `just gates` + 门开/门关 smoke。
- **spatial 的逐位等价自证（结构论证，不是读数）**：邻居与当前像素**完全相同时**（同 reservoir /
  同面），`combine(state,center,0.5)` 与 `combine(state,nb,random)` 吃的是同一条 finalized
  reservoir、同一个 `targetNew`，`M` 与 `weightSum` 各加一份、`finalize` 再除一次
  `targetPdf·(2M)` ⟹ 实数域恰好等于 temporal 的单份结果；float32 域只差"除一次再乘一次"的
  舍入（相对 ~1e-7）。这与 GI spatial 的 `M` 双计**不是**一回事：DI 的 finalize 除以 `M`，
  两份同值候选等于把同一均值算两遍，不是有偏。本刀**不**为它造端到端读数（wetground 场景
  只有 1 盏 DI 灯、邻居几乎总是同面，"逐位"读数分不开舍入与算法），判据留在代数这一层。
- 读数（只记录，无画质阈值）：`rtgi_di_out` 非零像素 / 均值 → 任务报告。

## Stage 4c-1（已落地 2026-11-12）：9 邻域 temporal + M 钳制 + basic bias correction + worldPos 表面历史

- **不新增 pass / 附件**（图仍是 13 附件 / 4 pass）；只改 `rtgi_di_temporal` 与表面历史的打包。
- **表面历史新契约**（写端 = `rtgi_di_initial`，读端 = temporal）：
  · `surf0 = (prevWorldPos.xyz, valid)` —— valid 在 **surf0.w**（>0.5）；
  · `surf1 = (N.xyz, viewDepth)` —— view-space z（`sceneViewDepth`）。
  改版原因 = basic bias correction 要在**上一帧那个面**上求 `temporalP`，那个面需要世界位置。
  🔴 读端只准看 `surf0.w` 判有效；`surf1.w` 现在是视深（4a 的旧写法不许回来）。
  ⚠ worldPos 存在 **rgba16f** 里（格式未变）：相对精度 ~1e-3，`temporalP` 是选择权重、对这点
  误差不敏感；如果将来发现边界处闪烁，先查这里再考虑换 moment 档（那会改 13 附件里两张的格式）。
- **单像素重投影**（论文口径；本批 4c-3c 起）。4c-1 当时做的是**参考实现特有的 9 邻域**：
  `prevPos = round(重投影像素)`；`i == 0` 用 `prevPos` 本身，`i = 1..8` 加
  `int2((u01 − 0.5) · 4)` 抖动（x/y 两路独立随机）；越界/天空/表面不匹配 → continue；
  **第一条匹配表面就 break**。该机制已删除（理由与判决见 Stage 4c-3c / 规格 §9 第 29 行），
  现在 `prevPos` 是唯一候选，表面不匹配 ⟹ 原样写 cur（与 4a 的"历史无效"同一支，逐位等价
  那一条仍在）。
- **M 钳制**：`historyLimit = min(0x3fff, uint(maxHistoryLength · cur.M))`
  （⚠ 那层位宽上限 2026-11-14 已删：`cur.M` 恒 16、窗长 ≤ 20 ⟹ 上限 320，`min` 永不触发；现规格 §4.2 只留 `窗长 · cur.M`）；
  `hist.M = min(hist.M, historyLimit)`；`prevM` 用**钳制后**的值；`age += 1` 后再判
  `age >= maxHistoryLength`（**4c-1 当时的写法；4c-2 已删除这条 age 拒绝**，见 Stage 4c-2）。
- **basic bias correction**：Combine 从空起（`state = empty; combine(cur,0.5,cur.targetPdf);
  combine(hist, random, tHist)`），然后
  `pi = state.targetPdf`、`piSum = state.targetPdf · cur.M`；
  在**上一帧面**（`prevP/prevN/prevV`，来自表面历史）上现算 `temporalP`；
  `pi = selectedPrevious ? temporalP : pi`、`piSum += temporalP · prevM`；
  `diReservoirFinalizeBiasCorrected(state, pi, piSum)` =
  `weightSum · pi / (targetPdf · piSum)`（分母 0 ⟹ 0，与规格 §4.2 的 finalize 同式）。
  历史无效/出画/表面不匹配三支**不走** bias correction（原样写 cur）。
- **已知偏离**：① `temporalP` 用的是**当前**帧材质（表面历史没有上一帧材质 G-buffer —— 与 GI
  链 temporal 同一条裁决）；② 灯索引映射仍是 **identity**（固定 16 槽、灯集合不变才成立）；
  ③ 窗长仍写死 20（装配层常量，不走配置）。
- 验收：`just test`（源树契约：单像素重投影 —— `prevPos` 是唯一候选、无 9 邻域循环/抖动/
  `foundNeighbor`/`break`；4c-1 当时验的是 9 次循环/i==0 不偏移/抖动半径 4/break，4c-3c 换成
  反向判据、`historyLimit` →
  `min(hist.M,…)` → `prevM` → `age++` → `age>=max` 的**顺序**、`pi`/`piSum`/`temporalP`/`prevM`、
  `diReservoirFinalizeBiasCorrected`、surf0/surf1 新契约且旧写法不回来、0 次 `TraceRayInline`；
  图测试 13/4 不变）+ `test-gpu`（op21 新增 bias-corrected 四档：选中/不选中/piSum=0/pi=0）
  + `just gates` + 门开/门关 smoke。
- 读数（只记录，无画质阈值）：`rtgi_di_out` 与 Stage 4b 对照 → 任务报告。

## Stage 4c-2（已落地 2026-11-12；其中 **visibility 打包 / final visibility reuse** 已于 2026-11-13 删除）：规格位打包 + final visibility reuse + spatial 三参数 + 灯 hash

> ⚠ **本节是历史记录**：reservoir 的可见性字段、`StoreVisibility`/`ReuseVisibility`、final 的
> 复用分支与 `age` 的可见性年龄语义**已于 2026-11-13 删除**（净室口径，判决 = scope cut，规格
> §9 第 31 行）。下面描述的是**当时**的实现与**删除前**测的读数；现状（六字段 reservoir、
> `res1=(M,age,0,0)`、final 每帧追一根、`age` = 样本年龄 + 上限 32）见 §3 偏差表与规格 §4.4。

- **reservoir 的线上表示 = 两张 `rgba32_uint`**（通道表见规格 §2.4；2026-11-13 换成本仓
  自己的编码，函数 = `diReservoirEncode`/`diReservoirDecode`）：
  · `res0 = (asuint(weightSum), asuint(targetPdf), lightIndex, uvPacked)`（**未变**）
  · `res1 = (vis 3×8-bit, uint32(M), 两路 int16 距离, uint32(age))` —— **2026-11-13 已删除**，
    现为 `res1 = (uint32(M), uint32(age), 0, 0)`；后两格保留恒 0。
  · 🔴 **为什么必须是 UINT 图**（`kRtgiDiReservoirFormat = "rgba32_uint"`）：位型经帧末
    `vkCmdBlitImage` 提交，浮点图的 blit 不承诺 NaN/负零/denormal 位保持；整数图同格式
    NEAREST blit 是逐位拷贝。`asfloat/asuint` 只准出现在 `rtgi_di_reservoir.slang` 内部。
  · **没有有效位**：`diReservoirIsValid` 解码后现算 `M>0 && targetPdf>0 && weightSum>0 &&
    lightIndex<maxLights`（kill 过（`weightSum=0`）的样本因此算无效，见规格 §7）。
  · 新增 `diReservoirStoreVisibility`（8-bit 量化 + 距离/年龄归零 + 可选 kill 保留 M）与
    `diReservoirReuseVisibility`（`age∈(0,maxAge] && length(spatialDistance)<maxDistance`）；
    `diReservoirCombine` 选中时**一起拷** visibility / spatialDistance / age（4b 漏了最后一格）。
    🔴 **以上三个函数/字段已于 2026-11-13 删除**；`diReservoirCombine` 现在只拷 `age`。
- **final visibility reuse**（标准 `finalVisibilityMaxAge=4` / `finalVisibilityMaxDistance=16`）：
  final 先试复用，命中 ⟹ **0 射线**、age/dist 不动；未命中 ⟹ 追**一根**、`StoreVisibility`
  （age/dist 归零）、`enableVisibilityShortcut=false`（0 可见性也保留样本）。更新后的
  reservoir 写到**新的一对 `rtgi_di_shade_res0/1`**，帧末 commit 的源从 spatial 改成 **shade**
  —— 不这样改，`StoreVisibility` 的归零永远提交不出去、reuse 恒不触发（不报错）。
  🔴 **复用分支与 shortcut 已于 2026-11-13 删除**：final 现在**每帧无条件追一根**，写回 shade
  的是**原样** reservoir；commit 源仍是 shade（保留这条边只为通道位置单一，不是"只有 shade 存更新"）。
- **spatial 的邻居筛选（2026-11-13 起 = 论文口径）**：邻居数恒 = `min(numSamples, 32)`，
  不随中心 `M` 变化；邻居只按表面/材质/有效性筛选。参考实现那套
  `numDisocclusionBoostSamples` / `targetHistoryLength` / `discountNaiveSamples`
  （`M` 低时提高邻居数、`M ≤ 2` 的邻居跳过）是它在画质问题之后补的启发式、论文没有，
  **已删除**（判决 = 多余机制已删，规格 §9 第 26 行：push 三字段、`NAIVE_SAMPLING_M_THRESHOLD`
  与两条分支一并移除，push 36B → 24B）。每个邻居当时还会 `r.spatialDistance += 未夹回的 offset`；
  这一行**已于 2026-11-13 随可见性复用删除**（规格 §9 第 31 行）。
- **灯集合身份 hash**：`diLightIdentityHash(lights, count)`（纯函数，零设备；定义在
  `vkresources_di_lights.cppm`）只 hash **身份字段**：`count` + 每灯 `color` + `params.x`
  （范围）+ `params.y`（类型）。**不含 `position` / `direction`** —— position 是相对
  `RenderOrigin` 的（origin 每帧 snap 到阴影纹素粒度并跟相机走），direction 可能随太阳动画
  转，两者都不改变「索引 → 哪一盏灯」。`updateDiLightBuffer` 写完用它对 **n 个逻辑灯**算，
  存进 `Resources::diLightContentHash()`；temporal 每帧读，与上一帧不同（且上一帧非 0）⟹
  `historyValid=0` 并打一行日志。这是**偏离**（规格是灯索引翻译表，§9 第 13 行），理由 =
  丢一帧历史比维护翻译表便宜。残余风险 = 同槽换「类型/颜色/范围全同、位置不同」的灯不会
  触发重置（历史权重错几帧，不崩、不报错）。
- 图：附件 13 → **15**（加 shade 两张，moment 档、full-res、storage、无历史）；pass 仍四条；
  commit 仍四条（reservoir 源 = shade）。门关 = 15 附件 / 4 pass / 4 commit 全不在。
- 验收（**删除前**的口径，留作历史）：`just test`（源树契约：位布局四组位移/掩码、符号扩展、
  store/reuse 语义、combine 三件套、temporal `spatialDistance += (histPos - prevPos)`、
  spatial 邻居数 = `min(numSamples,32)` + 只按有效性筛选（无 boost/discount，2026-11-13 起）/
  未夹回 offset、final reuse 先于 trace 且 0 可见性不 discard、写 shade、图 15/4/4 +
  commit 源 = shade）+ `test-gpu`（op21 重写：pack 位布局 / unpack 手工解码 / combine /
  store 三档 / reuse 七档 / finalize / spatial 自证 / bias-corrected 四档）。
  2026-11-13 删除复用后：store/reuse 两档变成"不适用"空槽（编号不复用），反向往反锚点
  = `tests/test_restir_gi.cppm`。
- **`age` 的语义（4c-2 当时）**：`age` = 「可见性信息是几帧前生成的」。final 每次重新追可见性
  都会 `StoreVisibility`（`age/dist` 归零），稳态 age 在 0..4；所以 4a/4c-1 那条
  `age >= maxHistoryLength → 丢历史` 已删除，历史长度只由 M 钳制承担。⚠ 因此「maxAge=0 档应与
  4c-1 逐字节等价」这个预期**不成立**（提交的 reservoir 里 age 每帧归零、visibility 换成 final
  现追那份、dist 归零）。正确锚点 = op21 位级对拍 + final 着色表达式源码级未变 + 首帧路径同式。
  🔴 **2026-11-13 起 `age` 改为样本年龄**（initial 0、temporal +1、>32 丢历史）；上述可见性年龄
  读数是**删除前**测的，不再代表现状。
- **读数口径（删除前测的，留作历史）**：`rtgi_di_out` 与 4c-1 同机位对照只记录不设阈值
  （visibility 复用会让 0 可见性样本多活几帧）。⚠ **跨进程不逐位同**：帧锚点/绝对帧号进随机数，
  同二进制两次运行实测 3,549 / 3,686,400 字节不同（max 15、mean 0.001）—— 这是仪表噪声，别拿
  跨进程逐字节比对当判据。
- **量化误差（4c-2 当时）**：换编码后只剩**可见性每通道 8 位**一项（步长 1/255 ≈ 0.0039）；
  2026-11-13 删除可见性后，编码**全部无损**（UV 16+16 定点除外），解码→编码逐位幂等。

## Stage 4c-3a（已落地 2026-11-12；其中 ①② 已于 2026-11-13 删除）：permutation sampling + boiling filter + spatial Basic

> ⚠ **本节是历史记录**：①（permutation sampling）随 Stage 4c-3c 删除，②（boiling filter）随
> 2026-11-13 的净室删刀删除（规格 §9 第 30 行）。下面描述的是**当时**的实现与**删除前**测的读数，
> 不要当成现状读；现状见 §3 偏差表的 temporal 那两行。

- **范围裁决（不是 scope cut）**：`TemporalAndSpatial` 默认档 = temporal
  `enablePermutationSampling=true`、boiling `enable=true/strength=0.2`、spatial
  `biasCorrectionMode=Basic`。这三件是本刀。**pairwise MIS 不是默认档**（默认是 Basic），
  它和（当时还没接、**已于 2026-11-13 删除的**）`enableVisibilityShortcut`、ray-traced 纠正
  一起留到 **4c-3b**；ray-traced 还受 previous TLAS 架构约束。
- **① temporal permutation sampling —— 已删除（4c-3c）**：当时的做法是
  `jenkinsHash(frameIndex)` 作 `uniformRandomNumber`（`rtgi_hemi.slang` 的六行整数哈希）、
  9 邻域里**只对 `i == 0`** 的 idx 在表面读取之前置换（4×4 块内双射，偏移 ±3）。
  它只为"9 邻域搜索的起点轮转"服务：搜索一删，置换就没有消费者（`jenkinsHash` /
  `diApplyPermutationSampling` 都已删除）。详见 Stage 4c-3c 与规格 §9 第 29 行。
- **② temporal boiling filter —— 已于 2026-11-13 删除**（论文没有这条机制；规格 §9 第 30 行）。
  当时的做法（历史记录，**不在代码里**）：
  判据 = `diReservoirBoilingWeight`（`weightSum`，**不乘 luminance**，与 GI 刻意不同）+
  `diReservoirShouldBoil`（`weight > average · (10/clamp(strength,1e-6,1) − 9)`；strength 0.2
  ⟹ **41×**）。位置 = temporal 合并**之后**、写 tmp **之前**；**所有分支**都过过滤（含"历史
  无效原样写 cur"），命中 = `diReservoirEmpty()`（M 一起清）。
  🔴 **早退形态重构**：`main` 只做 `inBounds` + `temporalResample(p)`（所有早退改成 return 值）
  + 组内归约 + 过滤 + 统一写；越界线程照样过两条 `GroupMemoryBarrierWithGroupSync`（权重写 0、
  不写 storage）。`boilingEnabled` 是**组内一致**的分支 ⟹ 关时连 barrier 都不发。
- **③ spatial Basic bias correction**（= 规格 §4.3 的 Basic 段）：
  第一轮 `cachedResult |= 1u << i`（在 surface/material 判据之后、**邻居有效性判据之前** ——
  无效 reservoir 的邻居仍进第二轮分母）、`selectedIdx` 记录 RIS 选中项；
  第二轮只走 `cachedResult`，在**邻居面**上重建被选样本算 `ps`（位置/法向取邻居面，材质/视线
  取当前 —— 与 GI spatial 同一条已知偏离），`pi = selectedIdx==i ? ps : pi`、
  `piSum += ps · neighbor.M`（初值 `state.targetPdf` / `state.targetPdf · self.M`），最后
  `diReservoirFinalizeBiasCorrected`。**不做** pairwise MIS（`canonicalWeight` 不进结构体）。
- 自证：`pi = targetPdf`、`piSum = targetPdf · M` 时 bias-corrected finalize 与朴素 finalize
  同值 —— 记为 op21 子模式 10（非端到端读数）。
- 图不变（15 附件 / 4 pass / 4 commit）；本刀只改 push 与 shader 内部。
- 验收（**历史**）：源树契约（两条 barrier/无顶部 return/过滤在 store 前/`cachedResult`/
  `selectedIdx`/`pi/piSum`/`ps` 在邻居面/`FinalizeBiasCorrected`/无 `canonicalWeight`·`Pairwise`；
  置换那几条已换成反向判据，见 Stage 4c-3c）+ op21（boiling 七档、bias 同值自证；permutation
  双射 16 档已随该机制删除）+ `just gates` + 门开/门关 smoke。
  ⚠ 这几条在 2026-11-13 之后**不再成立**：两条 barrier / "无顶部 return" / 过滤在 store 前 /
  boiling 七档都随沸腾过滤删除，现行判据是"没有 barrier、守卫首行早退、sub9 保留槽恒 0"。
- 读数（只记录，无阈值，**均为删除沸腾过滤之前测的**）：`rtgi_di_out` 与 4c-2 对照 → 任务报告。
  预期会变（permutation 改历史采样、boiling 杀高权重闪光、spatial Basic 改归一化），
  **不调参压回去**。⚠ 如今 permutation 与 boiling 都已删除，这些读数只作历史对照。

## Stage 4c-3b（已落地 2026-11-12；其中 **visibility shortcut 已于 2026-11-13 删除**）：pairwise MIS + visibility shortcut（**都非默认档**）

> ⚠ **visibility shortcut 已删除**（随可见性复用下线的同一刀；配置键 `rtgi.di_visibility_shortcut`
> 与 final 的 `discardIfInvisible` 消费面一并移除，规格 §9 第 31 行）。下面涉及 shortcut 的
> 描述与读数 = **删除前测的**历史记录；pairwise MIS 仍现行（默认 false）。

- **范围裁决**：这两件都是**非默认 mode**。标准默认档 =
  spatial `biasCorrectionMode = Basic`、`enableVisibilityShortcut = false` ⟹ 两个新键默认
  **false**，默认路径与 4c-3a **逐位相同**（Basic 路径一个字符未动、`diReservoirCombine` 的
  `targetNew·weightSum·M` 左结合顺序未动、`canonicalWeight` 不进打包）。
- **配置键**（`kdx/base/config/runtime_config*.cppm`，相邻放 `rtgi.di` 后面）：
  · `rtgi.di_pairwise`（默认 **false**）：spatial 的 `biasCorrectionMode` 选 0/1；
  · `rtgi.di_visibility_shortcut`（默认 **false**）：final 的 `discardIfInvisible`。
    🔴 **该键已于 2026-11-13 删除**（final 不再有 shortcut 的消费面）。
  两者都**不蕴含/不改变** `rtgi.di`（只选 mode/语义，不控制 pass 在不在图里）。
- **reservoir 契约**：`DiReservoir` 加 `float canonicalWeight`（**pass 内暂存**，`res1.z/w` 仍 0、
  不上历史、`diReservoirCombine`/`diReservoirStream` 选中时都不拷）；新增纯函数
  `diMFactor` / `diPairwiseMisWeight` / `diReservoirStream`（= 规格 §4.3 的流式复用）/
  `diReservoirStreamNeighborWithPairwiseMIS`（两步 MIS：`w0`/`w1` balance、
  `M = neighbor.M·min(MFactor…)`、`canonicalWeight += 1−w1`）/
  `diReservoirStreamCanonicalWithPairwiseStep` / `diReservoirFinalizePairwise`
  （分母 = `targetPdf·max(1, validSpatialSamples)`）。
- **spatial pairwise 分支**（`biasCorrectionMode == 1`）：邻居数/判据与 Basic 同（表面/材质/
  有效性，无 boost/discount）；四个
  target 在**对应面**上现算（`neighborAtCanonical` / `neighborAtNeighbor` /
  `canonicalAtNeighbor` / `canonicalAtCanonical`，不偷懒复用 `targetPdf`）；`validSpatialSamples`
  在有效性判据之外自增（**无效 reservoir 也计入**）；邻居全部流完后补一次 canonical、再 pairwise
  finalize；以 `return` 收口 ⟹ 不会与 Basic 两轮同时跑。随机数流与 Basic 分开（53 / 7001 / 7777）。
- **final shortcut（已删除，2026-11-13）**：当时只在「未命中复用、现追一根」的分支里
  `StoreVisibility(..., discard)`；默认 false = 0 可见性也保留样本。现在 final 每帧无条件追
  一根，没有 shortcut 分支。
- **ray-traced bias correction 仍不实现**：需要 previous TLAS（架构约束），文档写
  blocked-by-previous-TLAS，**不**写「已对齐」。触发条件与成本已记 **债-194**（等蒙皮动画再加，
  当前 Default 档不受影响）。
- 测试（**删除 shortcut 前**的口径）：op21 子模式 11–14（`diMFactor` 5 档、
  `diPairwiseMisWeight` 4 档、`diReservoirStream` 选中/不选中且 M 用 `sampleM`/
  canonicalWeight 不拷、pairwise 两步序列 2 档 + 可分辨性）；源树契约（两 mode、四 target、
  `validSpatialSamples` 顺序、leaf 六条纯函数）；`test_restir_di_stage2` 两键默认 false /
  显式 true / 不蕴含 `rtgi.di`。2026-11-13 之后：shortcut 那几条换成反向往返锚点
  （键/成员/`StoreVisibility` 名 `== npos`），`test_restir_di_stage2` 只剩 pairwise 一键。
- 默认路径逐位锚：两个键 false 时 `rtgi_di_out` 与 4c-3a **逐字节相同**（Basic 未改、
  `canonicalWeight` 不打包、push 多两格 0）；跨构建抓图有帧锚噪声，读数给同源码两次运行的
  噪声作对照。
- 读数（wetground、`rtgi_di_out`，只记录无阈值，**均为删除 visibility shortcut 之前测的**）：
  · **默认档 vs 4c-3a：0 / 3,686,400 字节不同**（把工作树 kdx/ 临时 stash 回 HEAD 重建 4c-3a
    源做同树 A/B；同源码两次运行也是 0 字节）⟹ Basic 路径确实没被动；
  · `di_pairwise=true`：与默认 159,370 字节不同（4.3%），max 255，mean 1.4656；非零 52810
    （默认 53285），mean luma 7.9526（默认 7.9634）；
  · `di_visibility_shortcut=true`（**键已删除，历史读数**）：与默认 176,772 字节不同（4.8%），
    max 255，mean 2.5405；非零 58876（6.39%），mean luma 5.4954 —— 0 可见性样本被丢弃，
    阴影更硬/背景更亮，符合当时的预期。

## Stage 4c-3c（2026-11-13）：DI temporal 换回论文口径的**单像素重投影**

- **动机**：4c-1 起的时域复用是**参考实现特有的**机制 —— 9 个抖动候选 + 第一条表面匹配就停
  + `i == 0` 的 permutation sampling。公开的 ReSTIR 论文只做**单像素重投影**（backward motion
  vector 找回同一个像素，表面匹配通过就复用）。这一刀把它换回论文口径。
- **行为变更**（预期之内）：DI 实验臂的画质会变（解遮挡处不再从邻居借历史 ⟹ 历史命中率下降、
  该处方差上升）。**判据不受影响**：DI 链产物无消费者，四张锚
  （默认 / `restir` / `restir_spatial` / `di`）必须与改动前逐位相同 —— 真变了就是动错了路径。
- **改了什么**：
  · `rtgi_di_temporal.comp.slang`：删 `kTemporalNeighborCount` / `kTemporalNeighborRadius` /
    抖动 / `foundNeighbor` / `break`，`prevPos` 成为唯一候选；删 `uniformRandomNumber` 与
    `push.enablePermutationSampling` 的消费。**保留**：重投影与出画判定、`prevClip.w` 作期望
    视深、`restirGiSameReceiverSurface` 表面匹配、M 钳制、`age += 1`、非法/无效历史原样写 `cur`、combine、
    basic bias correction、（当时还保留的）沸腾过滤 —— 后者已于 2026-11-13 删除。
    （当时"保留"的 `hist.spatialDistance += (histPos − prevPos)` 也已于 2026-11-13 随可见性复用删除。）
  · `rtgi_di_reservoir.slang`：删 `diApplyPermutationSampling`。
  · `rtgi_hemi.slang`：删 `jenkinsHash`（唯一消费者就是置换采样）。
  · C++：`kDiEnablePermutationSampling` 删除；push 字段 `enablePermutationSampling`
    当时**保留不删**（跨侧布局稳定，offset 20 由 `test_compute_push_layout` 钉着），装配层写 0
    并注明"本仓不消费"—— 该字段已于 2026-11-14 删除（从来没有消费者），
    `RtgiDiTemporalPush` 24B → 20B；启动日志改成单像素重投影口径。
- **不动**（当时的边界）：M 钳制公式、GI 侧、reservoir 位布局；`age` 语义与 final 的可见性
  复用判据当时也不动，**两者已于 2026-11-13 删除/改写**（规格 §9 第 31 行）。
  （当时"不动"清单里还有沸腾过滤；它已在 2026-11-13 的删刀里整条移除。）
- **验收**：`just reflect && just build`（doc-check / style 0 警告）+ `just test` +
  `restir_spec_checks` / `cleanroom_gate` rc=0 + 四张 DI 锚逐位不变（期望
  `a7f66306a94ffb6e` / `fdcc11dc781c1ef0` / `4f50c2348fcdcecd` / `a7f66306a94ffb6e`）+
  源树里 `jenkinsHash` / `diApplyPermutationSampling` 只剩测试的反向断言。
- **偏离登记**：规格 §9 第 29 行（判决 = scope cut；何时接回 = 需要更强的解遮挡处理时）。

### Stage 5a（已落地 2026-11-21）：DI 直出接 deferred light pass（第一个消费者）

- **接线**：`light.frag` 增 `[[vk::binding(57)]] rtgiDiOut`，门 = scene data `finalParams.y`
  （CPU 真值 = **图事实** `rtgiDiDecorated`，读取面 `rtgi.slang::readRtgiDiConsume`）；
  `rtgi_di_out` 是**出射 radiance**（`BRDF·cos·L·visibility·weightSum`），消费者**直接加**，
  不再乘 albedo/π。图侧 `planRtgiDi` 在 `light` 末尾追加 `rtgi_di_out` 的
  `sampleRead` 边（布局 eGeneral → SRO + “真有消费者”的声明）。
- **不双计的类型分家**：`fillLightData` 增 `pointLightsViaDi`（生产值 = `RtgiGridTuning::diConsume`）。
  > **阶段 0B（`docs/raster_di_plan.md`）更新**：前向 `lightArray` 现在**永远保留全部灯**
  > （定向 + 点光 + VFX 闪光），透明段与 `restir_init` 消费完整灯表；`diLightArray` 仍只留
  > 点光（定向槽零辐亮度）。不透明 `light.frag` 的点光双计改由 `shadeLights` 的
  > `skipPointLights` 门（`readRtgiDiConsume() > 0.5`）跳过前向点光；`restir_init` binding 24
  > 直接绑前向全量数组。
- **🔴 被跳过的槽必须显式写成零辐亮度灯**：`std::array<Light>{}` 的默认成员初值是
  intensity=3 / 近白（不是零）。按类型跳过之后，未写的槽会变成“一盏默认 3×白灯”；
  实测症状 = 配置里所有灯为 0，画面仍是白天。修法 = `fillLightData` 用 `zeroLight`
  （direction 取 (0,−1,0)，避免 `normalize(0)` 的 NaN）填满两个数组。
- **测试配置**：`qa/configs/di_point/`（用户 F1 机位、方向光/环境关、曝光 4、`rtgi.di=true`、
  `rtgi.realtime=false`、SH9 探针盒挪到场景外、`shadow.mode="none"` 做前向/DI 同光对照）。
  - 干净单灯（相机前方空地）实机：DI 臂有**点光阴影**、前向臂无（前向点光不吃 CSM 之外的
    可见性）⟹ 两臂亮度不同是**预期**，不是尺度错；零灯时 `rtgi_di_out` 逐像素为 0（已用
    `/shot attachment` 直读）。
  - **点代理不能放在发射体几何内部**：三只灯球的点放在球心时，可见性射线先打中球面/灯罩
    ⟹ DI 输出≈0；放到球下方或几何外才亮。这是“代理点必须在几何外”（或改面光源 + MASK
    alpha-test）的实测证据，不是 DI 算法错。
- **验收**：`just test`（图消费者边 + `fillLightData` 类型分家/零槽）、`just build`、
  门开 `qa/configs/di_point` 出图、零灯 `rtgi_di_out` = 0、单灯 DI 出图非零；`just gates` 全绿。
- **实机读数（本机 AMD 8060S / RADV，1280×720，`--start-frame 64`）**：
  · 出厂默认（`rtgi.di=false`）截图 sha256 前缀 **`649ede97`** = 文档记录的当代出厂锚
    ⟹ 门关路径逐位不变；
  · `qa/configs/di_point`（单点光在相机前方空地、方向光/环境关、曝光 4、shadow=none）：
    DI 开 = 纯黑 28.85% / p50 4.5 / p95 142.7；DI 关（前向点光）= 纯黑 5.34% / p50 62.5 /
    p95 162.2。**DI 更暗是预期**：前向点光没有逐点可见性（只吃 CSM），DI 有阴影；
    两臂的差异里包含“阴影”这一项，不能当尺度错读；
  · 零灯（三只点光 intensity=0）时 `/shot attachment=rtgi_di_out` 全黑；
  · 三只灯球的点代理放在球心时 DI 输出≈0（可见性射线先命中球面/灯罩）；放到球下方/几何外
    才亮 —— **代理点必须在几何外**，这是下一步面光源 + MASK alpha-test 的触发条件。
- **已知边界**：只接了点光；**透明段未接**（`transparent.frag` 没有 binding 57；bistro 出厂
  0 个 BLEND，故本刀不影响出厂图；有 BLEND 的场景开 DI 时点光会从前向数组移走而透明段不补
  ⟹ 透明物体丢点光，接透明段前别在 BLEND 场景开门）；面光/环境光/BRDF MIS 仍未接；
  前向点光本来就没有逐点可见性，DI 臂因此更暗、更物理；与 GI 初始样本的合一仍是下一步。

### Stage 5b（已落地 2026-12-20）：DI 直出时域累积（动态噪点根治）

- **症状**：夜景 + 11 灯 + DI 开、相机往返推拉，交付图（尤其中央水井井壁）有强烈动态噪点；
  `di=false` 时 `imgqa motion-noise` 井壁 `swingMean` 仅 0.00063。
- **根因三件**：① 单帧 `rtgi_di_out` 是单样本可见度（0/1 根射线），逐帧沸点；TAA 的 box5 硬
  裁剪把大方差历史夹回当前帧，时域累积被短路。② 重投影用 `round(prevUv*extent)`（偏半像素 +
  nearest）⟹ jitter 下历史在相邻纹素间硬跳，是把空间噪声重新注入时域平均。③ `updateDiLightBuffer`
  比较的是相对渲染原点的 `GpuLight.position`：相机移动触发 RenderOrigin snap 时被误判成全部
  灯整体平移，`diLightHistoryWeight()` 掉 0 ⟹ DI 历史每隔几帧清零。
- **修法**：
  · `rtgi_di_final` 新增直出同表面重投影**真均值累积**（2026-12-27 由固定 EMA α=0.05 改为
    `.a` 存历史长度的爬坡：`newLen = min(hw·hist.a + 1, 256.0)`、`alpha = 1/newLen`，上限 256
    帧；旧档首帧噪声衰减慢且稳态残留方差）：世界点经 `prevViewProj * motion` 重投影，历史
    `rtgi_di_out_hist` 用 4 点双线性按有效纹素归一化取样并同时加权 rgb 与历史长度；上一帧表面
    历史 `surf_hist0/1` 做表面匹配（法向点积 ≥ 0.9 + 视深相对差 ≤ 2%），不匹配/出画/首帧/RT
    换代/灯身份 hash 变回退当前帧；无效样本当作 `currentO=0` 进均值（平均可见概率）；天空
    `.a = 0`；
  · 图侧新增附件 `rtgi_di_out_hist`（history、无 storage）与帧末提交 `rtgi_di_commit_out`
    （`rtgi_di_out` → `rtgi_di_out_hist`）；
  · `updateDiLightBuffer` 增加 `renderOrigin` 入参，在 double 域比较「相对位置 + 原点」的世界
    位移（`FrameDrawList::renderOrigin` 提供本帧原点）⟹ 原点 snap 不再误触发灯位移动；
  · 顺带修 `rtgi_di_temporal` mode 2：上一帧面被挡（`diPrevFaceClear <= 0`）时**合并前
    `return cur`**，不再把 `temporalP` 乘 0 导致选中被挡历史时整条 `weightSum` 为 0。
- **实测（B50 / xe+ANV，`imgqa motion-noise`，1280×720 headless，0.5 m / 16 帧 / 4 cycles，
  FOCUS 水井）**：基线 `swingMean 0.01699` / `p95 0.04790` / `relP95 0.7156` →
  **0.00438 / 0.01589 / 0.2082**（mean −74%）；ALL `0.01536 / p95 0.05408` →
  `0.00884 / 0.04169`。静态对照井壁 `swingMean 0.00209`（cycles=2）。α=0.03 对比：
  井壁 mean 0.00372、p95 0.01558（尾部无改善、拖影风险更大，故保留 0.05；此段为旧 EMA 档
  历史读数，2026-12-27 已改为真均值上限 256）。
- **验收**：`just reflect`、`just build`、`just test`（2065/2065）、图拓扑/哈希锚/Lua plan
  等价测试同步更新。

### Stage 5c（下一步）：secondary surface shading 接 GI 初始样本

- 用 DI 对次级面的着色替换/补充 GI 的 K=4 余弦候选。
- 验收：GI no-spatial 读数与初始样本质量对照；`docs/restir_standard_adoption.md` §6 的
  噪声/瞬态读数；标准承认缺陷逐条给「符合/不符合/测不出」。

## 5. 别再重推的结论

- **DI 与 GI 的样本身份不同**：DI 的 reservoir 键是**灯索引 + 灯面采样 UV**，target 是
  `lum(BRDF·灯 radiance)/solidAnglePdf`；GI 的 reservoir 键是**次级面世界点 + 法向**，
  target 是 `lum(BRDF·次级面 radiance)`。两者不能复用同一个 reservoir 结构或 target 函数。
- **不能复用 GI 的 reservoir 做 DI**：GI 的 `RestirGiReservoir` 没有 lightIndex/sampleUV，
  也没有“灯选择概率”这个自由度；把它当 DI 用会把灯选择与面采样混成一件事，M 与 target 都失去意义。
- **confidence 依赖 DI**：2026-11-12 的 confidence v1（当前帧空间梯度）被静态读数否决
  （p99 0.47→2.49、W8 0.55→2.55；`git:docs/denoise_shape_plan.md` §0.5「2026-11-12 尝试」）。根因是
  标准的 confidence 吃**按灯索引跨帧比较**的梯度（梯度提取 → 时域滤波 → confidence 合成三 pass），
  而按灯索引比较需要 DI 的灯身份与上一帧数据。**先有 DI，
  再谈 confidence**；不要在半分辨率出口上继续加空间梯度/调 sensitivity。
- **灯模型不要换成 `flux/d²`**：本仓点光就是线性衰减；DI 采样必须与前向/延迟同一式，否则
  DI 一开画面换一套直接光，读数无法归因。
- **不要扩前向 `kMaxLights`**：DI 用独立 buffer；扩容会改反射生成物与出厂锚的输入。
