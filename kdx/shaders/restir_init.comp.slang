// restir_init.comp.slang —— ReSTIR GI 第 1 段：**初始 reservoir**（K 条候选 → 流式累加 → 收尾归一化）。
//
// ## 这一段只回答一个问题
//
// **规格的 ReSTIR GI reservoir 数学接进本链之后，输出的 L 与现有 `rtgi_trace` 的 L 是不是
// 同一个量、同一个单位、同一个能量。**
// 第 1 段**没有时间复用、没有空间复用、没有 final visibility**——就是"初始候选直接最终着色"。
// 波纹不在本段的判据里（没有时域复用，噪声只会更高，那是预期的）；本段判的是**能量无偏**。
//
// ## 为什么先钉这个、再谈复用
//
// 上一版 spike（`stash@{0}`）一次上齐"天空-only reservoir + 时间复用 + 确定性选中"，读数出来
// 全图均匀压暗 9.5%，而**分不清是复用策略的问题还是单位/pdf/色度的问题**——因为那几个自由度
// 同时动了。本段把它们逐个隔离：先把"一个 reservoir 表示 K 个候选"这件事本身钉死，
// 第 2 段才谈合并。
//
// ## 数据产品：三张半分辨率 RGBA32F（通道契约 → `restir_gi.slang`，那里是唯一真相源）
//
//   img0 = ( position.xyz , weightSum )   img1 = ( normal.xyz , M )   img2 = ( radiance.xyz , age )
//
// 🔴 `radiance` 存的是**裸入射辐亮度 L**（不乘任何 pdf / 余弦因子）—— 规格 §2.1 的
// `radiance` 字段语义。而本 pass 的**输出产品是出射 radiance**（2026-11-11 起，规格 §3.4
// 的 final 口径）：
// `restir_resolve` 拿 `BRDF · (radiance·weightSum) · visibility` 写进 `rtgi_fixed`，
// 消费者**直接消费**，不再乘 albedo、不再乘 π。
// 完整推导（含"常数辐射 + 纯漫材质下它退化成 `L̂·albedo`、与旧消费者给的那一个数相同"）
// 逐字写在 `restir_gi.slang` 文件头（本文件不重述，重述就是第二个真相源）。
//
// ## 与 `rtgi_trace` 的四个共同点（A/B 可归因的前提）
//
//  ① **同一个方向序列**：`cosineHemiDir` 抽在 `rtgi_hemi.slang` 里两家共用。序号取
//     `frameIndex*K + k`（逐字同 trace 的 `frameIndex*kRaysPerPixel + r`）⟹ 第 f 帧用 R2 的第
//     Kf..Kf+K−1 个点，跨帧互补而不是同点重撒。⚠ 默认 K=4 而 trace 是 8 ⟹ 两条链取的是**同一条序列
//     的不同子集**（不是同一批点），这是采样率差异本身，不是"换了另一条序列"。
//  ② 同一枚 TLAS / 颜色表 / 两张天空表（`RtgiBake::traceSlots()` 借来的槽，不另建）；
//  ③ 同一个半分辨率对齐口径（线程 = 半 texel，读全分辨率取块左上 `tid*2`，uv 取那个纹素自己的中心）；
//  ④ 同一个天空判据 `kFarDepth = 0.9999`（与 trace/temporal/à-trous/upsample 必须同一个数）。
//
// ## 比 trace 多要的一件事：命中点的**世界法向**
//
// trace 只用 baseColor（它不需要法向），而 reservoir 要存次级表面法向（第 2 段按它算 target PDF）。
// 取法走 `rtgi_hit.slang::rtgiHitNormal`（共享实现，**不是**再抄一份——
// 那份的符号与 o2w 线性部分两个自由度错了都不报错，理由逐字在那个字模块文件头）。
//
// ## 确定性（判据的前提）
//
// 方向 = `cosineHemiDir(N, pixelIndex, frameIndex*K + k)`；reservoir 的"选中哪个候选"的随机数 =
// `u01(hashU(pixelIndex*K + k + 2))`，**同一路整数哈希**，不吃 GPU 随机数设备。
// ⟹ 同输入逐位同（跨驱动/跨机器同值：纯整数运算，浮点哈希会把确定性交给编译器的融合策略）。
// 🔴 这里的随机数**不能**省成确定性比较：`restir_gi.slang` 的 (★) 推论 ③ 依赖"选中概率 ∝ t"，
// 上一版就是把它改成"大者胜"才导致全图压暗。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整段号）
//
//   0 = TLAS（烘焙持有）              1 = `RtgiProbeGridColor` 颜色表
//   2 = `RtgiSkyCell` 天空细面表      3 = depth（全分辨率）
//   4 = gbuffer_normal（全分辨率 oct）5 = `RtgiSkyBaseFace` 天空基面表
//   6 = `RtgiProbeGridInstance` 实例几何表（命中法向用）
//   7 = RW img0                       8 = RW img1
//   9 = RW img2
//  10 = RW 元数据（方差亮度 + skyFlag）
//  11 = RW surface pos                12 = RW surface nrm
//  13 = gbuffer_albedo                14 = gbuffer_metalrough
//  15 = RW surface material —— `(albedo.rgb, 12+12 bit packed metallic/roughness)`，无效写 -1
//  22 = `scene.slang` 的 `sceneHeader`（worldFromDepth 吃它的 skyInvVP）
//  24 = `lights.slang` 的灯数组（命中面直接光；`rtgiHitRadiance` 场就绪与回落两路都读）
//  27 = `scene.slang` 的 `sceneIrradiance`（回落分支的未遮挡天空 SH9）
//  35 = `scene.slang` 的 `rtgiParams`（`sceneToRtSpace` 债-210 + 体场 uvw 的 origin/extent/grid）
//  36..44 = `rtgi_volume_field.slang` 的 9 枚 SH9 系数 3D 纹理（烘焙体场 F_k）
//  45 = `rtgi_volume_field.slang` 的 `rtgiGridSampler`（共享 LINEAR sampler heap 槽）
//
// 🔴 **13/14 是规格 target 的材质来源**（2026-11-11 这一刀加的）。为什么本 pass **必须**读材质
// 而不能只让 resolve 读：target 是**选择权重**，"哪个候选值得留下"这件事就发生在 init 把 K 个
// 候选合并成一条 reservoir 的那一步。材质只进 final（resolve）= 选择仍然只看亮度，这一刀白切。
// ⚠ 读的是**当前像素**的材质（本 pass 的接收面就是当前像素），而 temporal/spatial 的 target
//   也在**当前**接收面上算 —— 三条 pass 的"接收面材质"必须是同一个来源（G-buffer 同纹素、
//   同半→全口径），否则"本帧的 fresh target 与 temporal 重算的那个逐位相同"这条前提就断了。

import rtgi_probe_grid;  // RtgiProbeGridColor / RtgiSkyBaseFace / RtgiSkyCell / RtgiProbeGridInstance / skyCellOf / kSkyLocateMiss
import rtgi_hemi;        // cosineHemiDir / hashU / u01（与 rtgi_trace **同一份**方向序列）
import rtgi_hit;         // rtgiHitNormal（命中几何法向，共享实现）
import rtgi_hit_lighting; // rtgiHitRadiance（命中面直接光 + 环境；场就绪/回落共用，与网格烘焙同一份）
import rtgi_volume_field; // 烘焙体场 F_k（binding 36..45）：命中面环境的就绪路径
import lights;           // GpuLight 契约（binding 24 的载体；命中面着色读灯数组）
import restir_gi;        // RestirGiStream（Push / PushNormalized / Close）+ 存储契约 + BRDF/target
import rtgi_units;       // cosToSolidAnglePdf（π 的唯一出处；本文件不许出现 π 字面量）
import scene;            // worldFromDepth（binding 22 头区）+ octDecode（G-buffer 法向解码单一来源）
                         // + sceneToRtSpace / rtSpaceToScene（射线起点与命中点换空间，binding 35）
                         // + irradianceSH（binding 27：回落路径的命中面环境辐照度）
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）
import material_transport;  // A3c：SurfaceMaterial / MaterialCompatibility 传输契约
import material_surface; // A3c：G-buffer 事实 + ObjectMaterialExt → 统一派生 SurfaceMaterial
import wet_surface;      // A3c 收尾：命中面全局 WetTuning 调制（与 deferred/烘焙共享同一算式）
import rtgi_hit_material;  // 命中面 baseColor/ORM 纹理 → 统一 MaterialLobes 单点派生

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 9 个 4B 槽、零 padding。尺寸契约单一落点 = `kdx_reflect_compute_push` 的生成物
/// （理由逐字同 `restir_init.comp.slang` 那段：slang 没有 static_assert，手写 C++ assert
/// 量不到 shader）。
struct RestirInitPush
{
    uint  frameIndex;      // 帧号（样本序号的唯一时间输入——不读时钟，确定性前提）
    uint  halfW;           // 输出图宽（= dispatch 覆盖的像素数，越界守卫）
    uint  halfH;           // 输出图高
    uint  fullW;           // 渲染网格宽（半→全纹素换算与 uv 归一化）
    uint  fullH;           // 渲染网格高
    float tMax;            // 射线远界（装配层给 1000 米，与 rtgi_trace 同一个**占位值**，
                           //   待还的债逐字同那边：正确来源是场景包围半径）
    uint  skyBaseCount;    // 天空表基面数（CPU 传 20 = env_sh::kSkyTableBaseFaces）
    uint  skyCellsPerBase; // 每基面细面数（CPU 传 4^level = env_sh::kSkyTableCellsPerBase）
    uint  instanceCount;   // 实例数（= 颜色表长度 = 实例几何表长度，`rtgiHitNormal` 的越界护栏）
    uint  candidates;      // 每像素每帧的初始候选数 K（门 `rtgi.restir_candidates`，1..8；
                           //   合法域判点在 `RtgiRestirInit`，见下面那段）
};

[[vk::binding(0, 0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1, 0)]] StructuredBuffer<RtgiProbeGridColor> g_colors;
[[vk::binding(2, 0)]] StructuredBuffer<RtgiSkyCell> g_skyCells;
[[vk::binding(3, 0)]] Texture2D<float> g_depth;
[[vk::binding(4, 0)]] Texture2D<float2> g_normal;
[[vk::binding(5, 0)]] StructuredBuffer<RtgiSkyBaseFace> g_skyBase;
[[vk::binding(6, 0)]] StructuredBuffer<RtgiProbeGridInstance> g_instances;
[[vk::binding(7, 0)]] RWTexture2D<float4> g_outReservoir0;
[[vk::binding(8, 0)]] RWTexture2D<float4> g_outReservoir1;
[[vk::binding(9, 0)]] RWTexture2D<float4> g_outReservoir2;
// 第 4 张：候选集的**样本方差**（不是 reservoir 的字段 —— 它描述"这一批样本"而非"被选中那一个"，
// 理由与口径逐字在 `restir_gi.slang` 的「候选集的样本方差」段）。`.x` = 方差的亮度，`.yzw` 留 0。
[[vk::binding(10, 0)]] RWTexture2D<float4> g_outVariance;
// ── 第 5/6/7 张：本帧的 **primary 接收面**（position+视深 / normal+有效位 / 材质）────────
// 🔴 第 2.5 段的存在理由：temporal 要拿"上一帧那个屏幕位置是什么表面"与当前表面比，而此前
//   本仓没有上一帧 G-buffer，只能拿当前 G-buffer 在重投影像素处近似 ⟹ 静止场景下那两个 3D 点
//   是同一块表面的两个点 ⟹ 表面匹配永远通过（实测接受率 100%，切机位后也不拒）。
//   完整推导与读数 → `restir_temporal.comp.slang` 文件头与 `restir_gi.slang` 的
//   「primary 接收面的三张图」段（通道契约唯一真相源在后者）。
// ⚠ 这里的 normal 是 **primary 接收面**的法向，与 reservoir img1.xyz 里那个
//   **次级样本表面**的法向同名不同物 —— 三张图分开存就是为了不让人拿错。
// 写的是**本帧**的表面；帧末三条 `restir_commit_surface*` blit 把它提交成下一帧的历史。
[[vk::binding(11, 0)]] RWTexture2D<float4> g_outSurfacePos;
[[vk::binding(12, 0)]] RWTexture2D<float4> g_outSurfaceNrm;
// ── 规格 target 的两条材质输入（2026-11-11 这一刀加的）────────────────────────────────────
// 通道口径 = `deferred_geometry.frag.slang` 的 G-buffer 契约表：
//   albedo    = SV_Target0（RGBA8_SRGB，**线性值写入 + 硬件 sRGB 编码**，采样侧解回来）
//   metalrough= SV_Target3（RGBA8_UNORM，`.r = metallic`、`.g = roughness`，直存 unorm）
// 🔴 取纹素用 `Load(块左上纹素)` 而不是 `Sample(uv)`：本 pass 已经在按块左上取 depth/normal
//   （口径逐字同 trace），材质必须与**同一个纹素**配对。若材质走线性采样而 P/N 取左上纹素，
//   "接收面的材质"与"接收面的法向"就来自两个不同的面，掠射边界上会把邻居的材质接过来。
[[vk::binding(13, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(14, 0)]] Texture2D<float4> g_metalrough;
// 第 7 张接收面图：pass 内先把材质算成 `primary.material`，再用 `restirGiPackSurface2` 写它
// （打包契约 → `restir_gi.slang`，12+12 bit 的理由在那里）。write 在 material 之后 —— 本 pass
// 的材质本来就是给这张图准备的那一份，不另算。
[[vk::binding(15, 0)]] RWTexture2D<float4> g_outSurfaceMat;
// A3c：第 4 张接收面材质（specBase + 打包 model/behavior/transmission）；objectIndex 来自
// gbuffer_position.w（A3c 起新增读边），对象扩展表经 material_surface 的 binding 54 读取。
[[vk::binding(16, 0)]] Texture2D<float4> g_position;
[[vk::binding(17, 0)]] RWTexture2D<float4> g_outSurfaceMat2;
// A3c-4：命中面 baseColor 纹理 tint（纹理段连续数组 + 逐实例纹理下标；无纹理 = 白）。
[[vk::binding(18, 0)]] StructuredBuffer<RtgiProbeGridMask> g_masks;
[[vk::binding(19, 0)]] Texture2D<float4> g_textures[];

[[vk::push_constant]] RestirInitPush push;

// 天空判据与射线地板：`kFarDepth` 逐字同 trace/temporal/à-trous/upsample（0.9999）——
// 两个阈值不同 = 中间那条深度带一边写值一边清零。`kTraceTMin` 逐字同 trace（1mm 防自交地板）。
static const float kFarDepth = 0.9999;
// 🔴 尺度裁决 = **米**（0.001 = 1 mm，本意如此；归一前实际是 10 cm）。判定全文与「为什么不改成 sceneRadius 比例」
//    → `rtgi_probe.comp.slang::kProbeTMin` 那条（本族 10 枚 tMin 的权威位）。
static const float kTraceTMin = 0.1;   // 本族 tMin = 0.1 m（权威位 rtgi_probe.comp.slang::kProbeTMin）

// VkRayFlagsKHR 的 NONE 位（恒 0，同 trace/烘焙/探针那一条约定，权威位图在 rtgi_probe_impl）。
static const uint kTraceRayFlagsNone = 0u;

// ── 每像素每帧的**初始候选数 K** = `push.candidates`（门 `rtgi.restir_candidates`，默认 4）──
// 第 1.5 段起它**不再是编译期常量**。理由：第 2 段的公平对照是「K=8 无复用 vs K=4 有复用」，
// 而一个改不动的基线没法当对照 —— 立不成判据的数就不该钉死在代码里。
// ⚠ 副作用要说清：K 变成运行期值 ⟹ 循环不再被 slang 展开，**K=4 的毫秒数与它还是常量时
//   不可直接比较**（实测差异见任务报告）。所以本文件的 K=4/K=8 两条读数只在"同为动态循环"
//   这一前提下互相比。
// ⚠ K **不是**"省射线的数"，也不是与 trace 对齐的采样率（trace 是 `kRaysPerPixel = 8` 的
//   编译期常量）：(★) 对任意 K 成立 ⟹ K 只影响方差，不影响无偏性。取 4 是为了让"K 个候选
//   合并"真的被走到 K−1 次（K=1 时 Combine 只跑一次、选中判据恒真，等于没测合并路径）。
// 🔴 合法域 1..8 的权威判点在**唯一消费点** `RtgiRestirInit` 构造函数（非法 = 抛 = 拒启动）。
//   不在配置层校验的理由逐字同 `runtime_config_impl.cppm` 那条"配置层校验管不住真正的写入方"；
//   而这里**不写死上界**：shader 拿什么就跑什么，把 8 抄进 shader 就是第二个真相源。
// ⚠ 与 rtgi_trace 的 `kRaysPerPixel` **不是一枚常量，也不许合并**：合并就等于同时改两件事。

/// 命中点直接光的遮挡判据（ReSTIR init 次级命中用）：命中点参数是**渲染相对空间**
/// （与灯位置同空间），先经 `sceneToRtSpace` 换到 TLAS/射线空间；射线走与次级命中同一套
/// MASK 重打 + 透射穿透口径（不另造第二套可见性语义）。
struct RestirInitLightVisibility : IRtgiLightVisibility
{
    bool occluded(float3 hitRender, float3 dir, float tMax)
    {
        RayDesc rd;
        rd.Origin = sceneToRtSpace(hitRender);
        rd.Direction = dir;
        rd.TMin = kTraceTMin;
        rd.TMax = min(tMax, push.tMax);
        float tStart = rd.TMin;
        for (uint attempt = 0u; attempt < kRtgiMaskMaxAttempts + kRtgiTransmissionMaxHits; ++attempt)
        {
            if (tStart >= rd.TMax)
                return false;
            RayDesc rdTry = rd;
            rdTry.TMin = tStart;
            RayQuery<RAY_FLAG_NONE> q;
            q.TraceRayInline(g_tlas, kTraceRayFlagsNone, 0xFFu, rdTry);
            q.Proceed();
            if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
                return false;
            const uint idx = q.CommittedInstanceIndex();
            if (idx < push.instanceCount)
            {
                const RtgiProbeGridColor tc = g_colors[idx];
                if (materialIsTransmissive(tc.behaviorFlags, tc.transmission))
                {
                    tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
                    continue;
                }
                const RtgiProbeGridMask mask = g_masks[idx];
                if (mask.isMask != 0u && mask.textureId != 0xFFFFFFFFu)
                {
                    const float2 uv = rtgiHitUv(g_instances, push.instanceCount, idx,
                        q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics());
                    const uint texId = NonUniformResourceIndex(mask.textureId);
                    uint tw = 1u, th = 1u;
                    g_textures[texId].GetDimensions(tw, th);
                    const int2 pix = rtgiMaskTexel(uv, tw, th);
                    const float4 baseTexel = g_textures[texId].Load(int3(pix, 0));
                    if (!rtgiMaskAccept(mask, baseTexel.a))
                    {
                        tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
                        continue;
                    }
                }
            }
            return true;
        }
        return false;
    }

    float directionalTMax() { return push.tMax; }
};

/// 命中面着色策略（编译期泛型特化；`kdx_shader_specialize` 选 Full / None / NoneField）：
/// · Full = 完整 `rtgiHitRadiance<RestirInitLightVisibility>`（含逐灯直接光 + 遮挡射线，原版行为）；
/// · None = 场景灯数组已判定无有效非灯具灯（`RtgiTraceSlots::hitDirectLightsEmpty`）时，
///   编译期删掉整段灯循环与 `RestirInitLightVisibility` 的 RayQuery，降低寄存器/占用率压力；
/// · NoneField = None 之上再钉死「体现就绪且已并入自发光」（`RtgiTraceSlots` 同两条启动期事实），
///   编译期删掉 9 次独立自发光 3D 采样与未就绪 SH/灯回落支（行为闭式等价）。
interface IRestirInitDirectLights
{
    float3 hitRadiance(float3 diffuseBase, float3 hitN, float3 hitP,
        float3 fallbackDir, float3 fallbackColor, float3 ambient, float3 envIrradiance);
    /// 命中面总着色：动态体场/回落策略或编译期钉死的体场路径（由具体策略实现决定）。
    float3 shadeHit(float3 diffuseBase, float3 hitRender, float3 hitNrm,
        float3 fallbackDir, float3 fallbackColor, float3 ambient, float envIntensity);
}

struct RestirInitLightsFull : IRestirInitDirectLights
{
    float3 hitRadiance(float3 diffuseBase, float3 hitN, float3 hitP,
        float3 fallbackDir, float3 fallbackColor, float3 ambient, float3 envIrradiance)
    {
        RestirInitLightVisibility visibility;
        return rtgiHitRadiance<RestirInitLightVisibility>(diffuseBase, hitN, hitP,
            fallbackDir, fallbackColor, ambient, envIrradiance, visibility);
    }
    float3 shadeHit(float3 diffuseBase, float3 hitRender, float3 hitNrm,
        float3 fallbackDir, float3 fallbackColor, float3 ambient, float envIntensity)
    {
        const bool volumeFieldReady = rtgiVolumeFieldReady();
        const bool needSeparateEmissive = rtgiEmissiveFieldReady()
            && !(volumeFieldReady && rtgiVolumeIncludesEmissive());
        const float3 E_emissive = needSeparateEmissive
            ? rtgiEmissiveFieldIrradiance(hitRender, hitNrm) : float3(0.0, 0.0, 0.0);
        if (volumeFieldReady)
        {
            const float3 E_field = rtgiVolumeFieldIrradiance(hitRender, hitNrm) + E_emissive;
            return hitRadiance(diffuseBase, hitNrm, hitRender, fallbackDir, fallbackColor,
                ambient, E_field);
        }
        return hitRadiance(diffuseBase, hitNrm, hitRender, fallbackDir, fallbackColor, ambient,
            irradianceSH(hitNrm) * envIntensity + E_emissive);
    }
}

struct RestirInitLightsNone : IRestirInitDirectLights
{
    float3 hitRadiance(float3 diffuseBase, float3 hitN, float3 hitP,
        float3 fallbackDir, float3 fallbackColor, float3 ambient, float3 envIrradiance)
    {
        return rtgiHitRadianceNoDirectLights(diffuseBase, ambient, envIrradiance);
    }
    float3 shadeHit(float3 diffuseBase, float3 hitRender, float3 hitNrm,
        float3 fallbackDir, float3 fallbackColor, float3 ambient, float envIntensity)
    {
        // 与 Full 同一动态体场/回落分支，只把直接光策略换无灯闭式。
        const bool volumeFieldReady = rtgiVolumeFieldReady();
        const bool needSeparateEmissive = rtgiEmissiveFieldReady()
            && !(volumeFieldReady && rtgiVolumeIncludesEmissive());
        const float3 E_emissive = needSeparateEmissive
            ? rtgiEmissiveFieldIrradiance(hitRender, hitNrm) : float3(0.0, 0.0, 0.0);
        if (volumeFieldReady)
        {
            const float3 E_field = rtgiVolumeFieldIrradiance(hitRender, hitNrm) + E_emissive;
            return hitRadiance(diffuseBase, hitNrm, hitRender, fallbackDir, fallbackColor,
                ambient, E_field);
        }
        return hitRadiance(diffuseBase, hitNrm, hitRender, fallbackDir, fallbackColor, ambient,
            irradianceSH(hitNrm) * envIntensity + E_emissive);
    }
}

struct RestirInitLightsNoneField : IRestirInitDirectLights
{
    float3 hitRadiance(float3 diffuseBase, float3 hitN, float3 hitP,
        float3 fallbackDir, float3 fallbackColor, float3 ambient, float3 envIrradiance)
    {
        return rtgiHitRadianceNoDirectLights(diffuseBase, ambient, envIrradiance);
    }
    float3 shadeHit(float3 diffuseBase, float3 hitRender, float3 hitNrm,
        float3 fallbackDir, float3 fallbackColor, float3 ambient, float envIntensity)
    {
        // 启动期已判定体场就绪且已并入自发光：不采样独立自发光场、不带未就绪回落支。
        const float3 E_field = rtgiVolumeFieldIrradiance(hitRender, hitNrm);
        return hitRadiance(diffuseBase, hitNrm, hitRender, fallbackDir, fallbackColor, ambient,
            E_field);
    }
};

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgPassKind::compute workgroup 逐字一致（同链 8×8）
void main<LightsPolicy : IRestirInitDirectLights>(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏，VVL 未必抓到）。同 trace 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 gpix = rtgiSignalFullPix(int2(tid.xy));  // 信号格 → 渲染格：取块左上渲染纹素（倍数的唯一来源 = rtgi_signal_grid.slang）
    const float d = g_depth.Load(int3(gpix, 0));

    // 天空：没有接收面就没有"入射辐照度"这个量 ⟹ 写**空 reservoir（M = 0）**。
    // 🔴 三个通道都要写：本 pass 的输出被 `restir_resolve` 无条件读，未初始化 texel 会被
    // 当成一个"权重随机、M 随机"的 reservoir（`restirGiIsValid` 判的是 M != 0，而 M 恰好
    // 落在 img1.w 这个通道上——不写就是拿未初始化的 float 去 uint(round(...))）。
    // 与 trace/temporal 的天空分支同判据（那边写全零）。
    if (d >= kFarDepth)
    {
        const RestirGiReservoir empty = {};
        g_outReservoir0[tid.xy] = restirGiPackPoint(empty);
        g_outReservoir1[tid.xy] = restirGiPackFacing(empty);
        g_outReservoir2[tid.xy] = restirGiPackIncidence(empty);
        // 元数据图同样要写（全 0 = "这一像素没有估计量"）：`restir_resolve` 与
        // `restir_temporal` 都无条件读它，未初始化 texel 会解出一个随机方差（直接开 à-trous 的
        // σ_l）与一个随机的 skyFlag（后者会让天空像素被当成"一个有限距离的几何样本"复用）。
        g_outVariance[tid.xy] = restirGiPackMeta(float3(0.0, 0.0, 0.0), 0.0);
        // 表面同样要写（**天空 = 无表面**，三张的 .w 都归 0 / 哨兵）：temporal 无条件读历史的
        // 三张，未初始化 texel 会解出一个"位置是垃圾、视深是随机大数"的表面，而它正是
        // 「历史被一条不存在的表面对齐」的形态——不崩、不 NaN，只是接受率虚高。
        const RestirGiSurface noSurface = restirGiEmptySurface();
        g_outSurfacePos[tid.xy] = restirGiPackSurface0(noSurface);
        g_outSurfaceNrm[tid.xy] = restirGiPackSurface1(noSurface);
        g_outSurfaceMat[tid.xy] = restirGiPackSurface2(noSurface);
        g_outSurfaceMat2[tid.xy] = restirGiPackSurface3(noSurface);
        return;
    }

    // uv 取**所读 depth 纹素自己的中心**（不是半分辨率像素中心，理由 → trace 文件头对齐口径）。
    const float2 uv = (float2(gpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
    const float3 P = worldFromDepth(uv, d);
    // 接收面 P 本身住渲染空间（surface 历史与 sceneViewDepth 要用它）；只有与 RT 样本混算
    // 的方向/target 判据才吃 P_rt（债-210 空间契约 → restir_gi.slang 文件头）。
    const float3 P_rt = sceneToRtSpace(P);
    const float3 N = octDecode(g_normal.Load(int3(gpix, 0)).xy);

    // ── 本帧 primary 接收面（第 2.5 段）──
    // 🔴 这里的 P/N **就是**本文件后面 K 个候选共用的那个接收面（同一个 `worldFromDepth` 调用、
    //   同一个 `octDecode`），不是另算一份。这条同一性是判据：temporal 拿历史里的 position
    //   与当前帧这里算出的 position 比，静止机位下必须**逐位相同**（静态验证读数见任务报告）；
    //   若两处走了不同的 uv 或不同的深度纹素，静止机位就会持续判"不是同一个表面"，
    //   症状是历史接受率莫名偏低——那比全通过更难查。
    // 视深取 **view-space z（clip.w）**，不是深度缓冲值、也不是径向距离：规格 §2.3
    // 就是这个口径，且与 `prevViewProj * P` 的 `.w` 同测度
    // （理由 → restir_gi.slang::restirGiSameReceiverSurface / scene.slang::sceneViewDepth）。
    RestirGiSurface primary;
    primary.pos = P;
    primary.nrm = N;
    primary.viewDepth = sceneViewDepth(P);
    primary.valid = true;

    // ── 本像素的接收面材质与视线方向（规格 target 的两条新入参）──────────────────────────
    // 🔴 材质取**块左上那个全分辨率纹素**（与上面的 P/N 同一个纹素，理由见绑定 13/14 那条）。
    // V = 表面指向相机（`readSceneEyePos()` 与 `worldFromDepth` 同一个空间，逐字同
    // `light.frag` 的 `normalize(shared.eyePos - P)`）。GGX 的 `H = normalize(V + L)` 吃它。
    const uint objectIndex = uint(g_position.Load(int3(gpix, 0)).w + 0.5);
    const SurfaceMaterial surfaceMaterial = surfaceMaterialFromExt(
        g_albedo.Load(int3(gpix, 0)).rgb,
        g_metalrough.Load(int3(gpix, 0)),
        readSurfaceMaterialExt(objectIndex));
    const RestirGiMaterial material = restirGiMakeMaterial(surfaceMaterial);
    const float3 V = normalize(readSceneEyePos() - P);

    // ── 三张 surface 图在材质算完之后写（第 3 张的内容就是 `primary.material`）──────────────
    primary.material = material;
    g_outSurfacePos[tid.xy] = restirGiPackSurface0(primary);
    g_outSurfaceNrm[tid.xy] = restirGiPackSurface1(primary);
    g_outSurfaceMat[tid.xy] = restirGiPackSurface2(primary);
    g_outSurfaceMat2[tid.xy] = restirGiPackSurface3(primary);

    const uint pixelIndex = tid.y * push.halfW + tid.x;
    // 空累加器 = 零初始化（`est.pooled == 0` 即"还没有任何候选"，见 `RestirGiStream` 那条）。
    RestirGiStream stream = {};
    // 候选集的方差累加器。🔴 累的是**出射域**的样本：`BRDF·L`（接收面上的出射辐亮度），
    // 不是裸入射 L。m1（`rtgi_fixed`）是出射 radiance，方差必须同域，à-trous 的
    // `var = m2 − m1²` 才有意义；少了 BRDF 这一乘 ⟹ σ_l 系统性偏小 ⟹ 该混的没混掉。
    // 仍然**不折 pdf**：`f = L·pdf` 里的 pdf 逐候选不同，拿它算出来的是"加权和的散布"，
    // 不是辐亮度散布。resolve 再乘 `weightSum²` 把它搬到 `O` 的刻度；隔离读数与
    // nospatial W8/均值的代价见 `restir_resolve.comp.slang` 文件头「二阶矩」段。
    RestirGiVariance variance = restirGiVarBegin();
    // 被**选中**那个候选的目标 PDF。收尾（`Close`）的归一化分母要用它（不是当前候选的 t！）——
    // 写成"最后一个候选的 t"是这类代码最典型的错：它不崩、不 NaN，只是归一化常数错，
    // 症状 = 全图按一个随机比例偏亮/偏暗。
    float selectedTargetPdf = 0.0;
    // 🔴 与 `selectedTargetPdf` **同一条 if 里一起更新**的另一格 = 元数据图的 `.z`（skyFlag）。
    // 两者必须描述**同一个候选**（被选中的那一个）：分开更新的症状是"skyFlag 是最后一个候选的、
    // 选中样本的却是另一个"，而天空样本的方向要从存储法向还原，拿错法向 = 方向错 = 可见性
    // 判据与 target 一起错。B′ 起这里**不再有第三格 q̂**：q 不跨帧存（理由 → restir_gi.slang
    // 的元数据字段契约那条），resolve 用当前像素的 P/N 现算。
    float selectedSkyFlag = 0.0;
    // 命中面着色的场景光照输入：头区单灯（灯数组为空时的回落）+ 本像素环境强度。
    // 🔴 只读一次、循环内复用（每候选重读 = 同一帧两种来源的入口）。灯数组本身经
    // `lights.slang` 的 binding 24 读（与出厂前向同一份契约）。
    const SceneLight sharedLight = readSceneLight();
    const float envIntensity = readEnvIntensity();
    // ambient 只在无环境（mipRange==0）时加：环境在场时命中面的环境光已由 env cubemap /
    // 天空表记账，再加常值 ambient = 双计。传 0 = IEEE 精确旁路。
    const float3 ambientTerm
        = readEnvMipRange() > 0.0 ? float3(0.0, 0.0, 0.0) : sharedLight.ambient;
    // A3c 收尾：命中面全局 WetTuning 调制参数（scene data 已在逐帧写好；restir_init 本来就
    // import scene，读 readWetParams/readWetSpatial/readSsrGate/readSsrParams = 零新增 binding）。
    // 颜色/粗糙度/法线经 `wet_surface.slang::applyWetSurface` 同一算式调制（与 deferred_geometry
    // 的 G-buffer 调制同源）；门关（strength<=0）或干面 k<=0 时逐位 no-op。
    const float4 wetParams = readWetParams();    // (strength, dark, roughLo, roughHi)
    const float4 wetSpatial = readWetSpatial();  // (rippleAmp, puddleFreqRadii, -, -)
    const float4 wetGate = readSsrGate();
    WetSurfaceParams wetP;
    wetP.strength = wetParams.x;
    wetP.dark = wetParams.y;
    wetP.roughLo = wetParams.z;
    wetP.roughHi = wetParams.w;
    wetP.rippleAmp = wetSpatial.x;
    wetP.puddleFreqRadii = wetSpatial.y;
    wetP.ssrGateLo = wetGate.x;
    wetP.ssrGateHi = wetGate.y;
    wetP.sceneRadius = readSsrParams().x;

    for (uint k = 0u; k < push.candidates; ++k)
    {
        RayDesc rd;
        // 渲染相对点 → 冻结 TLAS 的 RT 空间（债-210）；方向量不加平移。
        rd.Origin = P_rt;   // 不自交地板靠 TMin，不靠沿法向抬原点（同 trace/烘焙）
        rd.Direction = cosineHemiDir(N, pixelIndex, push.frameIndex * push.candidates + k);
        rd.TMin = kTraceTMin;
        rd.TMax = push.tMax;

        // 采样密度。余弦加权采样 ⟹ 真立体角密度 `p = cosθ/π`（sr⁻¹），换算走具名函数
        // `rtgi_units::cosToSolidAnglePdf`（π 的唯一出处）。
        // 🔴 **必须**是真密度而不是无量纲的 `cosθ`：`weightSum = 1/p` 要带 sr，
        //   `restirGiJacobian`（立体角测度比）才乘得对。第 1 段没有复用，两种写法逐位同量级
        //   （任意全局常数在 Make→Combine→Finalize→Shade 上相消），所以这条**不会**被
        //   no-spatial 的任何读数抓到 —— 它只在 temporal/spatial 换接收面时生效。
        //   完整推导 → `restir_gi.slang` 文件头「为什么密度必须是真立体角密度」那条。
        // ⚠ 这里不许出现逐候选的重标定：相消的前提是"p 与 cosθ 只差一个**全局**常数"。
        const float pdf = cosToSolidAnglePdf(max(dot(N, rd.Direction), 0.0));

        // 本候选的次级表面三元组 (position, normal, radiance)。
        // 天空假点也住 RT 空间：拿渲染空间 P 起算会让 samplePos − receiver 混两个空间。
        float3 hitPos = rd.Origin + rd.Direction * push.tMax;
        float3 hitNrm = -rd.Direction;
        float3 L = float3(0.0, 0.0, 0.0);
        // 本候选是不是"命中几何"（不是天空）。🔴 只在这里定一次，下面 skyFlag 复用这个 bool
        // —— 两处各算一次就是两个判据，而"同一个表达式写两遍"本身就是漂移的入口。
        bool hitGeometry = false;
        RtgiProbeGridColor hitCol = {};
        float4 baseTexel = float4(1.0, 1.0, 1.0, 1.0);
        float4 ormTexel = float4(1.0, 1.0, 1.0, 1.0);
        // MASK alpha-test 拒绝后从 t+ε **重打**（与烘焙 `rtgi_probe_grid.comp.slang` 同口径，
        // 上界与 ε 走 `rtgi_probe_grid.slang` 的共享常量；超过上界按 miss/sky 处理）。
        float tStart = rd.TMin;
        for (uint attempt = 0u; attempt < kRtgiMaskMaxAttempts + kRtgiTransmissionMaxHits; ++attempt)
        {
            if (tStart >= rd.TMax)
                break;
            RayDesc rdTry = rd;
            rdTry.TMin = tStart;
            RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
            q.TraceRayInline(g_tlas, RAY_FLAG_FORCE_OPAQUE, 0xFFu, rdTry);
            q.Proceed();
            if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
                break;
            const uint idx = q.CommittedInstanceIndex();
            // 透射面（窗玻璃）：次级射线穿过，继续追玻璃后方（不按 Lambert 命中吸收）。
            if (idx < push.instanceCount)
            {
                const RtgiProbeGridColor tc = g_colors[idx];
                if (materialIsTransmissive(tc.behaviorFlags, tc.transmission))
                {
                    tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
                    continue;
                }
                // 复用这次已读的颜色表项（命中后不再重读 g_colors[hitIndex]）。
                hitCol = tc;
            }
            // baseColor（albedo 颜色 + MASK alpha）与 ORM 共用同一次 UV（不重复算命中 UV）。
            bool accept = true;
            float4 thisBase = float4(1.0, 1.0, 1.0, 1.0);
            float4 thisOrm = float4(1.0, 1.0, 1.0, 1.0);
            if (idx < push.instanceCount)
            {
                const RtgiProbeGridMask m = g_masks[idx];
                const bool hasBaseTex = m.textureId != 0xFFFFFFFFu;
                const bool hasOrm = m.ormTextureId != 0xFFFFFFFFu;
                if (hasBaseTex || hasOrm)
                {
                    const float2 hitUv = rtgiHitUv(g_instances, push.instanceCount, idx,
                        q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics());
                    if (hasBaseTex)
                    {
                        // 非 MASK 也要采：rgb 进命中面 albedo（factor × texel），alpha 只对
                        // MASK 做 alpha-test（rtgiMaskAccept 自身短路非 MASK）。
                        const uint texId = NonUniformResourceIndex(m.textureId);
                        uint tw = 1u, th = 1u;
                        g_textures[texId].GetDimensions(tw, th);
                        const int2 pix = rtgiMaskTexel(hitUv, tw, th);
                        thisBase = g_textures[texId].Load(int3(pix, 0));
                        accept = rtgiMaskAccept(m, thisBase.a);
                    }
                    // MASK alpha-test 拒绝的命中不采 ORM（延后到 accept 通过之后）。
                    if (accept && hasOrm)
                    {
                        const uint ormId = NonUniformResourceIndex(m.ormTextureId);
                        uint ow = 1u, oh = 1u;
                        g_textures[ormId].GetDimensions(ow, oh);
                        const int2 opix = rtgiMaskTexel(hitUv, ow, oh);
                        thisOrm = g_textures[ormId].Load(int3(opix, 0));
                    }
                }
            }
            if (!accept)
            {
                tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
                continue;
            }
            hitGeometry = true;
            hitPos = rd.Origin + rd.Direction * q.CommittedRayT();
            float3 triPos[3] = q.CommittedGetIntersectionTriangleVertexPositions();
            hitNrm = rtgiHitNormal(triPos[0], triPos[1], triPos[2], rd.Direction,
                q.CommittedObjectToWorld3x4());
            baseTexel = thisBase;
            ormTexel = thisOrm;
            break;
        }
        if (hitGeometry)
        {
            // 命中面的出射辐亮度 = 材质 albedo × 命中处的实际入射光（债-195 根因①的修法：
            // 不再把 baseColorFactor 当常数发射面）。算式与网格烘焙共用
            // `rtgi_hit_lighting.slang::rtgiHitRadiance`（一处修两处生效）。
            // 🔴 不越界的构造性论证逐字同 trace 那段（实例下标定域 = 颜色表长度 = 建 TLAS 的
            // 实例数）；`rtgiHitNormal` 里那枚 `instanceCount` 护栏是它自己的第二道，不是替代。
            // A3c：命中面出射用统一派生的静态 diffuseBase（不再把 baseColorFactor 当 Lambert albedo）；
            // 当前 SH9 体场传输只支持 Lambert，镜面/透射光瓣不在此路径假装支持。
            const SurfaceMaterial hitMat = rtgiHitSurfaceMaterial(hitCol, baseTexel.rgb, ormTexel);
            float3 diffuseBase = hitMat.diffuseBase;
            // 命中点回**渲染相对空间**：灯位置住那里（writeGpuLight 的 toRelative），而
            // hitPos 住 RT 空间（rd.Origin = P_rt）。法向是方向量，平移不变，不用换。
            const float3 hitRender = rtSpaceToScene(hitPos);
            // A3c 收尾：命中面全局湿面调制（同一 `applyWetSurface`；命中面静态材质表只有
            // roughness，用它作身份判据）。调制后的 diffuseBase / hitNrm 才进下面的
            // `rtgiVolumeFieldIrradiance` / `rtgiHitRadiance`（先调制，再采场/算光）。
            WetSurfaceInput hitWetIn;
            hitWetIn.albedo = diffuseBase;
            hitWetIn.roughness = hitMat.roughness;
            hitWetIn.normal = hitNrm;
            hitWetIn.worldMinusAnchorXZ = hitRender.xz + wetSpatial.zw;
            const WetSurfaceResult hitWet = applyWetSurface(wetP, hitWetIn);
            diffuseBase = hitWet.albedo;
            hitNrm = hitWet.normal;
            // 命中面总着色交给编译期策略（体场就绪/含自发光事实由策略决定是否折进编译期）：
            // · 动态路径（Full/None）：体场存入射辐亮度场（天空可见性+弹射间接光，不含命中点
            //   直接光）⟹ 把 E_field 当环境辐照度交给共享 rtgiHitRadiance，补直接光与自发光
            //   灯具辐照度并统一除 π；场未就绪回落旧路径（未遮挡全局 SH 环境 + 直接光 +
            //   ambient）。主体体场已并入自发光场时跳过 9 次 rtgiEmissiveGrid 3D 采样（SH9 线性）。
            // · 钉死路径（NoneField）：体场就绪且含自发光已由启动期事实保证，编译期删掉落
            //   回支与独立自发光采样，只剩 `rtgiHitRadianceNoDirectLights`。
            LightsPolicy directLights;
            L = directLights.shadeHit(diffuseBase, hitRender, hitNrm,
                sharedLight.direction, sharedLight.color, ambientTerm, envIntensity);
        }
        else
        {
            // miss = 天空。查表本体与烘焙/trace **共用 `rtgi_probe_grid.slang::skyCellOf`**
            // （不是第二份实现）；定位哨兵按 0 处理，理由逐字同 trace（烘焙侧已有硬失败保证覆盖）。
            const uint cell = skyCellOf(rd.Direction, push.skyBaseCount, push.skyCellsPerBase,
                g_skyBase, g_skyCells);
            if (cell != kSkyLocateMiss)
            {
                // 天空表建表时已乘一次 envIntensity（单一收敛点）；这里直接用，不得再乘。
                const RtgiSkyCell sc = g_skyCells[cell];
                L = float3(sc.meanR, sc.meanG, sc.meanB);
            }
        }

        // 方差统计**每个候选都算**（含 pdf≈0 的切向候选）：它衡量的是"这一像素收到的**出射**
        // 辐亮度有多散"，与某个候选有没有被选中无关。反过来，若只统计被选中的那个，方差就
        // 退化成 0（一个样本没有散布），à-trous 的 σ_l 又回到 eps —— 正是本刀要治的病。
        // 🔴 方向走 `restirGiSampleDir`（与 target 同一条口径：天空样本还原自存储法向，
        // 几何样本是 `normalize(hitPos − P_rt)`，两侧都在 RT 空间），不要自己另写一个 normalize。
        const float3 sampleDir = restirGiSampleDir(hitPos, hitNrm, !hitGeometry, P_rt);
        const float3 outgoingSample = restirGiBrdfTimesNoL(N, V, sampleDir, material) * L;
        restirGiVarAccum(variance, outgoingSample);

        // ── 收进这条候选 ──────────────────────────────────────────────────────────────
        // 🔴 存进 reservoir 的是**裸 L**（不乘 pdf），单位契约的落点；target 在**本像素这个
        // 接收面**上现算（`restirGiTargetPdf` = `lum(BRDF·L·cos)`，与 temporal/spatial
        // 同一个函数、同一个接收面材质，所以本帧的 fresh target 与 temporal 重算出来的那个
        // **逐位相同**）。
        // ⚠ 这里的 `pdf` 与 target 里的 `cos` 是**同一个量的两次计算**（前者吃射线方向、后者吃
        //   存储位置），两处都从同一个接收面法向来，差 float 舍入（相对 ~1e-7）。
        //   红线不是"必须是同一个变量"，而是"必须是同一个测度"—— 一边除 π 一边不除都会坏
        //   （推导 → restir_gi.slang 文件头）。
        const float targetPdf = restirGiTargetPdf(hitPos, L, hitNrm, !hitGeometry, P_rt, N, V,
            material);
        // 随机数走整数哈希的另一路（不吃 GPU 随机数设备 ⟹ 逐位确定）。偏移 +2 是因为
        // `cosineHemiDir` 已经占了 pixelIndex*2 与 pixelIndex*2+1 两路，不能撞同一个流。
        const float random = u01(hashU(pixelIndex * push.candidates + k + 2u));
        if (stream.Push(hitPos, hitNrm, L, pdf, targetPdf, random))
        {
            selectedTargetPdf = targetPdf;
            // 天空判据 = 本候选走的是 miss 分支（与 hitPos/hitNrm 同一个 if/else，不另立判据：
            // 拿 `hitNrm` 或 `hitPos` 的值去反推"像不像天空"是第二个真相源，且会被
            // "命中了恰好辐射为 0 的暗面"这种正常情况误判）。
            selectedSkyFlag = hitGeometry ? 0.0 : 1.0;
        }
    }

    // basic 归一化（不做 bias correction，第 1 段没有邻居可 bias）：分子取 1、分母 = t̂·候选数
    // （规格 §3.1 的 `weightSum = W / (t̂ · M)`；`Close` 的 basic 档，见 `restir_gi.slang`）。
    stream.Close(1.0, selectedTargetPdf * float(stream.acc.est.pooled));

    g_outReservoir0[tid.xy] = restirGiPackPoint(stream.acc);
    g_outReservoir1[tid.xy] = restirGiPackFacing(stream.acc);
    g_outReservoir2[tid.xy] = restirGiPackIncidence(stream.acc);
    g_outVariance[tid.xy] = restirGiPackMeta(restirGiVarFinish(variance), selectedSkyFlag);
}
