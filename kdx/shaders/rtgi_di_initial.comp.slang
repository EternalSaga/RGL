// rtgi_di_initial.comp.slang —— ReSTIR DI **Stage 4a**：initial sampling → finalized reservoir
// + 本帧表面历史。
//
// ## 本刀做什么 / 不做什么
//
// **做**：门 `rtgi.di` 开时，每个全分辨率像素对 DI 灯 buffer 的 16 个槽做一次 RIS（空槽
// `color` 亮度 = 0 自动跳过），对选中的灯追一根**样本有效性**射线，然后：
//
//   · 射线**被遮挡** ⟹ 该像素交一条**只有候选数**的 reservoir（`M = stream.held.M`，样本四格
//     与 `age` 全 0）——"这块面积本帧数过 16 条候选、只是选中的那条看不见"是一件事，
//     "一条候选都没数过"是另一件事（后者才写全零）。为什么必须保住 `M`：temporal 的
//     `historyLimit = 窗长 · cur.M` 与 bias correction 的 `t̂·cur.M` 都吃它，连 `M` 一起清零
//     会让这些像素的历史窗口每帧从 0 重建（规格 §4.1 / §4.2，2026-11-14 改的规定）；
//   · 射线**未被遮挡** ⟹ 把 RIS 结果**收尾归一化**（`DiReservoirStream::Close`）后存进 DI
//     reservoir 的两张 full-res RGBA32_UINT（`rtgi_di_res0/1`）。
//
// 另外写两张**本帧表面历史**（`rtgi_di_surf0/1`）——下一帧 temporal 的重投影遮挡校验原料。
//
// 本刀 `sampleU/V` 恒 0（面光是后续才用）、`age` 恒 0（样本年龄由 temporal 维护）。
//
// 🔴 reservoir **不存可见性**：这条初始射线只决定"这个样本要不要活"，结果不写进 reservoir
// ——final 每帧会对最终被选中的样本**无条件再追一根**（规格 §4.4）。参考实现的可见性复用
// （reservoir 里存三通道可见性 + 屏幕距离 + 可见性年龄）已删除，判决 = scope cut，规格 §9 第 31 行。
//
// **不做**（4c-3）：不做 pairwise MIS、不做 permutation sampling、不做 ray-traced 纠正。
// 最终着色由 `rtgi_di_final` 从 spatial 的 reservoir 重建（本文件**不算 O**）。
// 🔴 reservoir 附件是 **UINT 图**（`kRtgiDiReservoirFormat = rgba32_uint`）：位型经帧末 blit
// 提交要逐位保持，这是格式契约不是实测假设。
//
// ## 灯模型与 target（唯一来源 = Stage 1 契约）
//
//   · 点光：`radiance = color × pointLightAttenuation(...)`（普通灯线性衰减，自发光灯具走
//     物理平方反比 + 平滑窗；公式唯一实现 = `point_light_model.slang`，规格 §2.6 → §9 第 11 行）；
//   · 方向光：远处点 `P + toLight·1e7`，radiance = color；
//   · target：`lum(radiance ⊙ BRDF·cos)`（规格 §4.1 的 `TargetPdf`，
//     实现 = `rtgi_di_light.slang::diLightTargetPdf`）。
// 逐条纯函数住在 `rtgi_di_light.slang`，打包/归一化住在 `rtgi_di_reservoir.slang`，本文件只调用。
// 可见性射线住 `rtgi_di_visibility.slang::diTraceVisibilityRay`（与 final 同源，跳过灯具自身实例）。
//
// ## RIS 口径
//
// 灯选择概率 = 均匀 `1 / maxLights`（**空槽也计入**，保持齐全概率）。
// `risWeight = target / selectionPdf = target · maxLights`；累加、选中判据、收尾都走
// `rtgi_di_reservoir.slang::DiReservoirStream`（`CountCandidate` 记空槽那一条的候选数、
// `MergeRaw` 交样本与权重、`Close` 收尾）—— 于是这里的 RIS 与 temporal / spatial 的合并不可能
// 长成两套判据。
//
// `M` = **全部 maxLights 个候选**（含空槽；选择概率 1/maxLights 的分母），不是有效灯数。
// 天空 / 一条候选都没选中 → reservoir 两张图都写 `uint4(0,0,0,0)`（`M = 0` 即无效）。
// ⚠ **选中了但被遮挡**不走这一支：那一档保住 `M`、只清样本（见上面「做」那一段与末尾的射线
// 那一段），因为"数过候选"与"有可用样本"是两件事，而 temporal 只问前一件事。
// 无论哪一支，**表面历史都照写**（表面存在与否与灯是否被选中无关，temporal 的重投影校验要用它）。
//
// ## 表面历史通道（唯一声明点；读端 = `rtgi_di_temporal.comp.slang`）
//
//   surf0 = (P.xyz, valid ? 1 : 0)        P = `worldFromDepth(uv, d)`（与重投影同一个空间）
//   surf1 = (N.xyz, viewDepth)            viewDepth = `sceneViewDepth(P)`（view-space z = clip.w）
//
// 🔴 Stage 4c-1 改版（4a 是 `surf0=(viewDepth,0,0,0)` / `surf1=(N,valid)`）：bias correction
// 要在**上一帧那个面**上求 `temporalP`，而那个面需要世界位置（只有视深重建不出 P 之外的法向
// 与视线）。valid 因此挪到 `surf0.w`（读端只准看这一格）。
// 🔴 视深为什么存 view-space z：深度项要比的是**线性视深**（规格 §2.5：`surf1.w` 存
// `view-space z`，与 `prevViewProj * P` 的 `.w` 同测度），深度缓冲值是 NDC 非线性量，两帧
// 不能直接比；`sceneViewDepth(P)` 与 `prevViewProj * P` 的 `.w` 同测度（理由与 GI 链的
// `restirGiSameReceiverSurface` 同一条）。
//
// ## 确定性
//
// 随机数 = 整数哈希 `hashU(pixelIndex·23 + frameIndex·37 + i + 1013)`（与 GI 的 init/temporal/
// spatial 三条流乘数都不同，与 DI temporal 的乘数也不同）。不吃 GPU 随机数设备、不读时钟
// ⟹ 同输入逐位同。
//
// ## 绑定面（避让 `scene` 的 22 起 / `lights` 的 24）
//
//   0 = depth（全分辨率）              1 = gbuffer_normal（oct）
//   2 = gbuffer_albedo                 3 = gbuffer_metalrough
//   4 = TLAS                           5 = DI 灯 buffer（`StructuredBuffer<GpuLight>`, 运行期容量）
//   6 = RW `rtgi_di_res0`（**uint4**：asuint(weightSum), asuint(targetPdf), lightIndex, uvPacked）
//   7 = RW `rtgi_di_res1`（**uint4**：M, age, 0, 0）
//   8 = RW `rtgi_di_surf0`（P.xyz, valid）
//   9 = RW `rtgi_di_surf1`（N.xyz, viewDepth）
//   22 = sceneHeader（`import scene` 带出）
//   24 = lightArray（`import lights` 带出；本 pass **不读** —— 若 SPV 声明存活，节点体映射到
//        scene data 灯槽即可，绝不把它当 DI 灯源）

import scene;             // worldFromDepth / octDecode / readSceneEyePos / sceneViewDepth
import lights;            // GpuLight（DI buffer 的元素契约；24 号绑定本 pass 不读）
import point_light_model; // pointLightSkipInstance / pointLightAttenuation（零绑定）
import rtgi_di_light;     // DiLight / DiLightSample / diSample* / diLightTargetPdf
import rtgi_di_visibility; // diTraceVisibilityRay（DI 可见性射线唯一实现）
import rtgi_di_reservoir; // DiReservoir / pack / finalize（Stage 4a 的归一化提前点）
import rtgi_hemi;         // hashU / u01（确定性随机数）
import restir_gi;         // RestirGiMaterial / restirGiMakeMaterial / restirGiLuminance / Surface 打包
import material_transport;  // A3c：SurfaceMaterial / MaterialCompatibility 传输契约
import material_surface;  // A3c：G-buffer 事实 + ObjectMaterialExt → 统一派生 SurfaceMaterial

struct RtgiDiInitialPush
{
    uint fullW;      // 渲染网格宽（越界守卫 / uv）
    uint fullH;      // 渲染网格高
    uint frameIndex; // 帧号（随机数哈希的时间输入）
    uint maxLights;  // DI 灯槽数（= Resources::diLightCapacity，按场景灯数运行期给出；空槽 color=0 跳过）
};

[[vk::binding(0, 0)]] Texture2D<float> g_depth;
[[vk::binding(1, 0)]] Texture2D<float2> g_normal;
[[vk::binding(2, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(3, 0)]] Texture2D<float4> g_metalrough;
[[vk::binding(4, 0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(5, 0)]] StructuredBuffer<GpuLight> g_diLights;
[[vk::binding(6, 0)]] RWTexture2D<uint4> g_outRes0;
[[vk::binding(7, 0)]] RWTexture2D<uint4> g_outRes1;
[[vk::binding(8, 0)]] RWTexture2D<float4> g_outSurf0;
[[vk::binding(9, 0)]] RWTexture2D<float4> g_outSurf1;
// A3c：表面历史第 2 张材质切片（diffuseBase+roughness / specBase+meta）与 objectIndex 来源。
[[vk::binding(10, 0)]] Texture2D<float4> g_position;
[[vk::binding(11, 0)]] RWTexture2D<float4> g_outSurf2;
[[vk::binding(12, 0)]] RWTexture2D<float4> g_outSurf3;

[[vk::push_constant]] RtgiDiInitialPush push;

// 天空判据：逐字同 trace/temporal/atrous 的 kFarDepth（同链必须同一个数）。
static const float kFarDepth = 0.9999;
// 初始**样本有效性**射线的近端（与规格 §5.1 的 `brdfRayMinT = 1e-3` 同一量级；自交由 TMin 挡）。
static const float kDiRayTMin = 0.001;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.fullW || tid.y >= push.fullH)
        return;

    const int2 p = int2(tid.xy);
    const float d = g_depth.Load(int3(p, 0));
    if (d >= kFarDepth)
    {
        // 天空：reservoir 无效 + 表面历史无效（两者都要写——未初始化 texel 会被读成
        // "M 随机大数 / 表面视深随机"的假历史）。
        g_outRes0[p] = uint4(0u, 0u, 0u, 0u);
        g_outRes1[p] = uint4(0u, 0u, 0u, 0u);
        const RestirGiSurface noSurface = restirGiEmptySurface();
        g_outSurf0[p] = restirGiPackSurface0(noSurface);
        g_outSurf1[p] = restirGiPackSurface1(noSurface);
        g_outSurf2[p] = restirGiPackSurface2(noSurface);
        g_outSurf3[p] = restirGiPackSurface3(noSurface);
        return;
    }

    const float2 uv = (float2(p) + 0.5) / float2(float(push.fullW), float(push.fullH));
    const float3 P = worldFromDepth(uv, d);
    const float3 N = octDecode(g_normal.Load(int3(p, 0)));
    const float3 V = normalize(readSceneEyePos() - P);
    const uint objectIndex = uint(g_position.Load(int3(p, 0)).w + 0.5);
    const RestirGiMaterial material = restirGiMakeMaterial(surfaceMaterialFromExt(
        g_albedo.Load(int3(p, 0)).rgb,
        g_metalrough.Load(int3(p, 0)),
        readSurfaceMaterialExt(objectIndex)));

    // ── 本帧表面历史（A3c：与 GI 同四张布局：pos/viewDepth、normal/valid、diffuse+rough、spec+meta）──
    // 🔴 在灯采样之前写：reservoir 无效（无选中）时表面仍然存在，temporal 的重投影校验
    //    不能因为"这个像素没选中灯"就把表面历史当无效。
    const float viewDepth = sceneViewDepth(P);
    RestirGiSurface primarySurface;
    primarySurface.pos = P;
    primarySurface.nrm = N;
    primarySurface.material = material;
    primarySurface.viewDepth = viewDepth;
    primarySurface.valid = true;
    g_outSurf0[p] = restirGiPackSurface0(primarySurface);
    g_outSurf1[p] = restirGiPackSurface1(primarySurface);
    g_outSurf2[p] = restirGiPackSurface2(primarySurface);
    g_outSurf3[p] = restirGiPackSurface3(primarySurface);

    const uint pixelIndex = tid.y * push.fullW + tid.x;
    const float selectionPdf = 1.0 / float(max(push.maxLights, 1u));

    // RIS 累加走 reservoir 代数那同一个落点（`rtgi_di_reservoir.slang::DiReservoirStream`）：
    // 选中判据与候选数记账因此与 temporal / spatial 结构上同源，不在这儿再抄一份。
    // `selectedSample` / `selectedType` 只为**下面那根样本有效性射线**存在（射线的终点与 TMax
    // 要样本位置与灯类型）；reservoir 那一侧的身份与两条账全由累加器记，不在外面养副本 ——
    // 连"有没有选中"都不另存一个 bool：累加器只在选中时写 `targetPdf`，所以 `targetPdf > 0`
    // 就是"选过"，两处判据同源。
    DiReservoirStream stream = {};
    uint selectedType = kDiLightTypeDirectional;
    uint selectedSkipInstance = 0xFFFFFFFFu;
    DiLightSample selectedSample;
    selectedSample.position = float3(0.0, 0.0, 0.0);
    selectedSample.normal = float3(0.0, 0.0, 0.0);
    selectedSample.radiance = float3(0.0, 0.0, 0.0);
    selectedSample.solidAnglePdf = 1.0;

    for (uint i = 0u; i < push.maxLights; ++i)
    {
        // 🔴 候选数必须数**全部** maxLights 条（含空槽）：选择概率是 1/maxLights，空槽也占一格；
        //    只数有效灯会让 RIS 归一化按 16/validCount 偏亮（bistro 12 灯 + 4 个空槽 = 1.33×）。
        //    所以计数走在两条 `continue` 前面，且与"交样本"分家（规格 §9 第 10 行 = 本仓口径）。
        stream.CountCandidate();
        const GpuLight g = g_diLights[i];
        // 空槽（color = 0）跳过；选择概率仍然按 1/maxLights 均匀。
        if (restirGiLuminance(g.color.rgb) <= 0.0)
            continue;
        const uint type = uint(round(g.params.y));
        if (type != kDiLightTypeDirectional && type != kDiLightTypePoint)
            continue;

        const DiLight light = diLightFromGpuFields(g.position, g.direction, g.color, g.params);
        const DiLightSample sample = (type == kDiLightTypeDirectional)
            ? diSampleDirectionalLight(light, P)
            : diSamplePointLight(light, P);
        const float target = diLightTargetPdf(sample, P, N, V, material);
        // 本仓 Stage 1 只送 delta 灯（点光 / 方向光）：样本值就是灯辐亮度，不再乘立体角密度，
        // 所以 `MergeRaw` 里那个 `solidAnglePdf` 因子恒 1（规格 §2.4 的量纲那一节）。
        // 灯身份 = 循环下标；`age = 0u`（本帧新生成的样本没有跨帧血统）、`sampleUV = 0`
        // （delta 灯的采样参数在本 Stage 恒 0）。两者都由下面的零初始化给出，不重复赋。
        DiReservoir src = {};
        src.lightIndex = i;
        const float random = u01(hashU(pixelIndex * 23u + push.frameIndex * 37u + i + 1013u));
        if (stream.MergeRaw(src, random, target, selectionPdf, 1.0))
        {
            selectedType = type;
            selectedSkipInstance = pointLightSkipInstance(g.params);
            selectedSample = sample;
        }
    }

    // "到底有没有选中一条样本" = 累加器写没写过 `targetPdf`（它只在选中时被写），所以这里不再
    // 养一个平行的 `hasSelection`。`M == 0` 那一支留给 `maxLights = 0` 的退化输入。
    if (stream.held.targetPdf <= 0.0 || stream.held.M == 0.0)
    {
        g_outRes0[p] = uint4(0u, 0u, 0u, 0u);
        g_outRes1[p] = uint4(0u, 0u, 0u, 0u);
        return;
    }

    // ── 初始样本有效性射线（本 pass 唯一的一条）：点光到灯位置、方向光沿 toLight ──
    // 命中 = 选中样本被遮挡 ⟹ 交一条"只有候选数"的 reservoir（见下面那一支与文件头「做」那一段）；
    // 结果本身不存进 reservoir（不存可见性），被清掉的是**样本**、不是候选数。
    const float3 L = normalize(selectedSample.position - P);
    float rayTMax = kDiDistantLightDistance;
    if (selectedType == kDiLightTypePoint)
        rayTMax = max(length(selectedSample.position - P) - kDiRayTMin, 0.0);
    bool occluded = false;
    if (rayTMax > 0.0)
    {
        // 起点搬进 TLAS 空间（见 scene.slang::sceneToRtSpace 头注释）；方向平移不变。
        // 与 final 同源：自发光灯具点光跳过自身 ownerSlot（否则灯罩把首帧 ~80% 样本遮死）。
        occluded = diTraceVisibilityRay(g_tlas, sceneToRtSpace(P), L, kDiRayTMin, rayTMax,
            selectedSkipInstance) < 0.5;
    }
    if (occluded)
    {
        // 只交候选数：`stream.held.M` = 本轮数过的**全部**灯槽（含空槽，见上面 RIS 那段），
        // 样本四格与 `age` 全 0 ⟹ 读端的 `diReservoirIsValid` 仍然拒它（final 不会拿它着色、
        // spatial 不会把它当邻居搬），而 temporal 仍能从它身上读到 `M`。
        // 🔴 走 leaf 那一份编码，不手抄通道：`diReservoirEncode` 是这两张图唯一的通道表。
        const DiReservoirBits bits = diReservoirEncode(diReservoirCountOnly(stream.held.M));
        g_outRes0[p] = bits.sample;
        g_outRes1[p] = bits.evidence;
        return;
    }

    // ── 存 reservoir（Stage 4a：**先收尾再存**，final shading 直接乘 weightSum）──
    // 两条账与选中样本的身份（`lightIndex` / `targetPdf`）都在 `stream.held` 里，收尾只需一步；
    // `sampleUV` 恒 0（delta 灯）、`age` 恒 0（样本年龄从本帧开始，temporal 才推进）——两者都是
    // 零初始化给的，不重复赋（规格 §2.4 的 `age = 0` ⟺ 本帧新生成）。
    stream.Close();
    const DiReservoirBits bits = diReservoirEncode(stream.held);
    g_outRes0[p] = bits.sample;
    g_outRes1[p] = bits.evidence;
}