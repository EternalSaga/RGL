# 渲染共享底座计划：材质分账 / 重投影收敛 / 场景辐亮度场与缓存

> 状态：进行中 —— 2026-12-24 渲染模式匹配收敛已完成（唯一数值 `RenderMode` 通道：删除 `classFromStyle` / `surface_model` 字符串与 `material_styles` pattern 兜底，sidecar 显式 `render_mode` + 物理事实回落）；2026-12-23 W-B1 已完成（重投影纯数学单源，阶段 A 逐位零漂移）；2026-12-24 W-A1/A2/A3a/A3b 已完成（MaterialLobes 契约/派生 + 资产显式声明 + GPU 数据面 + 核心消费者接线）；2026-12-24 W-C1/C2 已完成（SceneRadianceField 纯契约 + 多弹射修正烘焙）；2026-12-24 W-B2 已完成（历史事件单源 + 世代快照 + velocity 多消费者）；2026-12-24 W-D1 已完成（图属 RT 多 mip/usage/描述符规格 + 单一转换器 + 执行器接线）；2026-12-24 W-D2a/D2b 已完成（EVSSM/hybrid 图属 RT + 整删 `externalImage`，`just test` 0 失败，SSGI 前置清零）；2026-12-24 W-C3a 已完成（最终场 F_k 写回 9 枚 3D 纹理、realtime=false A/B 已记）；2026-12-24 W-C3b 已完成（`restir_init` 命中面环境读体场 F_k + 未就绪回落旧路径，默认基线重锚 `d00a555d…`/`156239ba…`）；2026-12-24 W-C4 已完成（RTGI 烘焙持久磁盘缓存：13 组键（A3c 尾加 wet 组）/原子写/损坏拒绝/冷热跑同图、`just rtgi-gate-on` 强制冷跑）；下一步 C2c 镜面探针、C3d 镜面消费者（2026-12-24 设计拍板：**完成后默认开启**、以更正确画面为验收、先在本机 `strixhalo-gentoo`（8060S，主流 RT≈RTX4060 级，非最弱档）实测、预烘焙精度可分档，见 §5.4）与 A3d 材质专项判据余项按余力推进；**C2c-0 已完成（2026-12-24）**：契约补齐（header version 2、`radius`=覆盖元数据、`atlasLayer`=探针首层、flags 口径、单次命中边界）+ 纯函数/CPU 探针表 + `TextureCubeArray` 设备可行性探针（8060S 通过、VVL 0、108 cases；`imageCubeArray` 可选位启用）；**C2c-1 已完成（2026-12-24）**：GGX 预滤波数学抽到零 binding `ggx_prefilter.slang`（env 预滤波复用、旧角剖面读数一致）+ 命中路径抽到 `rtgi_hit_path.slang`（MASK 重打/UV+tint/静态材质表/wet/场`lambertOutgoing` vs `rtgiHitRadiance` 单分支；漫反射烘焙 dump 与原入口逐字节一致）；W-A3c 已完成（2026-12-24：传输契约 + ReSTIR GI/DI 统一材质/四图历史 + RTGI 命中/烘焙静态材质表与 baseColor 纹理 tint，默认双基线已重锚；残留见 §9.1/§9.2）。
> 目的：这三块 + EVSSM/hybrid 图内化（消灭 externalImage）是 SSGI+GTAO 的开工前置，但对**现行 RTGI/RTAO/IBL/SSR/TAA 路线立刻有益**；
> 不依赖 SSGI 立项，也不引入全局 tier。先补共享「小脑」，再回 VFX P3 与 SSGI。
> 施工纪律：每条轨道先「阶段 A 逐位零漂移保锚」再「允许重锚单独 A/B」；
> 配置不新增枚举真相源（不复活 `ao.mode`/tier），默认值唯一源在 C++ 成员初始化器。
> 🔴 **验收口径（2026-12-24 用户拍板，适用全部画面/功能门控）**：门控的判定标准是「改动后的画面/结果是否更正确」，
> 不是「旧画面是否不变」。旧锚不变只用于防退化；若有更正确的画面/结果，应单独 A/B 记录旧/新锚与差异归因后
> **更新锚点**（不得为了保旧图拒绝正确性改动；门开为默认，门关留给退化时回退/对照）。见 `AGENTS.md §给大模型`。

## 0. 结论速览（三轨道 + 已知红基线 + EVSSM 图内化）

| 轨道 | 内容 | 对应 SSGI 前置 | 判据 |
|---|---|---|---|
| **已知红基线** | 16 条 `just test` 失败（externalImage 特判半删）；D2a 后余 9 条，D2b 已全部归零（旧 externalImage 专属测试文件删除、余下用例重写为图属 RT 正反契约） | — | **2026-12-24 已达成：`just test` 2315/2315 通过、0 失败（C3a 后 2318/2318）** |
| **A 材质分账** | `MaterialLobes` 单点派生：canonical 参数 + 显式 surface model + `wet_film` overlay → `diffuseBase/specBase/clearcoat/sheen/transmission/wetFilm` | §5 / 0 阶段 | V10–V14 |
| **B 重投影收敛** | `TemporalReprojection` 共享纯数学 helper（阶段 A 零漂移）→ reset/generation 单源 + `deriveVelocityField` 多消费者（阶段 B）→ 阶段 C 逐项 A/B | §4.6 / 0.5 阶段 | V15/V16/V17/V23/V24 |
| **C 场景辐亮度场 + 缓存** | 载入期 RT 烘统一场景辐亮度场（漫反射 SH9 + 镜面 radiance probes）+ 持久磁盘缓存；统一 IBL/SSR/水面/次级命中/未来 SSGI fallback | §2.3 / 1.5 阶段 | V19/V20/V22 |
| **D EVSSM/hybrid 图内化** | **不恢复 externalImage 后门**；把 EVSSM/hybrid 的矩图/深度图集变成图属 RT（图知道 view/layout/barrier），然后删掉 `externalImage` kind 与全部特判 | SSGI 开工前必须完成 | 16 条红归零；EVSSM/hybrid 夜景 A/B 保锚；零 VVL/sync |

依赖与顺序：**16 条已知红先挂着**（不恢复特判）→ **B 阶段 A**（纯数学零漂移，最先落）→ **A 契约+派生** → **C 场烘焙与缓存** → B 阶段 B / C 消费者统一接线 → **D EVSSM/hybrid 图内化 + 删 externalImage**（SSGI 开工前完成）→ 再回 VFX P3 / SSGI。
同一时间只有一个 worker 构建（共用 `build/`）；并行探索只读，落盘改动按任务卡串行。

## 1. 背景

`docs/ssgi_gtao_plan.md` 把 SSGI 前置拆成 0/0.5/1/1.5 四个阶段。其中 0（材质分账）、0.5（重投影收敛）、
1.5（统一场景辐亮度场与持久缓存）不只为 SSGI 服务，而是现行渲染路线的公共底座：

- 现行 RTGI/RTAO/IBL/SSR/TAA/denoise 各算各的材质权重、各写一份重投影、IBL 只看 skybox；
  再加一个消费者就会长第 N 份副本（漂一处就双计/漏光/拖影，且没有判据会响）。
- `cut-rt-off-ssao` 砍掉 RT-off/SSAO 退化链后，RT/AO 只剩硬前置单通路；共享底座必须补齐，
  否则每个新特性都在补丁式接线（VFX P2 的 `tonemap_vfx` 描述符通道与图边双真相就是同型教训）。

## 2. 已知红基线：16 条 `just test` 失败（暂不修，交给轨道 D 归零）

### 2.1 根因（子 agent 只读调研结论，HEAD = `37d2c737`）

16 条全部来自同一族回归：commit `3be35c2e`（「同批带入工作树内既有的影子渲染图 ops 纯图化改动」）
删掉了校验器里 **externalImage 的三类特判** 与 **graphics pass 的 `storageImage*` 放行**，
但计划/执行器/枚举/Lua 词表/测试仍按旧契约运行。`cut-rt-off-ssao`（`f3882ac3`）在这些文件上零改动，
**不是 merge 解决错**。调研推荐的「恢复旧特判」方案已被否决：**不恢复后门**，EVSSM/hybrid 是重要夜景选项，
目标是在轨道 D 把它们的图真正纳入渲染图（删 `externalImage` 而非放行特例）；在那之前这 16 条**先红着**。

| 族 | 文件:行 | 当前缺口（轨道 D 迁走后自然消失） |
|---|---|---|
| R `resident` 收窄（4 条） | `rgl/scene/render_graph_impl.cppm` `validateAttachmentResident` | 只允许 buffer/AS；externalImage 迁成图属 offscreen/depthOffscreen 后不再需要 resident 特例 |
| D `depthWrite` 豁免/引用档规则被删（9 条） | `rgl/scene/render_graph_impl.cppm` depthWrite 检查；`rgl/scene/render_graph_compute.cppm` `validateStorageUsageMatch` | externalImage 迁走后不再需要 `validateExternalImageUsage`（9a/9b/9）与 depthWrite 豁免；图属 depth 目标由常规 depth 规则 + `GraphicsPassTargets` 接 |
| P plan-only 早退（2 主 + 3 次生） | `rgl/scene/render_graph_impl.cppm` `planBarrier` / `planBeginRenderingEntry` | externalImage 迁成图属 image 后，图正常产布局/barrier/beginRendering 条目，不再需要 `graphPlansImageLayout` 早退 |
| S graphics `storageImage*`（1 条） | `rgl/scene/render_graph_compute.cppm` `validateStorageUsageMatch` | 恢复 `pass.kind != compute && pass.kind != graphics` 与消息 `only compute or graphics passes may declare it`（这条与 externalImage 无关，D 或任意刀可先修） |

### 2.2 真实运行期 bug（当前红基线里藏着的）

1. **对 externalImage 发 null-image barrier**：`emitBarriers` 会用 `VK_NULL_HANDLE` 物化 `VkImageMemoryBarrier2`
   （子 agent 单跑 `shadow.evssm 落图` 日志见 `externalImages=1 ... transitions=2`）——轨道 D 让矩图/深度图
   变成图属 image 后由图发真实 barrier，消失。
2. **`GraphicsPassTargets` 对 externalImage 深度条目 throw**：`point_evssm_face` 一旦过 depthWrite 校验，
   执行器录制时 `buildGraphicsPassTargets` 会因 externalImage 无 view 抛错——轨道 D 让它成为图属
   depthOffscreen 目标，`GraphicsPassTargets` 拿到真实 view（该能力已由 VFX 先例验证）。

### 2.3 必须顺手收口的口径矛盾（轨道 D 一起做）

- `rgl/scene/render_graph_model.cppm` 的 `RgAttachmentDesc::resident` / externalImage 段注释与规则不一致；
  删 externalImage 后统一为「resident 只准 buffer/AS；图属 image 用 history/reserved」。
- `rgl/gfx/evssm_shadow.cppm` 注释仍说矩链是图外 compute；实际是图内 `evssm_moments` compute 节点
  （`rgl/frame/evssm_moments_body.cppm`）。`pass_vocabulary.cppm` 说 `kEvssmMomentsName` 是
  `kEvssmMomentsAttachment` 别名，但 `evssm_shadow` 改成了字面量（值相同但单一来源破）——D 统一回单一来源。
- `rgl/frame/vkrenderer_passrec.cppm` 注释称 externalImage 在 barrier 物化路径「不可达」——D 删档后该注释连同 switch 分支一起删。
- `precheckGraphicsPass` 已放行 graphics 的图属 `depthWrite` 目标（`GraphicsPassTargets` 已能解析 view），
  D 的点光 EVSSM face 就是第一个正式用户。
- IZB 不受这 16 条影响：它用 `buffer` 附件（`izb_head`/`izb_nodes`/`izb_mask`）与 `izb_create`/`izb_mask` pass，
  已是图内形态；本计划不动 IZB（后续是否被方向光 RT 阴影替代另议）。

### 2.4 已知红基线纪律（D 完成前）

- 允许这 16 条保持红（文件族：`test_attachment_buffer`、旧 externalImage 专属测试（已删除）、
  `test_attachment_kind`、`test_attachment_sync`、`test_compute_pass`、`test_render_graph`（point_shadows）、
  `test_render_graph_assembly`（S5a point_shadows）、`test_render_graph_point_evssm` 4 条、
  `test_render_graph_shadow_evssm`）。
- 每刀收尾跑 `just test`：失败集合必须 **⊆ 这 16 条**，不得新增；若新增必须当刀修绿。
- 轨道 D 完成后：这 16 条对应的旧 externalImage 测试被删除/改写为新图属契约测试，`just test` 必须 100% 全绿；
  `just build` / `just checks --strict` / `just tools-check` 全程保持绿。

## 3. 轨道 A：材质分账 `MaterialLobes`（对应 SSGI §5，判据 V10–V14）

### 3.1 现状与问题

- 历史现状（W-A1/A2 前）与当前收敛后的边界：材质渲染模式唯一走 `rgl/base/render_mode.cppm` 的数值
  `RenderMode` 通道（固定数值 anchor：OpaquePbr/TransmissivePbr/Vegetation/UnlitEmissive/WaterBody/Light +
  proc_* 变体）；`RenderMode → MaterialClass`（shader/兼容视图）与 `RenderMode → SurfaceModel`（GPU
  `ObjectMaterialExt.surfaceModel` / MaterialLobes 派生）是纯派生投影。旧 `classFromStyle` 的
  style/pattern 字符串匹配、sidecar `materials[].surface_model` 字符串、`material_styles` 名称 pattern
  兜底与 `material_wiring` 的 style 路由已删除；`style`/材质名只作显示标签，不参与任何分类或管线路由。
- 解析边界：CPU 装载/资产边界只解析一次 `RenderMode`（`resolveRenderMode`）：显式数值 `render_mode` 覆盖 >
  unlit 事实 → `UnlitEmissive` > `saturation(transmission)>0` → `TransmissivePbr` > `OpaquePbr`；
  `Vegetation`/`Light`/`WaterBody`/`proc_*` 必须显式数值声明（不从名字/标签猜）。
- 目标（SSGI §5 已裁）：① canonical 参数（albedo/metallic/roughness/normal/emissive/ior/transmission/
  clearcoat/sheen）→ ② `RenderMode` 数值通道派生 `SurfaceModel`（不按名字/字符串猜）→ ③ 可选 `wet_film`
  overlay → ④ 引擎**单点派生** `MaterialLobes`；所有估计器只读派生结果。`water_body` 独立 pass 不参与分账；
  镜面 AO 另立（`specBase × specularAO`）不进 GTAO；不复活 `ao.mode` 式配置枚举。

### 3.2 切片（按风险从低到高）

- **A1 契约 + 单点派生函数（纯数学，先零行为变化）**：在 `.slang` 定义 canonical 参数与 `MaterialLobes` 结构
  + 唯一派生函数（`diffuseBase = albedo×(1−metallic)×(1−transmission)`、`specBase = F0(metallic,ior)+roughness`、
  clearcoat/sheen/transmission/wetFilm 掩码）；schema/反射生成 C++ 侧同名枚举/结构（需要时）；C++ 纯函数镜像只作
  单测/资产诊断，不另写第二份真相（或直接由生成物/测试向量对账）。补派生闭式单测（金属/电介质/玻璃/植被/湿膜）。
- **A2 `surface model` + `wet_film` 显式声明与资产读入口**：资产 sidecar 的显式声明原以 `surface_model`
  五名精确串落地；后续渲染模式匹配收敛已改为**数值 `materials[].render_mode`**（`surface_model` 字符串键
  移除，未知枚举 = 启动错误点名路径与值）。`wet_film` 五字段全必填语义不变；导入/编辑器只给诊断提示不写
  运行时真相源。
- **A3 消费者接线（材质正确性优先；2026-12-24 用户覆盖原「阶段 A 零漂移」口径）**：`pbr.slang` / `light.frag.slang` /
  `transparent.frag.slang` / `rtgi_units.slang` / `ssr_trace.frag.slang` / `rtgi_hit_lighting.slang` 等改用
  `MaterialLobes` 的 `diffuseBase`/`specBase`/`specRoughness` 等派生值；补齐 GPU 数据面（`RenderMode` 装载期
  解析一次、消费点投影 `SurfaceModel` 到 `ObjectMaterialExt`、`wet_film` 唯一施加点）并按 V10–V14 补判据。
  **不再以旧画面逐位零漂移为前提**（用户 2026-12-24：当前 bistro 材质并不正确，改材质导致画面漂移正常；不漂才奇怪）。
  修复旧材质语义不一致优先，哪怕改 `lerp`/结合序/特例；仍按消费者/数据面分刀做 A/B，记录旧/新截图哈希与差异归因并重锚。
- **A4 回归与文档**：旧 `material_class` 保留为管线/着色类别（不与其冲突）；更新 `docs/材质接线收敛_plan.md`
  或新章节记录派生点与边界；`just test` 新增纯函数/契约用例 + 变异红线。

### 3.3 A 验收

V10 同一参数各估计器读到的 `diffuseBase`/`specBase` 逐位相同；V11 金属/镜子上 SSGI/GTAO 漫反射贡献≈0；
V12 电介质/玻璃；V13 水面/湿膜；V14 镜面 AO 不混入 `ao` 附件。A1/A2 阶段零行为变化已保锚；A3 材质接线按正确性优先，
允许并预期画面漂移——每刀单独 A/B 记录旧/新锚与差异归因并重锚，不把「逐位不变」当 A3 验收前提。

## 4. 轨道 B：`TemporalReprojection` 重投影收敛（SSGI §4.6.2/§4.6.4，判据 V15/V16/V17/V23/V24）

### 4.1 现状（五类消费者）

| 消费者 | 文件 | motion/矩阵来源 | 历史/网格 |
|---|---|---|---|
| TAA | `rgl/shaders/taa.frag.slang` | `prevViewProj`（抖动后）+ `readTaaMotion`，减 `contentShiftPrev` 得 `prevUvBase` | base 空间、CR 4×4、颜色历史 |
| ReSTIR GI temporal | `rgl/shaders/restir_temporal.comp.slang` | 同 `prevViewProj` + `readTaaMotion`，不减 contentShift | 半分辨率 `floor` 左代表纹素、表面 G-buffer + reservoir |
| ReSTIR DI temporal | `rgl/shaders/rtgi_di_temporal.comp.slang` | 同 `prevViewProj` + `readTaaMotion`，单候选 `prevPos` | 全分辨率、previous TLAS 可见性 |
| 降噪尾 | `rgl/shaders/rtgi_denoise_temporal.comp.slang` + `rtgi_denoise_pack.comp.slang` | `velocity` 图 UV 位移 + pack 用 `prevViewProj` 算的 `mvZ` | 半分辨率样本点 `denoiseHalfSampleUv`/`denoiseHalfTexelAt`、historyLen/confidence |
| SSGI（未来） | — | 共享契约 + 自有 motion 供给 | 新数据、`rtgi_signal_grid` 半分辨率网格口径 |

其它公共件：`rgl/shaders/scene.slang` 的 `sceneTaa`（`prevViewProj` / `contentShiftPx` / `sceneViewDepth`）、
`rgl/base/taa_jitter.cppm`、`rgl/base/restir_window.cppm`（CPU `reprojectionDisplacementPx` 是预算窗口近似，
与 shader 抖动后 `prevViewProj` 不是同一公式）、velocity 字段推导（`aa="fsr"` 或 `rtgi.denoise_shape`）。

### 4.2 切片

- **B1（阶段 A，必须逐位零漂移）**：抽共享 `.slang` 契约/纯数学 helper `TemporalReprojection`：
  - 输入当前世界点/深度/法线（或视深）、motion / prevViewProj、`contentShiftPrev`、需要的上一帧表面历史；
  - 输出纯事实：`prevClip`、`prevUv`、`prevUvBase`（减 contentShiftPrev 基空间坐标）、`prevViewDepth = prevClip.w`、
    `depthRefUsable = prevClip.w > 0`、`prevUvInFrame`、原始差量 `worldPointDelta`/`viewDepthRel`/`normalDot`；
  - 单一来源：`mulM(prevViewProj, mulM(motion, float4(P,1)))` 运算次序、y 翻转、`sceneViewDepth` 测度、
    `contentShiftPx`、原点 rebase 平移、`depthRefUsable`；
  - **不放进契约**：深度/法线/材质阈值、历史有效性/置信度/年龄、采样网格/量化、motion 来源、历史载荷、reset 策略、滤波/clamp；
  - 逐消费者迁到 helper，保持原运算顺序/floor/mulM 结合序/阈值/jitter/载荷/采样核不变；现有 TAA/ReSTIR/denoise/velocity
    的截图锚与逐位用例**全零漂移**（V23）；共享数学测试向量逐位一致（V15）。
- **B2（阶段 B，单独 A/B 重锚）**：统一 reset/generation 事件来源（首帧 / resize / 相机跳切 / 渲染原点 rebase /
  历史换代），所有消费者同帧失效；统一或显式分名 CPU `restir_window.reprojectionDisplacementPx` 与 shader 的
  抖动后 `prevViewProj`（不能阶段 A 硬拉齐）；`deriveVelocityField` 改为多消费者推导（`aa="fsr"` || `rtgi.denoise_shape`
  || 未来 SSGI；`aa="off"` + SSGI 时仍自动开 velocity，V16）；重锚逐条记录旧/新 sha、A/B 读数与 attributable 差异（V24）。
- **B3（阶段 C，后续可选不阻塞）**：采样网格/量化（半分辨率块中心 vs 左代表）、velocity 图 vs 解析 motion、
  深度/法线/材质阈值统一（逐消费者单独 A/B、有证据才动）。
- 约束：SSGI 不硬绑 TAA、不直接接 `rtgi_denoise_*` 整条尾；只共享通用数学/零件（V17）。

### 4.3 B 验收

V15 同输入各消费者共享事实逐位一致（阈值/网格/reset 各自保留）；V16 `aa=off` + 未来 SSGI 时域靠 velocity 自动运行；
V17 不与 RTGI 降噪尾混源；V23 阶段 A 现有锚逐位零漂移；V24 阶段 B reset 同帧失效且重锚有记录。全部有单测/截图锚 + 变异红线。

## 5. 轨道 C：统一场景辐亮度场 + 持久缓存（SSGI §2.3，判据 V19/V20/V22）

### 5.1 现状与问题

- 现有 IBL 全来自 skybox：`rgl/shaders/scene.slang` 的 `irradianceSH`、环境预滤波 cubemap（`rgl/scene/environment.cppm`
  / `rgl/gfx` 预滤波）、`ssr_trace.slang` 的 `iblSpec` 减法基线、`water.comp.slang` 水面反射、`rtgi_hit_lighting.slang` /
  `restir_init.comp.slang` 的次级命中环境项。封闭室内会漏天光/反射天空；`rtgi_probe_grid.comp.slang` 给命中面加
  未遮挡全局 `irradianceSH(hitNrm)`，直接复用仍漏光。
- 现有磁盘缓存先例：`rgl/base/asset_cache.cppm`（`asset_cache_disk` / `env` / `bc`，`.cache/<kind>/`，tmp+rename 原子写，
  `AssetCacheKey`、计数器、头部逐字段校验）可复用形态，但**不要**把 RT 烘焙缓存混进纹理解码缓存语义，键/计数/目录独立。

### 5.2 切片

- **C1 契约与数据布局**：定义 `SceneRadianceField` 契约（`.slang` + schema + 生成物）：
  ① 漫反射 SH9 探针场（复用/升级 `rtgi_probe_grid` 的 SH9 探针体积与插值，多轮 2–3 弹射）；
  ② 镜面 radiance probes（粗探针网格/房间/簇级；小 cubemap / octahedral atlas + roughness/GGX 预滤波 mip，
  覆盖外显式回退 skybox 并出声）；探针查找/插值函数单源；C++ 侧字节/键/布局单测。
- **C2 烘焙管线升级**：`rgl/shaders/rtgi_probe_grid.comp.slang` 命中着色去掉未遮挡全局 `irradianceSH`，读场景场/带可见性
  （多轮迭代）；新增镜面 radiance probes 烘焙 pass（载入期一次性、逐帧零新增 RT；静态几何/静态灯冻结边界写清）；
  CPU 侧装配/运行期挂到现有 `rgl/gfx/rtgi_bake.cppm` / `main_rtgi_boot.cppm` 启动链；探针参数（密度/分辨率/射线数/
  迭代/格式）可调且进缓存键。
- **C3 统一消费者接线（依次 A/B，保现行锚）**：`shadeAmbient` 的 IBL 镜面、SSR `iblSpec` 减法基线（必须同一份场否则
  不相消）、水面反射、`rtgi_hit_lighting` / `restir_init` 次级环境项、未来 SSGI miss fallback（按接收点 `P,N` 查场，
  覆盖外/未烘显式回退天空 SH 并出声/分桶）；skybox 只留相机背景 + 烘焙 miss 边界 + 覆盖外显式兜底；
  不把屏幕 IBL 漫反射加回来（V9）。阶段 A 先保室外现有锚（室外场应贴近 skybox），封闭室内另立 V19 判据。
- **C4 持久磁盘缓存（承重契约）**：独立缓存目录/魔数/版本/计数器；缓存键至少覆盖：场景/资产几何指纹（静态 TLAS 输入）、
  静态灯数组（位置/颜色/强度/范围/类型）、sky HDR/style 来源指纹、烘焙参数（探针 res/分辨率/射线数/迭代/格式）、
  baker 版本；冷启动首次烘一次**原子落盘**（tmp+rename）；同键重载/切回旧场景直接加载不跑 ray query，日志回显命中/
  加载耗时/键；键任一变化 = miss = 重烘并点名变了哪项；缺失/损坏 = 重烘并出声/计数；多场景共享缓存根；
  不静默复用过期室内光或天空顶替（V22）。
- **C5 预算实测**：预算基线仍按最弱 RT = `gentoo-9950x` 的 Raphael 核显（若可隔离实测；不拿 5090 读数估）；
  **2026-12-24 用户拍板**：先在当前 `strixhalo-gentoo` 的 Radeon 8060S 实测（8060S 属主流 RT、≈RTX4060 级，B50 同为主流，
  **不是最弱档**，其读数不能冒充最弱核显预算）；实测冷烘墙钟/显存并落盘（V20）：超预算先降探针密度/分辨率/射线数/迭代/
  预滤波样本，**允许把预烘焙精度做成参数档位组合**（不新增全局 tier 枚举），靠缓存摊首次成本；最弱核显待可行时补测；
  资产预烘兜底只在实测烘不起且明确拍板后才考虑（不推荐、不默认、不替代统一场）。

### 5.3 C 验收

V19 封闭室内无 skybox 屋顶漏光/反射天空、室外正常、覆盖外回退有声可分桶；V20 最弱 RT 设备（9950X 核显，本机
8060S 只作主流档先测）冷烘实测落盘；
V22 冷/热载入与换场景缓存命中、键变化/损坏可观测；V9 天空只算一次不双计；SSR 减法相消关系不变（与 GI 分账 V21 同形）。

### 5.4 C2c 镜面探针 / C3d 镜面消费者设计（2026-12-24 拍板，待实施）

> 用户裁决：① **默认开启**：门控标准 = 画面更正确，旧图不变只用于防退化；验收通过后出厂默认开，
> 门关只作退化回退/对照臂。② 预算先在本机 `strixhalo-gentoo`（Radeon 8060S）实测；8060S ≈ RTX4060 级主流 RT，
> B50 同为主流，都不是最弱档（最弱 = 9950X 的 Raphael 核显；8060S 读数不冒充最弱基线）。
> ③ 超预算允许**预烘焙精度分档**（探针密度/面分辨率/mip 数/每 texel 射线数/预滤波样本数的配置组合，
> 不是全局 tier 枚举）。以下把调研结论固化为实施约束，`C2c` 与 `C3d` 分刀落地，每刀单独 A/B。

#### C2c 契约与实现裁决

- **网格几何**：第一版镜面探针复用漫反射的同一套 3D 格点几何（同 AABB、`RtgiGridParams` 分辨率、`RtgiParamsBlock`），
  `specularProbeCount == diffuseProbeCount`；`SceneSpecularProbe` 记录（位置/半径/layer/flags）用于采样元数据与诊断。
  查找复用 `sceneRadianceFieldUvw/Tap/probeIndex` 的三线性混合；`radius` 定义为覆盖/有效性元数据（不另写距离加权算法），
  `bounceCount` 仍表示漫反射 Neumann 轮数（镜面第一版固定为单次命中，不借 `reserved0..3` 偷塞语义；需要时升 header version）。
- **探针容器**：第一版用 cube-compatible RGBA16F 图像 + `TextureCubeArray` 采样视图（`arrayLayers = 6×probeCount`，
  每 6 层一探针，`faceSize × faceSize`，`mipLevels = specularMipCount`）；写入用 `RWTexture2DArray` 逐面/逐 mip。
  **C2c-0 先做小探针**验证 Slang/驱动/VVL 支持 `TextureCubeArray` 与同图 storage 视图/布局转换；失败则退回
  2D face atlas（手动 cube 方向映射）或 octahedral atlas，不带着未验证假设往下做。
- **能量与单位**：镜面场存最终辐射亮度 L（与漫反射场 `units=0` 同域），烘焙时把 `envIntensity` 乘进环境贡献并置
  `kSceneRadianceFieldFlagEnvIntensityAtBake`，`IncludesDirect`/`SunInSkySH` 按实际输入置位；消费者查场后**不再乘**
  `env.intensity`，门关/未烘/覆盖外回落天空 cubemap 时按旧路径乘回 `env.intensity` 以保持同单位。运行时 `envIntensity`
  变更不自动刷新场（属启动期冻结输入且进缓存键）；`env.intensity==0` 仍保持环境全关门控。太阳/天空双计属单独能量 A/B，
  第一版沿用漫反射烘焙的共享命中着色并如实记 flags，不把能量修正混进 C2c 基线。
- **命中着色单源**：从 `rtgi_probe_grid.comp.slang` 抽出共享命中路径（MASK 重打、UV/baseColor tint、静态材质表、
  wet 调制、`rtgiHitRadiance`/场 `lambertOutgoing` 分支），漫反射烘焙与镜面烘焙只调这一份；命中面优先读已安装的漫反射
  体场 `F_k`（`lambertOutgoing(E_field, diffuseBase)`），未就绪回落旧式。只做单次命中 + 命中面漫反射出射；无二次镜面/
  透射/透明/自发光/动态几何与动态灯，能力边界写进注释与判据。
- **预滤波单源**：从 `env_prefilter.comp.slang` 抽出 `radicalInverseVdC/hammersley/importanceSampleGGX` 与逐样本 LOD
  公式成零绑定共享函数，env 预滤波与镜面 atlas 预滤波共用；mip0 为原始射线辐亮度，mip1..L-1 先盒式链再 GGX filtered
  importance sampling（`roughness = level/(mips−1)`，与 env 同口径）。
- **配置**：`rtgi.specular` 子表（`enabled` **完成后默认真**，`face_size=16`、`mips=5`、`rays_per_texel=1`、
  `prefilter_samples=128` 等；合法域：face_size 为 2 的幂、mips ∈ `[2, log2(faceSize)+1]`；默认值唯一源在
  `RuntimeConfig` 成员初始化器，lua 只显式覆盖）；探针参数与格式全部进缓存键。按精度分档 = 这些参数的命名组合，
  不新增全局 tier 枚举。
- **资源与槽位**：沿用两段式（装配期先占槽+合法占位；烘焙后覆写真资源）。预留绑定 `75..79`（atlas/sampler/header/
  probe 表/回退计数）；资源 `ensureSceneRadianceFieldSlots` / `installSceneRadianceField` 形态同 `ensureRtgiGridSlots`。
  sampler 复用 sky sampler 时须保证 `maxLod ≥ specularMipCount−1`（或另领专用 sampler 槽），不能静默钳 mip。
- **持久缓存**：扩展现有 `rtgi_grid` 缓存为 v4（`kRtgiGridCacheFormatVersion/BakerVersion` 抬版，旧 v3 自然 miss）：
  新增/扩充键组覆盖镜面参数与两个新 SPV 内容哈希，payload 含 header + probe 记录 + atlas 全 mip 字节；冷路径原子写，
  命中路径读盘上传并跳过射线/预滤波/诊断 dump，损坏/缺失仍 WARN+删除+点名变化组，不静默退回天空。
- **限制**：探针位于格点，落在几何内部的探针由 TMin/后续房间级/簇级方案处理；第一版接受均匀格点的近似并记风险。

**C2c 切片**：C2c-0 契约补齐+纯函数+`TextureCubeArray` 可行性探针（含 `radius`/`bounceCount`/fallback flags 裁决；**已完成 2026-12-24**：`scene_radiance_field.slang` version 1→2、新增 `kSceneSpecularCubeFaceCount=6` 与 `sceneRadianceFieldCubeFaceDir`（与 `env_sh::cubeFaceDir` 同表）/`sceneRadianceFieldCovers`/`sceneSpecularRoughnessToLod`/`sceneSpecularProbeBaseLayer`/`sceneSpecularProbeFaceLayer`；`rtgi_bake.cppm` 新增 `specularProbeRadius`（半格点单元对角线元数据）/`sceneSpecularAtlasLayers`/`buildSceneSpecularProbes`；`features_config.json` 增 `imageCubeArray` 可选位并由 `vkdevice.cppm` 探测后置位；`tests/test_specular_cube_array.cppm` 在 8060S 上用 descriptor heap+shader object 跑通同图 `RWTexture2DArray` 逐 mip 写 → 布局转换 → `TextureCubeArray` 采样，108 cases/1208 断言全过、VVL 0（无需回退 2D atlas）；GPU 纯函数 44 cases 与 CPU `just test` 2360/2360 绿；变异采样层号改 0 红 54/1208，还原后绿；未做真正烘焙，保留 C2c-1 起）→
C2c-1 共享命中着色与 GGX 预滤波数学提取（旧烘焙零漂移/锚不变；**已完成**）→ C2c-2/3 raw radiance 探针烘焙 + 盒式链/GGX 预滤波 + 两段式装槽 + GPU 探针/回读健康检查（**已完成 2026-12-24**：`RuntimeConfig::rtgiSpecular*` 配置 + 三枚 shader `rtgi_specular_probe/box/prefilter.comp.slang` + `rtgi_specular_bake{,:_gpu,:_impl}` + `vkresources_scene_field` 装槽；header 升 **v3**，`reserved0` 改为 `specularAtlasProbes`；8060S 实测 RGBA16F `maxArrayLayers=8192` 而默认 2048×6=12288 超限 ⟹ 按设备容量拆成**至多两枚** cube-compatible atlas（默认 1365+683），槽位扩为 binding **75 atlas0 / 76 sampler / 77 header / 78 probes / 79 fallback / 80 atlas1**；`tests/test_rtgi_specular_prefilter.cppm` 用引擎真 SPV 验盒式 mip 链/预滤波源视图隔离/层号，1447 断言全过；`just smoke --set rtgi.specular.enabled=true` PASS errors=0，2048 探针 2 atlas 12288 层×5 mip 冷烘 339 ms、fallback 0）→ C2c-4 缓存 v4 扩展 + 8060S 预算读数/日志（**已完成 2026-12-24**：`rtgi_grid` format/baker 升 **v4**、键分组 13→**14**（新增 `specular` 组含开关/四项参数/三枚镜面 SPV 内容身份）、payload 增 64B specular 段头 + 内嵌 header/probe 表/两枚 atlas 全 mip 原始字节；命中走 `RtgiSpecularBake::installCached` 跳过射线/预滤波/诊断读回，冷跑由 `RtgiBakeCacheHandoff` 延后与漫反射一起原子写；`tests/test_rtgi_cache.cppm` 11 例/1148 断言（含镜面段往返/键逐项/损坏拒绝）与 `test_rtgi_specular_bake` 等 18 例/1342 断言全过；8060S 冷跑写 33,882,240B（镜面冷烘 340 ms），热跑读盘 16 ms + 镜面安装 58 ms，冷/热 smoke 均 PASS errors=0；`RuntimeConfig::rtgiSpecularEnabled` 与 `configs/runtime.lua` 默认改 **true**）。下一步 C3d 消费者接线（当前镜面场已烘/装槽但尚无消费者，画面门关/开同锚）。

#### C3d 消费者接线裁决

- **统一查询模块**：在 `rgl/shaders/` 下新增 specular_field.slang（绑定 75..80，含 atlas1；纯数学仍住 `scene_radiance_field.slang`）：
  `sceneSpecularFieldReady()`（header `Specular` 位）与 `sceneSpecularFieldRadiance(P,R,roughness)`（同格点三线性混合，
  mip LOD = `roughness×(specularMipCount−1)`；返回值是已含烘焙 `envIntensity` 的 L）；覆盖判据显式判 AABB 内外，覆盖外/
  未就绪由上层回落旧 env 路径并原子计数（仿 `rtgiSurfaceFallback` 退出汇总，不静默）。
- **`shadeAmbient` 处理**：不动旧 `shadeAmbient` 的算式/常数，把光瓣合成部分抽成共享核心，旧 `shadeAmbient` 保持为
  skybox 回落路径；新增 `shadeAmbientResolved(P,N,V,lobes,model,env,envMap,envSampler)`：场就绪且覆盖内查镜面场（不再乘
  `env.intensity`），否则走旧路径逐位不变。若新增分支导致门关 SPV 浮点漂移，改用编译期 shader 变体而非接受静默漂移。
- **四个消费者必须同一入口**：`light.frag`（@249）、`transparent.frag`（@170/@253 两处）、`ssr_trace.frag`（@275）
  改调 `shadeAmbientResolved` 并传 `P`；`ssr_trace` 与 `light` 必须函数/输入完全一致以保证 `iblSpec` 相消。`water.comp`
  反射（@415）改用同一场查询（`S,R,roughness`），SSR DDA/混合与 Fresnel 语义不动；`WaterPass` 手工补齐绑定映射。
  管线映射同步加入 `addLightEntry`/`addModelEntry`/`addSsrTraceEntry`/`WaterPass`，并用源树契约测试钉住“只有一个镜面查询入口”。
- **回落与默认**：`enabled` 完成后默认真；门关/设备不支持时显式退化并出声/计数（不静默当天空）；覆盖外/未烘回落
  skybox 旧路径并计数，`FellBackToSkybox` 探针标志与日志可见。ReSTIR/体场仍只支持 Lambert 命中面，不接镜面光瓣假装支持。
- **验收**：V19（封闭室内 IBL 镜面/水面不再反射天空，室外接近 skybox 且 A/B 读数落盘）、V21 同形（SSR 开关只换镜面项、
  `iblSpec` 相消、漫反射不受影响）、V22 缓存冷/热跑；门关只作退化对照，门开为默认且旧/新锚与归因记录后重锚。

**C3d 切片**：C3d-0 查询模块+绑定/槽位两段式+映射 → C3d-1 `light`/`transparent`/`ssr_trace` 同一入口接线与 SSR 相消契约 →
C3d-2 `water.comp` 接线 → C3d-3 覆盖外/未烘计数出声 + 室内外/水面真机 A/B + 8060S 预算复核 + 文档重锚（**C3d 主体已完成 2026-12-24**：新增 `rgl/shaders/specular_field.slang` 绑定 75 atlas0/76 sampler/77 header/78 probes/79 fallback/80 atlas1，`sceneSpecularFieldReady` + 唯一查询入口 `sceneSpecularFieldRadiance(P,R,roughness,out L)` 复用 `scene_radiance_field.slang` 三线性/覆盖/粗糙度→LOD，按 `header.specularAtlasProbes` 选 atlas0/atlas1 并在覆盖外/未就绪原子累加 `coverageMiss/notReady`、命中累加 `sampled`；`pbr.slang` 增 `shadeAmbientResolved(P,N,V,lobes,model,env,envMap,envSampler)`（场命中按同一 split-sum 权重合成、不再乘 `env.intensity`；失败逐字回落旧 `shadeAmbient`；旧 `shadeAmbient` 算式未动）；`light.frag`/`transparent.frag`×2/`ssr_trace.frag` 改调同一入口（light 与 ssr_trace 实参逐字一致保证 `iblSpec` 相消），`water.comp` 用同一查询（`S,R,roughness`）且 SSR DDA/Fresnel 不动；`ShaderRegistry` 增 `appendSceneFieldSlots` 挂进 `addModelEntry`/`addLightEntry`/`addSsrTraceEntry`，`WaterPass` 按名补六槽 + `rtgiParams`；新增 `reportSceneRadianceFieldFallback` 登记退出账本。测试：新增 `tests/test_specular_field.cppm`（源树/四端映射/四消费者同一入口/相消调用逐字对账），`tests/test_compute_bindings.cppm` 补 water 75..80 锚，`tests/test_material_lobes.cppm` 更新 light 入口；`just test` 2373/2373 通过、`just reflect`/`just build` 通过；真机 8060S smoke：默认 field on PASS errors=0（sampled 3,790,332 / coverageMiss 0 / notReady 0）、默认+SSR+water PASS errors=0（sampled 3,981,480 / 0 / 0）、门关 `rtgi.specular.enabled=false` PASS errors=0 且退出 WARN notReady 3,790,332（回落旧 env 计数出声）；基线 A/B（on 相对 off，线性亮度）：外景 wetground 平均 0.1147→0.0531（-53.72%，差值像素 93.38%，变暗 90.88%），室内 DI 0.0400→0.0716（+78.78%，差值像素 98.21%，变亮 82.37%）；两条基线重锚为 `64cee912b44d96c4`（外）/`36bc81912f4d48bf`（内）。**注意**：bistro 室外可反射内容主要是水膜、室内玻璃杯由透明/透射路覆盖；本轮未单独沉淀水膜/玻璃像素级判据；SSR 相消以「light/ssr_trace 调用逐字一致 + 共用 pbr 函数」源树契约钉住，尚未单独立真机像素相消量具。最终复测（8060S 默认出厂 bistro smoke、干净缓存）：漫反射体场 A 33.7 ms + B 139.3 ms ≈ 173 ms，镜面探针 344.0 ms，RTGI 冷烘计算合计 ≈ 517 ms（miss→写盘汇总 0.64 s 含 33.9 MB 缓存序列化/原子写与诊断落盘）；缓存热读 16.5 ms + 镜面安装 57.0 ms。）。

## 6. 轨道 D：EVSSM/hybrid 图内化 + 删除 `externalImage`（SSGI 开工前完成）

### 6.1 目标与不变量

- **不恢复 externalImage 后门**；`RgAttachmentKind::externalImage` 是过渡形态，最终**整个删掉**
  （枚举值、`kindName`、所有穷尽 switch、Lua 词表、`graphPlansImageLayout` 特判、`validateExternalImageUsage`、
  `validateAttachmentResident` 特例、depthWrite 豁免、相关测试与注释）。
- **EVSSM/hybrid 保留且行为不变**：方向光 `shadow.mode="evssm"` 与点光 `point_shadows="evssm"`/`"hybrid"`
  是重要夜景选项；迁移必须**逐位保锚**（同配置同帧号画面与迁移前逐位相同或已登记容差内，先 A/B 记录旧锚）。
- 资源所有权不变：图像仍由 `RenderTargetCache` 托管（多 mip/自定义 usage/多描述符），但**图知道它**：
  图声明附件规格/name、执行器按图 ensure、图产布局链/barrier/beginRendering 条目、模块拿到解析好的句柄/目标。
- 模块自有同步边中，纯 mip 链内部边（`evssm_moments_chain`、`pointEvssmMomentsChain`）可保留为 OffGraphSync
  （mip 级 barrier 图不拆）；跨 pass 边（face depth→moments、moments→point_shadow、moments→light）交给图的
  布局/barrier 计划或明确记账，不许双发/漏发。

### 6.2 技术路线（建议，实施时按代码细化）

1. **图属自定义 RT 规格（不新增特例 kind）**：让 `RgAttachmentDesc` 的 `offscreen`/`depthOffscreen` 能表达
   EVSSM 需要的 RT 规格（多 mip、RGBA16F/D32、storageImage 多描述符链、自定义 usage/数组面若需要），
   执行器 `ensureOffscreenAttachments` 用既有 `RenderTargetCache::ensure(name, extent, format, RtAttachmentSpec)`
   统一 ensure；`SlotResolver` 能解析其 view/extent/mip 子资源；图正常为它产布局转换/barrier。
   - 方向光 `evssm_moments`（8 mip RGBA16F，storage 每 mip + sampled 全 mip）：从 `externalImage` 改为图属
     多 mip offscreen；`evssm_moments` compute pass 写 storageImageWrite，light 读 sampleRead，图产
     General→ShaderReadOnly 等布局/同步；`EvssmShadow` 不再自己 ensure 图属 RT/预发采样槽（或改为按图解析），
     `kEvssmMomentsName` 单一来源恢复别名。
   - 点光 `point_evssm_depth`（D32 atlas）→ 图属 `depthOffscreen`；`point_evssm_face` graphics pass 的
     `depthWrite` 由图的 `planBeginRenderingEntry` 产 depth 条目，执行器经 `GraphicsPassTargets` 把解析好的
     depth view/layout 交给节点体（`PointEvssmFaceBody` 用 targets 开 dynamic rendering；不再自己 ensure/自转布局）。
   - 点光 `point_evssm_moments`（RGBA16F + mip）→ 图属多 mip offscreen；`point_evssm_moments` compute pass
     storageImageWrite、`point_shadow` sampleRead，图产布局链；`PointEvssmShadow` 的 RT/描述符槽解析随图走。
   - 描述符槽：管线 shader object 需要 heap 槽号；沿用「装配期预发号 + 缓存照规格写描述符」模式或让图属 RT
     在装配期 ensure 拿槽，规则写清单一来源（不要在模块和图各算一份）。
2. **删 externalImage**：迁移完成后删除 `RgAttachmentKind::externalImage` 与所有分支（`kindName`、诊断/Lua 词表、
   `render_graph_usage` 谓词、`render_graph_external`、`offgraph_sync_impl`、`vkrenderer_offgraph`/`passrec`、
   `debug_rpc_capabilities` 等），把所有穷尽 switch 收口到编译通过；删旧 externalImage 专属测试或改写为
   图属多 mip/depth RT 的正反用例（验证图产 barrier、beginRendering 条目、无 null-image）。
3. **注释/文档收口**：`render_graph_model.cppm` 的 kind 注释、`pass_vocabulary` 的别名、`evssm_shadow`/
   `point_evssm_shadow` 头注释、`docs/ssgi_gtao_plan.md` 里「externalImage」历史提法标注已退役（或改为图属 RT）。

### 6.3 D 验收

- `externalImage` 在生产代码/Lua 词表/测试中零出现（仅历史文档可留）；`just test` 从已知 16 红回到 **0 失败**。
- 新单测：方向光 EVSSM + 点光 evssm/hybrid 的图编译形状 golden（附件 mip/format、pass 输入输出、barrier 计划、
  point face depth 条目与 `GraphicsPassTargets` 解析），以及「图属多 mip 矩图写→读 barrier 非空、无 null-image」。
- 真机：B50 上 `shadow.mode="evssm"`、`point_shadows="evssm"`、`point_shadows="hybrid"` 夜景 QA 截图 A/B
  与迁移前逐位比对（记录旧/新锚）；`--sync` hazard 0、VVL errors=0；`just regress` 相关锚不漂或重锚有记录。
- 门禁：`just build` / `just test`（全绿）/ `just checks --strict` / `just tools-check`。

## 7. 施工顺序与 worker 任务卡（共用构建锁，串行落盘）

1. **W-B1**：`TemporalReprojection` 纯数学 helper + 四消费者迁移（阶段 A 零漂移）；共享测试向量 + 现有锚零漂移证据。**已完成（2026-12-23）**：`temporal_reprojection.slang` + TAA/ReSTIR GI/DI temporal & final/降噪尾/velocity 迁移；CPU 源树契约 + GPU 探针 870/870；基线/截图 sha256 逐位不变；16 条已知红不扩。
2. **W-A1/A2**：`MaterialLobes` 契约/派生/资产显式声明；纯函数与资产解析单测；不接线或先只接一个消费者保锚。**W-A1 已完成（2026-12-24）**：`material_lobes.slang` 五模型 + `CanonicalMaterial`/`WetFilmParams`/`MaterialLobes` + 单点派生 + IOR→F0 单源；`rgl/base/material_lobes.cppm` 纯镜像；CPU 11 例 + GPU 逐位探针 1046/1046，变异 3 条红；基线截图 sha256 不变；16 条已知红不扩。**W-A2 已完成（2026-12-24）**：sidecar `materials[].surface_model`（五 canonical 名精确串）与 `wet_film`（五字段全必填嵌套表）严格解析 + 值轨迹；`AssetProfile::Material`/`GltfPrimitive`/`MaterialAsset` 尾追加字段并投影/去重/金丝雀；CPU +8 例、2 条变异红；无 GPU 布局/消费变化，16 条已知红不扩。
3. **W-A3**：消费者接线（light/transparent/pbr/rtgi_units/SSR/rtgi_hit_lighting 等）+ GPU 数据面 + V10–V14 分区判据。**材质正确性优先（用户 2026-12-24 覆盖原阶段 A 零漂移口径）**：允许并预期画面漂移，按消费者/数据面分刀 A/B 记录旧/新锚与归因并重锚；不为了让旧画面不动而保留 `lerp`/旧结合序/特例。拆分建议 → §9.2。**W-A3a 已完成（2026-12-24）**：`ObjectMaterialExt` 尾追加 32B（64→96B：`surfaceModel` tag + wet 五参数），`fillObjectMaterialExt` 跑 `resolveSurfaceModel` 并直传 wet（缺省全零 = `amount=0` no-op）；schema/反射生成/场景数据区偏移与哨兵测试同步（`kSceneDataBytes` 1270528→1401600）；GPU 消费者尚未接线，两张基线截图仍逐位不变，16 条已知红不扩。**W-A3b 已完成（2026-12-24）**：`pbr.slang` 着色核全改吃 `MaterialLobes`（canonicalFromExt/deriveObjectLobes 单入口；删 f0Override/inline F0/旧 diffuse；植被环境镜面按显式模型归零），`light/transparent/ssr/rtgi_units/rtgi/deferred_geometry/water` 接线，水膜唯一施加点在 G-buffer（`wetAmount>0`，有限性守卫），透明/水面不吃水膜，`point_shadow` 不动；GPU 探针 16 cases/1350 assertions、`smoke --sync` hazard 0、基线 sha256 当前仍逐位不变（bistro 无显式模型/湿膜，差异被 8-bit 输出吸收）；16 条已知红不扩。余项 A3c：ReSTIR/DI/`rtgi_hit_lighting` 数据缺口 + V10–V14 专项判据。
4. **W-C1/C2**：`SceneRadianceField` 契约 + 探针烘焙升级（去未遮挡天空）+ 镜面 probes；室内外机位与预算读数。**W-C1 已完成（2026-12-24）**：`scene_radiance_field.slang`（零 binding/零 import）定义 64B Header、32B `SceneSpecularProbe`、flags/units/fallback 与 uvw/三线性 tap/探针下标纯函数；schema + 反射生成物 + CPU 源树/布局测试 + GPU 探针 1302/1302，4 条变异红。**W-C2a/C2b 已完成（2026-12-24）**：`rtgi.grid.iterations`（默认 0，上界 3）→ `RtgiProbeGridPush` 124B + binding16 `g_fieldPrev` + `rtgi_bake:field` ping-pong Neumann 修正（`C1=T·(F0−E_sky·I)`、`Ck=T·C(k−1)`、`F_k=F0+ΣCk`，修正轮不重加天空/直接光/ambient）；新槽 20 / 占位表面烘焙槽 17；默认 0 基线两张截图 sha256 不变、F0 dump 未重写；iterations=1/3 smoke（C1=7.2446/C2=5.72948/C3=5.47425，DC 均值 3.634→3.872→4.109→4.274，确定性）通过；脚本测试 16 红不扩。**未做**：C2c 镜面 radiance probes 单独立项/后续；C3 消费者仍读基准场（9 枚纹理仍是 F0，修正场仅落盘）。
5. **W-C4/C3**：持久缓存（键/原子写/命中/失效/计数）+ 统一消费者接线（IBL/SSR/水面/次级命中/未来 SSGI fallback）。**状态**：C2 已让修正场落盘但 9 枚纹理仍装 F0；C4/C3 调研完成、未实施（调研见 §9.2/工作记录；时间不足时明确留给后续，不假称通过 V19/V22）。
6. **W-B2**：reset/generation 单源 + `deriveVelocityField` 多消费者（单独重锚；可放 C 之后或与 D 并行）。**已完成（2026-12-24）**：`history_events.cppm`（HistoryEvent 5 位/kInvalidating=FirstFrame|Resize|CameraCut/HistoryGenerationEpoch）、`historyEventsFor` 单探测 + `taaHistoryUsable` 薄包装；TAA 每帧算一次经 FrameDrawList/SceneDataService 快照喂 TAA/降噪尾/ReSTIR GI/DI/FSR；`OriginRebase`/`MaterialEpoch` 仅通知不失效（MaterialEpoch 无生产者）；velocity 改 `VelocityConsumer` 位集派生（SSGI 位已定义今天 false）；静态基线 sha256 不变、smoke sync hazard0、16 红不扩、3 条变异红。
7. **W-D**：EVSSM/hybrid 图内化（图属多 mip RT + point face 图属 depth）+ 删除 `externalImage` 与全部特判；
   16 条已知红归零；夜景 A/B 保锚；**SSGI 开工前必须完成**。**W-D1 已完成（2026-12-24）**：`RgAttachmentDesc`/
   `RgCompiledAttachment` 尾追加 `mipLevels`/`usage`/`descriptors`（`RgAttachmentDescriptorDesc` 无 heapSlot），
   `visitAttachmentFields` 尾展开（四枚 attachmentTableHash 有意重锚，activeGraphHash 不变）；新 `render_graph:attachment_spec`
   校验（仅图属 RT、mip 段合法、至多一 sampled、storage 不上 depth、显式描述符需显式 format、usage 完整覆盖、
   storageImage 与显式 storage 互斥）；新 `graph_rt_spec::rtSpecFor` 单一转换器 + `needsPreCreatedRtEntry`/`checkPreCreatedRtEntry`
   预建条目护栏；执行器 `ensureOffscreenAttachments` 全部图属 RT 走转换器。新增 8 例 + 2 条变异红；16 已知红不变、
   两张基线 sha256 仍逐位不变、smoke sync hazard0。**W-D2a 已完成（2026-12-24）**：EVSSM 矩图/点光深度图集/点光矩图
   均迁为图属 RT（见 §9.2）；方向光/点光模块删本地规格、一次性布局转移与跨 pass 边（`evssmDepthToCompute`/
   `evssmMomentsToLight` 及 `anyWriteGlobal`/`fragmentRead` 原子），只留 mip 级间链；点光 face 用 `GraphicsPassTargets::depth`
   单整幅 dynamic rendering 实例 + 逐 tile 动态态；`kEvssmMipLevels` 归 `pass_vocabulary`；`just build`/`checks`/`tools-check` 绿，
   `just test` 2320 例 2311 过 9 红（全是旧 externalImage 家族，属已知 16 子集），默认/方向 EVSSM/点光 EVSSM/hybrid `--sync`
   smoke 全过（errors=0/hazard0），两张基线 sha256 仍 `6ff57d6e…`/`19ac7bb4…`，1 条变异（sampled 描述符布局）红并 `cp` 还原。
   下一步 W-D2b（删 `externalImage` kind 与重写旧测试至 0 失败）。**W-D2b 已完成（2026-12-24）**：`RgAttachmentKind::externalImage`
   整档删除（枚举/kindName/usage 四谓词/`graphPlansImageLayout` 死辅助/`render_graph_external`/`slot_compat`/assembly ledger
   `externalImageAttachments` 与 `externalImages=` 日志键/`lua_graph_plan_impl` 词表/`render_graph_config_impl` Lua 词表/
   执行器 `vkrenderer_passrec`/`vkrenderer_offgraph`/`debug_rpc_capabilities`/`graphics_registry` 全部分支与注释）；恢复 graphics
   pass `storageImage*` 合法档并把 `usageInfo(storageImageRead/Write).stage` 扩成 `AllGraphics|ComputeShader`（避免 graphics
   消费者 barrier 漏阶段）；旧 externalImage 专属测试文件删除，其余 8 个测试文件改写为图属 RT 正反契约
   （resident 仅 buffer/AS、六档 kind 表、graphics storageImage 正向+barrier、AS/buffer slot 兼容追加）；`just build`/
   `checks --strict`/`tools-check` 绿，`just reflect` 无生成物变化；`just test` **2315 例 2315 过 0 失败 / 390057 断言全过**；
   smoke 默认/方向 EVSSM/点光 EVSSM/hybrid `--sync` 全 PASS errors=0/warnings=4/hazard0；两张基线 sha256 仍
   `6ff57d6e…`/`19ac7bb4…`；变异（graphics storageImage 退回 compute-only）`test_compute_pass` 红并 `cp` 还原全绿。
   **W-D 轨道收口：SSGI 开工前置已清零。**
8. 收尾：`just build` / `just test`（必须 0 失败）/ `just checks --strict` / `just tools-check` / 相关 `just regress`
   锚更新；文档更新（本计划状态、`docs/ssgi_gtao_plan.md` 引用、`docs/技术概念.md` 若新增机制）。

每刀都带：无设备单测、至少一条变异红线、涉及画面的刀跑 `just shot`/`just regress` 对比、门关/旧锚零漂移证明。
W-D 之前 `just test` 的 16 条已知红基线允许保持，但失败集合不得扩大；W-D 之后必须全绿。
若某刀必须重锚，单独 A/B 记录旧/新哈希与差异归因，不与阶段 A 混刀。

## 8. 已知风险 / 待决

- **锚的既有漂移**：F4 发现出厂 `just regress floor --start-frame 64` 读得 `673f122f…` 与旧文档锚不同（未追因，
  可能是工作区既有改动/机器绑定）；W-D 前先记录当前基线，不把既有漂移混进新刀。
- **EVSSM/hybrid 图内化的取舍（已裁）**：不恢复 externalImage 后门、也不删 EVSSM/hybrid——它们是重要夜景选项、
  刚加入不久。留给轨道 D：把矩图/深度图集变成图属 RT（多 mip/自定义规格由图声明与同步），完成后删 `externalImage`
  整个 kind 与特判；16 条已知红在 D 完成前保持红，但不得扩大。D 的风险点是描述符 heap 槽号（管线 shader object
  需装配期确定槽）与多 mip/subresource 的图布局链；先在无设备形状 golden 钉住再由 B50 夜景 A/B 验。
- **阶段 A 的逐位零漂移**：`.slang` 函数边界/SSA 重排可能改 FP 形态（VFX/RTGI 已有实测先例）；每刀先拿既有锚当红绿灯，
  任何 1-LSB 变化按阶段 B/C 处理并重锚，不硬塞进 A。
- **缓存键完备性**：漏掉静态灯/sky/style/格式/baker 版本 = 缓存成为第二真相源；键比较与失效日志要可读可测试。
- **预算**：SH9 + 镜面 radiance probes 可能远超「两秒」；先降参数、再缓存；单卡隔离测，别拿 5090 估。
  **2026-12-24 用户拍板**：先在当前 `strixhalo-gentoo`（Radeon 8060S）实测；8060S 是主流 RT（≈RTX4060 级，B50 同为主流），
  **不是最弱档**（最弱是 9950X 上的 Raphael 核显）；超预算允许预烘焙精度分档（参数组合，非全局 tier 枚举，见 §5.4）。
- **不要顺手回 VFX P3 / SSGI**：本计划收口前 VFX P3（play_script/编辑器/marker）暂停；SSGI 等本计划 + VFX P3 之后按
  `docs/ssgi_gtao_plan.md` 再启。

## 9. 施工裁决 / 哲学与决策风险台账（自治推进，待用户醒后复核）

> 用户 2026-12-24 睡前授权：按计划自主推进，重大抉择/架构问题不必等醒；可能违反哲学或与既有决策冲突之处记入本表。
> 每条记「事实 → 本次裁决 → 风险/何时复核」，不是新增需求。

### 9.1 已落地（W-B1 / W-A1）
- **W-B1 范围比任务卡四消费者多两处**：实际把 `rtgi_di_final.comp.slang` 与 `velocity.frag.slang` 迁到同一 `TemporalReprojection`
  数学；纯数学抽离不改策略/量化，截图/探针逐位零漂移。风险 = 未来改共享 helper 会多动两个消费者，按阶段 B/C 单刀 A/B。
- **W-A1 `specBase` 与粗糙度拆字段**：计划字面 `specBase = F0 + roughness` 若照字面会把颜色与标量混进一个字段；本次裁决
  `specBase` 只存 F0 颜色，粗糙度另置 `specRoughness`（plan 中 `+` 按「同一分支一起给」解释）。风险 = A3 接线必须同时读两字段。
- **W-A1 显式插值 `lobeLerp(x,y,a)=x*(1-a)+y*a`**：实测 Slang `lerp`→`FMix` 在 a=1 时不等 y（NVIDIA 5090 上差 2 ulp），
  故 `material_lobes.slang` 不用 `lerp`。**与现有消费者 `lerp` 的差异**属 A3 阶段 B/重锚边界：接线时若出现 ≤2 ulp 漂移，
  单独 A/B 并记录旧/新锚，不能塞进阶段 A 硬改；风险 = A3 零漂移不是结构性保证而是逐消费者实测。
- **W-A1 植被环境镜面未加独立布尔**：`specBase` 保持 `0.04`（直接光高光不能绕），环境镜面 ×0 仍由 A3 消费者按显式
  `SurfaceModel == Vegetation` 保留。**哲学风险**：模型语义在派生点与消费者两处都被知道（不是单点真相），A3 必须明确标注并
  在 V10–V14 判据里钉住；若后续要消灭这处双读，需再改契约并 A/B。
- **W-A1 `wet_film` 与现有全局湿面并存**：现有 `WetTuning` + `deferred_geometry` 按 roughness 门控做的场景级湿面调制**原样保留**；
  新 `wet_film` 是逐资产显式 overlay（`amount/thickness/absorption/ior/roughness`），两者同名不同义。**风险**：未来同屏叠加可能
  双计/互相覆盖；A2/A3 期间必须保持两条路径独立，是否合并由后续单独裁决并 A/B，不在 A1/A2 顺手改。
- **W-A1 `SurfaceModel` vs `MaterialClass` 双分类**：后续已收敛到唯一数值 `RenderMode` 通道（`RenderMode →
  MaterialClass` / `SurfaceModel` 纯派生）；旧 `legacyClass` 回落删除。优先级固定在资产边界：
  显式数值 `render_mode` > unlit 事实 > transmission>0 > OpaquePbr；`WaterBody` 只能显式，`Light` 落 `OpaquePbr`。
- **W-A1 IOR→F0 单源化了 `transmission.slang`**：`transmissionF0` 改为转发 `material_lobes.slang::iorToF0`，`transparency/point_shadow`
  SPV 依赖补登。实测 `transparent.frag.spv` 仅 ID 编号变化、归一化指令流相同，其余三个产物字节相同；主 agent 重采
  `baseline1_ext_gi`/`baseline2_int_di` sha256 与 W-B1 前一致。风险 = `transmission.slang` 现在传递依赖 `material_lobes`，
  后续动该 helper 的影响面更大，依赖清单必须随 `just reflect`/R1 维持。
- **W-A1 水膜 Beer–Lambert 的 GPU 判据边界**：GPU 探针只用零吸收（`exp(-0)=1` 精确逐位），非零吸收由 CPU 数学闭式覆盖；
  GPU `exp` 与 CPU `expf` 不保证逐位相同。**风险**：未来若把非零吸收纳入逐位契约，需要专用数值判据而非硬加容差。
- **W-B2 历史事件/重置收敛落地（2026-12-24）**：新增 rlbase `history_events.cppm`：`HistoryEvent`
  `FirstFrame/Resize/CameraCut/OriginRebase/MaterialEpoch` 五位、`kInvalidatingHistoryEvents = FirstFrame|Resize|CameraCut`
  唯一策略点、`invalidatesTemporalHistory`、`HistoryGenerationEpoch<N>` + `historyGenerationAdvanced`（精确逐元素，基准
  同刻推进）。`taa_jitter.cppm::historyEventsFor` 是事件探测唯一来源（`cameraJumps` 阈值不复制），`taaHistoryUsable` 改薄包装。
  `TaaState.historyEvents` 每帧算一次（`ecs_impl.cppm`），`historyValid`/`denoiseHistoryValid` 从它派生；`FrameDrawList`/
  `SceneDataService` CPU 快照（无 GPU schema 变更）喂 TAA、降噪尾、ReSTIR GI temporal、ReSTIR DI temporal/final、FSR reset；
  `OriginRebase`/`MaterialEpoch` 只通知不失效（rebase 由 payloadMotion 补偿；参数 0/0 = 无材质修订生产者）；三处消费者
  generation 数组换共享快照。`deriveVelocityField` 改 `velocityConsumers(fsr,denoise,ssgi)` 位集（`VelocityConsumer::Ssgi` 位
  已定义、今天传 false）；`velocity.object_motion` 仍只跟 FSR（既有测试保留）；`restir_window` 预算位移与 shader 抖动后
  `prevViewProj` 已文档分名、公式不合并。验证：`just build`/`checks --strict`/`tools-check`/`just velocity-check` 绿；
  `just test` 2309 例 16 已知红无新增；`just smoke --sync` hazard0；`baseline-ext/int` sha256 仍 `6ff57d6e…`/`19ac7bb4…`；
  3 条变异红（CameraCut 移出失效集、OriginRebase 加入失效集、velocity 漏 Denoise 位）经 `cp` 还原。残留：材质切换
  reset 无生产者（MaterialEpoch 仅词表）；无相机跳切图像判据（仅 CPU 单测/接线）；FSR 只加 reset 未改抖动相位；无消费者
  读 OriginRebase 通知位；`DenoiseCameraSnapshot` 矩阵/jitter 字段无读者保留；世代名单仍各自持有（仅比较/快照统一）。
- **W-C1 契约落地（2026-12-24）**：`SceneRadianceFieldHeader` 64B（16×4B 标量，magic `0x31465253` 'SRF1'、
  version 1、flags 含 Diffuse/Specular/SkyFallbackSkybox/SkyFallbackSkyTable/IncludesDirect/SunInSkySH/EnvIntensityAtBake、
  bounceCount、diffuseProbeCount、specularProbeCount/FaceSize/MipCount/AtlasLayers、skyFallbackMode、units、envIntensity、
  4 reserved）与 `SceneSpecularProbe` 32B（位置/半径/atlasLayer/flags/pad）；`units=0` 唯一允许（L 投影，消费者自己做
  余弦卷积），`units=1` 保留禁写；网格 origin/extent/res 刻意不进 header（唯一源 = `RtgiParamsBlock`/`RtgiGridParams`）。
  纯函数 `sceneRadianceFieldUvw`（与 `rtgi_volume_field.slang` 同式）、`sceneRadianceFieldTap`（x 最快 8 角权）、
  `sceneRadianceFieldProbeIndex`（与 `gridProbeIndex` 同式）。`scene_radiance_field.slang` 零 binding/零 import；schema +
  `rgl_reflect_slang` 生成 `scene_radiance_field_types_generated`；CPU 5 例/152 断言 + GPU 探针 1302/1302；4 条变异红
  （uvw res−1、tap 权重对调、flag 值、schema offset）；无运行期变化，16 条已知红不扩。C2 交接：烘焙必须置 units=0，
  正确填 bounceCount 与 SunInSkySH/IncludesDirect/EnvIntensityAtBake；缓存键需含 magic/version/flags/envIntensity/spec 维度。
- **W-C2a/C2b 多弹射修正落地（2026-12-24）**：配置 `rtgi.grid.iterations`（RuntimeConfig::rtgiGridFieldIterations，默认 0，上界
  `kMaxGridFieldIterations=3`，越界由 `bakeInputIssue` 硬拒；配置层不静默 clamp）→ `RtgiBakeInput::fieldIterations`。push
  `RtgiProbeGridPush` 124B（fieldIteration @84 / fieldOrigin @88 / fieldExtent @100 / fieldRes @112；≤128 硬界）+
  `[[vk::binding(16)]] g_fieldPrev`；`rtgi_bake:field` 新分区做逐轮 ping-pong（cells→fieldPrev→dispatch→staging 读回）和
  `F_k=F(k−1)+C_k` 累加；落盘 `rtgi_grid_field_iter{k}.bin`（每轮累加场，布局同 cells）+ `logFieldRounds` 逐轮 maxAbs。
  修正公式：`F0` 为现行基准（含命中面未遮挡天空×envIntensity、直接光/ambient）；第 1 轮 `C1=T·(F0−E_sky·I)`、第 k≥2 轮
  `Ck=T·C(k−1)`，修正命中着色只取上一轮场的三线性辐照度（经 C1 uvw/tap/probeIndex + `sh9Irradiance`），不再加天空/direct/
  ambient；不写面/平面/命中表；`units=0` L 投影。新增槽 `rtgi.bake.fieldprev`（共 20 槽）；`rtgi_surface_bake` 复用同 SPV
  补了占位 `g_fieldPrev`（17 槽）但该路径在 HEAD 本就因缺 `lightArray`/`sceneHeader` 映射而 VUID-11292（未越权修，记债）。
  验证：`just build` / `just reflect` / `just checks --strict` / `just tools-check` 绿；`just test` 2297 例 16 已知红无新增；默认 iterations=0
  `baseline-ext/int` sha256 仍逐位不变，F0 dump 未重写；smoke `iterations=1` PASS C1=7.2446、`iterations=3` PASS
  C1=7.2446/C2=5.72948/C3=5.47425（DC 均值 3.634→3.872→4.109→4.274，逐轮递减，两次启动 1 轮文件 sha 相同）；
  变异①第 1 轮天空减法改加、②删 ping-pong 拷贝，均在 `test_rtgi_bake` 红并 `cp` 还原。风险/交接：修正轮用场原生单位（不乘
  envIntensity），第 1 轮精确抵消基准命中面天空项；`sh9Irradiance` 的 max(·,0) 对负残差非线性会偏亮（C3 A/B 量）；
  命中面当时仍只有 baseColor（后由 A3c 静态材质表/baseColor tint 关闭）；9 枚 3D 纹理仍装 F0，修正场只落盘（C3 才消费）；C2c 镜面 probes 未做；
  性能未单独计时（bistro smoke 墙钟 4.3–4.4s 主导为启动其它开销，不作 V20 预算读数）。
- **C2c 镜面探针烘焙 + 缓存 v4 落地（2026-12-24）**：`scene_radiance_field` header v3（`specularAtlasProbes` @48；
  `SceneSpecularProbeFlag`/`SceneRadianceFieldFallbackStat` 入 schema/生成物）；`rtgi.specular` 五键配置（`enabled` 默认 true、
  `face_size=16/mips=5/rays_per_texel=1/prefilter_samples=128`），合法域 `specularParamsIssue` 硬拒。三枚镜面 shader 与
  `RtgiSpecularBake`（raw→盒式链→GGX 预滤波→host 回读 flags/counter→装槽）；8060S `maxArrayLayers=8192` 小于 12288 ⟹
  **偏差**：不改头字段语义，按设备容量拆至多两枚 cube-compatible RGBA16F atlas（默认 1365+683），槽位比计划多 **binding 80 atlas1**，
  消费者须按 `probeIndex < header.specularAtlasProbes` 选 atlas 并对 atlas1 用局部 probe index；`atlasCount>2` 显式 WARN+跳过。
  `rtgi_grid` 缓存 **v4**（format/baker=4，14 组键，含 specular 组与三枚镜面 SPV 哈希；payload = 漫反射平面 + 64B specular 段头 +
  64B header + probe 表 + 两枚 atlas 全 mip 字节）；命中读盘 16 ms + 安装 58 ms，冷跑写 33.9 MB、镜面冷烘 340 ms（8060S smoke）。
  默认开启（`RuntimeConfig`/`configs/runtime.lua`）；但 C3d 消费者尚未接线，当前镜面场只烘/装槽，画面消费留待 C3d。风险 = 缓存键
  未含设备 `maxArrayLayers`（跨设备复用如果容量不足由 `installCached` 校验后跳过并 WARN）；`rtgi_bake_cache.cppm` 拆出
  `:cache_spec` 分区；后续 C3d 收尾又拆出 `rtgi_specular_bake:cache_ops`（缓存段/装槽发布/阶段编排/布局规划），
  `rtgi_specular_bake_impl.cppm` 已压回 500 行内，风格门禁 0 警告。
- **C3d 镜面场消费者接线（2026-12-24）**：新增 `specular_field.slang`（绑定 75..80；唯一查询入口
  `sceneSpecularFieldRadiance(P,R,roughness,out L)` + `sceneSpecularFieldReady()`；复用 `scene_radiance_field` 三线性/覆盖/LOD；
  atlas 选择按 `header.specularAtlasProbes` 且 atlas1 用局部探针号；三枚回退计数 `sampled/coverageMiss/notReady` 原子累加）。
  `pbr.slang::shadeAmbientResolved` 场命中用同一 split-sum 权重（基础+clearcoat+sheen，**不再乘 `env.intensity`**），未命中/覆盖外
  逐字回落旧 `shadeAmbient`；旧 `shadeAmbient` 算式零改动。`light.frag`、`transparent.frag` 两处、`ssr_trace.frag` 改调同一入口
  （light 与 ssr_trace 调用实参逐字一致，新增 `test_specular_field.cppm` 源树钉住），`water.comp` 反射改查同一场（S,R,roughness）
  且 DDA/Fresnel 不动；`appendSceneFieldSlots` 进 model/light/ssr_trace，`WaterPass` 按名映射六槽 + `rtgiParams`，退出账本登记
  `reportSceneRadianceFieldFallback`。验证：`just test` 2373/2373；`just reflect`/`just build` 绿；8060S smoke 默认/默认+SSR+water/
  门关三臂均 PASS errors=0（field on sampled 3,790,332/0/0；+SSR+water 3,981,480/0/0；门关 notReady 3,790,332 并 WARN）；
  基线 A/B（on vs off）：外景 wetground 线性平均 0.1147→0.0531（-53.72%，差值像素 93.38%）、室内 DI 0.0400→0.0716（+78.78%，
  差值 98.21%）；重锚 `docs/画面基线.md` 与 `tools/rtgi_gate_on.py` 为 `64cee912b44d96c4`/`36bc81912f4d48bf`。已知残留（记风险）：
  bistro 室外镜面内容主要是水膜、室内玻璃杯走透明/透射路，尚未把这两类做成独立像素级 V19/V21 判据；SSR 相消为源树/同函数契约
  而非真机像素量具；缓存键未含设备 `maxArrayLayers`（跨设备不足由 `installCached` 检测跳过）。
  最终烘焙时长（8060S，默认出厂 bistro，干净缓存）：漫反射 A 33.7 ms + B 139.3 ms ≈ 173 ms + 镜面探针 344.0 ms
  ≈ RTGI 冷烘计算 517 ms（总冷启动 miss→写盘 0.64 s 含 33.9 MB 缓存写盘/诊断）；热缓存读盘 16.5 ms + 镜面安装 57.0 ms。
  收尾：`rtgi_specular_bake_impl.cppm` 已拆出 `rtgi_specular_bake:cache_ops` 分区，`just gates` 六步全绿（style/doc 0 警告）。
- **W-A2 sidecar 策略与影响面（其字符串 `surface_model` 已被后续 RenderMode 收敛取代）**：`wet_film` 在场即五字段
  全必填（`amount`/`thickness`/`absorption`/`ior`/`roughness`，`amount=0` 是显式关闭；无隐式默认避免 silent no-op），
  嵌套子键不在 `present` 采集面、靠严格子解析白名单兜底（已知盲区，已在测试钉住）。只落 sidecar（不做 glTF extras
  解析——无标准扩展，别的 DCC 写 extras 暂不识别），字段尾追加到 `AssetProfile::Material`/`GltfPrimitive`/`MaterialAsset`。
  为守住 500 行预算按职责拆了 `asset_profile:lua_read` 与 `asset_profile:material`（纯搬移 + 新条目语法）。
- **渲染模式匹配收敛落地（2026-12-24）**：新增 `rgl/base/render_mode.cppm`（`RenderMode` 固定数值 anchor 0..18 +
  `renderModeName/FromName` 唯一显示名映射 + `materialClassOf` / `surfaceModelOf` / `resolveRenderMode`）；
  `AssetProfile::Material`/`GltfPrimitive`/`MaterialAsset` 用数值 `renderMode` 取代 `surface_model` 字符串；
  loader/资产边界解析一次（unlit/transmission 事实回落，显式数值覆盖）；`resolvePipelineSpecName` 与
  `material_wiring` 改为按数值枚举查表（配置可读 mode 名只在装载边界转枚举）；删除 `classFromStyle`、
  `patternStyleForMaterial`、`materialRules`、`main_assets` pattern 审计、`material_styles` 键与显示标签对渲染的
  一切影响。bistro 外景 12 灯 `render_mode=5` / 10 植被 `render_mode=2`、室内植被 `render_mode=2`；
  blend_lit QA 由 `tools/qa_scenes.py` 生成同名 sidecar 显式声明 0/2/5。防复发：`tests/test_render_mode.cppm`
  只改材质名/style 标签时全部派生结果逐位不变 + 源码树字符串匹配护栏（显示名映射白名单）；变异（模式匹配改回
  字符串、破坏装载边界 unlit/transmission 参数回落）均实测红后 `cp` 还原。
  验证（2026-12-24 本机 gentoo-9950x / RTX 5090）：`just gates` 六步全绿（`just test` 2340 例 / 397954 断言全过）；
  `just smoke --sync` PASS（errors=0 / hazard 0）；默认双基线 `baseline1_ext_gi` / `baseline2_int_di` 文件 sha256
  仍分别为 `0bab2bbebed50817…` / `d24f13f88adf1e95…`（逐位不变，未重锚）；`just test-gpu` 84 例 76 过 / 8 红
  （全部为本机既有设备 golden 红，见 `docs/机器档案/gentoo-9950x.md`，无新增）。
- **A3d-0 V10–V14 CPU/源树判据（2026-12-24）**：`tests/test_material_lobes.cppm` 新增「A3d-0 V10–V14」用例，
  钉住单源派生逐位一致（V10）、金属漫反射零与 `rtgi_units` 唯一 Lambert 公式（V11）、电介质/玻璃闭式（V12）、
  水面零光瓣 + wet_film 只经统一 overlay/G-buffer 施加（V13）、`rtao.frag.slang` 不绑定材质/镜面项且 AO 只乘
  GI 漫反射（V14）；`tests/test_asset_profile.cppm` 增补 `assets/bistro_interior_wine.rgl.lua` 出厂草稿断言
  （Plants=Vegetation(2)、glass/wine/water/ice 仅显示标签且无显式 render_mode、8 条登记 + 2289/74 对账）。
  A3d-1 仍为残项：专用金属/玻璃/植被/湿膜/白 factor+彩色纹理场景、材质 debug views（diffuseBase/specF0/
  transmission/roughness）、四路图像/附件分桶与逐刀 A/B；A3c-4 收尾裁决（SSOT+SOLID）：本轮收尾做
  ReSTIR 次级 MASK（已完成，见下）+ MaterialEpoch 生产者 + 空间 WetTuning 命中响应（抽共享纯函数模块
  + 烘焙期/命中点施加 + 进缓存键）；ORM 纹理命中拆为后续可选增强；命中点 normal map（SH9 Lambert 体场
  收益极低）与顶点色（ModelVertex 48B 无字段且无真实资产驱动）明确记为能力边界/残债，不塞进本轮收尾。
- **A3d-1 材质专项验收与受门控 debug views（2026-12-24）**：
  - 受门控独立通道：`configs/diagnostics.lua` 新增 `material_debug` 字符串开关（off / diffuse_base /
    spec_f0 / transmission / roughness；默认 off，未知值启动失败）。off = 渲染图没有 `material_debug`
    pass/附件、`light.frag.slang` 一字不动；开 = 在 deferred light 之前插独立 compute pass
    `material_debug`（输入 gbuffer_albedo / gbuffer_metalrough / gbuffer_position / depth，输出 linear
    rgba16_sfloat storage `material_debug`），节点体 `MaterialDebugPass` 构造首行早退。shader 调用
    `material_surface.surfaceMaterialFromExt`（内部单点 `deriveMaterialLobes`），不手写 F0/diffuse 公式；
    命名回读补了 compute 阶段依赖（`frame_capture_impl.cppm`）。
  - 场景与配置：`tools/qa_scenes.py` 新增 `material_spheres`（6 颗同深同半径球：电介质 / 金属 / 玻璃 /
    植被 / wet_film 湿膜 / 白 factor+彩色内嵌贴图；sidecar 写 render_mode/wet_film；manifest 每球带屏幕
    区域与闭式期望；连跑两次 sha256 逐字节一致）。`qa/configs/material_spheres/` 独立配置（aa=off、
    全局 wet strength=0、shadow=none、rpc 开）。
  - 真机分桶读数（gentoo-9950x / RTX 5090，headless + VVL syncval on，errors=0；PNG 按 sRGB 反解）：
    diffuse_base：电介质 (0.799,0.202,0.202)、金属 (0,0,0)、植被 (0.202,0.651,0.202)、湿膜
    (0.429,0.429,0.429)、纹理 tint (0.202,0.701,0.896)；spec_f0：电介质/植被/湿膜/纹理 0.0395、
    金属 (0.947,0.784,0.352)；transmission：全部 0；roughness：电介质 0.501、金属 0.250、植被 0.799、
    湿膜 0.205、纹理 0.501。玻璃球因 transmission>0 走透明段、不写不透明 G-buffer，material_debug 在
    其区域读背景 0（如实记录，无造假）。ao 附件 6 球区域均为 1.0（球体孤立在空场景、无遮挡物，读数
    随金属度/粗糙度无分叉；另有 `rtao.frag.slang` 源树契约）。
  - 验证：`just reflect` / `just build` / `just test`（2355 例 0 失败）/ `just checks --strict` /
    `just tools-check` 绿；`just smoke --sync`（errors=0 / hazard 0）；`just rtgi-gate-on` 默认门关双基线
    逐位命中 `ca057c6db344586f…` / `0af89f6c9bb8a42a…`（零漂移）；两条变异（shader 源树破坏单点调用 /
    门关误开）实测红后 `cp` 还原复测绿。
- **A3c-4 第一刀：ReSTIR 次级命中 MASK 与 `restir_resolve` 可见性对齐（2026-12-24）**：
  - 共享实现收拢到 `rtgi_probe_grid.slang`：`kRtgiMaskMaxAttempts=8u`、`kRtgiMaskRayEpsilon=1e-4`、
    `rtgiMaskTexel(uv, w, h)`、`rtgiMaskAccept(m, alpha)`，`rtgi_probe_grid.comp.slang` /
    `restir_init.comp.slang` / `restir_resolve.comp.slang` 三处同源，删除重复手写。
  - `restir_init.comp.slang` 次级命中改为有界重打循环，同一次纹理采样复用给 alpha-test 与 `baseColorTint`；
    `restir_resolve.comp.slang` 追加 `instanceCount`（@68，72B）与 `g_instances/g_masks/g_textures`
    （binding 18/19/20，复用烘焙槽），final visibility（去 `RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH`）
    与 NEE 射线接入同一有界 MASK 重打；`rtgi_restir_detail.cppm` 拆出共享装配 helper 保 `:impl` <500 行。
  - 双基线 A/B 重锚（冷跑 `RGL_RTGI_CACHE=0`，RTX 5090）：
    - `baseline1_ext_gi`：`0bab2bbebed50817…` → `ca057c6db344586f…`（SSIM=0.999780，mean Δ=-0.23%；
      差异集中在左上树篱/右侧盆栽等 MASK 叶片区域及地面 GI，外景 165 MASK 实例拒绝率 54.5%）；
    - `baseline2_int_di`：`d24f13f88adf1e95…` → `8c0305d4d2fee237…`（SSIM=0.999998，U(2)=0，最大厚度
      1.37px，mean Δ≈0，仅室内植被边缘薄差异）。
  - 验证：`just reflect`/`just build`/`just test`（2343/2343，+46 断言 + 2 变异红后还原）/`just checks --strict`/
    `just tools-check`/`just smoke --sync`（errors=0/hazard 0）/`just rtgi-gate-on` 全绿。
- **A3c-4 第二刀：MaterialEpoch 生产者与消费闭环（2026-12-24）**：
  - SSOT：`scene_context.cppm::MaterialEpoch`（`uint64_t value` + `bump()`）与 `bumpMaterialEpoch(entt::registry&)` /
    `bumpMaterialEpoch(MaterialEpoch*)` 唯一入口；`main_scene_world.cppm::wireTuningContexts` 装配期无条件 emplace；
    `TaaState::prevMaterialEpoch` + `taaSystem` 每帧 `find<MaterialEpoch>()`（缺位按 0）传入 `historyEventsFor`
    并在帧尾簿记推进（单帧脉冲、不粘滞；默认 0/0 不置位）。
  - 生产者：`scene_param_mirror::applyHotParam` 返回是否实际变化，仅 `water.*`（水面材质外观）变化时经可选
    `MaterialEpoch*` bump；`param_pages_impl` 材质六参数 + 水面颜色直写仅在值变化时 `bumpMaterialEpoch(rg)`；
    `main_wiring`（hot param sink / scene.lua 热载的 `applyHotParam`）接线。当前 `runtime.lua` 热载只有
    `rtgi.denoise`、`scene.lua` 无湿面/材质键、`main:cell_style` v1 白名单无材质字段 ⟹ 不硬造配置面，第三刀
    `WetTuning` 热更新直接复用 `bumpMaterialEpoch`。
  - 消费闭环：`history_events.cppm::HistoryEventSnapshot`（保完整位集 + `materialEpochThisFrame` 不粘滞 +
    `materialEpochPulses` 计数），`SceneDataService::setHistoryEvents` 经它观测并暴露 `historyEventSnapshot()`；
    `rtgi_denoise_impl` temporal 消费该观测位作诊断日志。通知位仍不失效历史（B2 策略未改）。
  - 验证：`just test` 2348/2348（398742 断言）；新增脉冲/回落/缺 ctx、快照消费、hot 镜像与参数页写入口同值不误触；
    变异红线实测（`cp` 还原）：漏传 `curMaterialEpoch` → 4 条断言红；删帧尾 `prevMaterialEpoch` 推进 → 5 条红，
    还原后绿。`just build`/`checks --strict`/`tools-check` 绿；`just smoke --sync` PASS errors=0 hazard0；
    `just rtgi-gate-on` 双基线逐位命中 `ca057c6db344586f…` / `8c0305d4d2fee237…`（零漂移）。
- **A3c-4 第三刀：空间 WetTuning 命中响应与共享湿面模块（2026-12-24；A3c 收尾三刀完成）**：
  - SSOT：新增零 binding / 零 import 纯函数模块 `rgl/shaders/wet_surface.slang`（`wetHash`/`wetFbm`/`wetFbmGrad`/`applyWetSurface`，`k<=0` 精确旁路），`deferred_geometry.frag.slang` / `restir_init.comp.slang` / `rtgi_probe_grid.comp.slang` 三处共享同一实现；`aggregateSceneBounds(registry)` 抽为单一聚合来源避免启动期空半径；`wetAnchorOffsetRt` 在 double 域算 `(rtOrigin - wetSceneAnchor).xz` 后收窄与光栅空间对齐。
  - 烘焙数据面与缓存键：`rtgi_probe_grid.slang` 新增 48B `RtgiProbeGridWet`（binding 17 `g_wet`，避开 124B push constant 上限），体烘焙与表面烘焙共用；`RtgiGridCacheKey` 扩为 13 组（新增 `Wet` 组序列化全部 11 个非 pad 字段，格式/baker 版本升 3），防止缓存成为过期第二真相源。
  - 双基线 A/B 重锚（冷跑 `RGL_RTGI_CACHE=0`，RTX 5090）：
    - `baseline1_ext_gi`：`ca057c6db344586f…` 逐位不变（SSIM=1.0；实测外景落入门控的 `Pavement_*` 材质 `metallicFactor=1.0`，静态 `diffuseBase=0`，Lambert 命中响应被金属漫反射通道结构性屏蔽）；
    - `baseline2_int_di`：`8c0305d4d2fee237…` → `0af89f6c9bb8a42a…`（SSIM=0.999465，全图变暗 0.43%，99.96% 差异像素为变暗；室内 `wet.strength=1.0` 且玻璃/酒/水/冰 `metallic=0, roughness=0.02–0.12` 落入门控，体场与 ReSTIR 命中面受同源湿面压暗）。
  - 验证：`just reflect`/`just build`/`just test`（2351/2351，1 条缓存键变异红后还原）/`just checks --strict`/`just tools-check`/`just smoke --sync`（hazard 0）/`just rtgi-gate-on` 全绿。
- **用户 2026-12-24 口径覆盖（材质正确性优先）**：原计划要求 A3「阶段 A 现有锚零漂移」作废。当前 bistro 材质并不正确，
  改材质导致渲染漂移正常（不漂才奇怪）；A3 以所有消费者读同一份 `MaterialLobes` 派生、修正现有材质语义为目标，
  允许改 `lerp`/结合序/特例与 `lerp→lobeLerp` 误差；仅要求分刀 A/B、记录旧/新截图哈希与归因并重锚。该覆盖只针对材质轨道，
  重投影/场/缓存仍按原纪律。A3 调研发现的硬冲突需在实施时逐条 A/B 裁决：`shadeAmbient` 既有硬约束、`forcesDielectric` 后传
  metallic、`Vegetation` 环境镜面归零与 `specBase=0.04` 分离、`f0Override` 哨兵 vs `specBase==0`、`wet_film` 唯一施加点
  （`deferred_geometry`）与全局 `WetTuning` 并存、ReSTIR/命中面缺少材质数据需补 GPU binding、`water`/`point_shadow` 语义不同
  不接线。
- **W-A3b 落地事实与裁决（2026-12-24）**：`MaterialLobes` 单源进入 `pbr.slang`（`shadeLight`/`shadeLightVeg`/`shadeAmbient`/
  `shadeLightExt`/`shadeLights` 全部改签名，删 `f0Override` 哨兵与内联 F0/旧 diffuse；`canonicalFromExt`+`deriveObjectLobes`
  唯一入口；`surfaceModelFromTag` 越界回落 OpaquePbr；`sanitizeWetFilm` 防 NaN）、`light.frag`、`transparent.frag`、
  `ssr_trace.frag`、`rtgi_units`/`rtgi`、`deferred_geometry`、`water.comp`（独立显式水面光瓣，不派生 WaterBody 全零）。
  裁决：saturate/lerp 等旧公式不再保留（正确性优先）；`forcesDielectric()` 仍作为消费者策略在派生**前**作用于 metallic；
  `Vegetation` 仅环境镜面按显式模型归零，`specBase=0.04` 不动；**per-asset wet_film 顺序 = 全局 WetTuning 之后施加一次**
  （只回写 G-buffer albedo/roughness；ior 无 G-buffer 通道；透明/水面不施加），与全局湿面并存风险已记。
  `shadeAmbient` 冻结约束本次以改签名但基线 sha256 仍逐位不变（两枚）作 A/B 裁决，风险 = 既有计划文档约束已被覆盖，需醒后确认。
  实测：`just build`/checks/tools 绿；`just test` 2286 例 16 已知红无新增；GPU `MaterialLobes*` 16 cases/1350 assertions；
  `just smoke --sync` hazard 0；SSR/水面 `--sync` 通过；变异（pbr diffuse 改回乘 `(1-specBase)`）源树契约红并还原。
  残留：ReSTIR GI/DI 与 `rtgi_hit_lighting` 当时未吃 `MaterialLobes`（后由 A3c 关闭，见下条）；V10–V14 专项
  图像/附件判据未全部落；`ObjectMaterialExt::hasShadingExt()` 已无 shader 消费者（保留待清理）；每像素多一次派生未测性能。

- **W-A3c 落地事实与残留（2026-12-24）**：按 §9.2 切片实施，统一语义、未强求统一载荷。
  - **A3c-0 传输契约**：新增零 binding `material_transport.slang`（`SurfaceMaterial`/`MaterialCompatibility`/行为位
    `kMaterialBehavior*`/`surfaceMaterialFromLobes`/`materialCompatibilityOf`/`materialCompatible`/`canonicalFromFields`）
    与 `material_surface.slang`（G-buffer albedo+metalRough + binding 54 `ObjectMaterialExt` → `surfaceMaterialFromExt`，
    wet=0 防二次施加）；`pbr.slang` 的 `canonicalFromExt` 共用 `canonicalFromFields`；CPU 镜像扩 `SurfaceMaterial`/
    `MaterialCompatibility` 及同式函数（`material_lobes.cppm`），`test_material_lobes` 新增兼容性/静态表/源树判据。
    未支持光瓣（transmission/clearcoat/sheen/Vegetation/Unlit/Water/wetFilm）以行为位显式携带，兼容性要求
    surfaceModel+behaviorFlags 完全一致，历史不得跨策略复用；`RestirGiMaterial` 的 BRDF 仍只实现 Lambert+单 GGX，
    行为位用于隔离与策略记录，不代表 ReSTIR/体场已支持透射/清漆/绒毛光瓣。
  - **A3c-1 RTGI 命中/烘焙静态材质表**：`RtgiProbeGridColor` 16B→64B（保留 r/g/b=baseColorFactor 旧 GT 位置，追加
    diffuseBase/specBase/roughness/transmission/surfaceModel/behaviorFlags），schema/生成物同步；CPU 唯一派生点
    `rtgiMaterialRecord(MaterialAsset)`（canonical+显式 SurfaceModel+资产 wet_film），`collectRtgiInstanceMaterials`
    填实例表并进 `RtgiBakeInput`/`RtgiSurfaceBakeInput`/缓存键全字段；`kRtgiGridCacheFormatVersion/BakerVersion`
    1→2（旧 v1 缓存自然 miss，磁盘文件名带 `-v2`）；`rtgi_probe_grid`/`rtgi_hit_lighting`/`restir_init` 命中 Lambert
    出射吃派生 `diffuseBase`，不再吃 baseColorFactor 冒充材质。静态表不含空间 `WetTuning`/纹理采样结果/ORM/法线/
    顶点色（命中面仍未全对，见下）。
  - **A3c-2 ReSTIR GI/DI 统一派生**：`RestirGiMaterial` 改 `diffuseBase/specBase/roughness/transmission/surfaceModel/
    behaviorFlags`，删旧 albedo/metallic/`restirGiSpecularF0`；BRDF、target/PDF、采样与 final 同组改吃派生光瓣；
    `restir_init/temporal/spatial/resolve` 与 DI 四 pass 全部经 `surfaceMaterialFromExt`；DI temporal 的历史
    `temporalP` 改吃历史存储材质（修复旧“历史样本用当前材质重算”的偏差），并加 `restirGiSameMaterial` 拒收。
  - **A3c-3 历史载荷与兼容性**：GI/DI 表面历史从 3/2 张扩为共享 4 图布局（pos/viewDepth、normal/valid、
    diffuseBase/roughness、specBase+meta；meta 低 12 位 surfaceModel(4)+behaviorFlags(8)、高 12 位量化 transmission），
    图契约/commit/附件/绑定与并发测试同步；兼容性阈值 = roughness 相对 0.5、反射率亮度差 0.25、漫反射亮度差 0.25，
    且 surfaceModel/behaviorFlags 必须相等；格式换代靠新图布局/缓存 v2。`MaterialEpoch` 通知位已由 A3c-4 第二刀
    接入真实生产者/消费快照（见下条），但热改资产仍须显式失效/重建，不宣称动态失效已接入。
  - **A3c-4 纹理/UV 内容（部分，债-169 未清零）**：新增共享 `rtgiHitUv`（顶点 BDA 偏移 24，硬件重心插值），
    `rtgi_probe_grid` 与 `restir_init` 绑定 `g_masks`/`g_textures`，命中用 UV 采材质 `textureId` baseColorTexture
    并乘到 `diffuseBase`（Lambert 场能力）；`RtgiTraceSlots::masks`/slotSpecs[13] 与 ReSTIR init 槽位接线。
    残留：ORM/metallic-roughness/normal 纹理、顶点色（`ModelVertex` 当前无顶点色字段）、空间 WetTuning 命中响应、
    ReSTIR 次级命中 MASK alpha-test 仍未接；不得将此刀读成命中面材质全对。
  - **验证与 A/B**：`just reflect`/`just gates` 全绿（build → test 2332/2332 → tools-check → checks --strict →
    rtgi-gate-on 冷跑双锚命中 → velocity-check）；`just smoke --sync` PASS errors=0/hazard 0；`just test-gpu`
    76/84（新增 `MaterialLobes`/restir_gi_algebra 设备用例全过；8 条红为本机既有设备事实红，见
    `docs/机器档案/gentoo-9950x.md`，非本刀引入）。变异红线（`cp` 还原）：CPU `materialCompatible` 删 behaviorFlags
    比较 → 兼容性用例红；`material_surface.slang` 改 `noWetFilm()` → 源树契约红；`rtgi_probe_grid.comp.slang`
    命中出射去掉 `* baseColorTint` → 源树契约红。默认双基线 A/B（材质正确性优先，允许漂移）：ext 旧
    `d00a555d67da7c5c5b2ec8608cfebaf6beb4bff5ac9715bc6ca2305816df979` → 新
    `0bab2bbebed50817c3f98547372b306661fc3496861ca1b0f939450afbb9ec6f`；int 旧
    `156239ba3cc262106ec067d86b823791c5140a4cf68e4329eea113c77d8357ce` → 新
    `d24f13f88adf1e95ef38c5a174249bf40841d9103c4ebd028c580f5e69952634`；归因 = ReSTIR/DI 历史材质改统一派生 +
    命中 baseColorTexture tint + 静态材质表，`docs/画面基线.md` 与 `tools/rtgi_gate_on.py` 锚已重锚。

### 9.2 待实施轨道的已识别冲突 / 高风险管理
- **W-A3 拆分建议（材质正确性优先，按数据面/消费者分刀便于归因）**：
  - A3a **已完成（2026-12-24）**：数据面 `ObjectMaterialExt` 尾追加 32B（64→96B：`uint surfaceModel` @64、
    `wetAmount/@68`、`wetThickness/@72`、`wetAbsorption(vec3)/@76`、`wetIor/@88`、`wetRoughness/@92`）；
    CPU `fillObjectMaterialExt` 唯一解析 `resolveSurfaceModel` 落 tag + 直传 wet（缺省全零，`wetAmount=0`
    使派生无算术前早退）；`scene.slang`/`scene_forward_schema.lua`/生成物/场景数据区与哨兵断言同步
    （材质表 262208→393312B，其后的透射/点光策略/face 区与 `kSceneDataBytes` 1401600 整体后移 +131104B）。
    成本风险 = staging 拷贝多 ~128KB、材质表 span ×1.5（未做性能读数）；旧 10 字段偏移不动，无消费者读新字段，
    `baseline-ext/int` sha256 仍为 `6ff57d6e…`/`19ac7bb4…`；`test_object_material_ext` 新增五模型/回落/湿膜/
    覆写用例，2 条变异红；16 红不扩。风险 = `wetIor/wetRoughness` 缺席为 0 不在值域内，A3b 必须先看 `wetAmount`；
    shader 读 tag 要用 `material_lobes.slang` 的 `kSurfaceModel*` 锚点，不硬抄数字。
  - A3b **已完成（2026-12-24）**：核心光瓣消费者（pbr 着色核/light/transparent/ssr/rtgi_units/rtgi + deferred_geometry
    wet 单点 + water 显式光瓣）已接；`point_shadow` 语义不同不动；`shadeAmbient` 签名改吃 lobes/model（覆盖既有冻结令，
    基线截图暂仍逐位不变）。详见 §9.1。
  - A3c（余项）：ReSTIR GI/DI 与 `rtgi_hit_lighting` 数据缺口补齐与接线（历史材质三图打包缺 surface model/wet；烘焙/实例
    颜色表可考虑 CPU 先派生 diffuseBase 或新增 per-instance 光瓣表）；`water`/`point_shadow` 语义不同不硬接。
  - **W-A3c 设计契约（2026-12-24 讨论记录，未实施；先 A3c-0 定契约，再动代码）**：
    - **总原则：统一语义，不强求统一载荷。** `MaterialLobes` 是唯一材质语义解释结果；G-buffer、Reservoir History、
      RTGI Hit Material Table 各自按消费者能力定义最小无损传输格式，不再各自重解旧 PBR 参数；`MaterialCompatibility`
      与 `MaterialLobes` 分轴——前者只答历史样本能否复用（按 surface class/行为 flag/关键光瓣量化特征，不用 Material ID
      或原始参数），后者答物理着色光瓣；两者都只认同一套派生逻辑。
    - **三层概念与现码边界**：资产/对象定义（`AssetProfile`/`MaterialAsset`/`ObjectMaterialExt`/`g_colors` 目前只带静态
      baseColorFactor）→ 表面求值上下文（UV/纹理/顶点色/全局 `WetTuning` 位置噪声/逐资产 `wet_film`）→ per-surface
      `MaterialLobes`。**`MaterialLobes` 不是纯静态实例数据**：现码 `deferred_geometry` 已逐像素施加全局 WetTuning 与
      逐资产 wet_film 并写 G-buffer albedo/roughness，`light/transparent/ssr` 以 G-buffer 事实 + `ObjectMaterialExt` 经
      `deriveObjectLobes(canonicalFromExt(...), ext)`（wet=0）重建逐像素光瓣；因此 RT 命中/烘焙表不能把最终
      `MaterialLobes` 当实例静态量直接缓存，应存静态 canonical 材质参数 + 不可从光瓣推导的行为 flag（例如 Vegetation
      环境镜面归零、Unlit/Water 特殊策略），命中点有 UV/世界位置/法线等上下文时再按统一 evaluator 求值。A3c-1 可先只
      接静态 canonical 参数，但必须显式标注未含空间湿膜/纹理，不得当“命中面材质已全对”。
    - **消费者能力矩阵（草案，先声明再实现；数据能表达 ≠ 算法支持）**：ReSTIR GI/DI 当前 BRDF = Lambert + 单 GGX 光瓣
      （接收面只读 G-buffer albedo/metallic/roughness；F0 目前 `lerp(0.04, albedo, metallic)`；history 存 albedo + 12+12bit
      metal/rough）；不含 transmission/clearcoat/sheen/Vegetation 特例/空间湿膜响应，也未带 G-buffer 外的材质上下文。
      RTGI SH9 体场传输 = Lambert 漫反射（命中面与接收面各乘一次 `diffuseBase`），不含镜面/透射，不得假装支持。
      Hit fallback `rtgiHitRadiance` = Lambert 直接/ambient/未遮挡天空 SH，无材质光瓣。Clearcoat/sheen 仅主 `pbr.slang`
      (`shadeLightExt`) 支持，ReSTIR/体场不支持。每个消费者对不支持的光瓣必须显式策略（隔离/近似/独立通道/flag），
      不能静默按旧 PBR 猜；`F_k` 是入射辐亮度场（烘焙必须含命中面材质响应，消费端只乘一次自己的接收面响应，不把材质
      从烘焙里删掉）；体场多弹射仍只走 Lambert，镜面/透射另立 C2c/C3d 或独立通道。
    - **CPU/GPU 单源保证（现状与要求）**：`rgl/shaders/material_lobes.slang` 与 `rgl/base/material_lobes.cppm` 目前是人工
      镜像的同公式实现 + CPU/GPU 探针向量对账（不是共享可执行代码/自动生成）；新增 A3c CPU 派生载荷必须同步扩探针
      向量与源树/布局断言，防止两实现漂移；新光瓣/新派生规则先改契约和两侧镜像再接线，禁止出现第三套材质语义。
    - **传输与历史设计**：G-buffer 只存消费者能力所需的最小无损派生切片（可能压缩 `diffuseBase/F0/roughness/transmission/
      行为 flag`，不必塞原始字符串标签/`wet_film`）；ReSTIR 的 BRDF evaluate、target/PDF、采样分布、reservoir
      权重是一套估计量，必须同批检查/更新（不得只换最终着色公式）；历史格式/派生规则变更新增 schema 版本或
      `MaterialEpoch`/HistoryEvent 失效（B2 已留 `MaterialEpoch` 无生产者）。RTGI 命中表从 `g_colors`/baseColorFactor
      升级为实例→材质绑定/静态参数表，复用现有 `MaterialAsset`/`ObjectMaterialExt`/`deriveMaterialLobes` 语义，不新造
      平行材质系统；纹理/UV/顶点色/baseColorTexture（债-169）独立为 A3c-4，不与语义正确混刀。
    - **建议切片顺序**：A3c-0 传输契约 + 能力矩阵（含 schema/源树断言，不改渲染）→ A3c-1 RTGI 命中/烘焙实例材质表
      升级（静态语义先通，标明空间缺口）→ A3c-2 ReSTIR GI/DI 当前表面 BRDF + target/PDF/采样同组接线 → A3c-3 历史兼容
      判据 + 失效（接 B2）→ A3c-4 纹理/UV/顶点色内容（债-169）→ A3d V10–V14 专项验证：金属/玻璃/植被/湿膜/白 factor+
      彩色纹理场景，四路对比（主着色 / ReSTIR / 历史复用 / RTGI 命中）+ debug views（diffuseBase/specF0/transmission/
      roughness）+ 能量无偏/变异红线。当前状态：A3c-0/1/2/3 已实施；A3c-4 已接命中 baseColorTexture tint，
      ORM/normal/顶点色/空间 wet 命中仍为残留（见 §9.1 W-A3c 记录）；`MaterialEpoch` 生产者/消费已由 A3c-4 第二刀接通。
  - A3d V10–V14 判据（CPU 源树契约 + GPU 探针 + 图像/附件分桶）；逐刀 `just shot`/`just regress` A/B 记录旧/新哈希与归因重锚。
    当前 A3b 两张基线未漂，不能据此宣称 bistro 材质已正确；需专门场景（金属/玻璃/植被/湿膜/水面）验证。
- **W-D1 图属 RT 规格落地（2026-12-24）**：新 `RgAttachmentDesc` 字段 `mipLevels=1/usage{}/descriptors`（仅
  offscreen/depthOffscreen；descriptor 项含 mipLevel/mipCount/type/layout，无 heapSlot）；`render_graph:attachment_spec`
  校验与 `graph_rt_spec` 转换器（默认档与老四参 ensure 规格逐字段同、显式链预发槽只发 sampled、执行器对显式链首建
  响亮失败/退役重建继承槽）；四枚附件表哈希重锚（activeGraphHash 不变）；`test_attachment_rt_spec` 8 例 + 2 变异红；
  D2 交接风险：矩图 sampled 描述符 layout 必须与图 light pass SRO 计划一致、启动期一次性 Undefined→General 转移必须删、
  多 mip 主 view 不能直接作 color/depth 渲染目标、预发槽需扩为按项槽表/或首建由缓存领槽、`dedicatedMemory/allocationName`
  不是图事实。D1 未迁 EVSSM/未删 externalImage，16 红原样。
- **W-D2a EVSSM/hybrid 图内化落地（2026-12-24，commit `91e1758a`）**：`planShadowEvssm` 与点光 evssm/hybrid plan 改为
  图属 RT 共享工厂（`render_graph.cppm`/`:facts` 的 `evssmMomentsAttachmentDesc`/`pointEvssmDepthAttachmentDesc`/
  `pointEvssmMomentsAttachmentDesc`/`compiledAttachmentFromDesc`，plan 与节点体启动期 ensure 同吃一份）。方向光矩图 =
  `evssm_moments` offscreen RGBA16F 2048²×8 mip、usage STORAGE|SAMPLED、8 枚 per-mip STORAGE General + 1 枚全 mip SAMPLED SRO；
  点光深度图集 = `point_evssm_depth` depthOffscreen D32 atlas²（默认 sampled SRO）；点光矩图 = `point_evssm_moments` offscreen
  RGBA16F atlas²×mips、同描述符链。策略参数经 `RgPointEvssmPlanPolicy`（`ShadowConfig::pointShadowPolicy.evssmMaxLights/
  evssmFaceResolution`，默认常量归 `shadow_config.cppm`）由 `assembleGraph` → `compileFeatures` → `RgPlanInput` 透传，
  atlas/mip 由 `pointEvssmAtlasLayout` 算术驱动。节点体（`EvssmMomentsBody`/`PointEvssmShadow` 构造）用共享工厂 →
  `compiledAttachmentFromDesc` → `rtSpecFor`（矩图带预发 sampled 槽）在启动期 ensure 拿槽；删除本地 `momentsSpec`/`depthSpec`、
  `runOnce` 一次性 Undefined→General、`depthLayout` 追踪、深度手动 barrier 链与 `evssmDepthToCompute`/`evssmMomentsToLight`
  两条跨 pass 边（同步原子 26→24），图产布局链/barrier；level 间 `evssmMomentsChain`/`pointEvssmMomentsChain` 与门保留。
  `PointEvssmFaceBody` 从 `GraphicsPassTargets::depth` 取图解析深度目标（校验非空/view/layout=DSAO），整幅一个 dynamic
  rendering 实例 + 逐 tile `applyDynamicState`。验证：`just build`/`checks --strict`/`tools-check` 绿；`just test` 2320 例
  2311 过 9 红（全属旧 externalImage 家族，无新增；此前 16 红中的 render_graph/assembly/point evssm/shadow evssm 已转绿）；
  smoke 默认/方向 EVSSM/点光 EVSSM/hybrid `--sync` 全 PASS（errors=0/hazard0）；基线 sha256 仍 `6ff57d6e…`/`19ac7bb4…`；
  变异 sampled 描述符布局 General→红并 `cp` 还原。裁决/风险：① sampled 描述符布局从旧模块的 General 改为 SRO，与图把
  light 前矩图转到 SRO 的计划一致（旧 General 与图计划错配是必然）；② `rtSpecFor` 不携 `dedicatedMemory/allocationName`，
  旧模块分配名/专用内存标记随迁移丢弃（D1 已知非图事实）；③ 点光 face 整幅单实例子 tile 动态 viewport/scissor 依赖图先发
  depth 写前 barrier（已由图 plan 产出）；④ 点光 downsample 级间 hazard 归因日志仍打印 `evssm_moments_chain`（对称首匹配
  既有行为，图边本身正确）；⑤ 共享工厂在 `render_graph_facts.cppm` 实现但声明在 `render_graph.cppm`，`render_graph_assembly`
  透传策略参数，`compileFeatures` 尾参数带默认值以兼容旧调用。D2b 待删 `RgAttachmentKind::externalImage` 全部分支/Lua 词表/
  旧测试并收口 graphics `storageImage*` 规则到 0 失败。
- **W-D2b 删 externalImage 与测试归零（2026-12-24）**：`RgAttachmentKind` 从七档收回六档；所有穷尽 switch 去掉
  `externalImage` 分支。删掉 `graphPlansImageLayout`（D1 交接的“无生产调用点”裁决：plan-only 结构性护栏已由
  `usageInfo(...).layout == nullopt` 的 buffer/AS 类型承载；不存在外部图档后该函数无意义）。`slot_compat` 仅允许终图追加
  buffer/AS；assembly 摘要删 `externalImageAttachments` 字段与 `externalImages={}` 日志键（仓内无解析消费方）；Lua 词表
  与 prelude 只剩六 kind。恢复 graphics `storageImageRead/Write` 放行（原 `3be35c2e` 契约），并**顺手把
  `usageInfo(storageImageRead/Write).stage` 从 `ComputeShader` 扩成 `AllGraphics|ComputeShader`**：因为 pass-kind 校验已
  允许 graphics 声明这两档，若 stage 只留 compute，未来 graphics 消费者的 barrier 会漏掉图形阶段（同 buffer storage 档
  给 AllGraphics 的宽档理由；增加 barrier 范围但默认 compute 路径画面/基线逐位不变，修正了 D2b worker 原卖出的残留风险）。
  测试：删旧 externalImage 专属测试文件（原 externalImage 专属 43 断言面），旧测试重写/扩充（`test_attachment_buffer`
  resident 图属两档拒绝、`test_attachment_kind` 六档表、`test_attachment_sync` 图属 image vs buffer 不对称、`test_compute_pass`
  graphics storageImage 正向与 barrier stage、`test_meshlet_cull_graph` AS+buffer 追加、RTGI plan 附件改图属 offscreen）；
  `just test` 2315/2315 0 失败。验证全绿、baseline sha256 不变；smoke 默认/方向 EVSSM/点光 EVSSM/hybrid `--sync` 全过。
  变异：graphics `storageImage*` 退回 compute-only → `test_compute_pass` 正向用例红（1 failed）→ `cp` 还原重建全绿。
  残留：`docs/compute_调研.md`/`docs/还债总账.md` 等历史文档仍可保留 externalImage 记载（历史，不是生产真相）；
  `test_render_graph_shadow_evssm.cppm` 保留来源树反“externalImage”纪律断言；graphics `storageImage*` 现无生产消费者
  （仅正向编译/单测），`usageInfo` stage 已提前覆盖 graphics 阶段；旧 assembly 日志消费方若解析 `externalImages=` 需同步更新
  （仓内无）。D2a/D2b 均无 `just reflect` 生成物变化。
- **W-C3a 最终场写回 9 枚 3D 纹理（2026-12-24）**：`rtgi_bake.cppm` 新增纯函数 `packGridFieldPlanes`（探针主序
  probeCount×27 float → 平面主序 9×probeCount×4，rgb 分通道、a 恒 0，非法形状返空）+ `static_assert` 9×3=27；
  `bakeFieldRounds` 轮数 0 仍首行早退返回空场（零 dispatch/落盘/日志/上传），>0 返回最终累加场 F_k。
  `rtgi_bake_gpu.cppm` 新增 `uploadGridPlanes`：`planesBuffer` 加 `TransferDst` usage，分块 `vkCmdUpdateBuffer`
  （≤65536B、4B 对齐；无新 VmaBuffer 分配）+ compute 写→transfer 写 WAW 屏障 + submit/wait；`rtgi_bake_impl.cppm`
  把 `copyPlanesToImages` 从基准读回前挪到修正轮之后，轮数 >0 时 pack→upload→copy（copy 屏障源阶段 transfer/TW），
  轮数 ==0 原样 compute/SW→transfer/TR；`initialized` 仅在最终 copy 成功后才置 true。单测 +3 例（打包 golden/形状
  拒绝/源树契约），`just test` 2318/2318 0 失败；变异①打包 plane/probe stride 对调（74 断言红）②上传闸 `>0` 改 `>1`
  （源树契约红）均还原重建绿。默认 `smoke --sync`/两张基线 sha256 仍 `6ff57d6e…`/`19ac7bb4…`，默认不触碰场 dump；
  iterations=1/3 `--sync` 全 PASS hazard0；真实变化在烘场消费者（`rtgi.realtime=false`，wetground 第 64 帧）：旧
  iter1/iter3 同 `a6ce5d00…`，新 iter1 `aff45581…`（luma 94.44→116.38，+21.93）、新 iter3 `4faed878…`
  （94.44→128.33，+33.89），98.5%/98.7% 像素变化、97.5%/98.7% 变亮、无全白塌缩且 iter3 单调强于 iter1，方向与
  Neumann 累加 F_k 相符；默认 `rtgi.realtime=true` 读屏幕空间 `rtgi_diffuse_full` 不经烘场故截图逐位不变（归因明确）。
  残留：C3b（`restir_init`/`rtgi_hit_lighting` 次级环境读体场）与 C3d（IBL/SSR/水面镜面，待 C2c）未做；轮数 >0 启动期
  多一条 CB/5 次更新，无性能预算读数（启动期一次性）。
- **W-C3b 命中面环境读体场（2026-12-24）**：`restir_init.comp.slang` import `rtgi_volume_field`，命中几何分支按
  `rtgiVolumeFieldReady()` 门：就绪时 `hitRender = rtSpaceToScene(hitPos)`（渲染相对空间）→ `E_field =
  rtgiVolumeFieldIrradiance(hitRender, hitNrm)` → `L = lambertOutgoing(E_field, albedo)`（**不**调 `rtgiHitRadiance`、不叠
  `irradianceSH*envIntensity` —— 场已是含直接光/环境/天空/多弹射的总场，避免双计）；未就绪（未烘/不支持线性过滤）逐字回落旧
  `rtgiHitRadiance(... irradianceSH*envIntensity)`。`RtgiRestirInit` 构造期 `ensureRtgiGridSlots()` 幂等取 9 槽并逐名映射
  `rtgiGrid0..8`（36..44）+ 混合 `makeMappedCompute` 映射 sampler heap `rtgiGridSampler`（45），装配链
  `main_scene` 传 `samplers.ensureShared()` → `assembleRtgiTrace` → `registerRestirProduction` → `RtgiRestirInit`；
  `computeAccess` 无新增 compute hazard（只读场槽由 bake/transfer 写）；`just reflect` 更新 `compute_access.json`/
  `compute_bindings_generated.cppm`（restir_init 绑定 28→47，含被 DCE 的 emissive 声明）/`reflection_manifest.txt`。
  单测 +2（`test_restir_gi` 源树契约 + `test_compute_bindings` 绑定面）；`just test` 2320/2320 0 失败；`checks --strict`/
  `tools-check` 绿；默认 `smoke --sync` errors=0/hazard0；iterations=1/3 `--sync` 通过（p50 59.0→59.7→61.0，证明修正场进入
  实时链）；`rtgi.realtime=false`（含关 `denoise_shape`/`denoise_split_tail`）`--sync` 通过；变异①场分支加回
  `rtgiHitRadiance` 双计（4 断言红）②映射丢 `rtgiGrid8`（1 断言红）均 `cp` 还原重建绿。默认基线 A/B（iterations=0，F0 场）：
  ext 旧 `6ff57d6e…` → 新 `d00a555d67da7c5c5b2ec8608cfebaf6beb4bff5ac9715bc6ca2305816df979`（95.7% 像素变，亮度均值
  101.72→105.64 +3.86%，80.7% 变亮/12.5% 变暗，无白裁塌缩）；int 旧 `19ac7bb4…` → 新
  `156239ba3cc262106ec067d86b823791c5140a4cf68e4329eea113c77d8357ce`（75.7% 变，亮度 64.19→82.31 +28.2%，室内场
  低于未遮挡天空 SH 的漏光被收回后重新按空间辐亮度定标，主体变亮且无暗斑）；`docs/画面基线.md` 与
  `tools/rtgi_gate_on.py` 锚已重锚（`just rtgi-gate-on` 过）。残留/风险：场用**烘焙时** `envIntensity`/灯/天空，运行时改
  envIntensity/灯的标定不随场刷新（`SceneRadianceFieldHeader` 标志无 GPU 消费）；场仅漫反射 SH9（无镜面）；命中面当时仍为
  逐实例 baseColorFactor（后由 A3c 静态材质表/baseColor tint 取代）；回落臂仅源树契约/逻辑验证，默认烘焙成功故 smoke 不触发；每命中候选多
  10 个描述符 + 9 次 3D 采样，无性能预算读数。
- **W-C4 持久磁盘缓存（2026-12-24）**：新增 `rtgi_bake:cache`（纯 CPU 键/头/payload 编解码）与 `rtgi_bake:cache_disk`
  （磁盘 IO/原子写/旁路/计数），缓存对象 = 最终场 F_k 的 9 平面打包 float（`packGridFieldPlanes` 布局）。默认目录
  `.cache/rtgi_grid`（`RGL_RTGI_CACHE_DIR` 覆盖；`RGL_RTGI_CACHE=0|false|off` 禁用；`RtgiBakeInput::cacheBypass` 或
  `dynamicBlasCount>0` WARN 旁路）。文件名 `rtgi_grid-<key16>-p<probeCount>-v1.bin`，192B 小端头（magic `RLRTGI01`/
  format+baker 版本/keyHash/payload 长度/checksum/形状/13 组哈希）+ 小端 float payload；写盘同目录唯一 tmp+rename
  原子替换（失败只 WARN 不阻断）；读盘校验 magic/版本/键与 13 组哈希/形状/文件长/payload 校验和，坏文件 WARN+删除+重烘，
  缺失为正常 miss 并相对最近条目点名变化组（如 `bake`）。键 13 组：format（版本/常量）、shader（实际加载
  `rtgi_probe_grid.comp.spv` 字节内容哈希+长度）、grid（RT 相对 AABB double 位型/res/rays）、bake（iterations/tMax/
  skyNee/debug）、instances（instanceCount+colors）、geometry（逐实例 stride/objectSlot/vertex/triangle/index 数 + CPU
  顶点字节内容 FNV，**不含设备地址**）、masks、alphaMaps（内容）、lights（GpuLight 全字段）、lighting（sun/ambient/
  envIntensity）、sky（HDR 字节内容哈希+长度+天空表形状但非路径）、transforms（逐实例 TLAS 世界矩阵 float 位型）、wet（A3c：WetTuning 六枚 + ssrGate 两枚 + sceneRadius + rtToWetAnchor xz）；
  显式排除 tlasAddress/tlasSize/prevTlasAddress/vertexAddress/rtOrigin/skyHdrPath/dynamicBlasCount/cacheBypass。
  命中路径：`prepare`（CPU 缓冲/天空表/描述符，traceSlots 有效）→ `createGridImages` → 读缓存 → `uploadGridPlanes`
  → `copyPlanesToImages(input,true)` 装 9 图 → `probeLinearFilter` → `initialized=true`；跳过两档 `bakeOnce`、修正轮、
  MASK/健康诊断与全部 `rtgi_grid_*.bin` 重写。冷路径沿用原烘焙后在 `and_then` 成功尾写缓存（轮数 0 写 F0、>0 写 F_k）。
  `tools/rtgi_gate_on.py` 强制 `RGL_RTGI_CACHE=0` 并只认冷跑汇总行（阳性样本 + 命中行反向样本），新增
  `tests/test_rtgi_cache.cppm` 9 例；`just test` 2329/2329 0 失败；`just build`/`checks --strict`/`tools-check` 绿。
  设备验证（`--sync`）：默认冷跑 miss 写 294912B（key `4a195538ba6953d8`，A 9.40ms/B 29.09ms，wall 5306ms）→ 热跑 hit
  （read 0.073ms，wall 4870ms），errors=0/hazard0；ext/int 冷/热图 sha256 逐位相同并保持 `d00a555d…`/`156239ba…`；
  热跑不重写 `rtgi_grid_*` 与 `rtgi_mask_stats.bin`；iter=1/3 分别独立键（`882a4a23…`/`816491f7…`）冷写热读通过，
  realtime=false 冷/热通过；`just rtgi-gate-on` 冷跑过。变异三条（灯光 position 漏入键、payload 校验和检查失效、
  payload 解码首 float 改 0）均 `cp` 还原重建绿。审查补丁：C3b 漏登的 `rgl_shader(restir_init.comp ... rtgi_volume_field)` 依赖表
  补入 `rgl/CMakeLists.txt`，`shader-dep-check` ERROR 1→0（原 C3b 交付未报该非阻断 ERROR）。残留风险：合成/自定义
  `MeshAsset` 无 CPU 顶点源时 `meshContentKey=0` 仅靠拓扑计数；无 alpha 平面的 MASK 材质/索引 buffer 内容未入键；
  烘焙时 envIntensity/灯不变运行期；缓存命中不重写诊断 dump（门禁强制冷跑）；无淘汰/GC（按键累积）；仅 64 位 FNV
  非密码学（有形状/校验和/键组多重校验）；目录相对 CWD `.cache/rtgi_grid`（清理 `rm -rf`）。
- **W-C4/C3 调研结论（未实施项，待后续）**：
  - 缓存键候选（C4 已落地见 §9.1；后续扩面时注意）：`collectTlasInstances` 绝对空间实例表 + `MeshAsset` 拓扑字段 + instanceColors/instanceGeometries（只哈希
    stride/slot，禁设备地址）+ masks/maskAlphaMaps + `instanceColors` + 静态灯/太阳/ambient + sky HDR 内容键 +
    envIntensity + grid 参数 + iterations + 格式/版本/SPV 内容哈希。缺口：顶点/索引内容（需 model source 哈希）、
    蒙皮/动态 BLAS（`dynamicBlasCount()>0` 建议旁路缓存并出声）、纹理内容（烘焙只用 baseColorFactor+MASK alpha）；
    `rtOrigin`/device 身份是否入键、命中路径绕开诊断 dump（`rtgi-gate-on` 必须冷跑）、缺失文件需出声——均为需裁决项。
  - C3 分层：C3a **已完成（见 §9.1）**、C3b **已完成（见 §9.1）**（`restir_init` 命中面环境读体场，默认基线已重锚）；C3c/C3d 与 C2c 镜面 probes 的既定设计见 §5.4（2026-12-24 拍板：完成后默认开、统一查询入口、旧 `shadeAmbient` 仅留作回落、A/B 记录后重锚）；A3c 的命中面静态材质表/baseColor tint 已接（残留见 §9.1 W-A3c）。
    C2c 已把 `envIntensity` 口径定为「场存最终 L、烘焙乘入并置标志、消费者不二次乘、回落路径乘回」；`band gain` 仍只作用于
    `irradianceSH` 不入烘焙场，`rtgi_volume_field.slang` 过期注释在 C3d 前清理。
- **SH9 能量问题（用户 2026-12-24 提示）**：当前烘焙主路径未“减去太阳”；真实施加的是 ReSTIR 的 B-only 天空表
  （`makeSkyCellsNoSun` + resolve 加回，实测净偏亮 +0.081 LSB，属无偏估计量不是能量损失）。实际隐患 = 命中面用**未遮挡**全局
  天空 SH（室内漏天光）且又加直接太阳（潜在双计）、`envIntensity` 在天空/命中面两处标定不一致、单次弹射、镜面仍走 env cubemap。
  Track C 契约必须显式定：场存 L 还是 E；太阳/直接光归场一次还是灯 pass 一次；`envIntensity` 单点乘法；场外回退。
  任何修正都改既有锚，必须单独 A/B 分桶记录，不与阶段 A 混刀。
  **2026-12-24 裁决**：场存 L（`units=0`）；`envIntensity` 烘焙时乘入（置 `EnvIntensityAtBake`），消费端不二次乘；
  太阳/天空双计仍按独立能量修正 A/B（C2c 先沿用漫反射共享命中着色并如实记 `SunInSkySH`/`IncludesDirect`）。
- **Track C 现有 `shadeAmbient` 硬约束**：`docs/rtgi_plan.md` 有“不许改 `shadeAmbient` 常数与形态”的既有约束。
  **2026-12-24 裁决**：不直接改旧函数体；抽出共享光瓣合成核心，旧 `shadeAmbient` 保留为 skybox 回落路径，新增
  `shadeAmbientResolved(P,...)` 统一入口供 light/transparent/ssr_trace（及水面同类查询），门关/未就绪仍走旧路径并验证漂移。
- **Track C 多份 SH9 场并存**：主体探针 SH9、表面探针、自发光 SH9 已三份；新 `SceneRadianceField` 若再加第四份，有双源/预算风险；
  合并它们会动 `rtgi.surface_probes*` 门与落盘契约，C1/C2 先不合并，只做统一消费入口并记录。
- **Track C 缓存即第二真相源风险**：键必须包含几何/静态灯/天空 HDR/`envIntensity`/style/band gain/探针参数（密度、射线数、迭代数、
  面大小/mip/预滤波样本/格式）/镜面 SPV 内容哈希/baker 版本；miss 必须逐项点名，损坏不得静默回天空。C2c 按 §5.4 扩为缓存 v4
  （单文件含 header+probe 记录+atlas 全 mip 字节）；缺失/失效行为与现有纹理缓存“缺失不出声”不同，需新口径。
- **Track D `externalImage` 删除与既有 16 红**：不恢复后门、保留 EVSSM/hybrid；需要把 `externalImage` 整 kind 删掉并以图属
  `offscreen`/`depthOffscreen` 多 mip/多描述符/depth 目标替换。风险：`graphPlansImageLayout` 目前无生产调用点（计划声称的 plan-only
  早退实际不在），D 必须决定删除该函数或真正接进 plan（否则“单一来源不承重”）；描述符 sampled SRO vs storage General 布局、
  预发堆槽与首建顺序、图哈希/旧测试重写都要单独 A/B/重锚；旧 externalImage 等旧用例不能只改断言保绿而要让新机制
  带变异红线。
- **Track D 点光 face depth 多 tile 渲染**：`GraphicsPassTargets` 可给 depth view，建议整图一个 rendering 实例逐 tile viewport/scissor；
  若保留逐 tile 实例需为 `GraphicsDepthTarget` 补 image 句柄发同布局 barrier。风险 = 动态渲染实例间无隐式依赖，漏 barrier 是 VVL 级错误。
- **阶段 B/C 的既有锚债务**：F4 记录的出厂 f64 floor hash 与旧文档锚差异（`673f122f…` vs 旧文档）未追因；任何阶段 B/C 重锚前
  先记录当前基线并单列差异，不把既有漂移混入新刀。

## 10. 指针

- `docs/ssgi_gtao_plan.md`（§2.3 辐亮度场/缓存、§4.6 重投影、§5 材质分账、§7 分阶段、§8 判据）
- 材质相关：`rgl/base/render_mode.cppm`、`rgl/shaders/material_class.slang`、`rgl/base/material_lobes.cppm`、`rgl/base/material_wiring.cppm`、
  `rgl/shaders/pbr.slang`、`rgl/shaders/light.frag.slang`、`rgl/shaders/transparent.frag.slang`、`rgl/shaders/rtgi_hit_lighting.slang`
- 重投影相关：`rgl/shaders/taa.frag.slang`、`rgl/shaders/restir_temporal.comp.slang`、`rgl/shaders/rtgi_di_temporal.comp.slang`、
  `rgl/shaders/rtgi_denoise_temporal.comp.slang`、`rgl/shaders/rtgi_denoise_pack.comp.slang`、`rgl/shaders/scene.slang`、
  `rgl/base/taa_jitter.cppm`、`rgl/base/restir_window.cppm`
- 辐亮度场/缓存相关：`rgl/shaders/rtgi_probe_grid.comp.slang`、`rgl/shaders/rtgi_hit_lighting.slang`、`rgl/shaders/ssr_trace.slang`、
  `rgl/shaders/water.comp.slang`、`rgl/gfx/rtgi_bake.cppm`、`rgl/base/asset_cache.cppm`、`rgl/scene/environment.cppm`
- EVSSM/图内化相关：`rgl/scene/render_graph_impl.cppm`、`rgl/scene/render_graph_compute.cppm`、
  `rgl/scene/render_graph_usage.cppm`、`rgl/scene/render_graph_model.cppm`、`rgl/frame/vkrenderer_passrec.cppm`、
  `rgl/frame/vkrenderer_offgraph.cppm`、`rgl/frame/graphics_registry.cppm`、
  `rgl/scene/render_graph_feature_compiler_plans_point_shadows.cppm`、`rgl/scene/render_graph_feature_compiler_plans.cppm`、
  `rgl/gfx/evssm_shadow.cppm`、`rgl/gfx/evssm_shadow_impl.cppm`、`rgl/frame/evssm_moments_body.cppm`、
  `rgl/frame/point_evssm_bodies.cppm`、`rgl/frame/point_evssm_shadow.cppm`、`rgl/frame/point_evssm_shadow_impl.cppm`、
  `rgl/gfx/render_target_cache.cppm`
- 判据/基线：`docs/rtao_plan.md`、`docs/rtgi_plan.md`、`docs/技术概念.md`、`docs/画面基线.md`
