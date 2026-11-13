// restir_gi_algebra.comp.slang —— [测试专用] 真 `restir_gi.slang` / `rtgi_nrd_shape.slang`
// 的设备端代数与 NRD 形状契约探针
//
// ## 为什么需要它
//
// `tests/test_restir_gi.cppm` 测的是 **CPU 侧抄写的同一套代数**（Make/Combine/Finalize/Shade
// 四条公式），它**不会**因为 `rgl/shaders/restir_gi.slang` 改错而变红——那正是「测试在教引擎
// 怎么写」的反面。本文件把**引擎真模块** import 进来，在设备上跑一遍闭式输入，让 shader 侧
// 的四则运算（含 0 分母、pdf<=0、随机选中判据）也有机器判据。
//
// 🔴 这里 import 的是**源模块本身**（`rgl/shaders/restir_gi.slang`，经
// `compile_slang_imports` 的 `-I` 找到），不是测试侧副本。别把它改成镜像：镜像与真文件的
// 漂移会让本用例在真模块改坏时保持全绿（先例 → `test_izb_engine_contract.cppm` 文件头）。
//
// ## 输入/输出都走 R32_SFLOAT storage image（不是 buffer）
//
// 理由只有一条：测试夹具已经验证过 `makeImage` / `writeImage` / `readImage` 这条回读链路
// （`test_device_primitives` 的 golden），复用它就不会把「buffer 映射错」混进「代数错」。
// 每个 case 占输入 32 个 float、输出 16 个 float；宽 = caseCount×32 / ×16，高 = 1。
// 这张表的字段位置**只在本文件与 `test_restir_gi_algebra.cppm` 各出现一次**，两边必须同步；
// 它只是测试协议，不是引擎契约（所以没有生成物）。
//
// ## 输入槽位（每个 case 32 个 float）
//
//   [0] op                    0=Make 1=Combine 2=Finalize 3=FinalizeBiasCorrected
//                             4=Shade 5=Pack 6=Unpack 7=Empty
//                             8=NRD normal/roughness 9=NRD radiance/hitDist
//                             10=NRD motion 11=NRD confidence 12=NRD demod roundtrip
//                             13=Jacobian（+ Validate 成对）14=TargetPdf（**标准 BRDF 口径**）
//                             15=Boiling（沸腾过滤判据，见下面 op15 那条）
//                             16=ValidNeighbor（表面匹配：法向 + 线性视深相对差）
//                             17=BrdfTimesNoL（BRDF 单方向闭式，见下面 op17 那条）
//                             18=MaterialSimilar（规格 §2.8 的三条判据，见下面 op18 那条）
//                             19=SurfaceMaterial（surface2 的 12+12 bit 打包/解包往返，见 op19）
//                             20=DiLight（DI 灯采样纯函数契约：点光/方向光 + target PDF）
//                             21=DiReservoir（DI reservoir 代数：pack/unpack 往返 / combine /
//                                finalize；被测 = `rtgi_di_reservoir.slang` 真模块）
//   [1] random                Combine 的随机数
//   [2] targetPdf             Combine 的 incoming 目标 PDF
//   [3] selectedTargetPdf     Finalize(basic) 的被选中样本目标 PDF
//   [4] numerator             FinalizeBiasCorrected 的分子
//   [5] denominator           FinalizeBiasCorrected 的分母
//   [6..8]   A.position       [9..11]  A.normal       [12..14] A.radiance
//   [15]     A.pdf            [16]     A.weightSum    [17]     A.M          [18] A.age
//   [19..21] B.position       [22..24] B.normal       [25..27] B.radiance
//   [28]     B.pdf
//   [29..31] 保留（op14 复用为 albedo 的 y/z，见下面那张表；其余 op 恒 0）
//
// ## op13 / op14 / op17 复用哪些槽（名字按各自的语义读，不是 reservoir 字段）
//
//   op13（Jacobian）  A.position = **当前接收面**位置，A.normal = **样本**位置，
//                     A.radiance = **样本法向**，B.position = **旧接收面**位置。
//     输出 [0]=未钳制 J、[1]=Validate 的 bool（1=留 / 0=丢）、[2]=钳制后的 J、[3]=1.0（跑到了）。
//     🔴 本 op 存在的理由 = 本刀把退化分支从 `return 1` 改成 `return 0`，而 CPU 那份镜像
//        不会因为 `restir_gi.slang` 改错而红。这条 op 打的是**引擎真模块**。
//   op14（TargetPdf，**2026-11-11 起是标准 BRDF 口径**）
//     A.position = 样本位置，A.normal = 样本存储法向，A.radiance = 样本裸 L，
//     A.pdf = sky flag（>0.5），**A.weightSum = metallic**，**A.M = roughness**，
//     B.position = 接收面位置，B.normal = 接收面法向，B.radiance = 接收面视线方向 V，
//     **B.pdf = albedo.x**，**[29] = albedo.y**，**[30] = albedo.z**（复用"保留"三格里的两格；
//     C++ 侧对未用的 [31] 仍写 0，哨兵判据要求"每个输入槽都被写过"）。
//     输出 [0]=target、[1]=余弦（`restirGiSamplePdf`）、[2]=`luminance(brdfTimesNoL)`、
//          [3]=真密度 p（`cosToSolidAnglePdf`，见下面那条为什么还留着它）。
//     🔴 **口径变了，说清免得读成笔误**：旧 op14 的 target 是 `lum(L)·cos/π`（B′ 的替身），
//        现在是 `lum(L ⊙ brdfTimesNoL)`，**不再含采样密度**。那为什么 [3] 还要交回密度？
//        因为 `p = cos/π` 这条测度**仍然承重**（`restirGiMake` 的 `weightSum = 1/p`、
//        `restirGiJacobian` 的测度对账都靠它），而 [1] 与 [3] 摆在一起才是它的机器判据：
//        `cosToSolidAnglePdf` 退化成 `return cosTheta` ⟹ [1] == [3]，本条红（M14）。
//        三条一起交回（target / 余弦 / 密度）还同时钉住"target 里**没有**密度"：
//        有人顺手把 `· p` 加回去，[0] 会偏离独立算出的期望，而 [1]/[3] 不动。
//   op17（BrdfTimesNoL，**本刀新增**）
//     A.normal = N，B.normal = V，B.position = L（shader 内 normalize），
//     A.radiance = albedo，A.pdf = metallic，A.weightSum = roughness。
//     输出 [0..2] = `brdfTimesNoL` 的 rgb、[3] = NdotL、[4] = 1.0（跑到本分支）。
//     🔴 存在的理由 = 把 BRDF 从 target 里**单独摘出来**钉：op14 的 [0] 是 `lum(L⊙b)`，
//        b 写错与 L 的乘法写错在那里混成一个标量，分不开归因。op17 直接交回 float3 b 本体，
//        于是"NdotL 忘了乘""F0 没用 metallic 混""GGX 的 epsilon 丢了"三种错各有独立的红点。
//   op18（MaterialSimilar，**本刀新增**）
//     A 材质：A.radiance = albedo、A.pdf = metallic、A.weightSum = roughness；
//     B 材质：B.radiance = albedo、B.pdf = metallic、B.weightSum = roughness。
//     两侧都经 `restirGiMakeMaterial` 构造（钳 roughness 下限 0.03，与产品同一个构造点）。
//     输出（16 槽）：
//       [0] = `restirGiAreMaterialsSimilar(a, b)` 的 bool
//       [1] = roughness 子判据 bool（`restirGiCompareRelativeDifference`，阈值 0.5）
//       [2] = specularF0 子判据 bool（亮度差 ≤ 0.25）
//       [3] = albedo 子判据 bool（亮度差 ≤ 0.25）
//       [4] = `luminance(restirGiSpecularF0(a))`
//       [5] = `luminance(restirGiSpecularF0(b))`
//       [6] = `luminance(a.albedo)`
//       [7] = `luminance(b.albedo)`
//       [8] = 1.0（跑到本分支的哨兵）、[9..14] = 0、[15] = 1.0
//     🔴 存在的理由 = `restirGiAreMaterialsSimilar` 是 `restir_gi.slang` 的**真函数**，
//        CPU 那份镜像不会因为它改错而红。三个子判据分别交回 ⟹ "整体恒真/恒假" 与
//        "某一半写反了" 分得开；[4..7] 又钉住 `restirGiSpecularF0` 的
//        `lerp(0.04, albedo, metallic)` 真的被算出来（不是只回一个 bool）。
//        阈值在测试侧各写一份（下面是 `kTestMaterial*Threshold`）：它们是对拍协议的一部分，
//        与产品具名常量分开，产品阈值漂了会让 [0] 与 [1..3] 的合取不一致，从而红。
//   op19（SurfaceMaterial，**本刀新增**）
//     A.radiance = albedo、A.pdf = metallic、A.weightSum = roughness、A.M = valid（1/0）。
//     用 `restirGiMakeMaterial` 构造表面并把 `valid` 写进去，然后**真走三张图的**
//     `restirGiPackSurface0/1/2` → `restirGiUnpackSurface` 往返。
//     输出：[0..2] = unpack 后的 albedo、[3] = metallic、[4] = roughness、[5] = valid、
//           [6] = 1.0（跑到本分支）、[7..14] = 0、[15] = 1.0。
//     🔴 容差按 1/4095 量级（12-bit 量化是设计的一部分），C++ 侧用 per-case 容差，不拿
//        1e-5 卡死；无效表面 = packSurface2 的 `-1.0` 哨兵 ⟹ unpack 出 valid=0 + 零材质
//        （roughness 仍经 `restirGiMakeMaterial` 的下限 = 0.03）。
//   op20（DiLight，**本刀新增**）
//     DiLight（A）：A.position = light.position、A.normal = light.direction、
//                   A.radiance = light.radiance、A.pdf = range、A.weightSum = type
//                   （0 = directional / 1 = point）。
//     接收面（B）：B.position = P、B.normal = N、B.radiance = V；
//                  albedo = (B.pdf, [29], [30])、metallic = A.M、roughness = A.age。
//     输出：[0..2] = sample.position、[3..5] = sample.normal、[6..8] = sample.radiance、
//           [9] = sample.solidAnglePdf、[10] = diLightTargetPdf、[11] = 1.0（跑到本分支）、
//           [12..14] = 0、[15] = 1.0。
//     🔴 存在的理由 = `rtgi_di_light.slang` 是 Stage 1 的**纯函数契约**（点光线性衰减、
//        方向光远处点、target 必须过 BRDF）；CPU 镜像按本仓灯模型手写，不抄 shader。
//   op21（DiReservoir，Stage 4c-2：规格 §2.4 的**本仓**通道布局）
//     被测 = `rtgi_di_reservoir.slang` 的 encode/decode/combine/finalize/storeVisibility/
//     reuseVisibility（真模块）。子模式 = `[3]`；random = `[1]`；targetNew/piSum/maxDistance = `[2]`。
//     基准 reservoir（A 侧）：lightIndex = A.pdf、u/v = A.pos.xy、weightSum = A.weightSum、
//       M = A.M、targetPdf = A.nrm.x、vis = (A.nrm.y, A.nrm.z, A.rad.z)、
//       dist = (A.rad.x, A.rad.y)、age = A.age。
//     邻居 reservoir（B 侧）：lightIndex = B.pdf、u/v = B.pos.xy、M = B.pos.z、
//       weightSum = B.weightSum、targetPdf = B.nrm.x、vis = (B.nrm.y, B.nrm.z, B.rad.x)、
//       dist = (B.rad.y, B.rad.z)、age = B.reserved30。
//     store 子模式：待存可见性 = B.rad.xyz、discard 标志 = B.pdf > 0.5。
//     unpack 子模式（手工组装两张字）：A.pos = (uvLow, uvHigh, lightIndex)、
//       A.nrm = (weightSum, targetPdf, visRbits)、A.rad = (visGbits, visBbits, M)、
//       A.pdf = distX（int）、A.weightSum = distY（int）、A.M = age。
//       （旧协议的 validBit 槽没有了：有效性不是位，是解码后现算。）
//     输出：
//       pack     → [0]=lightIndex [1]=**灯下标字的 bit31（必须恒 0）** [2]=uvLow [3]=uvHigh
//                  [4]=weightSum [5]=targetPdf [6..8]=vis 3×8bit [9]=M（原值，不压位）
//                  [10]=dist.x（int16） [11]=dist.y [12]=age（原值） [13]=1
//                  [14]=diReservoirIsValid(base, 0xffff) 的 bool [15]=1
//       unpack   → [0]=lightIndex [1]=u [2]=v [3]=weightSum [4]=M [5]=targetPdf
//                  [6..8]=vis [9]=dist.x [10]=dist.y [11]=age [12]=1
//       combine  → [0]=lightIndex [1]=weightSum [2]=M [3]=targetPdf [4]=dist.x [5]=dist.y
//                  [6]=age [7..9]=vis [10]=selected [11]=1
//       store    → [0..2]=vis [3]=dist.x [4]=dist.y [5]=age [6]=weightSum [7]=lightIndex
//                  [8]=M [9]=1
//       reuse    → [0]=ok [1..3]=vis [4]=1
//       finalize / spatial-same / bias → [0]=weightSum [1]=M [2]=targetPdf [3]=1
//       permutation（8）→ [0]=mapped.x [1]=mapped.y [2]=1（pos = A.pos.xy、rnd = [1]）
//       boiling（9）   → [0]=shouldBoil [1]=weight [2]=average [3]=multiplier [4]=1
//       bias-same（10）→ [0]=naive.weightSum [1]=bc.weightSum [2]=同值标志 [3]=M [4]=1
//       MFactor（11）  → [0]=factor [1]=1
//       pairWeight（12）→ [0]=weight [1]=1（w0=[1] w1=[2] m0=[4] m1=A.pdf）
//       stream（13）   → [0..9]=合并后语义字段 [10]=selected [11]=canonicalWeight(必须 0) [12]=1
//       pairwiseSeq（14）→ [0..9]=两步后语义字段 [11]=canonicalWeight [12]=1
//         （canonical=A、neighbor=B；nn=[2] nc=[4] cn=[5] cc=[6] numSpatial=[7]）
//       [15] = 1.0（跑到本分支）

//
// ## 输出槽位（每个 case 16 个 float）
//
//   [0..3]   reservoir pack0 = (position.xyz, weightSum)
//   [4..7]   reservoir pack1 = (normal.xyz, M)
//   [8..11]  reservoir pack2 = (radiance.xyz, age)
//   [12..14] final shading = restirGiShade(r)
//   [15]     op1 = Combine 的 selected 标志（1/0）；其余 op = restirGiIsValid(r)
//
// op6（Unpack）是唯一例外：它的 [0..11] 是**手工展开**的 unpacked 字段，而不是 pack 回去：
//   [0..2]=position [3]=weightSum [4..6]=normal [7]=M [8..10]=radiance [11]=age
// 理由：如果 pack 与 unpack 在 `restir_gi.slang` 里被同一个通道交换同时改掉，pack→unpack→pack
// 的往返仍然会通过；只有让 C++ 侧按**语义字段**读回，才能让「位置读到法向」这种交换变红。

import restir_gi;
import rtgi_units;     // cosToSolidAnglePdf（op14 要独立拿密度，不能只拿 target）
import rtgi_nrd_shape;  // NRD 形状语义契约（纯函数；本文件是它的 GPU 探针）
import rtgi_di_light;   // DI 灯采样纯函数契约（Stage 1；op20 的**被测真模块**）
import rtgi_di_reservoir;  // DI reservoir 代数（Stage 4a；op21 的**被测真模块**）

[[vk::binding(0, 0)]] RWTexture2D<float> g_in;
[[vk::binding(1, 0)]] RWTexture2D<float> g_out;

static const uint kFloatsPerCase = 32u;
static const uint kOutFloats = 16u;

// 输入槽位（唯一声明点；C++ 侧按同一张表填充）
static const uint kOp = 0u;
static const uint kRandom = 1u;
static const uint kTargetPdf = 2u;
static const uint kSelectedTargetPdf = 3u;
static const uint kNumerator = 4u;
static const uint kDenominator = 5u;
static const uint kAPosition = 6u;
static const uint kANormal = 9u;
static const uint kARadiance = 12u;
static const uint kAPdf = 15u;
static const uint kAWeightSum = 16u;
static const uint kAM = 17u;
static const uint kAAge = 18u;
static const uint kBPosition = 19u;
static const uint kBNormal = 22u;
static const uint kBRadiance = 25u;
static const uint kBPdf = 28u;
static const uint kBWeightSum = 29u;  // op16 复用为 depthThreshold

// NRD 形状用例的 op（与 C++ 侧同名常量同步；输入槽位复用上面的 A/B 字段）
static const uint kOpNrdNormal = 8u;
static const uint kOpNrdRadiance = 9u;
static const uint kOpNrdMotion = 10u;
static const uint kOpNrdConfidence = 11u;
static const uint kOpNrdDemod = 12u;

// 测度口径用例的 op（与 C++ 侧同名常量同步；槽位复用见文件头那张表）
static const uint kOpJacobian = 13u;
// op14 = **标准 BRDF target**（2026-11-11 从 `lum(L)·cos/π` 换成 `lum(L ⊙ brdfTimesNoL)`）。
static const uint kOpTargetPdf = 14u;
// 沸腾过滤判据的 op（🔴 本 op 是 `restirGiShouldBoil` / `restirGiBoilingWeight` 这两条
// 纯函数的**唯一**"引擎真模块"判据 —— CPU 那份镜像不会因为 restir_gi.slang 改错而红）
static const uint kOpBoiling = 15u;
// 表面匹配判据（`restirGiIsValidNeighbor` + `restirGiCompareRelativeDifference`）的 op。
// 槽位：A.normal = 当前法向、B.normal = 另一法向、A.pdf = 当前视深、B.pdf = 另一视深、
//       A.weightSum = normalThreshold、B.weightSum = depthThreshold。
static const uint kOpValidNeighbor = 16u;
// BRDF 单方向闭式的 op（🔴 2026-11-11 新增：`restirGiBrdfTimesNoL` 的**唯一**设备端判据）。
// 槽位：A.normal = N、B.normal = V、B.position = L、A.radiance = albedo、
//       A.pdf = metallic、A.weightSum = roughness。
static const uint kOpBrdfTimesNoL = 17u;
// 材质相似（规格 §2.8 的三条判据）的 op。槽位：
// A.radiance = albedo、A.pdf = metallic、A.weightSum = roughness（B 同）。
static const uint kOpMaterialSimilar = 18u;
// surface2 的 12+12 bit 打包/解包往返（见文件头 op19 那条）。槽位：
// A.radiance = albedo、A.pdf = metallic、A.weightSum = roughness、A.M = valid。
static const uint kOpSurfaceMaterial = 19u;
// DI 灯采样纯函数（`rtgi_di_light.slang`；Stage 1）。槽位见文件头 op20。
static const uint kOpDiLight = 20u;
// DI reservoir 代数（`rtgi_di_reservoir.slang`；Stage 4a）。槽位见文件头 op21。
static const uint kOpDiReservoir = 21u;
// op21 的子模式（选择子 = [3] selectedTargetPdf 槽；Stage 4c-2 起编号重排）。
static const uint kDiResPack = 0u;             // 打包位布局（输出各分量的整数）
static const uint kDiResUnpack = 1u;           // 手工组装 packed 分量 → unpack（语义字段）
static const uint kDiResCombine = 2u;          // combine 选中/不选中（含可见性三件套拷贝）
static const uint kDiResFinalize = 3u;         // 朴素 finalize
static const uint kDiResSpatialSame = 4u;      // 同一 finalized reservoir 合并两次（spatial 自证）
static const uint kDiResStoreVisibility = 5u;  // storeVisibility（量化/清零/discard）
static const uint kDiResReuseVisibility = 6u;  // reuse 条件边界
static const uint kDiResBiasCorrected = 7u;    // bias-corrected finalize
static const uint kDiResPermutation = 8u;      // permutation sampling（4×4 块内双射）
static const uint kDiResBoiling = 9u;          // 沸腾判据（阈值/false 负例）
static const uint kDiResBiasSame = 10u;        // bias-corrected 同值自证（pi=t, piSum=t·M）
static const uint kDiResMFactor = 11u;         // pairwise 的 MFactor
static const uint kDiResPairwiseWeight = 12u;  // pairwise 的 balance-heuristic 权重
static const uint kDiResStream = 13u;          // `Stream`（规格 §4.3；选中/不选中）
static const uint kDiResPairwiseSeq = 14u;     // canonical + 1 neighbor 的 pairwise 两步序列
// op21 的 B 侧槽位补充（encode 把 B.reserved30 写在 [30]）。
static const uint kBReserved30 = 30u;

// 材质相似的三枚阈值 = 规格 §2.8 的三条判据（同值）。
// 本 op 把三个子判据分别交回，阈值因此也在测试侧各写一份；产品侧具名常量在 `restir_gi.slang`，
// 两者若漂开，[0]（产品判据）与 [1..3] 的合取会不一致。
static const float kTestMaterialRoughnessThreshold = 0.5;
static const float kTestMaterialReflectivityThreshold = 0.25;
static const float kTestMaterialAlbedoThreshold = 0.25;

// op14 复用「保留」两格装 albedo 的 y/z（x 在 B.pdf，见文件头那张表）。
static const uint kAlbedoY = 29u;
static const uint kAlbedoZ = 30u;

float inAt(uint caseIdx, uint slot)
{
    return g_in[uint2(caseIdx * kFloatsPerCase + slot, 0u)];
}

float3 inVec3(uint caseIdx, uint slot)
{
    return float3(inAt(caseIdx, slot), inAt(caseIdx, slot + 1u), inAt(caseIdx, slot + 2u));
}

void outAt(uint caseIdx, uint slot, float value)
{
    g_out[uint2(caseIdx * kOutFloats + slot, 0u)] = value;
}

RestirGiReservoir makeA(uint caseIdx)
{
    return restirGiMake(inVec3(caseIdx, kAPosition), inVec3(caseIdx, kANormal),
        inVec3(caseIdx, kARadiance), inAt(caseIdx, kAPdf));
}

RestirGiReservoir makeB(uint caseIdx)
{
    return restirGiMake(inVec3(caseIdx, kBPosition), inVec3(caseIdx, kBNormal),
        inVec3(caseIdx, kBRadiance), inAt(caseIdx, kBPdf));
}

/// 把 A 的 weightSum/M/age 覆盖成输入值（Finalize/Pack 用例要“不经过 Make 的 reservoir”）。
void overrideWeightFields(inout RestirGiReservoir r, uint caseIdx)
{
    r.weightSum = inAt(caseIdx, kAWeightSum);
    r.M = uint(round(inAt(caseIdx, kAM)));
    r.age = uint(round(inAt(caseIdx, kAAge)));
}

/// 统一输出：pack 三行 + shade + flag。
void writePacked(uint caseIdx, const RestirGiReservoir r, float flag)
{
    const float4 p0 = restirGiPack0(r);
    const float4 p1 = restirGiPack1(r);
    const float4 p2 = restirGiPack2(r);
    outAt(caseIdx, 0u, p0.x);
    outAt(caseIdx, 1u, p0.y);
    outAt(caseIdx, 2u, p0.z);
    outAt(caseIdx, 3u, p0.w);
    outAt(caseIdx, 4u, p1.x);
    outAt(caseIdx, 5u, p1.y);
    outAt(caseIdx, 6u, p1.z);
    outAt(caseIdx, 7u, p1.w);
    outAt(caseIdx, 8u, p2.x);
    outAt(caseIdx, 9u, p2.y);
    outAt(caseIdx, 10u, p2.z);
    outAt(caseIdx, 11u, p2.w);
    const float3 shade = restirGiShade(r);
    outAt(caseIdx, 12u, shade.x);
    outAt(caseIdx, 13u, shade.y);
    outAt(caseIdx, 14u, shade.z);
    outAt(caseIdx, 15u, flag);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint caseIdx = tid.x;
    const uint op = uint(round(inAt(caseIdx, kOp)));

    // 每个 case 的默认返回值（op 分支一定会覆盖它；这里只是让编译器看到初始化）。
    RestirGiReservoir r = restirGiEmpty();
    float flag = 0.0;

    switch (op)
    {
    case 0u:  // Make：pdf>0 / pdf<=0 两条路径都由同一个函数覆盖
        r = makeA(caseIdx);
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case 1u:  // Combine：选中/不选中两条路径
        {
            r = makeA(caseIdx);
            const RestirGiReservoir incoming = makeB(caseIdx);
            const bool selected = restirGiCombine(r, incoming,
                inAt(caseIdx, kRandom), inAt(caseIdx, kTargetPdf));
            flag = selected ? 1.0 : 0.0;
        }
        break;

    case 2u:  // Finalize basic（分母 = selectedTargetPdf · M）
        r = makeA(caseIdx);
        overrideWeightFields(r, caseIdx);
        restirGiFinalize(r, inAt(caseIdx, kSelectedTargetPdf));
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case 3u:  // FinalizeBiasCorrected
        r = makeA(caseIdx);
        overrideWeightFields(r, caseIdx);
        restirGiFinalizeBiasCorrected(r, inAt(caseIdx, kNumerator),
            inAt(caseIdx, kDenominator));
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case 4u:  // Shade：radiance · weightSum
        r = makeA(caseIdx);
        overrideWeightFields(r, caseIdx);
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case 5u:  // Pack：C++ 侧按语义字段核对通道映射
        r = makeA(caseIdx);
        overrideWeightFields(r, caseIdx);
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case 6u:  // Unpack：手工展开，见文件头“输出槽位”那条
        {
            const float4 i0 = float4(inVec3(caseIdx, kAPosition), inAt(caseIdx, kAWeightSum));
            const float4 i1 = float4(inVec3(caseIdx, kANormal), inAt(caseIdx, kAM));
            const float4 i2 = float4(inVec3(caseIdx, kARadiance), inAt(caseIdx, kAAge));
            const RestirGiReservoir u = restirGiUnpack(i0, i1, i2);
            outAt(caseIdx, 0u, u.position.x);
            outAt(caseIdx, 1u, u.position.y);
            outAt(caseIdx, 2u, u.position.z);
            outAt(caseIdx, 3u, u.weightSum);
            outAt(caseIdx, 4u, u.normal.x);
            outAt(caseIdx, 5u, u.normal.y);
            outAt(caseIdx, 6u, u.normal.z);
            outAt(caseIdx, 7u, float(u.M));
            outAt(caseIdx, 8u, u.radiance.x);
            outAt(caseIdx, 9u, u.radiance.y);
            outAt(caseIdx, 10u, u.radiance.z);
            outAt(caseIdx, 11u, float(u.age));
            const float3 shade = restirGiShade(u);
            outAt(caseIdx, 12u, shade.x);
            outAt(caseIdx, 13u, shade.y);
            outAt(caseIdx, 14u, shade.z);
            outAt(caseIdx, 15u, restirGiIsValid(u) ? 1.0 : 0.0);
        }
        return;

    case 7u:  // Empty：M=0 + 全零
        r = restirGiEmpty();
        flag = restirGiIsValid(r) ? 1.0 : 0.0;
        break;

    case kOpNrdNormal:  // 8：normal+roughness 打包往返
        {
            const NrdNormalRoughness u = nrdUnpackNormalRoughness(
                nrdPackNormalRoughness(inVec3(caseIdx, kAPosition), inAt(caseIdx, kAPdf)));
            r.position = u.normal;
            r.weightSum = u.roughness;
            flag = 0.0;
        }
        break;

    case kOpNrdRadiance:  // 9：radiance+hitDist 打包往返
        {
            const NrdRadianceHitDist u = nrdUnpackRadianceHitDist(
                nrdPackRadianceHitDist(inVec3(caseIdx, kARadiance), inAt(caseIdx, kAPdf)));
            r.position = u.radiance;
            r.weightSum = u.hitDist;
            flag = 0.0;
        }
        break;

    case kOpNrdMotion:  // 10：像素位移 → UV + viewZ 差
        {
            const float2 mvPixels = float2(inAt(caseIdx, kAPosition), inAt(caseIdx, kAPosition + 1u));
            const float2 extent = float2(inAt(caseIdx, kAM), inAt(caseIdx, kAAge));
            const float2 mvUV = nrdMotionVectorUV(mvPixels, extent);
            const float mvZ = nrdMotionVectorZ(inAt(caseIdx, kAPdf), inAt(caseIdx, kAWeightSum));
            const float4 mv = nrdPackMotion(mvUV, mvZ, 1.0);
            r.position = mv.xyz;
            r.weightSum = mv.w;
            flag = 0.0;
        }
        break;

    case kOpNrdConfidence:  // 11：confidence 钳制
        r.position = float3(nrdPackConfidence(inAt(caseIdx, kAPdf)), 0.0, 0.0);
        flag = 0.0;
        break;

    case kOpNrdDemod:  // 12：toOutgoing → toIncident 往返
        {
            const float3 incidentL = inVec3(caseIdx, kARadiance);
            const float3 diffFactor = inVec3(caseIdx, kANormal);
            const float3 outgoing = nrdToOutgoing(incidentL, diffFactor);
            r.position = nrdToIncident(outgoing, diffFactor);
            r.normal = outgoing;
            flag = 0.0;
        }
        break;

    case kOpJacobian:  // 13：Jacobian + Validate（**成对**判，退化必须被丢）
        {
            // A.position = 当前接收面，A.normal = 样本位置，A.radiance = 样本法向，
            // B.position = 旧接收面。语义 ↔ `restirGiJacobian(cur, prev, samplePos, sampleNrm)`。
            float j = restirGiJacobian(inVec3(caseIdx, kAPosition), inVec3(caseIdx, kBPosition),
                inVec3(caseIdx, kANormal), inVec3(caseIdx, kARadiance));
            const float raw = j;
            const bool kept = restirGiValidateJacobian(j);
            // 输出**不**走 reservoir 语义（这里没有 reservoir），按文件头那条槽位表放：
            // [0] 未钳制 J、[1] kept、[2] 钳制后 J、[3] 1.0 = "本 op 跑过了"。
            outAt(caseIdx, 0u, raw);
            outAt(caseIdx, 1u, kept ? 1.0 : 0.0);
            outAt(caseIdx, 2u, j);
            outAt(caseIdx, 3u, 1.0);
            for (uint s = 4u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);   // 未用槽显式写 0（哨兵判据要求"每个槽都被写过"）
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpTargetPdf:  // 14：target = lum(L ⊙ brdfTimesNoL)（**标准 BRDF 口径**）
        {
            const float3 samplePos = inVec3(caseIdx, kAPosition);
            const float3 storedNrm = inVec3(caseIdx, kANormal);
            const float3 rad = inVec3(caseIdx, kARadiance);
            const float3 recvPos = inVec3(caseIdx, kBPosition);
            const float3 recvNrm = inVec3(caseIdx, kBNormal);
            const float3 recvViewDir = inVec3(caseIdx, kBRadiance);
            const bool sky = inAt(caseIdx, kAPdf) > 0.5;
            // 材质（槽位见文件头那张表）：metallic / roughness 复用 A 的两个标量槽，
            // albedo 拆成 B.pdf + 保留两格。
            const RestirGiMaterial mat = restirGiMakeMaterial(
                float3(inAt(caseIdx, kBPdf), inAt(caseIdx, kAlbedoY), inAt(caseIdx, kAlbedoZ)),
                inAt(caseIdx, kAWeightSum), inAt(caseIdx, kAM));
            const float t = restirGiTargetPdf(samplePos, rad, storedNrm, sky,
                recvPos, recvNrm, recvViewDir, mat);
            // 🔴 四条一起交回（口径见文件头 op14 那条）：target、余弦、BRDF 的亮度、真密度。
            // 少了 [2]，"target 里把 BRDF 写成 1"与"target 写成 lum(L)·BRDF"分不开；
            // 少了 [3]，`cosToSolidAnglePdf` 退化成恒等就没人管（它仍承重于 weightSum=1/p）。
            const float cosTheta = restirGiSamplePdf(samplePos, storedNrm, sky, recvPos, recvNrm);
            const float3 L = restirGiSampleDir(samplePos, storedNrm, sky, recvPos);
            const float3 brdf = restirGiBrdfTimesNoL(recvNrm, recvViewDir, L, mat);
            outAt(caseIdx, 0u, t);
            outAt(caseIdx, 1u, cosTheta);
            outAt(caseIdx, 2u, restirGiLuminance(brdf));
            outAt(caseIdx, 3u, cosToSolidAnglePdf(cosTheta));
            outAt(caseIdx, 4u, 1.0);
            for (uint s = 5u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpBrdfTimesNoL:  // 17：BRDF 单方向闭式（把 b 从 target 里**单独摘出来**钉）
        {
            const float3 N = normalize(inVec3(caseIdx, kANormal));
            const float3 V = normalize(inVec3(caseIdx, kBNormal));
            const float3 L = normalize(inVec3(caseIdx, kBPosition));
            const RestirGiMaterial mat = restirGiMakeMaterial(
                inVec3(caseIdx, kARadiance), inAt(caseIdx, kAPdf), inAt(caseIdx, kAWeightSum));
            const float3 b = restirGiBrdfTimesNoL(N, V, L, mat);
            outAt(caseIdx, 0u, b.x);
            outAt(caseIdx, 1u, b.y);
            outAt(caseIdx, 2u, b.z);
            // [3] = NdotL 本体：钉"NdotL <= 0 必须整条归零"（反向用例拿背面 L 打这里）。
            outAt(caseIdx, 3u, dot(N, L));
            outAt(caseIdx, 4u, 1.0);   // 跑到本分支的哨兵
            for (uint s = 5u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpMaterialSimilar:  // 18：材质相似（**真函数**，规格 §2.8 的判据）
        {
            // 槽位见文件头 op18 那条：两侧材质都走产品同一条构造点（钳 roughness 下限）。
            const RestirGiMaterial a = restirGiMakeMaterial(inVec3(caseIdx, kARadiance),
                inAt(caseIdx, kAPdf), inAt(caseIdx, kAWeightSum));
            const RestirGiMaterial b = restirGiMakeMaterial(inVec3(caseIdx, kBRadiance),
                inAt(caseIdx, kBPdf), inAt(caseIdx, kBWeightSum));
            // 三个子判据分别交回：用的阈值是上面测试侧的 `kTestMaterial*Threshold`。
            const bool roughOk = restirGiCompareRelativeDifference(
                a.roughness, b.roughness, kTestMaterialRoughnessThreshold);
            const float3 f0a = restirGiSpecularF0(a);
            const float3 f0b = restirGiSpecularF0(b);
            const bool reflOk = abs(restirGiLuminance(f0a) - restirGiLuminance(f0b))
                <= kTestMaterialReflectivityThreshold;
            const bool albedoOk = abs(restirGiLuminance(a.albedo) - restirGiLuminance(b.albedo))
                <= kTestMaterialAlbedoThreshold;
            outAt(caseIdx, 0u, restirGiAreMaterialsSimilar(a, b) ? 1.0 : 0.0);
            outAt(caseIdx, 1u, roughOk ? 1.0 : 0.0);
            outAt(caseIdx, 2u, reflOk ? 1.0 : 0.0);
            outAt(caseIdx, 3u, albedoOk ? 1.0 : 0.0);
            outAt(caseIdx, 4u, restirGiLuminance(f0a));
            outAt(caseIdx, 5u, restirGiLuminance(f0b));
            outAt(caseIdx, 6u, restirGiLuminance(a.albedo));
            outAt(caseIdx, 7u, restirGiLuminance(b.albedo));
            outAt(caseIdx, 8u, 1.0);   // 跑到本分支的哨兵
            for (uint s = 9u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpSurfaceMaterial:  // 19：surface2 的 12+12 bit 打包 → unpack 往返（**真函数**）
        {
            // A = albedo / metallic / roughness / valid（valid 复用 A.M）。先构造真实表面，
            // 再走三张图的打包函数 —— 这样 pack0/pack1 的 valid 语义也一起被钉住。
            RestirGiSurface s = restirGiEmptySurface();
            s.pos = float3(1.0, 2.0, 3.0);
            s.nrm = float3(0.0, 1.0, 0.0);
            s.viewDepth = 10.0;
            s.material = restirGiMakeMaterial(inVec3(caseIdx, kARadiance),
                inAt(caseIdx, kAPdf), inAt(caseIdx, kAWeightSum));
            s.valid = inAt(caseIdx, kAM) > 0.5;
            const RestirGiSurface u = restirGiUnpackSurface(
                restirGiPackSurface0(s), restirGiPackSurface1(s), restirGiPackSurface2(s));
            outAt(caseIdx, 0u, u.material.albedo.x);
            outAt(caseIdx, 1u, u.material.albedo.y);
            outAt(caseIdx, 2u, u.material.albedo.z);
            outAt(caseIdx, 3u, u.material.metallic);
            outAt(caseIdx, 4u, u.material.roughness);
            outAt(caseIdx, 5u, u.valid ? 1.0 : 0.0);
            outAt(caseIdx, 6u, 1.0);   // 跑到本分支的哨兵
            for (uint s2 = 7u; s2 < 15u; ++s2)
                outAt(caseIdx, s2, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpDiLight:  // 20：DI 灯采样纯函数（点光/方向光 + target PDF，**真函数**）
        {
            DiLight light;
            light.position = inVec3(caseIdx, kAPosition);
            light.direction = inVec3(caseIdx, kANormal);
            light.radiance = inVec3(caseIdx, kARadiance);
            light.range = inAt(caseIdx, kAPdf);
            light.type = uint(round(inAt(caseIdx, kAWeightSum)));
            const float3 P = inVec3(caseIdx, kBPosition);
            const float3 N = normalize(inVec3(caseIdx, kBNormal));
            const float3 V = normalize(inVec3(caseIdx, kBRadiance));
            const RestirGiMaterial material = restirGiMakeMaterial(
                float3(inAt(caseIdx, kBPdf), inAt(caseIdx, kAlbedoY), inAt(caseIdx, kAlbedoZ)),
                inAt(caseIdx, kAM), inAt(caseIdx, kAAge));
            const DiLightSample sample = light.type == kDiLightTypeDirectional
                ? diSampleDirectionalLight(light, P)
                : diSamplePointLight(light, P);
            const float target = diLightTargetPdf(sample, P, N, V, material);
            outAt(caseIdx, 0u, sample.position.x);
            outAt(caseIdx, 1u, sample.position.y);
            outAt(caseIdx, 2u, sample.position.z);
            outAt(caseIdx, 3u, sample.normal.x);
            outAt(caseIdx, 4u, sample.normal.y);
            outAt(caseIdx, 5u, sample.normal.z);
            outAt(caseIdx, 6u, sample.radiance.x);
            outAt(caseIdx, 7u, sample.radiance.y);
            outAt(caseIdx, 8u, sample.radiance.z);
            outAt(caseIdx, 9u, sample.solidAnglePdf);
            outAt(caseIdx, 10u, target);
            outAt(caseIdx, 11u, 1.0);   // 跑到本分支的哨兵
            for (uint s2 = 12u; s2 < 15u; ++s2)
                outAt(caseIdx, s2, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpValidNeighbor:  // 16：表面匹配（**真函数**，规格 §3.2 `ValidNeighbor` 的语义）
        {
            const float3 ourNrm = normalize(inVec3(caseIdx, kANormal));
            const float3 theirNrm = normalize(inVec3(caseIdx, kBNormal));
            const float ourDepth = inAt(caseIdx, kAPdf);
            const float theirDepth = inAt(caseIdx, kBPdf);
            const float normalThreshold = inAt(caseIdx, kAWeightSum);
            const float depthThreshold = inAt(caseIdx, kBWeightSum);
            const float dotN = dot(ourNrm, theirNrm);
            const bool relative = restirGiCompareRelativeDifference(
                ourDepth, theirDepth, depthThreshold);
            outAt(caseIdx, 0u, restirGiIsValidNeighbor(ourNrm, theirNrm, ourDepth, theirDepth,
                normalThreshold, depthThreshold) ? 1.0 : 0.0);
            outAt(caseIdx, 1u, relative ? 1.0 : 0.0);
            outAt(caseIdx, 2u, dotN);
            outAt(caseIdx, 3u, 1.0);
            for (uint s = 4u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpBoiling:  // 15：沸腾过滤判据（**真函数**，CPU 镜像测不到它）
        {
            // 槽位（名字按本 op 的语义读，不是 reservoir 字段）：
            //   A.radiance = reservoir.radiance（裸 L）、A.weightSum = reservoir.weightSum
            //   A.pdf      = averageNonzeroWeight（组内非零权重平均）、A.M = strength
            // 输出 [0] = 判据结果、[1] = 引擎自己算出的权重 w、[2] = **avg 传 0** 时的判据
            // （必须是 0 —— 这一槽就是 `averageNonzeroWeight > 0` 那半条 guard 的探针：删掉它，
            //  本槽从 0 变 1，而 [0] 完全不变，即"只钉阈值不钉 guard"的那种写法会在这里漏掉），
            // [3] = 1.0（跑到本分支）、[15] = 1.0。
            RestirGiReservoir r = makeA(caseIdx);   // radiance / weightSum 由 override 覆盖
            overrideWeightFields(r, caseIdx);
            const float avg = inAt(caseIdx, kAPdf);
            const float strength = inAt(caseIdx, kAM);
            const float w = restirGiBoilingWeight(r);
            outAt(caseIdx, 0u, restirGiShouldBoil(w, avg, strength) ? 1.0 : 0.0);
            outAt(caseIdx, 1u, w);
            outAt(caseIdx, 2u, restirGiShouldBoil(w, 0.0, strength) ? 1.0 : 0.0);
            outAt(caseIdx, 3u, 1.0);
            for (uint s = 4u; s < 15u; ++s)
                outAt(caseIdx, s, 0.0);
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    case kOpDiReservoir:  // 21：DI reservoir（Stage 4c-2 = 规格 §2.4 的打包形状 + 可见性复用）
        {
            // 槽位（协议见文件头 op21 那条）：
            //   子模式 = [3]（selectedTargetPdf 槽）；random = [1]；targetNew = [2]。
            //   基准 reservoir（A 侧）：lightIndex = A.pdf、u/v = A.pos.xy、weightSum = A.weightSum、
            //     M = A.M、targetPdf = A.nrm.x、vis = (A.nrm.y, A.nrm.z, A.rad.z)、
            //     dist = (A.rad.x, A.rad.y)、age = A.age。
            //   邻居 reservoir（B 侧）：lightIndex = B.pdf、u/v = B.pos.xy、M = B.pos.z、
            //     weightSum = B.weightSum、targetPdf = B.nrm.x、vis = (B.nrm.y, B.nrm.z, B.rad.z)、
            //     dist = (B.rad.x, B.rad.y)、age = B.reserved30。
            const uint sub = uint(round(inAt(caseIdx, kSelectedTargetPdf)));

            DiReservoir base;
            base.lightIndex = uint(round(inAt(caseIdx, kAPdf)));
            base.sampleUV = inVec3(caseIdx, kAPosition).xy;
            base.weightSum = inAt(caseIdx, kAWeightSum);
            base.M = inAt(caseIdx, kAM);
            base.targetPdf = inAt(caseIdx, kANormal);
            base.visibility = float3(inAt(caseIdx, kANormal + 1u),
                inVec3(caseIdx, kANormal).z, inVec3(caseIdx, kARadiance).z);
            base.spatialDistance = int2(int(round(inVec3(caseIdx, kARadiance).x)),
                int(round(inVec3(caseIdx, kARadiance).y)));
            base.age = uint(round(inAt(caseIdx, kAAge)));
            base.canonicalWeight = 0.0;  // pass 内暂存，起步 0（不打包）

            if (sub == kDiResPack)
            {
                // 通道布局：第一张是"样本身份与权重"、第二张是"可见性证据"（见文件头那张表）。
                // 输出各字段的**线上分量**（本 op 自定的观测口径，不是引擎契约）。
                const DiReservoirBits bits = diReservoirEncode(base);
                const uint4 s0 = bits.sample;
                const uint4 s1 = bits.evidence;
                outAt(caseIdx, 0u, float(s0.z));              // lightIndex（纯下标）
                outAt(caseIdx, 1u, float(s0.z >> 31));        // 高位必须恒 0（没有有效位）
                outAt(caseIdx, 2u, float(s0.w & 0xffffu));    // uv 低半
                outAt(caseIdx, 3u, float(s0.w >> 16));        // uv 高半
                outAt(caseIdx, 4u, asfloat(s0.x));            // weightSum（leaf 内部才 asuint）
                outAt(caseIdx, 5u, asfloat(s0.y));            // targetPdf
                outAt(caseIdx, 6u, float(s1.x & 0xffu));      // visR（8-bit）
                outAt(caseIdx, 7u, float((s1.x >> 8) & 0xffu));
                outAt(caseIdx, 8u, float((s1.x >> 16) & 0xffu));
                outAt(caseIdx, 9u, float(s1.y));              // M（uint32，不压位）
                outAt(caseIdx, 10u, float(int(s1.z << 16) >> 16));  // dist.x（int16）
                outAt(caseIdx, 11u, float(int(s1.z) >> 16));        // dist.y（int16）
                outAt(caseIdx, 12u, float(s1.w));             // age（uint32，不压位）
                outAt(caseIdx, 13u, 1.0);
                // 有效性是**现算**的判据（不是位）：这里给 maxLights 一个够大的测试上界。
                outAt(caseIdx, 14u, diReservoirIsValid(base, 0xffffu) ? 1.0 : 0.0);
            }
            else if (sub == kDiResUnpack)
            {
                // 用**手工组装**的两张字调 decode（不经过 encode）⟹ 通道映射独立可归因。
                // 槽位：A.pos = (uvLow, uvHigh, lightIndex)、A.nrm = (weightSum, targetPdf,
                // visRbits)、A.rad = (visGbits, visBbits, M)、A.pdf = distX（int）、
                // A.weightSum = distY（int）、A.M = age。
                const uint uvPacked = uint(round(inVec3(caseIdx, kAPosition).x))
                    | (uint(round(inVec3(caseIdx, kAPosition).y)) << 16);
                const uint visPacked = uint(round(inVec3(caseIdx, kANormal).z))
                    | (uint(round(inVec3(caseIdx, kARadiance).x)) << 8)
                    | (uint(round(inVec3(caseIdx, kARadiance).y)) << 16);
                const int dx = int(round(inAt(caseIdx, kAPdf)));
                const int dy = int(round(inAt(caseIdx, kAWeightSum)));
                const uint distancePacked = (uint(dx) & 0xffffu) | ((uint(dy) & 0xffffu) << 16);
                const DiReservoir u = diReservoirDecode(
                    uint4(asuint(inVec3(caseIdx, kANormal).x), asuint(inVec3(caseIdx, kANormal).y),
                        uint(round(inVec3(caseIdx, kAPosition).z)), uvPacked),
                    uint4(visPacked, uint(round(inVec3(caseIdx, kARadiance).z)), distancePacked,
                        uint(round(inAt(caseIdx, kAM)))));
                outAt(caseIdx, 0u, float(u.lightIndex));
                outAt(caseIdx, 1u, u.sampleUV.x);
                outAt(caseIdx, 2u, u.sampleUV.y);
                outAt(caseIdx, 3u, u.weightSum);
                outAt(caseIdx, 4u, u.M);
                outAt(caseIdx, 5u, u.targetPdf);
                outAt(caseIdx, 6u, u.visibility.x);
                outAt(caseIdx, 7u, u.visibility.y);
                outAt(caseIdx, 8u, u.visibility.z);
                outAt(caseIdx, 9u, float(u.spatialDistance.x));
                outAt(caseIdx, 10u, float(u.spatialDistance.y));
                outAt(caseIdx, 11u, float(u.age));
                outAt(caseIdx, 12u, 1.0);
                outAt(caseIdx, 13u, 0.0);
                outAt(caseIdx, 14u, 0.0);
            }
            else if (sub == kDiResCombine)
            {
                // incoming 按语义构造（本子模式测 combine 的拷贝语义，不经过 pack/unpack）。
                DiReservoir inc;
                inc.lightIndex = uint(round(inAt(caseIdx, kBPdf)));
                inc.sampleUV = inVec3(caseIdx, kBPosition).xy;
                inc.weightSum = inAt(caseIdx, kBWeightSum);
                inc.M = inVec3(caseIdx, kBPosition).z;
                inc.targetPdf = inAt(caseIdx, kBNormal);
                inc.visibility = float3(inAt(caseIdx, kBNormal + 1u),
                    inVec3(caseIdx, kBNormal).z, inVec3(caseIdx, kBRadiance).x);
                inc.spatialDistance = int2(int(round(inVec3(caseIdx, kBRadiance).y)),
                    int(round(inVec3(caseIdx, kBRadiance).z)));
                inc.age = uint(round(inAt(caseIdx, kBReserved30)));
                inc.canonicalWeight = 0.0;
                const bool selected = diReservoirCombine(base, inc, inAt(caseIdx, kRandom),
                    inAt(caseIdx, kTargetPdf));
                outAt(caseIdx, 0u, float(base.lightIndex));
                outAt(caseIdx, 1u, base.weightSum);
                outAt(caseIdx, 2u, base.M);
                outAt(caseIdx, 3u, base.targetPdf);
                outAt(caseIdx, 4u, float(base.spatialDistance.x));
                outAt(caseIdx, 5u, float(base.spatialDistance.y));
                outAt(caseIdx, 6u, float(base.age));
                outAt(caseIdx, 7u, base.visibility.x);
                outAt(caseIdx, 8u, base.visibility.y);
                outAt(caseIdx, 9u, base.visibility.z);
                outAt(caseIdx, 10u, selected ? 1.0 : 0.0);
                outAt(caseIdx, 11u, 1.0);
                outAt(caseIdx, 12u, 0.0);
                outAt(caseIdx, 13u, 0.0);
                outAt(caseIdx, 14u, 0.0);
            }
            else if (sub == kDiResStoreVisibility)
            {
                const float3 visIn = float3(inVec3(caseIdx, kBRadiance).x,
                    inVec3(caseIdx, kBRadiance).y, inVec3(caseIdx, kBRadiance).z);
                diReservoirStoreVisibility(base, visIn, inAt(caseIdx, kBPdf) > 0.5);
                outAt(caseIdx, 0u, base.visibility.x);
                outAt(caseIdx, 1u, base.visibility.y);
                outAt(caseIdx, 2u, base.visibility.z);
                outAt(caseIdx, 3u, float(base.spatialDistance.x));
                outAt(caseIdx, 4u, float(base.spatialDistance.y));
                outAt(caseIdx, 5u, float(base.age));
                outAt(caseIdx, 6u, base.weightSum);
                outAt(caseIdx, 7u, float(base.lightIndex));
                outAt(caseIdx, 8u, base.M);
                outAt(caseIdx, 9u, 1.0);
                for (uint s3 = 10u; s3 < 15u; ++s3)
                    outAt(caseIdx, s3, 0.0);
            }
            else if (sub == kDiResReuseVisibility)
            {
                float3 vis = float3(0.0, 0.0, 0.0);
                const bool ok = diReservoirReuseVisibility(base,
                    uint(round(inAt(caseIdx, kRandom))), inAt(caseIdx, kTargetPdf), vis);
                outAt(caseIdx, 0u, ok ? 1.0 : 0.0);
                outAt(caseIdx, 1u, vis.x);
                outAt(caseIdx, 2u, vis.y);
                outAt(caseIdx, 3u, vis.z);
                outAt(caseIdx, 4u, 1.0);
                for (uint s4 = 5u; s4 < 15u; ++s4)
                    outAt(caseIdx, s4, 0.0);
            }
            else if (sub == kDiResSpatialSame)
            {
                DiReservoir state = diReservoirEmpty();
                diReservoirCombine(state, base, 0.5, base.targetPdf);
                diReservoirCombine(state, base, 0.5, base.targetPdf);
                diReservoirFinalize(state);
                outAt(caseIdx, 0u, state.weightSum);
                outAt(caseIdx, 1u, state.M);
                outAt(caseIdx, 2u, state.targetPdf);
                outAt(caseIdx, 3u, 1.0);
                for (uint s5 = 4u; s5 < 15u; ++s5)
                    outAt(caseIdx, s5, 0.0);
            }
            else if (sub == kDiResBiasCorrected)
            {
                diReservoirFinalizeBiasCorrected(base, inAt(caseIdx, kRandom),
                    inAt(caseIdx, kTargetPdf));
                outAt(caseIdx, 0u, base.weightSum);
                outAt(caseIdx, 1u, base.M);
                outAt(caseIdx, 2u, base.targetPdf);
                outAt(caseIdx, 3u, 1.0);
                for (uint s6 = 4u; s6 < 15u; ++s6)
                    outAt(caseIdx, s6, 0.0);
            }
            else if (sub == kDiResPermutation)
            {
                // pos = A.pos.xy、rnd = [1]；输出 (mapped.x, mapped.y)（其余槽给诊断哨兵）。
                const int2 pos = int2(int(round(inVec3(caseIdx, kAPosition).x)),
                    int(round(inVec3(caseIdx, kAPosition).y)));
                const int2 mapped = diApplyPermutationSampling(pos,
                    uint(round(inAt(caseIdx, kRandom))));
                outAt(caseIdx, 0u, float(mapped.x));
                outAt(caseIdx, 1u, float(mapped.y));
                outAt(caseIdx, 2u, 1.0);
                for (uint s8 = 3u; s8 < 15u; ++s8)
                    outAt(caseIdx, s8, 0.0);
            }
            else if (sub == kDiResBoiling)
            {
                // weight = [1]、average = [2]、strength = A.pdf；输出判据、三个入参与倍数。
                const float weight = inAt(caseIdx, kRandom);
                const float average = inAt(caseIdx, kTargetPdf);
                const float strength = inAt(caseIdx, kAPdf);
                const float multiplier = 10.0 / clamp(strength, 1e-6, 1.0) - 9.0;
                outAt(caseIdx, 0u,
                    diReservoirShouldBoil(weight, average, strength) ? 1.0 : 0.0);
                outAt(caseIdx, 1u, weight);
                outAt(caseIdx, 2u, average);
                outAt(caseIdx, 3u, multiplier);
                outAt(caseIdx, 4u, 1.0);
                for (uint s9 = 5u; s9 < 15u; ++s9)
                    outAt(caseIdx, s9, 0.0);
            }
            else if (sub == kDiResBiasSame)
            {
                // `pi = targetPdf`、`piSum = targetPdf·M` 时 bias-corrected 与朴素 finalize 同值。
                DiReservoir naive = base;
                DiReservoir bc = base;
                diReservoirFinalize(naive);
                diReservoirFinalizeBiasCorrected(bc, bc.targetPdf, bc.targetPdf * bc.M);
                outAt(caseIdx, 0u, naive.weightSum);
                outAt(caseIdx, 1u, bc.weightSum);
                outAt(caseIdx, 2u,
                    abs(bc.weightSum - naive.weightSum) <= 1e-6 * max(1.0, abs(naive.weightSum))
                        ? 1.0 : 0.0);
                outAt(caseIdx, 3u, naive.M);
                outAt(caseIdx, 4u, 1.0);
                for (uint s10 = 5u; s10 < 15u; ++s10)
                    outAt(caseIdx, s10, 0.0);
            }
            else if (sub == kDiResMFactor)
            {
                // q0 = [1]、q1 = [2]；输出 (factor, 1)。
                outAt(caseIdx, 0u, diMFactor(inAt(caseIdx, kRandom), inAt(caseIdx, kTargetPdf)));
                outAt(caseIdx, 1u, 1.0);
                for (uint s11 = 2u; s11 < 15u; ++s11)
                    outAt(caseIdx, s11, 0.0);
            }
            else if (sub == kDiResPairwiseWeight)
            {
                // w0=[1]、w1=[2]、m0=[4]、m1=A.pdf；输出 (weight, 1)。
                outAt(caseIdx, 0u, diPairwiseMisWeight(inAt(caseIdx, kRandom),
                    inAt(caseIdx, kTargetPdf), inAt(caseIdx, kNumerator), inAt(caseIdx, kAPdf)));
                outAt(caseIdx, 1u, 1.0);
                for (uint s12 = 2u; s12 < 15u; ++s12)
                    outAt(caseIdx, s12, 0.0);
            }
            else if (sub == kDiResStream)
            {
                // base = A、incoming = B；random=[1]、targetPdf=[2]、
                // sampleNormalization = [4]、sampleM = [5]。
                // 🔴 incoming.canonicalWeight 故意置 9：验证 stream **不拷**它。
                DiReservoir inc;
                inc.lightIndex = uint(round(inAt(caseIdx, kBPdf)));
                inc.sampleUV = inVec3(caseIdx, kBPosition).xy;
                inc.weightSum = inAt(caseIdx, kBWeightSum);
                inc.M = inVec3(caseIdx, kBPosition).z;
                inc.targetPdf = inAt(caseIdx, kBNormal);
                inc.visibility = float3(inAt(caseIdx, kBNormal + 1u),
                    inVec3(caseIdx, kBNormal).z, inVec3(caseIdx, kBRadiance).x);
                inc.spatialDistance = int2(int(round(inVec3(caseIdx, kBRadiance).y)),
                    int(round(inVec3(caseIdx, kBRadiance).z)));
                inc.age = uint(round(inAt(caseIdx, kBReserved30)));
                inc.canonicalWeight = 9.0;
                // sampleNormalization = [4]、sampleM = [5]（B 侧仍是 incoming 的语义字段）。
                const bool selected = diReservoirStream(base, inc, inAt(caseIdx, kRandom),
                    inAt(caseIdx, kTargetPdf), inAt(caseIdx, kNumerator),
                    inAt(caseIdx, kDenominator));
                outAt(caseIdx, 0u, float(base.lightIndex));
                outAt(caseIdx, 1u, base.weightSum);
                outAt(caseIdx, 2u, base.M);
                outAt(caseIdx, 3u, base.targetPdf);
                outAt(caseIdx, 4u, float(base.spatialDistance.x));
                outAt(caseIdx, 5u, float(base.spatialDistance.y));
                outAt(caseIdx, 6u, float(base.age));
                outAt(caseIdx, 7u, base.visibility.x);
                outAt(caseIdx, 8u, base.visibility.y);
                outAt(caseIdx, 9u, base.visibility.z);
                outAt(caseIdx, 10u, selected ? 1.0 : 0.0);
                outAt(caseIdx, 11u, base.canonicalWeight);  // 必须仍是 0（不拷 9）
                outAt(caseIdx, 12u, 1.0);
                outAt(caseIdx, 13u, 0.0);
                outAt(caseIdx, 14u, 0.0);
            }
            else if (sub == kDiResPairwiseSeq)
            {
                // canonical = A、neighbor = B。四个 target 与邻居数借槽：
                //   nn = [2] targetPdf 槽、nc = [4] numerator、cn = [5] denominator、
                //   cc = [6] A.pos.x、numSpatialSamples = [7] A.pos.y（A 的 u/v 本子模式恒 0）。
                DiReservoir neighbor;
                neighbor.lightIndex = uint(round(inAt(caseIdx, kBPdf)));
                neighbor.sampleUV = inVec3(caseIdx, kBPosition).xy;
                neighbor.weightSum = inAt(caseIdx, kBWeightSum);
                neighbor.M = inVec3(caseIdx, kBPosition).z;
                neighbor.targetPdf = inAt(caseIdx, kBNormal);
                neighbor.visibility = float3(inAt(caseIdx, kBNormal + 1u),
                    inVec3(caseIdx, kBNormal).z, inVec3(caseIdx, kBRadiance).x);
                neighbor.spatialDistance = int2(int(round(inVec3(caseIdx, kBRadiance).y)),
                    int(round(inVec3(caseIdx, kBRadiance).z)));
                neighbor.age = uint(round(inAt(caseIdx, kBReserved30)));
                neighbor.canonicalWeight = 0.0;
                const float nn = inAt(caseIdx, kTargetPdf);
                const float nc = inAt(caseIdx, kNumerator);
                const float cn = inAt(caseIdx, kDenominator);
                const float cc = inVec3(caseIdx, kAPosition).x;
                const uint numSpatialSamples = uint(round(inVec3(caseIdx, kAPosition).y));
                const float random = inAt(caseIdx, kRandom);
                DiReservoir state = diReservoirEmpty();
                state.canonicalWeight = 0.0;
                diReservoirStreamNeighborWithPairwiseMIS(state, random, neighbor, nn, nc, cn, cc,
                    numSpatialSamples, base.M);
                if (numSpatialSamples == 0u)
                    state.canonicalWeight = 1.0;
                // 第二步的随机数 = 第一条的确定性派生（本 op 不需要引擎哈希流）。
                diReservoirStreamCanonicalWithPairwiseStep(state,
                    frac(random * 0.6180339887 + 0.5), base);
                diReservoirFinalizePairwise(state, numSpatialSamples);
                outAt(caseIdx, 0u, float(state.lightIndex));
                outAt(caseIdx, 1u, state.weightSum);
                outAt(caseIdx, 2u, state.M);
                outAt(caseIdx, 3u, state.targetPdf);
                outAt(caseIdx, 4u, float(state.spatialDistance.x));
                outAt(caseIdx, 5u, float(state.spatialDistance.y));
                outAt(caseIdx, 6u, float(state.age));
                outAt(caseIdx, 7u, state.visibility.x);
                outAt(caseIdx, 8u, state.visibility.y);
                outAt(caseIdx, 9u, state.visibility.z);
                outAt(caseIdx, 10u, 0.0);
                outAt(caseIdx, 11u, state.canonicalWeight);
                outAt(caseIdx, 12u, 1.0);
                outAt(caseIdx, 13u, 0.0);
                outAt(caseIdx, 14u, 0.0);
            }
            else
            {
                diReservoirFinalize(base);
                outAt(caseIdx, 0u, base.weightSum);
                outAt(caseIdx, 1u, base.M);
                outAt(caseIdx, 2u, base.targetPdf);
                outAt(caseIdx, 3u, 1.0);
                for (uint s7 = 4u; s7 < 15u; ++s7)
                    outAt(caseIdx, s7, 0.0);
            }
            outAt(caseIdx, 15u, 1.0);
        }
        return;

    default:  // 不可达（C++ 侧只发 0..21）；写成显式分支是为了不让未初始化 r 漏到输出
        r = restirGiEmpty();
        flag = 0.0;
        break;
    }

    writePacked(caseIdx, r, flag);
}
