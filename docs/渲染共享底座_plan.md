# 渲染共享底座计划：材质分账 / 重投影收敛 / 场景辐亮度场与缓存

> 状态：主线完工（2026-12-24）。Track A/B/C/D 与 C2c/C3d 已落地，出厂默认开启；`just gates` 六步全绿。
> 剩余专项验证与已知风险集中在 §8 / §9.2，不影响共享底座作为现行渲染公共层交付。
> 目的：材质分账、重投影收敛、统一场景辐亮度场 + 缓存、EVSSM/hybrid 图内化是 SSGI+GTAO 的开工前置，
> 同时对**现行 RTGI/RTAO/IBL/SSR/TAA 路线立刻有益**；不依赖 SSGI 立项，也不引入全局 tier。
> 施工纪律：每条轨道先「阶段 A 逐位零漂移保锚」再「允许重锚单独 A/B」；
> 配置不新增枚举真相源（不复活 `ao.mode`/tier），默认值唯一源在 C++ 成员初始化器。
> 🔴 **验收口径（2026-12-24 用户拍板，适用全部画面/功能门控）**：门控的判定标准是「改动后的画面/结果是否更正确」，
> 不是「旧画面是否不变」。旧锚不变只用于防退化；若有更正确的画面/结果，应单独 A/B 记录旧/新锚与差异归因后
> **更新锚点**（不得为了保旧图拒绝正确性改动；门开为默认，门关留给退化时回退/对照）。见 `AGENTS.md §给大模型`。

## 0. 结论速览

| 轨道 | 设计交付 | 验收判据 | 状态 |
|---|---|---|---|
| **A 材质分账** | `MaterialLobes` 单点派生：canonical 参数 + 显式 `RenderMode`/`SurfaceModel` + `wet_film` overlay → `diffuseBase/specBase/specRoughness/clearcoat/sheen/transmission/wetFilm`；消费者统一接线 | V10–V14（A3d 专项场景余项见 §9.2） | 主体完成 |
| **B 重投影收敛** | `TemporalReprojection` 共享纯数学 + reset/generation 事件单源 + `deriveVelocityField` 多消费者 | V15/V16/V17/V23/V24 | 已完成 |
| **C 场景辐亮度场 + 缓存** | 载入期 RT 烘统一场景辐亮度场（漫反射 SH9 + 镜面 radiance probes）+ `rtgi_grid` v5 持久磁盘缓存；统一 IBL/SSR/水面/次级命中/未来 SSGI fallback | V19/V20/V21/V22 | 已完成（C2c/C3d 默认开启） |
| **D EVSSM/hybrid 图内化** | 不恢复 `externalImage` 后门；EVSSM/hybrid 矩图/深度图集改为图属 RT（图知道 view/layout/barrier）并整档删除 `externalImage` | 图属 RT 正反契约；夜景 A/B 保锚；零 VVL/sync | 已完成 |

依赖关系：已知红基线（`externalImage` 特判半删）已由轨道 D 归零，不再保留红基线。

## 1. 背景

`docs/ssgi_gtao_plan.md` 把 SSGI 前置拆成 0/0.5/1/1.5 四个阶段。其中 0（材质分账）、0.5（重投影收敛）、
1.5（统一场景辐亮度场与持久缓存）不只为 SSGI 服务，而是现行渲染路线的公共底座：

- 现行 RTGI/RTAO/IBL/SSR/TAA/denoise 各算各的材质权重、各写一份重投影、IBL 只看 skybox；
  再加一个消费者就会长第 N 份副本（漂一处就双计/漏光/拖影，且没有判据会响）。
- `cut-rt-off-ssao` 砍掉 RT-off/SSAO 退化链后，RT/AO 只剩硬前置单通路；共享底座必须补齐，
  否则每个新特性都在补丁式接线。

## 2. 工程约束

- 单一真相源优先：材质语义、重投影数学、场坐标/三线性抽头、GGX 预滤波数学、查询入口各只保留一份。
- 默认值唯一源在 `RuntimeConfig` 成员初始化器；配置键不新增 tier/`ao.mode` 式全局枚举；
  允许的精度分档是 `rtgi.specular.*` 这类参数组合。
- 阶段 A（纯数学抽离/数据契约）保持既有锚逐位零漂移；阶段 B/C（策略/画面语义变化）允许按正确性漂移，
  但必须单独 A/B、记录旧/新锚与归因并重锚。
- 内部子系统只走 C++ 模块与接口，不设计 C API/ABI；跨 shared library 线程边界单独审查。

## 3. 轨道 A：材质分账 `MaterialLobes`（判据 V10–V14）

### 3.1 设计

- 唯一数值分类通道 = `kdx/base/config/render_mode.cppm` 的 `RenderMode`（固定数值 anchor：OpaquePbr/TransmissivePbr/
  Vegetation/UnlitEmissive/WaterBody/Light + proc_* 变体）；`RenderMode → MaterialClass`（管线/着色类别）与
  `RenderMode → SurfaceModel`（GPU 派生）都是纯派生投影。`style`/材质名只作显示标签，不参与分类或管线路由。
- 解析边界：CPU 装载/资产边界只解析一次 `RenderMode`（`resolveRenderMode`）：显式数值 `render_mode` 覆盖 >
  unlit 事实 → `UnlitEmissive` > `saturation(transmission)>0` → `TransmissivePbr` > `OpaquePbr`；
  `Vegetation`/`Light`/`WaterBody`/`proc_*` 必须显式数值声明（不从名字/标签猜）。
- 数据流：① canonical 参数（albedo/metallic/roughness/normal/emissive/ior/transmission/clearcoat/sheen）→
  ② `RenderMode` 数值派生 `SurfaceModel` → ③ 可选 `wet_film` overlay → ④ 单点派生 `MaterialLobes`；
  所有估计器只读派生结果。`water_body` 独立 pass 不参与分账；镜面 AO 另立（`specBase × specularAO`）不进 GTAO。
- `MaterialLobes` 字段口径：`diffuseBase = albedo×(1−metallic)×(1−transmission)`；`specBase` 只存 F0 颜色，
  粗糙度另置 `specRoughness`（避免标量混入颜色字段）；`clearcoat/sheen/transmission/wetFilm` 为显式光瓣/掩码。
  `lobeLerp(x,y,a)=x*(1-a)+y*a` 显式实现，不用 Slang `lerp`（FMix 在 a=1 时不保证返回 y）。

### 3.2 数据面与边界

- 资产 sidecar 的材质策略以数值 `materials[].render_mode` 声明（旧 `surface_model` 字符串与 `material_styles`
  pattern 兜底已删除，未知枚举 = 启动错误点名路径与值）；`wet_film` 五字段
  （`amount`/`thickness`/`absorption`/`ior`/`roughness`）全必填，`amount=0` 是显式关闭。
- 两条湿面机制独立并存：全局 `WetTuning` 是场景级程序化湿面（`deferred_geometry` 按 roughness 门控写 G-buffer），
  逐资产 `wet_film` 是显式 overlay；两者都只在 G-buffer 写入者施加一次，透明/水面不吃水膜。
- 材质公式两侧同步：`kdx/shaders/material_lobes.slang`（GPU）与 `kdx/base/core/material_lobes.cppm`（CPU 镜像）
  用共享探针向量对账；新增派生规则先改契约与两侧镜像再接线，禁止第三套材质语义。
- 消费者接线：`pbr.slang` / `light.frag.slang` / `transparent.frag.slang` / `ssr_trace.frag.slang` /
  `rtgi_units.slang` / `rtgi_hit_lighting.slang` 等统一从 `MaterialLobes` 取 `diffuseBase`/`specBase`/`specRoughness`。
  材质正确性优先于旧画面零漂移；按消费者/数据面分刀 A/B 后重锚。

### 3.3 A 验收

V10 同一参数各估计器读到的 `diffuseBase`/`specBase` 逐位相同；V11 金属/镜子上漫反射贡献≈0；
V12 电介质/玻璃；V13 水面/湿膜；V14 镜面 AO 不混入 `ao` 附件。A1/A2 阶段零行为变化已保锚；
A3 材质接线按正确性优先，允许并预期画面漂移——每刀单独 A/B 记录旧/新锚与差异归因并重锚，不把「逐位不变」当 A3 验收前提。

## 4. 轨道 B：`TemporalReprojection` 重投影收敛（判据 V15/V16/V17/V23/V24）

### 4.1 五类消费者

| 消费者 | 文件 | motion/矩阵来源 | 历史/网格 |
|---|---|---|---|
| TAA | `kdx/shaders/taa.frag.slang` | `prevViewProj`（抖动后）+ `readTaaMotion`，减 `contentShiftPrev` 得 `prevUvBase` | base 空间、CR 4×4、颜色历史 |
| ReSTIR GI temporal | `kdx/shaders/restir_temporal.comp.slang` | 同 `prevViewProj` + `readTaaMotion`，不减 contentShift | 半分辨率 `floor` 左代表纹素、表面 G-buffer + reservoir |
| ReSTIR DI temporal | `kdx/shaders/rtgi_di_temporal.comp.slang` | 同 `prevViewProj` + `readTaaMotion`，单候选 `prevPos` | 全分辨率、previous TLAS 可见性 |
| 降噪尾 | `kdx/shaders/rtgi_denoise_temporal.comp.slang` + `rtgi_denoise_pack.comp.slang` | `velocity` 图 UV 位移 + pack 用 `prevViewProj` 算的 `mvZ` | 半分辨率样本点 `denoiseHalfSampleUv`/`denoiseHalfTexelAt`、historyLen/confidence |
| SSGI（未来） | — | 共享契约 + 自有 motion 供给 | 新数据、`rtgi_signal_grid` 半分辨率网格口径 |

公共件：`scene.slang` 的 `sceneTaa`（`prevViewProj`/`contentShiftPx`/`sceneViewDepth`）、`taa_jitter.cppm`、
`restir_window.cppm`（CPU `reprojectionDisplacementPx` 是预算窗口近似，与 shader 抖动后 `prevViewProj` 分名）、
velocity 字段推导（`aa="fsr"` 或 `rtgi.denoise_shape`）。

### 4.2 共享契约（B1 纯数学）

- 输入当前世界点/深度/法线（或视深）、motion / prevViewProj、`contentShiftPrev`、需要的上一帧表面历史。
- 输出纯事实：`prevClip`、`prevUv`、`prevUvBase`（减 contentShiftPrev 基空间坐标）、`prevViewDepth = prevClip.w`、
  `depthRefUsable = prevClip.w > 0`、`prevUvInFrame`、原始差量 `worldPointDelta`/`viewDepthRel`/`normalDot`。
- 单一来源：`mulM(prevViewProj, mulM(motion, float4(P,1)))` 运算次序、y 翻转、`sceneViewDepth` 测度、
  `contentShiftPx`、原点 rebase 平移、`depthRefUsable`。
- **不放进契约**：深度/法线/材质阈值、历史有效性/置信度/年龄、采样网格/量化、motion 来源、历史载荷、
  reset 策略、滤波/clamp。

### 4.3 阶段 B/C 设计

- reset/generation 事件单源：`HistoryEvent`（`FirstFrame/Resize/CameraCut/OriginRebase/MaterialEpoch`）、
  `kInvalidatingHistoryEvents = FirstFrame|Resize|CameraCut`、`HistoryGenerationEpoch<N>`；
  所有消费者同帧失效，`OriginRebase`/`MaterialEpoch` 只通知不失效（rebase 由 payloadMotion 补偿）。
- `deriveVelocityField` 改为多消费者位集推导（`aa="fsr"` || `rtgi.denoise_shape` || 未来 SSGI；
  `aa="off"` + SSGI 时仍自动开 velocity，V16）；SSGI 不硬绑 TAA、不直接接 `rtgi_denoise_*` 整条尾，只共享通用数学/零件（V17）。
- B3（后续可选不阻塞）：采样网格/量化（半分辨率块中心 vs 左代表）、velocity 图 vs 解析 motion、
  深度/法线/材质阈值统一；逐消费者单独 A/B、有证据才动。

### 4.4 B 验收

V15 同输入各消费者共享事实逐位一致（阈值/网格/reset 各自保留）；V16 `aa=off` + 未来 SSGI 时域靠 velocity 自动运行；
V17 不与 RTGI 降噪尾混源；V23 阶段 A 现有锚逐位零漂移；V24 阶段 B reset 同帧失效且重锚有记录。全部有单测/截图锚 + 变异红线。

## 5. 轨道 C：统一场景辐亮度场 + 持久缓存（判据 V19/V20/V21/V22）

### 5.1 设计目标

- 场景辐亮度场（`SceneRadianceField`）是现行 IBL 镜面、SSR `iblSpec` 减法基线、水面反射、次级命中的统一查询面；
  封闭室内不再直接反射天空，室外贴近 skybox；覆盖外/未烘显式回退旧路径并计数、出声，不静默当天空。
- 场由启动期一次性烘焙产生，逐帧零新增 RT；烘焙输入（场景几何/静态灯/天空 HDR/配置）冻结并进入缓存键，
  运行时改 `envIntensity` 等不自动刷新场。
- 缓存与现有纹理解码缓存语义独立（目录/魔数/版本/键/计数分开），缺失/损坏可观测且不静默退回天空。

### 5.2 场契约与烘焙设计

- `kdx/shaders/scene_radiance_field.slang` 是零 binding/零 import 纯契约：
  - `SceneRadianceFieldHeader` 64B（16×4B 标量）：magic `'SRF1'`、version、flags（Diffuse/Specular/
    SkyFallbackSkybox/SkyFallbackSkyTable/IncludesDirect/SunInSkySH/EnvIntensityAtBake）、bounceCount、
    diffuseProbeCount、specularProbeCount/FaceSize/MipCount/AtlasLayers/AtlasProbes、skyFallbackMode、units、envIntensity。
  - `units=0` 唯一允许 = 辐亮度 L 投影；`units=1`（辐照度 E 预卷积）保留禁写。需要 E 的消费者自己做余弦卷积；
    需要平均辐亮度的消费者用 E/π，不重复乘除 π。
  - `SceneSpecularProbe` 32B（posX/Y/Z、radius、atlasLayer、flags、pad）；`radius` 是覆盖/有效性元数据，
    `atlasLayer = probeIndex × 6`（首层面号，不是单面）；`flags` = `Valid`/`FellBackToSkybox`。
  - 网格 origin/extent/res 刻意不进 header：唯一源 = GPU 侧 `RtgiParamsBlock`（binding 35）与 CPU 侧 `RtgiGridParams`；
    纯函数 `sceneRadianceFieldUvw`/`sceneRadianceFieldTap`/`sceneRadianceFieldProbeIndex`/`sceneRadianceFieldCovers`/
    `sceneRadianceFieldCubeDirST`/`sceneRadianceFieldCubeFaceDir`/`sceneSpecularRoughnessToLod` 提供唯一数学。
- 漫反射 SH9 探针场：复用 `rtgi_probe_grid` 的格点几何；命中路径共享 `rtgi_hit_path.slang`（MASK 重打、UV/baseColor tint、
  静态材质表、wet 调制、`rtgiHitRadiance`/场 `lambertOutgoing` 单分支）；多弹射 Neumann 修正 `rtgi.grid.iterations ∈ [0,3]`：
  `F0` 基准 + `C1=T·(F0−E_sky·I)`、`Ck=T·C(k−1)`、`F_k=F0+ΣCk`；修正轮不重加天空/直接光/ambient。
- 镜面 radiance probes 与 GGX 预滤波：
  - 三枚 shader：`rtgi_specular_probe.comp.slang`（raw radiance mip0）、`rtgi_specular_box.comp.slang`（盒式链）、
    `rtgi_specular_prefilter.comp.slang`（逐级 GGX filtered importance sampling）；预滤波数学单源在
    `ggx_prefilter.slang`（与 env 预滤波共用），`roughness = level/(mips−1)`，mip0 raw、mip1..L−1 先盒式链再 GGX。
  - 容器 = cube-compatible RGBA16F `TextureCubeArray` 采样视图；8060S 实测 RGBA16F `maxArrayLayers=8192`，
    默认 2048 探针 ×6=12288 层超限 ⟹ 按设备容量拆成**至多两枚** atlas（默认 1365+683 探针），header v3 的
    `specularAtlasProbes` 记录第一枚探针数；超过 2 枚上限显式 WARN 跳过并计 notReady。
  - 能量与单位：镜面场存最终辐射亮度 L（`units=0`），烘焙时把 `envIntensity` 乘进环境贡献并置
    `EnvIntensityAtBake`；消费者查场后**不再乘** `env.intensity`；门关/未烘/覆盖外回落旧 skybox 时按旧路径乘回。
  - 命中着色单源与能力边界：复用 `rtgi_hit_path.slang`（命中点 UV/法线/静态材质/wet/体场 F_k 或回落旧式），
    镜面第一版只做单次命中 + 命中面漫反射出射；无二次镜面/透射/透明/自发光/动态几何/动态灯。
  - 配置：`rtgi.specular` 子表：`enabled`（默认 true）、`face_size=16`、`mips=5`、`rays_per_texel=1`、
    `prefilter_samples=128`；合法域：`face_size` 为 2 的幂 ∈ `[2,512]`、`mips ∈ [2, log2(faceSize)+1]`、
    `rays_per_texel ∈ [1,64]`、`prefilter_samples ∈ [1,4096]`；默认值唯一源在 `RuntimeConfig` 成员初始化器，
    lua 只显式覆盖；参数/格式/三枚镜面 SPV 内容哈希全部进缓存键。超预算时按参数组合分档，不新增全局 tier 枚举。
- 资源与槽位（两段式：装配期先占槽 + 合法占位，烘焙后覆写真资源）：
  - binding **75 atlas0 / 76 sampler（CLAMP LINEAR，maxLod=20）/ 77 header / 78 probe 表 / 79 fallback 计数 /
    80 atlas1**（比原计划多 binding 80，来自双 atlas 偏差）；`ensureSceneRadianceFieldSlots` 与
    `installSceneRadianceField` 同 `ensureRtgiGridSlots` 形态。
- 持久缓存（`rtgi_grid` **v5**，`kRtgiGridCacheFormatVersion/BakerVersion = 5/6`）：
  - 键分组 15 组（v4 14 组 + `emissive`）：format/baker 版本、漫反射 SPV、网格、烘焙模式（iterations/tMax/skyNee/
    debugEmit）、实例材质、几何、MASK、alpha 平面、静态灯、光照（sun/ambient/envIntensity）、天空 HDR 内容+表形状、
    实例变换、湿面参数、specular（开关/四项精度参数/三枚镜面 SPV 内容哈希）、emissive（方案 A：开关/scale/range/
    全部发射样本 pos/normal/color/area/自发光 SPV 内容哈希）。
  - payload = 漫反射平面（9×probeCount×4×float32 小端，已含方案 A 前置并入的自发光场）+ 64B specular 段头 +
    内嵌 64B header + probe 表 + atlas0/atlas1 全 mip 原始字节；头部 200B（magic `'KDXRTGI1'`、版本、键哈希、
    payload 字节数/校验和、形状、15 组哈希至偏移 192，保留至 200）。
  - 冷路径原子写（tmp+rename）；命中路径读盘上传并跳过射线/预滤波/诊断 dump；损坏/缺失 WARN + 删除 + 点名变化组；
    `KDX_RTGI_CACHE=0`/动态 BLAS/`cacheBypass` 旁路并出声；缓存不可写只 WARN 不阻断。
  - 缓存键当前未含设备 `maxArrayLayers`；跨设备容量不足由安装路径校验后跳过并 WARN（见 §9.2）。
- 预算策略：先在 `strixhalo-gentoo`（8060S ≈ RTX4060 级主流 RT，**不是最弱档**）实测；最弱档是 9950X 的
  Raphael 核显，不能拿 8060S 读数冒充最弱基线；超预算先降探针密度/面分辨率/射线数/迭代/预滤波样本（参数组合），
  靠缓存摊首次成本；资产预烘兜底只在实测烘不起且明确拍板后才考虑。

### 5.3 C 验收

V19 封闭室内无 skybox 屋顶漏光/反射天空、室外正常、覆盖外回退有声可分桶；V20 最弱 RT 设备（9950X 核显，
本机 8060S 只作主流档先测）冷烘实测落盘；V21 SSR 开关只换镜面项、`iblSpec` 相消、漫反射不受影响；
V22 冷/热载入与换场景缓存命中、键变化/损坏可观测；V9 天空只算一次不双计。

### 5.4 C2c 镜面探针 / C3d 镜面消费者设计（已完成，默认开启）

> 设计裁决：① **默认开启**：门控标准 = 画面更正确，旧图不变只用于防退化；门关只作退化回退/对照臂。
> ② 预算先在 `strixhalo-gentoo`（8060S）实测，8060S 不是最弱档；③ 超预算允许预烘焙精度参数组合分档（非全局 tier）。
> 以下把 C2c 与 C3d 的最终实现契约固化为设计；验收读数见 §9.1。

#### C2c 镜面探针契约与实现

- **网格几何**：第一版镜面探针复用漫反射的同一套 3D 格点几何（同 AABB、`RtgiGridParams` 分辨率、`RtgiParamsBlock`），
  `specularProbeCount == diffuseProbeCount`；`SceneSpecularProbe` 记录位置/半径/atlasLayer/flags。
  查找复用 `sceneRadianceFieldUvw/Tap/probeIndex` 三线性混合；`radius` 是覆盖/有效性元数据（不另写距离加权），
  `bounceCount` 仍表示漫反射 Neumann 轮数（镜面固定单次命中，需要时再升 header version）。
- **探针容器与双 atlas 偏差**：cube-compatible RGBA16F 图像 + `TextureCubeArray` 采样视图（每 6 层一探针，
  `faceSize × faceSize`，`mipLevels = specularMipCount`），写入用 `RWTexture2DArray` 逐面/逐 mip。
  按设备 `maxArrayLayers` 把探针拆成至多两枚 atlas（第一枚探针数写 header `specularAtlasProbes`；atlas1 使用本地探针号）；
  `atlasCount > 2` 时显式 WARN + 跳过并计 notReady。第一枚 atlas 未装槽前用 1×1×6 零占位图与零 header/probe/fallback buffer。
- **能量与单位**：镜面场存最终 L（`units=0`），烘焙时乘入 `envIntensity` 并置 `kSceneRadianceFieldFlagEnvIntensityAtBake`，
  `IncludesDirect`/`SunInSkySH` 按实际输入置位；消费者查场后不再乘 `env.intensity`；运行时 `envIntensity` 不自动刷新场，
  但 `env.intensity==0` 仍关闭环境。太阳/天空双计属独立能量 A/B（见 §9.2），第一版沿用共享命中着色并如实记 flags。
- **配置与校验**：`rtgi.specular` 子表见 §5.2；合法域由 `specularParamsIssue` 在唯一消费点拒启动并点名，不静默截断。
- **资源与槽位**：沿用两段式（装配期占槽 + 占位；烘焙后覆写）；binding 75..80 见 §5.2；sampler 专用 CLAMP，
  不借用 sky sampler 的 mip 钳制。
- **持久缓存**：并入 `rtgi_grid` v5 的同一条目：specular 段含 header + probe 表 + 两枚 atlas 全 mip 字节；
  冷跑通过 `RtgiBakeCacheHandoff` 与漫反射一起原子写；命中走 `installCached` 上传字节装槽并跳过射线/盒式/预滤波/读回；
  损坏/缺失 WARN + 删除 + 点名变化组。
- **限制**：探针位于格点，落在几何内部的探针由 TMin/后续房间级/簇级方案处理；第一版接受均匀格点的近似并记风险。

#### C3d 消费者设计

- **统一查询模块**：`kdx/shaders/specular_field.slang`（绑定 75..80；纯数学仍住 `scene_radiance_field.slang`）：
  - `sceneSpecularFieldReady()`：header magic/version/Specular 位/维度自洽 + 当前网格分辨率与 header 探针数一致；
  - 唯一查询入口 `sceneSpecularFieldRadiance(P, R, roughness, out L)`：同格点三线性混合，mip LOD =
    `roughness × (specularMipCount−1)`；返回值是已含烘焙 `envIntensity` 的 L；按 `header.specularAtlasProbes`
    选择 atlas0/atlas1 并对 atlas1 用局部探针号；探针 flags 无 `Valid` 作零贡献；
  - 覆盖判据显式判 AABB 内外：未就绪/覆盖外/命中分别原子累加 `notReady/coverageMiss/sampled`，
    退出收口由 `reportSceneRadianceFieldFallback` 输出 INFO/WARN；探针级 `FellBackToSkybox` 由烘焙汇总日志可见。
- **`shadeAmbient` 处理**：旧 `shadeAmbient` 的算式/常数不动，保留为 skybox 回落路径；`pbr.slang` 新增
  `shadeAmbientResolved(P,N,V,lobes,model,env,envMap,envSampler)`：`env.mipRange<=0` 或 `env.intensity<=0` 直接返回 0；
  场就绪且覆盖内按同一 split-sum 权重合成（基础镜面 + clearcoat + sheen，不再乘 `env.intensity`），
  失败逐字回落旧 `shadeAmbient`。旧路径不产生 SPV 漂移（场分支只在运行时进入）。
- **四个消费者同一入口**：`light.frag`、`transparent.frag`（两处）、`ssr_trace.frag` 改调 `shadeAmbientResolved` 并传 `P`；
  `ssr_trace` 与 `light` 调用实参逐字一致以保证 `iblSpec` 相消；`water.comp` 反射改用同一场查询
  （`S,R,roughness`），SSR DDA/混合与 Fresnel 语义不动。管线映射在 `addModelEntry`/`addLightEntry`/`addSsrTraceEntry`
  统一追加 75..80，`WaterPass` 手工补齐六槽 + `rtgiParams`；源树契约测试钉住「只有一个镜面查询入口」。
- **回落与默认**：`enabled` 默认 true；门关/设备不支持/覆盖外/未烘显式退化并计数出声，不静默当天空；
  ReSTIR/体场仍只支持 Lambert 命中面，不接镜面光瓣假装支持。

**C3d 验收**：V19 封闭室内 IBL 镜面/水面不再反射天空、室外接近 skybox 且 A/B 读数落盘；V21 SSR 开关只换镜面项、
`iblSpec` 相消、漫反射不受影响；V22 缓存冷/热跑；门关只作退化对照，门开为默认且旧/新锚与归因记录后重锚。
bistro 室外可反射内容主要是水膜、室内玻璃杯走透明/透射路；这两类的独立像素级专项判据见 §9.2。

## 6. 轨道 D：EVSSM/hybrid 图内化 + 删除 `externalImage`（SSGI 开工前完成）

### 6.1 目标与不变量

- **不恢复 `externalImage` 后门**；`RgAttachmentKind::externalImage` 整档删除（枚举、`kindName`、所有穷尽 switch、
  Lua 词表、`graphPlansImageLayout` 特判、`validateExternalImageUsage`、`validateAttachmentResident` 特例、
  depthWrite 豁免、相关测试与注释）。
- **EVSSM/hybrid 保留且行为不变**：方向光 `shadow.mode="evssm"` 与点光 `point_shadows="evssm"`/`"hybrid"`
  是重要夜景选项；迁移逐位保锚或按已登记容差 A/B。
- 资源所有权不变：图像仍由 `RenderTargetCache` 托管（多 mip/自定义 usage/多描述符），但图知道它：
  图声明附件规格/name、执行器按图 ensure、图产布局链/barrier/beginRendering 条目、模块拿到解析好的句柄/目标。
- 模块自有同步边中，纯 mip 链内部边（`evssm_moments_chain`、`pointEvssmMomentsChain`）保留为 OffGraphSync；
  跨 pass 边（face depth→moments、moments→point_shadow、moments→light）交给图的布局/barrier 计划，不许双发/漏发。

### 6.2 图属 RT 设计

- **图属自定义 RT 规格（不新增特例 kind）**：`RgAttachmentDesc` 的 `offscreen`/`depthOffscreen` 支持 `mipLevels`、`usage`、
  `descriptors`（mip/type/layout，不含 heapSlot）；`render_graph:attachment_spec` 校验（仅图属 RT、mip 段合法、
  至多一 sampled、storage 不上 depth、显式描述符需显式 format、usage 覆盖完整、storageImage 与显式 storage 互斥）；
  执行器 `ensureOffscreenAttachments` 统一经 `graph_rt_spec::rtSpecFor` 转换器调用
  `RenderTargetCache::ensure(name, extent, format, RtAttachmentSpec)`；`SlotResolver` 能解析 view/extent/mip 子资源。
- 方向光 `evssm_moments`（8 mip RGBA16F，storage 每 mip + sampled 全 mip）为图属多 mip offscreen；
  `evssm_moments` compute 写 storageImageWrite，light 读 sampleRead，图产 General→ShaderReadOnly 等布局/同步；
  `EvssmShadow` 不再自己 ensure 图属 RT/预发采样槽（按图解析）；`kEvssmMomentsName` 单一来源恢复别名。
- 点光 `point_evssm_depth`（D32 atlas）为图属 `depthOffscreen`；`point_evssm_face` graphics pass 的 depthWrite
  由图的 `planBeginRenderingEntry` 产 depth 条目，执行器经 `GraphicsPassTargets` 交给 `PointEvssmFaceBody`；
  节点体用 targets 开 dynamic rendering，不再自己 ensure/自转布局。
- 点光 `point_evssm_moments`（RGBA16F + mip）为图属多 mip offscreen；`point_evssm_moments` compute 写 storageImageWrite、
  `point_shadow` 读 sampleRead，图产布局链；`PointEvssmShadow` 的 RT/描述符槽解析随图走。
- 描述符槽沿用「装配期预发号 + 缓存照规格写描述符」或图属 RT 在装配期 ensure 拿槽，规则写清单一来源。
- 迁移完成后删除 `externalImage` 与全部特判/日志键/Lua 词表/执行器分支，把所有穷尽 switch 收口到编译通过；
  旧 externalImage 专属测试删除或改写为图属多 mip/depth RT 的正反契约测试（图产 barrier、beginRendering 条目、无 null-image）。

### 6.3 D 验收

`externalImage` 在生产代码/Lua 词表/测试中零出现（仅历史文档可留）；`just test` 全绿。
新单测覆盖方向光 EVSSM + 点光 evssm/hybrid 的图编译形状 golden（附件 mip/format、pass 输入输出、barrier 计划、
point face depth 条目与 `GraphicsPassTargets` 解析）以及「图属多 mip 矩图写→读 barrier 非空、无 null-image」。
真机：`shadow.mode="evssm"`、`point_shadows="evssm"`、`point_shadows="hybrid"` 夜景 QA A/B，`--sync` hazard 0、
VVL errors=0；`just regress` 相关锚不漂或重锚有记录；门禁 `just build`/`just test`/`just checks --strict`/`just tools-check` 全绿。

## 7. 非目标与边界

- 不为内部子系统设计 C API/稳定 ABI；`CellMap`/`shader_playground` 等仍与核心一起编译（来由 → `docs/编辑器运行时边界与API.md` §1.2）。
- 不复活 SSAO/RT-off 退化链、不新增全局 tier 枚举或不透明配置双源。
- 不把 SSGI/GTAO 的专属算法提前塞进共享底座；本计划只为它们提供场/缓存/重投影/材质/图属 RT 基础。
- 不把水面、透明、点光阴影等语义不同的消费者硬套进单一材质路径假装支持。
- 不在本计划里回滚 VFX P3 / 编辑器功能；共享底座收口后再按 `docs/ssgi_gtao_plan.md` 启动 SSGI。

## 8. 已知风险 / 待决

- **预算与最弱设备**：冷烘 8060S 读数（§9.1）只代表主流 RT 档；最弱档 9950X 的 Raphael 核显仍需后续实测，
  不能拿 8060S 冒充最弱基线。超预算先降探针密度/分辨率/射线数/迭代/预滤波样本，必要时用参数分档并靠缓存摊首次成本。
- **缓存键完备性**：漏掉静态几何/灯/sky/style/烘焙参数/SPV 内容/版本 = 缓存成为第二真相源；键比较与失效日志必须可读可测。
  当前已知缺口：键未含设备 `maxArrayLayers`，跨设备容量不足由 `installCached` 检测跳过并 WARN；未来扩面增加纹理/顶点内容键时需复核。
- **SH9 能量与双计**：命中面用未遮挡全局天空 SH（室内漏天光）且又加直接太阳（潜在双计）、`envIntensity` 在天空/命中面两处
  标定、单次弹射，都属独立能量修正 A/B；C2c 第一版沿用共享命中着色并如实记 flags，不在主刀顺手改。
- **多份 SH9/辐亮度场并存**：漫反射体场、表面探针、自发光 SH9 与镜面场并存；合并会动 `rtgi.surface_probes*` 门与落盘契约，
  目前只统一消费入口，不强行合并。
- **锚与机器漂移**：性能/画面锚绑机器与 VVL 档；重锚必须单列旧/新 sha、A/B 读数、归因与机器档案。

## 9. 设计裁决与落地摘要

### 9.1 设计口径与验收读数

- **材质口径**：`specBase` 只存 F0 颜色，粗糙度另置 `specRoughness`；`lobeLerp` 显式实现避免 Slang `lerp` 2 ulp 差异；
  植被环境镜面按 `SurfaceModel == Vegetation` 在消费者归零而非把 `specBase` 归零；`wet_film` 是逐资产显式 overlay
  （G-buffer 唯一施加点），全局 `WetTuning` 是场景级程序化湿面，两者独立不合并。
- **重投影口径**：`TemporalReprojection` 只含纯数学；reset/generation 单源 `HistoryEvent`，`OriginRebase`/`MaterialEpoch`
  只通知不失效；`velocityConsumers` 位集统一派生；`restir_window` 预算位移与 shader 抖动后 `prevViewProj` 分名不合并。
- **场景场口径**：header v3（`specularAtlasProbes` @48）；`units=0` L 投影；`envIntensity` 烘焙单点乘法（`EnvIntensityAtBake`）；
  巡检场多弹射 `F_k = F0 + ΣCk`；镜面探针按设备容量拆至多两枚 atlas（默认 1365+683），槽位 75..80；缓存 v5 15 组键；
  镜面/漫反射统一由 `rtgi_grid` 一条缓存承载；SSR/light 共用 `shadeAmbientResolved` 与同一场查询入口。
- **C3d 验收读数（8060S，默认出厂 bistro smoke，干净缓存）**：漫反射体场 A 33.7 ms + B 139.3 ms ≈ 173 ms；
  镜面探针 344.0 ms（2048 探针 / 2 atlas / 5 mip / 128 样本）；RTGI 冷烘计算合计 ≈ 517 ms；
  miss→写盘汇总 0.64 s（含 33,882,240 B 缓存序列化/原子写与诊断落盘）；热缓存读盘 16.5 ms + 镜面安装 57.0 ms。
  查询健康：默认 field on PASS errors=0（sampled 3,790,332 / coverageMiss 0 / notReady 0）；
  默认 + SSR + water PASS errors=0（sampled 3,981,480；回退 0）；门关 `rtgi.specular.enabled=false` PASS errors=0
  且退出 WARN `notReady 3,790,332`。
- **基线 A/B（on vs off，线性亮度）**：外景 wetground 均值 0.1147→0.0531（-53.72%，差值像素 93.38%）；
  室内 DI 0.0400→0.0716（+78.78%，差值像素 98.21%）；重锚 `docs/画面基线.md` 与 `tools/rtgi_gate_on.py` 为
  `64cee912b44d96c4`（外景）/`36bc81912f4d48bf`（室内）。bistro 室外反射内容主要是水膜、室内玻璃杯走透明/透射路。
- **D 口径**：EVSSM/hybrid 三类矩/深度图均为图属 RT，`GraphicsPassTargets` 提供 point face depth；
  `externalImage` 整档删除，`just test` 全绿；`--sync` hazard 0。
- **总门禁**：`just build` / `just test` / `just tools-check` / `just checks --strict` / `just rtgi-gate-on` /
  `just velocity-check` 六步全绿；代码与文档严格检查 0 警告。

### 9.2 设计契约与未收尾项（尾巴）

- **材质传输设计契约**：统一语义不强求统一载荷。`MaterialLobes` 是唯一材质语义解释结果；G-buffer、Reservoir History、
  RTGI Hit Material Table 各自按消费者能力定义最小无损传输格式，不再各自重解旧 PBR 参数；`MaterialCompatibility` 与
  `MaterialLobes` 分轴——前者只答历史样本能否复用（surface class/行为 flag/关键光瓣量化特征，不靠 Material ID 或原始参数），
  后者答物理着色光瓣，两者只认同一套派生逻辑。
- **静态材质与逐像素上下文**：`MaterialLobes` 不是纯静态实例数据（全局 WetTuning 与逐资产 wet_film 逐像素调制 G-buffer）；
  RT 命中/烘焙表存静态 canonical 参数 + 不可从光瓣推导的行为 flag（Vegetation 环境镜面归零、Unlit/Water 特殊策略），
  命中点有 UV/世界位置/法线上下文时再按统一 evaluator 求值；A3c 先接静态 canonical 参数，必须明示未含空间湿膜/纹理。
- **消费者能力矩阵**：ReSTIR GI/DI 当前 BRDF 只有 Lambert + 单 GGX 光瓣，不含 transmission/clearcoat/sheen/Vegetation
  特例/空间湿膜；RTGI SH9 体场传输只做 Lambert 漫反射（命中面与接收面各乘一次 `diffuseBase`），不含镜面/透射；
  Hit fallback 只做 Lambert 直接/ambient/未遮挡天空 SH。不支持的光瓣必须显式隔离/近似/独立通道/flag，不能静默按旧 PBR 猜；
  `F_k` 是入射辐亮度场（烘焙含命中面材质响应，消费端乘自己的接收面响应，不把材质从烘焙删掉）。
- **未收尾专项（非阻塞，但正式清零前应补）**：
  - **A3d 材质专项判据**：金属/玻璃/植被/湿膜/水面的专门场景、四路对比（主着色/ReSTIR/历史复用/RTGI 命中）与
    V10–V14 图像/附件分桶尚未齐；特别是 bistro 室外水膜与室内玻璃杯尚无独立像素级判据（目前靠通用 A/B、
    回退计数与源树契约验收）。
  - **A3c 命中面残余**：baseColorTexture（albedo = factor × texel）与 ORM 纹理、静态材质表已接；normal 纹理、
    顶点色、空间 `WetTuning` 命中响应仍未接（债-169 边界）。
  - **SH9 能量修正**：太阳/天空双计属独立能量 A/B，未做；`envIntensity` 偏置已收敛到天空表建表
    单点乘法（2026-12-27：`scaleSkyTableRadiance`，体/镜面/ReSTIR 共用已定标天空表），需要时另立能量修正刀。
  - **SSR 相消量具**：目前以「light/ssr_trace 调用实参逐字一致 + 共用 pbr/specular_field」源树契约钉住，
    没有独立真机像素相消量具。
  - **缓存跨设备**：键未含设备 `maxArrayLayers`（容量不足由安装路径检测跳过并 WARN）；未来加纹理/顶点内容键时复核。
  - **最弱设备预算**：Raphael 核显冷烘实测待可行时补测；当前预算读数只代表 8060S 主流档。

## 10. 指针

- `docs/ssgi_gtao_plan.md`（§2.3 辐亮度场/缓存、§4.6 重投影、§5 材质分账、§7 分阶段、§8 判据）
- 材质相关：`kdx/base/config/render_mode.cppm`、`kdx/shaders/material_class.slang`、`kdx/base/core/material_lobes.cppm`、
  `kdx/base/config/material_wiring.cppm`、`kdx/shaders/pbr.slang`、`kdx/shaders/light.frag.slang`、
  `kdx/shaders/transparent.frag.slang`、`kdx/shaders/rtgi_hit_lighting.slang`、`kdx/shaders/material_transport.slang`
- 重投影相关：`kdx/shaders/taa.frag.slang`、`kdx/shaders/restir_temporal.comp.slang`、
  `kdx/shaders/rtgi_di_temporal.comp.slang`、`kdx/shaders/rtgi_denoise_temporal.comp.slang`、
  `kdx/shaders/rtgi_denoise_pack.comp.slang`、`kdx/shaders/scene.slang`、`kdx/base/render_math/taa_jitter.cppm`、
  `kdx/base/render_math/restir_window.cppm`、`kdx/base/core/history_events.cppm`
- 辐亮度场/缓存相关：`kdx/shaders/scene_radiance_field.slang`、`kdx/shaders/ggx_prefilter.slang`、
  `kdx/shaders/rtgi_hit_path.slang`、`kdx/shaders/rtgi_specular_probe.comp.slang`、
  `kdx/shaders/rtgi_specular_box.comp.slang`、`kdx/shaders/rtgi_specular_prefilter.comp.slang`、
  `kdx/shaders/specular_field.slang`、`kdx/gfx/backends/rtgi_bake.cppm`、`kdx/gfx/backends/rtgi_bake_cache.cppm`、
  `kdx/gfx/backends/rtgi_bake_cache_disk.cppm`、`kdx/gfx/backends/rtgi_bake_cache_spec.cppm`、`kdx/gfx/backends/rtgi_specular_bake.cppm`、
  `kdx/gfx/backends/rtgi_specular_bake_gpu.cppm`、`kdx/gfx/backends/rtgi_specular_bake_impl.cppm`、
  `kdx/gfx/backends/rtgi_specular_bake_cache_ops.cppm`、`kdx/gfx/resources/vkresources_scene_field.cppm`、
  `kdx/gfx/resources/vkresources.cppm`、`kdx/app/render_features/main_rtgi_boot.cppm`、`kdx/frame/renderer/shader_registry_impl.cppm`、
  `kdx/frame/passes/water_pass.cppm`
- EVSSM/图内化相关：`kdx/scene/render_graph/render_graph_impl.cppm`、`kdx/scene/render_graph/render_graph_compute.cppm`、
  `kdx/scene/render_graph/render_graph_usage.cppm`、`kdx/scene/render_graph/render_graph_model.cppm`、`kdx/frame/renderer/vkrenderer_passrec.cppm`、
  `kdx/frame/renderer/vkrenderer_offgraph.cppm`、`kdx/frame/renderer/graphics_registry.cppm`、
  `kdx/scene/render_graph/render_graph_feature_compiler_plans_point_shadows.cppm`、
  `kdx/scene/render_graph/render_graph_feature_compiler_plans.cppm`、`kdx/gfx/backends/evssm_shadow.cppm`、
  `kdx/gfx/backends/evssm_shadow_impl.cppm`、`kdx/frame/passes/evssm_moments_body.cppm`、`kdx/frame/passes/point_evssm_bodies.cppm`、
  `kdx/frame/renderer/point_evssm_shadow.cppm`、`kdx/frame/renderer/point_evssm_shadow_impl.cppm`、`kdx/gfx/resources/render_target_cache.cppm`
- 判据/基线：`docs/rtao_plan.md`、`docs/rtgi_plan.md`、`docs/画面基线.md`、`docs/技术概念.md`
