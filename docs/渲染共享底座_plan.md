# 渲染共享底座计划：材质分账 / 重投影收敛 / 场景辐亮度场与缓存

> 状态：计划，未实施（2026-12-23 从 `docs/ssgi_gtao_plan.md` 的 SSGI 前置中单拎）。
> 目的：这三块是 SSGI+GTAO 的开工前置，但对**现行 RTGI/RTAO/IBL/SSR/TAA 路线立刻有益**；
> 不依赖 SSGI 立项，也不引入全局 tier。先补共享「小脑」，再回 VFX P3 与 SSGI。
> 施工纪律：每条轨道先「阶段 A 逐位零漂移保锚」再「允许重锚单独 A/B」；
> 配置不新增枚举真相源（不复活 `ao.mode`/tier），默认值唯一源在 C++ 成员初始化器。

## 0. 结论速览（三轨道 + 开工顺序）

| 轨道 | 内容 | 对应 SSGI 前置 | 判据 |
|---|---|---|---|
| **S0 清障** | 修 16 条 `just test` 失败（恢复 externalImage 契约特判 + graphics `storageImage*` 放行） | 基础 | `just test` 全绿 |
| **A 材质分账** | `MaterialLobes` 单点派生：canonical 参数 + 显式 surface model + `wet_film` overlay → `diffuseBase/specBase/clearcoat/sheen/transmission/wetFilm` | §5 / 0 阶段 | V10–V14 |
| **B 重投影收敛** | `TemporalReprojection` 共享纯数学 helper（阶段 A 零漂移）→ reset/generation 单源 + `deriveVelocityField` 多消费者（阶段 B）→ 阶段 C 逐项 A/B | §4.6 / 0.5 阶段 | V15/V16/V17/V23/V24 |
| **C 场景辐亮度场 + 缓存** | 载入期 RT 烘统一场景辐亮度场（漫反射 SH9 + 镜面 radiance probes）+ 持久磁盘缓存；统一 IBL/SSR/水面/次级命中/未来 SSGI fallback | §2.3 / 1.5 阶段 | V19/V20/V22 |

依赖与顺序：**S0 先做**（否则门禁一直红）→ **B 阶段 A 可最先独立落**（纯数学零漂移，风险最低）→ **A 契约+派生** → **C 场烘焙与缓存** → B 阶段 B / C 消费者统一接线 → 再回 VFX P3 / SSGI。
同一时间只有一个 worker 构建（共用 `build/`）；并行探索只读，落盘改动按任务卡串行。

## 1. 背景

`docs/ssgi_gtao_plan.md` 把 SSGI 前置拆成 0/0.5/1/1.5 四个阶段。其中 0（材质分账）、0.5（重投影收敛）、
1.5（统一场景辐亮度场与持久缓存）不只为 SSGI 服务，而是现行渲染路线的公共底座：

- 现行 RTGI/RTAO/IBL/SSR/TAA/denoise 各算各的材质权重、各写一份重投影、IBL 只看 skybox；
  再加一个消费者就会长第 N 份副本（漂一处就双计/漏光/拖影，且没有判据会响）。
- `cut-rt-off-ssao` 砍掉 RT-off/SSAO 退化链后，RT/AO 只剩硬前置单通路；共享底座必须补齐，
  否则每个新特性都在补丁式接线（VFX P2 的 `tonemap_vfx` 描述符通道与图边双真相就是同型教训）。

## 2. 轨道 S0：清障（16 条 `just test` 失败）— 立刻做

### 2.1 根因（子 agent 只读调研结论，HEAD = `37d2c737`）

16 条全部来自同一族回归：commit `3be35c2e`（「同批带入工作树内既有的影子渲染图 ops 纯图化改动」）
删掉了校验器里 **externalImage 的三类特判** 与 **graphics pass 的 `storageImage*` 放行**，
但计划/执行器/枚举/Lua 词表/测试仍按旧契约运行。`cut-rt-off-ssao`（`f3882ac3`）在这些文件上零改动，
**不是 merge 解决错**，**不需要改任何测试**，应恢复 `7594b139` 对应 hunk：

| 族 | 文件:行 | 恢复内容 |
|---|---|---|
| R `resident` 收窄（4 条） | `rgl/scene/render_graph_impl.cppm` `validateAttachmentResident` | 允许 `externalImage` + 旧消息 `requires kind=buffer, accelerationStructure or externalImage ...` |
| D `depthWrite` 豁免/引用档规则被删（9 条） | `rgl/scene/render_graph_impl.cppm` depthWrite 检查；`rgl/scene/render_graph_compute.cppm` `validateStorageUsageMatch` | 恢复 `validateExternalImageUsage`（9a：externalImage 的 depthWrite 只准 graphics；9b：graphics 的 depthWrite 只准 externalImage；9：其余只收 `sampleRead/storageImageRead/storageImageWrite`）与 `&& compiled.kind != RgAttachmentKind::externalImage` |
| P plan-only 早退（2 主 + 3 次生） | `rgl/scene/render_graph_impl.cppm` `planBarrier` / `planBeginRenderingEntry` | 两处恢复 `&& graphPlansImageLayout(compiled.kind)`（`render_graph_usage.cppm` 注释与实现仍在，当前无生产调用者） |
| S graphics `storageImage*`（1 条） | `rgl/scene/render_graph_compute.cppm` `validateStorageUsageMatch` | 恢复 `pass.kind != compute && pass.kind != graphics` 与消息 `only compute or graphics passes may declare it`（与 `GraphicsPassTargets` 能力一致） |

### 2.2 真实运行期 bug（原因不只是测试过期）

1. **对 externalImage 发 null-image barrier**：`emitBarriers` 会用 `VK_NULL_HANDLE` 物化 `VkImageMemoryBarrier2`
   （子 agent 单跑 `shadow.evssm 落图` 日志见 `externalImages=1 ... transitions=2`）——族 P 修复后清零。
2. **`GraphicsPassTargets` 对 externalImage 深度条目 throw**：`point_evssm_face` 一旦过 depthWrite 校验，
   执行器录制时 `buildGraphicsPassTargets` 会因 externalImage 无 view 抛错——恢复 plan-only 早退后不产生条目。

### 2.3 顺带发现的口径矛盾（本轮最小修，或记入后续）

- `rgl/scene/render_graph_model.cppm` 的 `RgAttachmentDesc::resident` 字段注释（「仅 buffer/AS」）与同文件
  externalImage 段（`resident` 同义）矛盾；`depthWrite` 注释写「一律拒」与 9a 不一致。→ 本轮改成
  「buffer/AS/externalImage 合法；externalImage 的 depthWrite 仅 graphics pass 可声明」。
- `rgl/gfx/evssm_shadow.cppm` 注释仍说矩链是图外 compute；实际是图内 `evssm_moments` compute 节点
  （`rgl/frame/evssm_moments_body.cppm`）。`pass_vocabulary.cppm` 说 `kEvssmMomentsName` 是
  `kEvssmMomentsAttachment` 别名，但 `evssm_shadow` 改成了字面量（值相同但单一来源破）。→ 本轮顺手收口或记 P4 债。
- `rgl/frame/vkrenderer_passrec.cppm` 注释称 externalImage 在 barrier 物化路径「不可达」——族 P 回归时可达；修后恢复。
- `precheckGraphicsPass` 已放行 graphics 的 `depthWrite`/图属 depth 目标，但当前没有 plan 使用（半接线）；
  现在**不要**把 externalImage 9b 改成「graphics 可 depthWrite 图属 depth」去绕开——先恢复旧契约，
  等点光 EVSSM 真正迁到图属 depth（play/plan 同步改）再做迁移刀 + 测试。
- `graphics_registry.cppm` 的 `GraphicsPassTargets` 是 VFX 需要的能力，保留；与 externalImage 不冲突。

### 2.4 S0 验收

`just test` 从 16 失败回到 **0 失败**（2258 例全过/81 skip）；`just build`、`just checks --strict`、
`just tools-check` 绿；同时跑一条门关默认 smoke 与 VFX QA 锚（`just regress-vfx`）确认无回归。
不需要改任何测试文件；恢复 hunk 前后 `git diff 7594b139` 核对无额外语义混入。

## 3. 轨道 A：材质分账 `MaterialLobes`（对应 SSGI §5，判据 V10–V14）

### 3.1 现状与问题

- 现有 `rgl/base/material_class.cppm` / `rgl/shaders/material_class.slang` 只有 `Pbr/Vegetation/Light/Unlit`
  类别谓词（用于着色核强制电介质/自发光缩放），不是光瓣分账；`diffuseBase`/`specBase`/clearcoat/sheen/
  transmission/wetFilm 尚未收成单一派生层；`rgl/base/material_wiring.cppm` + `configs/material_wiring.lua`
  管 SPV 选择；`rgl/shaders/pbr.slang`、`light.frag.slang`、`transparent.frag.slang`、`rtgi_hit_lighting.slang`
  各自消费材质参数。材质类名/风格键（`classFromStyle` 的 style/pattern 兜底）仍在。
- 目标（SSGI §5 已裁）：① canonical 参数（albedo/metallic/roughness/normal/emissive/ior/transmission/
  clearcoat/sheen）→ ② 显式 `surface model`（`opaque_pbr`/`transmissive_pbr`/`vegetation`/`unlit_emissive`/
  `water_body`，不许按名字猜）→ ③ 可选 `wet_film` overlay → ④ 引擎**单点派生** `MaterialLobes`；
  所有估计器只读派生结果。`water_body` 独立 pass 不参与分账；镜面 AO 另立（`specBase × specularAO`）不进 GTAO；
  不复活 `ao.mode` 式配置枚举。

### 3.2 切片（按风险从低到高）

- **A1 契约 + 单点派生函数（纯数学，先零行为变化）**：在 `.slang` 定义 canonical 参数与 `MaterialLobes` 结构
  + 唯一派生函数（`diffuseBase = albedo×(1−metallic)×(1−transmission)`、`specBase = F0(metallic,ior)+roughness`、
  clearcoat/sheen/transmission/wetFilm 掩码）；schema/反射生成 C++ 侧同名枚举/结构（需要时）；C++ 纯函数镜像只作
  单测/资产诊断，不另写第二份真相（或直接由生成物/测试向量对账）。补派生闭式单测（金属/电介质/玻璃/植被/湿膜）。
- **A2 `surface model` + `wet_film` 显式声明与资产读入口**：资产 sidecar/glTF 导入把显式 surface model 与
  wet_film overlay 进 canonical 参数（现有 style/材质类映射保留兼容层，只做显式声明优先；不做按名猜的新逻辑）；
  导入/编辑器只给诊断提示不写运行时真相源。
- **A3 消费者接线（阶段 A 逐位保锚）**：`pbr.slang` / `light.frag.slang` / `transparent.frag.slang` /
  `rtgi_hit_lighting.slang` 等改用 `MaterialLobes` 的 `diffuseBase`/`specBase` 派生值；先保证现有出厂场景
  截图锚/逐位用例零漂移（不改公式/运算次序）；再按 V10–V14 补分区判据（镜子/金属/电介质/玻璃/水面/湿膜/镜面 AO）。
- **A4 回归与文档**：旧 `material_class` 保留为管线/着色类别（不与其冲突）；更新 `docs/材质接线收敛_plan.md`
  或新章节记录派生点与边界；`just test` 新增纯函数/契约用例 + 变异红线。

### 3.3 A 验收

V10 同一参数各估计器读到的 `diffuseBase`/`specBase` 逐位相同；V11 金属/镜子上 SSGI/GTAO 漫反射贡献≈0；
V12 电介质/玻璃；V13 水面/湿膜；V14 镜面 AO 不混入 `ao` 附件。阶段 A 现有锚不漂移；任何行为变化独立 A/B 记录。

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
- **C5 预算实测**：预算基线 = `gentoo-9950x` 上最弱的 RT 设备（按机器档案单卡隔离，不拿 5090 读数估）；实测冷烘
  墙钟/显存并落盘（V20）；超预算先降探针密度/分辨率/射线数/迭代，靠缓存摊首次成本；资产预烘兜底只在实测烘不起且
  明确拍板后才考虑（不推荐、不默认、不替代统一场）。

### 5.3 C 验收

V19 封闭室内无 skybox 屋顶漏光/反射天空、室外正常、覆盖外回退有声可分桶；V20 最弱 RT 设备冷烘实测落盘；
V22 冷/热载入与换场景缓存命中、键变化/损坏可观测；V9 天空只算一次不双计；SSR 减法相消关系不变（与 GI 分账 V21 同形）。

## 6. 施工顺序与 worker 任务卡（共用构建锁，串行落盘）

1. **W-S0**：`render_graph_impl.cppm` + `render_graph_compute.cppm` 恢复 externalImage 三类特判与 graphics `storageImage*`；
   顺手修 §2.3 两处注释矛盾；验证 16 条红全绿 + `just test` 全绿 + `just regress-vfx` + 门关 smoke；变异红线（删任一特判回红）。
2. **W-B1**：`TemporalReprojection` 纯数学 helper + 四消费者迁移（阶段 A 零漂移）；共享测试向量 + 现有锚零漂移证据。
3. **W-A1/A2**：`MaterialLobes` 契约/派生/资产显式声明；纯函数与资产解析单测；不接线或先只接一个消费者保锚。
4. **W-A3**：消费者接线（light/transparent/pbr/rtgi_hit_lighting 等）+ V10–V14 分区判据；阶段 A 锚零漂移。
5. **W-C1/C2**：`SceneRadianceField` 契约 + 探针烘焙升级（去未遮挡天空）+ 镜面 probes；室内外机位与预算读数。
6. **W-C4/C3**：持久缓存（键/原子写/命中/失效/计数）+ 统一消费者接线（IBL/SSR/水面/次级命中/未来 SSGI fallback）。
7. **W-B2**：reset/generation 单源 + `deriveVelocityField` 多消费者（单独重锚；可放 C 之后或与 C3 并行）。
8. 收尾：`just build` / `just test` / `just checks --strict` / `just tools-check` / 相关 `just regress` 锚更新；
   文档更新（本计划状态、`docs/ssgi_gtao_plan.md` 引用、`docs/技术概念.md` 若新增机制）。

每刀都带：无设备单测（现在 `just test` 应全绿，不允许留既有红）、至少一条变异红线、涉及画面的刀跑 `just shot`/`just regress`
对比、门关/旧锚零漂移证明。若某刀必须重锚，单独 A/B 记录旧/新哈希与差异归因，不与阶段 A 混刀。

## 7. 已知风险 / 待决

- **锚的既有漂移**：F4 发现出厂 `just regress floor --start-frame 64` 读得 `673f122f…` 与旧文档锚不同（未追因，
  可能是工作区既有改动/机器绑定）；W-S0 前先记录当前基线，不把既有漂移混进新刀。
- **externalImage 的去留**：恢复 externalImage 是为了让当前 point_shadows/EVSSM 回到已测契约；它仍是图属/模块自有的
  过渡形态。后续若迁到图属 depth 目标（`GraphicsPassTargets` 已支持），要连同 9b 测试与 plan 一起迁，单独一刀。
- **阶段 A 的逐位零漂移**：`.slang` 函数边界/SSA 重排可能改 FP 形态（VFX/RTGI 已有实测先例）；每刀先拿既有锚当红绿灯，
  任何 1-LSB 变化按阶段 B/C 处理并重锚，不硬塞进 A。
- **缓存键完备性**：漏掉静态灯/sky/style/格式/baker 版本 = 缓存成为第二真相源；键比较与失效日志要可读可测试。
- **预算**：SH9 + 镜面 radiance probes 可能远超「两秒」；先降参数、再缓存；单卡隔离测，别拿 5090 估。
- **不要顺手回 VFX P3 / SSGI**：本计划收口前 VFX P3（play_script/编辑器/marker）暂停；SSGI 等本计划 + VFX P3 之后按
  `docs/ssgi_gtao_plan.md` 再启。

## 8. 指针

- `docs/ssgi_gtao_plan.md`（§2.3 辐亮度场/缓存、§4.6 重投影、§5 材质分账、§7 分阶段、§8 判据）
- 材质相关：`rgl/base/material_class.cppm`、`rgl/shaders/material_class.slang`、`rgl/base/material_wiring.cppm`、
  `rgl/shaders/pbr.slang`、`rgl/shaders/light.frag.slang`、`rgl/shaders/transparent.frag.slang`、`rgl/shaders/rtgi_hit_lighting.slang`
- 重投影相关：`rgl/shaders/taa.frag.slang`、`rgl/shaders/restir_temporal.comp.slang`、`rgl/shaders/rtgi_di_temporal.comp.slang`、
  `rgl/shaders/rtgi_denoise_temporal.comp.slang`、`rgl/shaders/rtgi_denoise_pack.comp.slang`、`rgl/shaders/scene.slang`、
  `rgl/base/taa_jitter.cppm`、`rgl/base/restir_window.cppm`
- 辐亮度场/缓存相关：`rgl/shaders/rtgi_probe_grid.comp.slang`、`rgl/shaders/rtgi_hit_lighting.slang`、`rgl/shaders/ssr_trace.slang`、
  `rgl/shaders/water.comp.slang`、`rgl/gfx/rtgi_bake.cppm`、`rgl/base/asset_cache.cppm`、`rgl/scene/environment.cppm`
- S0 清障相关：`rgl/scene/render_graph_impl.cppm`、`rgl/scene/render_graph_compute.cppm`、
  `rgl/scene/render_graph_usage.cppm`、`rgl/scene/render_graph_model.cppm`、`rgl/frame/vkrenderer_passrec.cppm`、
  `rgl/frame/graphics_registry.cppm`、`rgl/scene/render_graph_feature_compiler_plans_point_shadows.cppm`
- 判据/基线：`docs/rtao_plan.md`、`docs/rtgi_plan.md`、`docs/技术概念.md`、`docs/画面基线.md`
