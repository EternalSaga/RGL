import scene;    // SceneLight/readSceneLight（共享 eyePos/ambient，头区 UBO binding 22）
import scene_tables;  // P2a：per-object 材质扩展表读取面（binding 54，readObjectMaterialExt）
import lights;   // 多灯载体（binding 24）；readLightCount/readGpuLight 的**调用点**已随刀0 进 pbr
import sky;      // 天穹射线重建：skyClipToWorld（读 @64 invViewProj）——sky 背景合成（@64 字段名 skyboxInvViewProj 的来历 = 已删的 forward skybox pass，契约字段保留）
import shadow;   // Phase 11 批 11.2：级联阴影采样（binding 12/13；forward 三个光照风格曾与本路共用，已随刀②.2 删除）
import pbr;      // 共享着色核（GGX / 植被 / IBL 环境光 / 多灯循环），2026-10-18 刀0 自本文件抽出
import point_light_model;  // 点光距离衰减唯一实现（Top-2 点光接触阴影选灯得分用）
import material_class;  // MaterialClass 具名谓词（材质类别收敛刀 A′：替换 emissive.a 开区间判据）
import rtgi;     // RTGI SH9 探针网格取样面（binding 36..45 + rtgiIrradiance/rtgiGridReady/rtgiDiffuse）
                 //——2026-11-02 自本文件搬出，透明段同吃这一份（docs/rtgi_gt_参考路径追踪.md §3.3/§5）
import rtgi_units;  // lambertOutgoing(E, diffuseBase)：π 的唯一出处（direct-GT 调试项）
import material_lobes;  // SurfaceModel / 单点派生（W-A3b：材质光瓣只从这里来）

// Phase 7 D1：deferred light pass —— 全屏逐灯光照，读 G-buffer 4+1 RT 重建 albedo/法线/
// 世界位置/metal-rough，套用与已删除的 model_pbr.frag **逐式相同**（历史对偶，git history）的简化 PBR（GGX Cook-Torrance）。
// Phase 7 D3：升级为多灯循环——灯数据源 = scene data 尾区 GpuLight[]（lights.slang）；
// 共享 eyePos(@12)/ambient(@36) 仍来自 scene.slang readSceneLight（与已删除的 forward 路同源）。
// 🔴 2026-10-18 透明混合管线刀0：GGX / 植被 / IBL 环境光 / 多灯循环**算式本体**已抽进 pbr.slang
//（git:docs/透明混合管线_plan.md §1-2），本文件与透明 frag 同吃那一份，不再各存副本；本文件剩下的
// 全是 light pass 专属形态：G-buffer 读取、材质类别分支（emissive.a）、天穹合成、IZB 消费。
// 点光（type=1）距离衰减走 point_light_model 唯一实现（普通灯线性、自发光灯具有理平方反比）；
// 定向（type=0）atten=1。
//
// 批次 2 refine（Phase 7 收尾）：
//   ① 简化 IBL——env.mipRange>0 时用环境贴图项替换常 ambient（与已删除的 model_pbr_ibl.frag 逐式
//      相同：diffuse=最高 mip 全环境平均、specular=反射向量+roughness→LOD、Schlick-F
//      能量补偿）；mipRange=0（无环境）回落常 ambient（旧行为，BIT 兼容）。
//   ② skybox 背景合成——天空像素（G-buffer position 清 0 = 无几何）重建世界射线采 env
//      cubemap（与已删除的 forward skybox.frag 同式，免 resolution）；mipRange=0 或 intensity=0 = 黑天。
//
// 绑定：（批 N+1 起 3 号位**空出**——sceneData 全区读已退役）；4=albedo(RGBA8_SRGB)；
//      5=normal(RG16_SNORM oct)；
//   6=worldPos(RGBA32_SFLOAT)；7=metalRough(RGBA8_UNORM .r=metal .g=rough)；8=sampler（共享）；
//   9=envMap(TextureCube) / 10=envSampler(sky sampler)（批次 2 refine 新增）；
//   **11=emissive(RGBA16_SFLOAT)**（Phase 8 剩余批次 B：G-buffer 第 5 通道——排在尾部是因
//   4-10 已被旧布局占用，勿按 kGBufferAttachments 序推断 binding）。4-11 经
//   PipelineBindings.extra 映射到 G-buffer RT / env 堆槽。
//   **17=contact_shadow(R8 可见度) / 18=sampler（共享 LINEAR，与 8 同一枚堆槽）**
//   （债-178 接触阴影，2026-11-07；门关 = 1×1 白纹理 ⟹ 恒 1.0 逐位旁路。12/13/14/15/16 已被
//   阴影图 / IZB / EVSSM 占用，17/18 是 light 条目侧下一段空号——meshlet 那两个 frag 的
//   17-20 是**簇 buffer**，不同条目不同用途，descriptor heap 按条目映射，不冲突。）
//   **63=pointVisibility（`StructuredBuffer<PointShadowWord>`，P2-I I1）**：按灯数伸缩的点光
//   可见度 storage buffer（每像素 words 个 uint，每 uint 打包 4 盏灯 8-bit）。生产 = 同帧
//   `point_shadow` pass；门关 / 无灯时 scene header `pointShadowWords = 0` ⟹ shadeLights 不读
//   buffer、点光因子恒 1.0（IEEE 精确旁路）；与 17 那条**定向光**轴互不覆盖。旧 RGBA8 附件
//   采样路径（binding 19）已退役。
//   **57 = rtgi_di_out（ReSTIR DI 点光源直出，RGBA16F）**：门 = scene data `finalParams.y`
//   （图事实 `rtgiDiDecorated`）；门关 = 1×1 占位且一次都不读。
// 注：不 import env.slang（其 envMap/envSampler 声明在 4/5，与本 pass G-buffer 冲突）——
//   env 绑定本地声明在 9/10，env 参数走 scene.slang 的 readEnvIntensity / readEnvMipRange。

[[vk::binding(4, 0)]] Texture2D<float4> albedoTex;
[[vk::binding(5, 0)]] Texture2D<float2> normalTex;
[[vk::binding(6, 0)]] Texture2D<float4> positionTex;
[[vk::binding(7, 0)]] Texture2D<float4> metalRoughTex;
[[vk::binding(8, 0)]] SamplerState gbufferSampler;
[[vk::binding(9, 0)]] TextureCube<float4> envMapL;
[[vk::binding(10, 0)]] SamplerState envSamplerL;
[[vk::binding(11, 0)]] Texture2D<float4> emissiveTex;
// AO 可见度（binding 46，RTAO 写的那张 R8 附件，1 = 通透）。AO 只剩 RTAO 一条通道 ⟹ 本 pass
// 把它乘在 **GI 间接漫反射**上（见下面 AO 施加点段）。AO pass 排在 light **之前**，
// 所以这里读到的就是本帧的 AO。
[[vk::binding(57, 0)]] Texture2D<float4> rtgiDiOut;  // ReSTIR DI 直出（门 finalParams.y；门关 = 1×1 占位）
[[vk::binding(46, 0)]] Texture2D<float> aoTexLight;
// 🔴 **debug-only**（门 `rtgi.direct_gt`，`readRtgiDirectGt`）：`/gt-direct` 产出的**屏幕空间
// 逐像素直接辐照度**（RGBA32F，render extent，帧边界由 `RtGtPixel` 的 out buffer 拷入）。
// 只在 `giConsumed && readRtgiDirectGt() > 0.5` 时被 `Load`（无 sampler，纹素直读）；门关
// 路径一次都不读——纹理内容可以是全 0，像素逐位不变。恒声明 = 恒绑定（VVL 静态活性，
// 槽由 addLightEntry 烘进 descriptor set）。
[[vk::binding(47, 0)]] Texture2D<float4> directGtTex;
// 债-178 **接触阴影**可见度（binding 17，R8，1 = 亮）+ 共享 sampler（binding 18）。
// 生产者 = 同帧**本 pass 之前**那条独立的 `contact_shadow` 全屏 pass（沿太阳方向的一条短
// 遮挡查询，两档实现 = `contact_shadow_ss.frag.slang` 屏幕空间深度步进 /
// `contact_shadow_rt.frag.slang` TLAS 短射线，选哪档 = configs/shadow.lua 顶层 `contact_shadow`）。
// 乘的位置在 `pbr.slang::shadeLights` 的**定向光分支**（`gl.params.y < 0.5`），
// 也就是**只乘定向光的直接光**——这是 `docs/rtgi_plan.md` §4.3「按光照项分工」表里
// 「直接光 | 阴影贴图（接触阴影缺）| 该补接触」那一格；两条 AO 通道碰不到这一项
//（它们乘 IBL 漫反射 / GI 间接漫反射），所以 AO 补不了这条亮缝 = 债-178 的立项理由。
// 🔴 **门关 = 白纹理 1×1**（`AssetTable::getTexture(0).heapSlot`，纹理段首槽契约在 `texture_pool`）
// ⟹ `SampleLevel` 恒 1.0 ⟹ `shadowFactor × 1.0` 是 **IEEE 精确**旁路 ⟹ 出厂锚逐位不变。
// 恒声明 = 恒绑定（VVL 静态活性看 SPV 声明不看门位，同 46/47 那条纪律）。
// 🔴 **2026-11-21 改准**：点光**不再**乘这个因子（原先乘在 `shadeLights` 所有直接光上）。
// 根因 = 这个因子是太阳 CSM + 沿太阳方向的接触阴影，室内整间房被建筑挡在太阳影里 ⟹
// shadowFactor≈0 ⟹ 点光被整条杀掉（Wine 室内灯开/灯关实测只差 850 px / 0.092%）。
// 点光改乘**自己的**可见度（binding 63 的 `point_shadow` pass 产物；每点光一条/一组硬影射线，
// 设计/边界 → `docs/点光阴影_plan.md`）。定向光路径仍逐字乘 shadowFactor ⟹ 外景单太阳
// 画面逐位不变；门关/无灯时 header `pointShadowWords = 0` ⟹ 点光可见度 = 1.0 = IEEE 精确旁路。
[[vk::binding(17, 0)]] Texture2D<float> contactShadowTex;
[[vk::binding(18, 0)]] SamplerState contactShadowSampler;
// 点光可见度（P2-I I1，binding 63）：按灯数伸缩的 storage buffer，每像素 words 个 uint、
// 每 uint 打包 4 盏灯（8-bit/灯）。生产者 = 同帧 `point_shadow` pass；乘的位置在
// `pbr.slang::shadeLights` 的**点光分支**（与 binding 17 定向光轴互不覆盖）。门关/无灯时
// scene header 的 pointShadowWords = 0 → shadeLights 不读 buffer，点光因子恒 1.0（IEEE 精确旁路）。
// 恒声明 = 恒绑定（VVL 静态活性看 SPV 声明不看门位），槽号由 Resources::pointVisibilitySlot 给。
[[vk::binding(63, 0)]] StructuredBuffer<PointShadowWord> pointVisibilityBuffer;
// 光栅直接光阶段 3 批 3B：不透明专用 Top-2 点光 Hi-Z 屏幕空间近场接触阴影（binding 85，
// 全仓唯一占位、此前空闲）。`di.raster` 下绑共享 `hi_z` 的全 mip sampled 槽（mip0 `.x` =
// 逐像素深度 d，与 `hi_z_init` 同源）；`di.restir` / 无 Hi-Z 时绑 1×1 fallback 且
// `computeTop2PointContactShadows` 在 `!diTileListActive()` 首行早退 ⟹ 一次都不读。
// 透明段不声明本绑定、不消费本槽（判据 D8：零屏幕空间自遮挡）。
[[vk::binding(85, 0)]] Texture2D<float2> hiZTex;
// 批 11.3-1e：IZB 消费 = **变体编译**——以下整块只存在于 -DIZB_CONSUME 变体 SPV
// （kdx_shader_defined，registry 按 izb_shadow 门选 spec）。无 -D 原版 = 1e 之前
// token 流 = 门关逐位红线构造性保证（运行时 flag 分支挡不住 slang 对源码差异的
// fp 重排——2026-10-02 实测 105401 像素漂移教训）。
#ifdef IZB_CONSUME
[[vk::binding(14, 0)]] ByteAddressBuffer izbMask;

// IZB 消费（批 11.3-1e，v1.5 起含覆盖外回落）：方向光硬阴影因子。参数 = ShadowParams
// 的 izb 字段（迁移批 S-2 起经 scene.slang `readShadowIzb()` 取，原手抄
// `sceneData.Load4(723456u)` + scene_data.cppm static_assert 的手写同步点已随之消失）
// = (flag, W, H, r)。
// flag=0 → 原样 sampleShadow1Tap（CSM 路径**逐位透传** = 门关红线）；flag=1 →
// cascade-0 IZB mask 接管方向光阴影（bit = 帧缓冲像素，与 izb_create 的 py·W+px
// 同向免翻转）。**patch 语义（v1.5，2026-10-02 用户拍板①）**：P 的光空间 uv 出
// cascade-0 盒 → 回落 sampleShadow1Tap（CSM 软影兜底）而非返回 1.0——c0 盒贴相机
// （CSM 本职），旧「界外无影」让影区边界随相机扫动 = 用户所见"影子游动"（swim 判据
// 结案，git:调试历史 2026-10-02 补账）；回落把边界变成硬→软过渡，影子永不整体消失。
// 替换而非相乘的实测依据：同一太阳下 IZB 遮挡集 ⊆ CSM 遮挡集，相乘画面零差异
// （补集判别 +177815 像素反证通路全通）。uv = light.mesh fb 归一化 y 上→下。
float izbShadowFactor(float3 P, float3 N, float2 uv)
{
    // ⚠️ 编译期陷阱（2026-10-02「门开无影」根因，SPV 反汇编实录）：
    // ByteAddressBuffer.Load 参数 = 字节偏移（与 izb_mask.frag InterlockedOr
    // 同口径）——传字索引 pid>>5 会被再 ÷4，读位置偏 4 倍。（当年同处的 sceneData
    // 浮点读数需 asfloat() 那条陷阱已随迁移批 S-2 消失：izb 现在是 ConstantBuffer
    // 的 float4 字段，不经 Load4，没有"位模式当整数转浮点"的降低路径。）
    const float4 izb = readShadowIzb();
    if (izb.x < 0.5)
        return sampleShadow1Tap(P, N);
    // 覆盖测试与 izb_create 同源：cascade-0 光空间（正交 w=1）；P = G-buffer 世界位
    const float2 luv = clipPos(readShadowViewProj(0u), P).xy * 0.5 + 0.5;
    if (luv.x < 0.0 || luv.x >= 1.0 || luv.y < 0.0 || luv.y >= 1.0)
        return sampleShadow1Tap(P, N);
    const uint pid = uint(uv.y * izb.z) * uint(izb.y) + uint(uv.x * izb.y);
    return (izbMask.Load((pid >> 5u) * 4u) & (1u << (pid & 31u))) != 0u ? 0.0 : 1.0;
}
#endif

// env 参数与 GGX / 植被 / 多灯循环 = 共享着色核 pbr.slang（刀0 抽出，见其文件头）；
// 本文件只留 light pass 专属形态：G-buffer 读取、材质类别分支、天穹合成、IZB 消费。

struct LightInput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

// ── 光栅直接光阶段 3 批 3B：不透明专用 Top-2 点光 Hi-Z 屏幕空间近场接触阴影 ──────────
// 与 kdx/base/render_math/di_contact_shadow_math.cppm 同一数学定义（短距上限 / 厚度容差 / 同分取小下标），
// 两侧必须同步改。只补近场：静态点光图集分辨率有限的漏光、动态物体在静态灯下的接触影、
// 超预算动态灯的近场遮挡。
static const uint kPointContactMaxLights = 2u;
static const uint kPointContactSteps = 8u;
static const uint kPointContactInvalidLight = 0xFFFFFFFFu;

/// 单盏点光的短距 Hi-Z 屏幕空间近场接触阴影（平方步长，命中返回末端柔和淡出可见度）。
float tracePointContactShadowHiZ(float3 P, float3 N, float3 lightPos, float sceneRadius,
    uint2 renderSize)
{
    if (sceneRadius <= 0.0)
        return 1.0;
    const float3 toLight = lightPos - P;
    const float dist = length(toLight);
    const float3 L = toLight / max(dist, 1e-4);
    if (dot(N, L) <= 0.0 || dist <= 1e-3)
        return 1.0;
    const float tMax = min(dist * 0.5, clamp(sceneRadius * 0.004, 0.08, 0.35));
    const float thickness = clamp(sceneRadius * 0.0015, 0.03, 0.25);
    const float lift = clamp(sceneRadius * 0.0002, 0.004, 0.02);
    if (tMax <= 0.0)
        return 1.0;
    const float3 origin = P + N * lift;
    const float3 eyePos = readSceneEyePos();
    const ObjectMatrix vp = readSsrViewProj();
    for (uint s = 1u; s <= kPointContactSteps; ++s)
    {
        const float frac = float(s) / float(kPointContactSteps);
        const float t = max(tMax * (frac * frac), 0.005);
        const float3 Rw = origin + L * t;
        const float4 clip = clipPos(vp, Rw);
        if (clip.w <= 1e-4)
            continue;
        // uv 口径 = scene.slang `uvFromClip`（y 翻转；与 `worldFromDepth` 互逆、与深度 /
        // Hi-Z 纹理行序同源），不能用裸 `ndc * 0.5 + 0.5`。
        const float2 uv = uvFromClip(clip);
        if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
            break;
        const int2 px = clamp(int2(uv * float2(renderSize)),
            int2(0, 0), int2(renderSize) - int2(1, 1));
        const float d = hiZTex.Load(int3(px, 0)).x;
        if (d >= 0.9999)
            continue;
        const float3 Qw = worldFromDepth(uv, d);
        const float depthDiff = length(Rw - eyePos) - length(Qw - eyePos);
        if (depthDiff > 0.003 && depthDiff < thickness)
            return smoothstep(0.6, 1.0, t / tMax);
    }
    return 1.0;
}

/// 按 tile 列表为本像素选 Top-2 点光并分别求屏幕空间近场接触阴影可见度。
/// `!diTileListActive()`（`di.restir` / 无 Tiled 列表）= 首行早退空槽 ⟹ 严格零开销旁路。
PointContactShadowSlot computeTop2PointContactShadows(uint2 pixel, float3 P, float3 N)
{
    if (!diTileListActive())
        return noPointContactShadow();
    const float sceneRadius = readSsrParams().x;
    if (sceneRadius <= 0.0)
        return noPointContactShadow();
    const uint2 renderSize = readSceneRenderSize();
    const uint tileBase = diTileBaseOffset(pixel);
    const uint count = readDiTileWord(tileBase);
    uint idx0 = kPointContactInvalidLight;
    uint idx1 = kPointContactInvalidLight;
    float score0 = 0.0;
    float score1 = 0.0;
    float3 pos0 = float3(0.0, 0.0, 0.0);
    float3 pos1 = float3(0.0, 0.0, 0.0);
    for (uint k = 0u; k < count; ++k)
    {
        const uint i = readDiTileWord(tileBase + 1u + k);
        const GpuLight gl = readGpuLight(i);
        if (gl.params.y < 0.5)
            continue;  // 定向光不参与点光接触阴影
        const float3 toLight = gl.position.xyz - P;
        const float dist = length(toLight);
        const float3 L = toLight / max(dist, 1e-4);
        const float atten = pointLightAttenuation(dist, gl.params.x, gl.params.z,
            gl.params.w > 0.5);
        const float lum = dot(gl.color.rgb, float3(0.2126, 0.7152, 0.0722));
        const float score = atten * lum * max(dot(N, L), 0.1);
        if (score <= 0.0)
            continue;
        if (score > score0 || (score == score0 && i < idx0))
        {
            idx1 = idx0;
            score1 = score0;
            pos1 = pos0;
            idx0 = i;
            score0 = score;
            pos0 = gl.position.xyz;
        }
        else if (score > score1 || (score == score1 && i < idx1))
        {
            idx1 = i;
            score1 = score;
            pos1 = gl.position.xyz;
        }
    }
    PointContactShadowSlot slot = noPointContactShadow();
    if (idx0 != kPointContactInvalidLight)
    {
        slot.lightIdx0 = idx0;
        slot.vis0 = tracePointContactShadowHiZ(P, N, pos0, sceneRadius, renderSize);
    }
    if (idx1 != kPointContactInvalidLight)
    {
        slot.lightIdx1 = idx1;
        slot.vis1 = tracePointContactShadowHiZ(P, N, pos1, sceneRadius, renderSize);
    }
    return slot;
}

// octDecode（G-buffer oct 法线解码）批 15.1 后半起走 `import scene;` 单一来源——
// 本文件曾是唯一消费者，ssr.frag 是第二个；抬升理由与逐字搬移纪律见 scene.slang
// 「屏幕 ↔ 世界重建」段头（clipToWorld 先例）。

[shader("fragment")]
float4 main(LightInput input) : SV_Target0
{
    float2 uv = input.uv;
    float3 albedo = albedoTex.Sample(gbufferSampler, uv).rgb;
    float3 N = octDecode(normalTex.Sample(gbufferSampler, uv).xy);
    // .w = objectIndex（deferred_geometry 写的对象身份）：本 pass 是固定全屏 pass，没有别的
    // 对象身份来源；per-object 材质扩展表（binding 54）靠它索引。天空像素 .w = 0 且下面
    // 天空分支早退，不会用它。
    float4 posSample = positionTex.Sample(gbufferSampler, uv);
    float3 P = posSample.xyz;
    float4 mr = metalRoughTex.Sample(gbufferSampler, uv);
    float metallic = clamp(mr.r, 0.0, 1.0);
    float roughness = clamp(mr.g, 0.04, 1.0);
    // Phase 8 批次 F：材质类别 = emissive.a 通道（deferred_geometry 写入，clear 0 = 标准
    // PBR）。1=植被 / 2=光源 → 强制电介质（已删除的 forward model_vegetation/model_light 均 metallic=0）。
    // 类别 0 恒不取分支 → 标准像素算式逐位不动（D1 基线保持）。
    float4 emis = emissiveTex.Sample(gbufferSampler, uv);
    // 材质类别收敛刀 A′：G-buffer emissive.a 存的是类别 tag（0/1/2/3，由 deferred_geometry
    // 从 od.materialClass 写入），转成具名 enum，判据全走谓词，不再有 >0.5/<1.5 开区间魔数。
    // +0.5 round：tag 写的是精确整数（RGBA16F 无精度损失），截断回整数索引。
    const MaterialClass mc = MaterialClass(uint(emis.a + 0.5));
    // class 3（2026-10-18）：unlit = baseColor 原样出像素（glTF KHR_materials_unlit），
    // 对齐已删除的 forward model.frag（历史对偶）：无光照、无自发光相加、无阴影。此前 deferred 没有 unlit 路
    //（deferred_styles 缺该风格 → 静默回落 deferred_geometry 被当 PBR 打光 = D1 破口，
    // 探针重立时由 aa-coverage 电平自检抓出，git:docs/archive/图变体收敛_plan.md）。早退在 env 采样前
    // 安全：SampleLevel 显式 LOD 不取偏导（上方 ② 的"现行理由"），sky 分支本就同款早退。
    if (mc.isUnlit())
        return float4(albedo, 1.0);
    if (mc.forcesDielectric())
        metallic = 0.0;

    SceneLight shared = readSceneLight();     // 共享项：eyePos@12、ambient@36
    float3 V = normalize(shared.eyePos - P);
    EnvParams env = readEnvParams();            // @48 intensity / @52 mipRange（读取面在 pbr）

    // ② skybox 背景合成：天空像素 = G-buffer position 清 0（无几何，dot(P,P)=0）。
    // 重建世界射线（与已删除的 forward skybox.frag 同式：near/far 两点差，免 resolution）采 env。
    // uv→ndc：light.mesh 写 uv=(ndc.x*0.5+0.5, 0.5-ndc.y*0.5)（framebuffer Y 翻转）→ 反解。
    // env 采样必须在 sky/几何分支**之前**（全 quad 活跃）。**这条约束的历史前提与现行理由**：
    // ① 历史（2026-09-13）：本行当时是隐式 `Sample()`，隐式 LOD 放进分支会让天空/几何混
    //    quad 的几何 lane 提前 return = partial quad 偏导未定义 → 边界天空像素 mip 漂移
    //   （对拍石锤 + red-probe 证实差异像素全走 sky 分支）。
    // ② 现行（2026-10-05）：本行已改 `SampleLevel(…, 0.0)`，**显式 LOD 不取偏导**，①的
    //    机制在结构上不存在了。位置仍留在分支前，只剩"两路共用一条语句、少一份重复"的理由。
    // ⚠ **改写自一条曾被当成普适结论的旧断言**（原文：「SampleLevel(0) 全局变差证实
    //    forward 隐式 LOD ≠ 固定 mip」）。那条对拍的**前提**是「deferred 隐式 LOD、forward
    //    固定 mip」两路**不对称**——彼时 env sampler 槽号与 AO point sampler 相撞
    //   （`getReservedSlots()+1` 双写，AO 的 maxLod=0 后写覆盖），deferred 的隐式 `Sample()`
    //    实际被钳在 mip0，于是"改成 SampleLevel(0)"改变的是**唯一那一路的对称性**，
    //    测到的"变差"是**打破不对称**的结果，不是"隐式 LOD 等价于某个固定 mip"的证据。
    //    槽号相撞 2026-10-05 修好后，两路都拿到真 mip 链，隐式 LOD 会按方向向量偏导
    //    选到非零 mip ⟹ 天穹糊 49%（全图梯度 5.939 → 3.024）。**结论：天穹必须显式 mip0，
    //    且当时两路同时改才对称**（forward skybox.frag 同步；该文件已随刀②.2 删除，
    //    这条约束今天只剩 light.frag 一处）。判据史 = D1 两路对等。
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 far  = skyClipToWorld(float4(ndc, 1.0, 1.0));
    float4 near = skyClipToWorld(float4(ndc, 0.0, 1.0));
    float3 dir  = normalize(far.xyz / far.w - near.xyz / near.w);
    // 天穹 = **锐利**环境辐射。env 立方图 mip 1..L−1 是 GGX 预滤波（按 roughness 糊，
    // env_prefilter.comp.slang:25「level 0 = sharp 源不生成，1..L−1 生成」），**不是**
    // 分辨率金字塔 ⟹ 任何隐式 LOD 拿到的都是"按粗糙度糊"的结果，天穹必显式取 mip0。
    float3 envSky = envMapL.SampleLevel(envSamplerL, dir, 0.0).rgb;
    if (dot(P, P) < 1e-10)
    {
        // 天穹在场 = env 资产已卷积（mipRange>0）**且 env 总闸开**（intensity>0）。
        // ⚠ 2026-10-18 加读 intensity（探针重立定案）：本分支此前只门控 mipRange ⟹
        // 「intensity=0 关环境」在 deferred 上**永远不归零**天穹（forward 由 skybox 标志
        // 关天穹，该标志是 forward draw 侧 knob，随 forward 一起删）——imgqa 合成 profile
        // 的 temporal 抑制比 / aa-coverage 电平被逐相位变化的天穹污染实测抓出。
        // 语义定案：intensity **不乘**天穹亮度（它是 env 总闸 + IBL 标定系数，不是显示增益），
        // 但 =0 时天穹与 IBL 一起关（本引擎里没人要「IBL 全关只剩天穹」的组合；
        // 反向论证 = 本行改动前 deferred 连「env 全关」都表达不了）。
        if (env.mipRange > 0.0 && env.intensity > 0.0)
            return float4(envSky, 1.0);
        return float4(0.0, 0.0, 0.0, 1.0);  // 无环境 = 黑天（旧行为：清 0 G-buffer 光照亦黑）
    }

    // 几何像素 ambient 项（Phase 8 批次 ④a 完整版 IBL）：算式本体在 pbr.shadeAmbient
    //（2026-10-18 刀0 抽出，与透明 frag 同源；逐式理由——Lambert 1/π、植被 env 镜面归零、
    //  mipRange=0 回落常 ambient——写在该函数注释里）
    // P2a：per-object 材质扩展（clearcoat/sheen/法线约定）。天空已在上面早退，这里才读表。
    const ObjectMaterialExt ext
        = readObjectMaterialExt(uint(posSample.w + 0.5));
    // W-A3b：材质光瓣 = 单点派生（canonical 由 G-buffer 事实 + ext 组成，水膜恒零：
    // per-asset wet_film 已在 deferred_geometry 写 G-buffer 时施加一次，V13）。
    const SurfaceModel model = surfaceModelFromTag(ext.surfaceModel);
    const MaterialLobes lobes = deriveObjectLobes(
        canonicalFromExt(albedo, metallic, roughness, emis.rgb, ext), ext);
    // AO 施加点：单生产者槽（ray/gtao 二选一，旧 `ao.mode` 双通道选路已删），只乘 **GI 间接漫反射**
    //（下面各 GI 项）。IBL 只剩镜面，`shadeAmbient` 不再有漫反射项、也不收 AO。
    // ⚠ 必须走 `lerp(1, ao, ao.strength)` 这同一条式（与 taa.frag / ao_apply.frag /
    //   tonemap.frag 逐字同口径）：AO pass 只在 strength=0 时写死 1.0，**strength 的 lerp
    //   不在贴图里**——直接用 `ao` 原字节 = 无论配置写 0.1 还是 1.0 都按满强度施加。
    // 采样器 = `gbufferSampler`（binding 8 与旧 `rtgiGridSampler` binding 45 在装配层映射到
    // **同一个**共享 LINEAR sampler，见 addLightEntry 的 samplerHeapOffset；AO 图是 1:1
    // 像素中心采样，逐位不变）。这样 `rtgiGridSampler` 只住 `rtgi_volume_field.slang`，
    // 不靠 `rtgi.slang` 的传递 import 暴露给兄弟单元。
    const float aoOnGi = lerp(1.0,
        aoTexLight.SampleLevel(gbufferSampler, uv, 0.0).r, readAoStrength());
    // 🔴 债-172 裁决（docs/rtgi_gt_参考路径追踪.md §3.1 第二行）：烘焙的 miss **回落到天空**
    // （均匀多面体表），GI 项 = 面项 + **带遮挡的天空**。天空已经在 GI 里 ⟹ 全局 IBL 漫反射
    // 整项移除（否则双计）——`shadeAmbient` 现在只算环境镜面。
    const bool giConsumed = rtgiGridReady();
    float3 color = shadeAmbientResolved(P, N, V, lobes, model, env, envMapL, envSamplerL);
    // RTGI 静态烘焙的间接漫反射（单次弹射、**只含命中面**）：E_GI / π · albedo（Lambert，
    // 与 shadeAmbient 镜面项不同项、不重叠）。🔴 AO 乘在 GI 项上（`aoOnGi`）：AO 只剩 RTAO 一条
    // 通道，它近似的是「间接光被近场遮挡」（债-184 的修法本体，口径 →
    // docs/rtgi_gt_参考路径追踪.md §3.2）。
    // 门关（grid.x=0）⟹ rtgiDiffuse 恰为 +0（IEEE 精确），交付图逐位不变的红线靠它。
    // 算式本体在 rtgi.slang（transparent.frag 同吃那一份，无第二份实现）。
    // 🔴 debug-only 门 `rtgi.direct_gt`（readRtgiDirectGt）：开 = GI 项改采 binding 47 的
    // 屏幕空间逐像素**直接**辐照度（`/gt-direct` 产出，同一 1/π · diffuseBase 口径），
    // 供 2AFC「真 GT 渲染」。**门开但纹理还没被 /gt-direct 更新 ⟹ 本项 = 0/旧值（图像明显
    // 异常）——这是工具时序的责任**（先 /readback + /gt-direct 再截图）；🔴 刻意不回落 SH9：
    // 回落 = 2AFC 两臂混源。像素坐标 = SV_Position.xy（framebuffer 像素，与 G-buffer/readback
    // 的行主序 top-down 一致；`/gt-direct` 的输入正是同序 readback，两侧逐像素对齐靠它）。
    // SSGI 接管门（scene data `finalParams.z`，图事实）：> 0.5 ⟹ SSGI 是唯一 GI 漫反射生产者
    // ⟹ light.frag 只出直接光 + IBL 镜面 + 自发光，**不叠加** RTGI 漫反射三分支与
    // `rtgiEmissiveDiffuse`（零双计；SSGI apply 在 light 后合入同一张 scene_hdr）。
    if (readRtgiSsgiConsume() < 0.5) {
        if (giConsumed && readRtgiDirectGt() > 0.5) {
            const int2 px = int2(input.position.xy);
            const float3 E = directGtTex.Load(int3(px, 0)).rgb;
            color += lambertOutgoing(E, lobes.diffuseBase);
        } else if (readRtgiFinalBrdf() > 0.5) {
            // 🔴 **ReSTIR 出射口径分支**（门 scene data `finalParams.x`，读取面 `readRtgiFinalBrdf`）：
            // `rtgi_diffuse_full` 里装的是 `restir_resolve` 算好的**出射 radiance**
            // （`BRDF·radiance·weightSum·visibility`，diffuse + specular 已合并），
            // 所以这里**直接加**，不走 `rtgiDiffuse` —— 那条会再乘一次 π 与 albedo/π，
            // 净效果 = 双乘 albedo（金属面直接变黑，暗墙亮墙差一个与材质成比例的量），
            // 而画面照动、VVL 静默、编译照过。两条分支由那道门**互斥**选择，不可叠加。
            // AO 口径与下面那条 else **逐字相同**（`× aoOnGi`，rtao 档才乘）：出射 radiance 是
            // 间接光，SSAO/RTAO 该不该乘与它是哪个口径无关。
            // 探针 / 对照臂 trace 两条路都在 else 那一支，本刀一字未动。
            color += rtgiRealtimeRadiance(input.position.xy) * aoOnGi;
        } else {
            // 屏幕像素坐标 = `input.position.xy`（SV_Position，与上面 direct-GT 分支同一个来源）：
            // 实时 GI 门开时它要按它把半分辨率 `rtgi_signal` 折回全分辨率（`rtgiIrradiance` 的
            // 实时分支）。门关路径不读这个参数 ⟹ 算式逐位不变。
            color += rtgiDiffuse(P, N, lobes.diffuseBase, input.position.xy) * aoOnGi;
        }
        // 自发光烘焙探针场（独立于主 GI/ReSTIR；门关 = 不采样、逐位不变）。
        if (rtgiEmissiveBakeReady())
            color += rtgiEmissiveDiffuse(P, N, lobes.diffuseBase) * aoOnGi;
    }

    // Phase 11 批 11.2：阴影因子。当年**与 forward 三个光照风格同体**（同一份 shadow.slang，
    // forward 已随刀②.2 删除）——11.0c 的教训：两路只要有一路没接就是“只有一路有”的破口。
    // 只乘直接光（环境光 IBL 无方向 → 不乘；自发光不乘）。
    // 批 11.3-1e：× IZB 近场硬阴影（cascade-0 mask；门/flag 关 = ×1.0 逐位旁路）。
    // 债-178：× 接触阴影（独立 contact_shadow pass 的 R8 可见度；门关 = 白纹理恒 1.0 = 逐位旁路）。
    // 🔴 乘在**阴影因子**上而不是新起一项 = 它天然只作用于直接光（本变量唯一的消费者是
    // `shadeLights` 的 shadowFactor 形参），不需要动 `shadeLights` / `pbr.slang` 的累加次序。
    // 采样用 `gbufferSampler` 同源的共享 LINEAR sampler（binding 18 与 binding 8 是**同一枚**
    // sampler 的堆槽，见 addLightEntry）；接触阴影图与成片 1:1 同网格，`SampleLevel(…, 0.0)`
    // 显式 mip0 = 逐像素中心取值，不引入邻域混合（那会把桩底那条窄带糊开）。
    const float contactVis = contactShadowTex.SampleLevel(contactShadowSampler, uv, 0.0).r;
#ifdef IZB_CONSUME
    const float shadowFactor = izbShadowFactor(P, N, uv) * contactVis;
#else
    const float shadowFactor = sampleShadow1Tap(P, N) * contactVis;
#endif
    // 直接光多灯循环（Phase 8 ③）——算式本体在 pbr.shadeLights（刀0 抽出）。🔴 color 作**初值
    // 累加**进去（不是「返回直接光再相加」）：浮点结合律不成立，抽出前后必须逐次同序。
    // 点光可见度走 P2-I I1 的按灯数伸缩 storage buffer（binding 63 + 像素坐标寻址）。
    // `di.restir` 下 `skipPointLights=true`：前向灯数组仍是全量灯（定向太阳 + 点光），
    // 点光由下面 DI 直出负责 ⟹ 前向循环必须跳过点光（不透明像素逐位不变、零双计）。
    // 不透明专用 Top-2 点光屏幕空间近场接触阴影（`di.raster`；`!diTileListActive()` 早退空槽）。
    const PointContactShadowSlot contactSlot
        = computeTop2PointContactShadows(uint2(input.position.xy), P, N);
    color = shadeLights(pointVisibilityBuffer, uint2(input.position.xy), true,
        /*skipPointLights=*/readRtgiDiConsume() > 0.5, color, N, V, P,
        lobes, model, shadowFactor, shared, contactSlot);
    // ── ReSTIR DI 的点光源直出（门 = scene data finalParams.y，CPU 真值 = 图事实
    // `rtgiDiDecorated`）────────────────────────────────────────────────────────────
    // `rtgi_di_out` 里是 **出射 radiance**：`BRDF·cos·L·visibility·weightSum`（diffuse+specular
    // 已合并）⟹ 这里**直接加**，不再乘 albedo/π 或 cos（再乘 = 双乘，暗一个材质因子）。
    // DI 只采点光；方向光仍走上面的 `shadeLights` ⟹ 两条路结构上不双计（前向数组含全部灯，
    // `skipPointLights` 门跳过前向点光）。门关 = 不读（binding 57 指向 1×1 占位）。
    if (readRtgiDiConsume() > 0.5)
        color += rtgiDiOut.Load(int3(input.position.xy, 0)).rgb;
    // Phase 8 剩余批次 B：自发光相加（deferred_geometry SV_Target4 写入的第 5 G-buffer 通道，
    // 与已删除的 forward model_pbr_ibl 的 od.emissive.rgb × emissiveTexture 相加项同源；天空分支已提前返回）
    // 2026-10-18 裁决：光源类净电平保持 0.25（观感取舍，影响面小；删掉要连 transparent 同改并重立锚）。
    // 单一来源 = material_class.slang::emissiveScale()（light.frag 与 transparent.frag 共用，不再各写一份）。
    color += emis.rgb * mc.emissiveScale();
    return float4(color, 1.0);
}
