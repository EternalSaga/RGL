// rtgi_probe_grid.slang —— RTGI 批 2 刀 5：世界空间 SH9 辐照度探针网格的**元素契约**（可 import）。
//
// 【形态】逐字照 `rtgi_probe.slang` / `cull_tables.slang` 的先例：契约 struct 住可 import 的
// `.slang` + schema 登记 + 两侧吃反射生成物（R3 闸门要求 `StructuredBuffer<T>` 的元素类型在
// 反射契约集合内，入口单元里的类型被放行面刻意排除——完整理由 → rtgi_probe.slang 文件头）。
// 字段全标量、零 padding：`float3`/`float4` 的尺寸对齐是编译器口径而不是契约声明，
// scalar layout flag 一掉就静默漂（同先例文件的【为什么字段全是标量】段）。
//
// 【RtgiProbeGridCell 的 27-float（108B）布局 = 落盘 .bin 的记录布局（两侧共同契约，逐字）】
// 每探针一条 cell：`c0r c0g c0b, c1r c1g c1b, …, c8r c8g c8b`（9 个系数 × rgb，系数主序）。
// 系数含义 = **radiance 投影** `c_l(p) = ∫_Ω L(ω)·Y_l(ω) dω`，`Y` = `sh9.slang` 的那一组基
// （决定 A：与 `scene.slang::irradianceSH` / `env_sh.cppm::shBasis` 同一约定；消费端做余弦卷积
// `E(N) = π·Y0·c0 + (2π/3)·Σ_l1 + (π/4)·Σ_l2`）。**已被多处消费**：烘出的 9 枚 SH9 3D 纹理由
// `Resources::installRtgiGridImages` 装进 `light.frag` 的 GI 采样槽（binding 36..44），`gi = baked`
// 与实时 ReSTIR（含合并自发光场后的路径）共用同一份 bake（见 rtgi_bake.cppm 文件头）。
// 落盘 = 本结构逐字节 dump（探针顺序 = rtgi_bake 接口的格点序；工具侧按 27×float32/108B 读，
// 记录尺寸由反射生成物 static_assert + 文件长度互推，不写死）。
//
// 【3D 纹理的平面映射（决定 E 的存储侧）】运行时另存 9 枚 RGBA32F 3D 纹理（每系数一枚，
// texel.rgb = c_l.rgb、texel.a = 0）——纹理是消费侧容器，**cell 布局才是落盘契约**；
// GPU 侧先写 cell buffer、CPU 读回后按平面主序拷进纹理（映射 = `rtgi_bake.cppm::packGridFieldPlanes`，
// texel.a 恒 0 是打包布局契约）。
struct RtgiProbeGridCell
{
    float c0r;  // @0    DC 项（l=0，Y = 0.282095）
    float c0g;  // @4
    float c0b;  // @8
    float c1r;  // @12   l=1 三分量：Y = 0.48860251·{y,z,x}（🔴 y,z,x 序，不是 x,y,z）
    float c1g;  // @16
    float c1b;  // @20
    float c2r;  // @24
    float c2g;  // @28
    float c2b;  // @32
    float c3r;  // @36
    float c3g;  // @40
    float c3b;  // @44
    float c4r;  // @48   l=2 五项（c4..c8）：基见 sh9.slang::sh9Basis 的 l=4..8 分支
    float c4g;  // @52   （1.09254843·{xy,yz,xz} + 0.31539157·(3z²−1) + 0.54627422·(x²−y²)，此处不重抄）
    float c4b;  // @56
    float c5r;  // @60
    float c5g;  // @64
    float c5b;  // @68
    float c6r;  // @72
    float c6g;  // @76
    float c6b;  // @80
    float c7r;  // @84
    float c7g;  // @88
    float c7b;  // @92
    float c8r;  // @96
    float c8g;  // @100
    float c8b;  // @104
};                  // 108B = 27×float，4B 对齐零 padding

// 【RtgiProbeGridColor】instanceIndex（= objectSlot，决定 A 的稠密排布）→ 命中面静态材质表。
// 命中面亮度不再把 baseColor 当常数发射：命中路径走共享 `rtgi_hit_path.slang` →
// `rtgiHitRadiance`（albedo × 命中处实际入射光：环境 SH / 灯数组 / 头区单灯 + ambient）；
// r/g/b 保留 baseColorFactor（线性域，GT 直出工具仍读），diffuse/spec/roughness 等是
// MaterialLobes 的 factor-only 静态派生切片，命中处再乘 baseColor 纹理与 ORM、经 wet 调制
// 重派生（债-169）。装配层从 registry 的 MaterialRef → AssetTable::MaterialAsset 取。
// pad 显式写 0：未初始化字节进 dump = 判据读数的噪声底不可复现。
struct RtgiProbeGridColor
{
    // 旧 4 字段（r/g/b=baseColorFactor, pad=0）偏移不变：GT 直出工具仍读它。
    float r;            // @0
    float g;            // @4
    float b;            // @8
    float pad;          // @12 恒 0
    // W-A3c：逐实例静态派生材质切片（MaterialLobes，canonical + 资产 wet_film）。
    // 命中/烘焙把 baseColor 纹理 tint 与 ORM（G=roughness/B=metallic）乘回 canonical，再走
    // `material_lobes.slang::deriveMaterialLobes` 单点派生；这里的 diffuse/spec/roughness 是
    // 无纹理（factor-only）静态参考值。不含 normal/顶点色（债-169 收窄为 ORM+baseColor 已接）。
    float diffuseR;     // @16
    float diffuseG;     // @20
    float diffuseB;     // @24
    float specR;        // @28
    float specG;        // @32
    float specB;        // @36
    float roughness;    // @40
    float transmission; // @44
    uint  surfaceModel; // @48
    uint  behaviorFlags;// @52
    // A3c 收尾 / 债-169 收窄：canonical + 资产 wet_film 原始输入（命中处采 ORM/baseColor 后重派生）。
    float metallicFactor;   // @56 pbrMetallicRoughness.metallicFactor
    float roughnessFactor;  // @60 pbrMetallicRoughness.roughnessFactor
    float ior;              // @64 KHR_materials_ior.ior
    float wetAmount;        // @68 资产 wet_film（sanitize 后的快照；全零 = 无膜）
    float wetThickness;     // @72
    float wetAbsorptionR;   // @76
    float wetAbsorptionG;   // @80
    float wetAbsorptionB;   // @84
    float wetIor;           // @88
    float wetRoughness;     // @92
};                          // 96B = 24×float

// 【RtgiProbeGridWet】A3c 收尾：烘焙命中面湿面调制的**只读参数快照**（`g_wet` binding 17）。
// 为什么走单元素 StructuredBuffer 而不是 push：`RtgiProbeGridPush` 已 124B，Vulkan 只保证
// `maxPushConstantsSize >= 128`（只差 4B），塞不下 48B；而启动期 scene data 尚未写入，
// 不能像实时链那样读 `sceneWet`（会读到全 0 = 静默不调制）。本表在烘焙启动期上传一次，
// 体烘焙与表面烘焙共用同一枚 SPV ⟹ 同一份参数快照与同一算式（`wet_surface.slang`）。
// 全部标量、4B 对齐零 padding；`rtToWetAnchorX/Z` = (rtOrigin − wetSceneAnchor).xz 在 double
// 域做差后收窄（与 deferred_geometry 的 `(P + (renderOrigin − anchor))` 坐标域严格等价）。
struct RtgiProbeGridWet
{
    float strength;         // @0  WetTuning.strength（0 = 关 = 消融档）
    float dark;             // @4  WetTuning.dark
    float roughLo;          // @8  WetTuning.roughLo（水洼粗糙度）
    float roughHi;          // @12 WetTuning.roughHi（湿石粗糙度）
    float rippleAmp;        // @16 WetTuning.rippleAmp
    float puddleFreqRadii;  // @20 WetTuning.puddleFreqRadii
    float rtToWetAnchorX;   // @24 (rtOrigin − wetSceneAnchor).x（收窄到 float32）
    float rtToWetAnchorZ;   // @28 (rtOrigin − wetSceneAnchor).z
    float ssrGateLo;        // @32 SsrTuning.roughFull（湿面身份门控下端点）
    float ssrGateHi;        // @36 SsrTuning.roughCutoff（上端点）
    float sceneRadius;      // @40 SceneBounds.radius（尺度锚点；0 → max 守卫）
    float pad;              // @44 恒 0
};                          // 48B = 12×float

// 【RtgiEmissiveSample】自发光烘焙的**发射面采样**（`rtgi_emissive_probe.comp.slang` 的输入）。
// 装配层把场景材质 `emissiveFactor × KHR_materials_emissive_strength` 非零的网格按面积
// 分层采样成固定数量（每实例 ≤ 64）的样本：pos/normal 在 **RT 原点空间**（与探针/射线同空间）、
// area 是世界面积除以样本数的每样本代表面积、rgb 是线性域自发光辐亮度（已含强度）。
// 逐样本面积近似保留总通量；双面发射由着色器的 `abs(dot(n, -dir))` 处理（与 glTF emissive 的双面语义一致）。
struct RtgiEmissiveSample
{
    float posX;     // @0
    float posY;     // @4
    float posZ;     // @8
    float normalX;  // @12
    float normalY;  // @16
    float normalZ;  // @20
    float colorR;   // @24
    float colorG;   // @28
    float colorB;   // @32
    float area;     // @36  每样本代表的发射面面积（m²）
};                  // 40B

// 【三条"标量记录也要进 schema"的契约（R4 stride-check 的口径，2026-10-28 实测撞线后写明）】
// `StructuredBuffer<uint>` / `<float4>` 这类标量/向量元素：R3 放行（无 C++ 对偶可漂），但
// R4（check_spirv_stride.py）**逐处使用**要求元素类型在契约集合内，且 R7 禁新
// ByteAddressBuffer ⟹ 本项目的合法形态只有"进 schema"。三条各 4/16B，字段含义：
//
//  · RtgiProbeGridHitRec：逐射线命中事实（0 = miss，k+1 = instanceIndex k；+1 编码让
//    "打了 0 号实例"与 miss 可分）。落盘 = rtgi_grid_hits.bin 的记录本体（两侧共同契约）。
//  · RtgiProbeGridCounter：命中计数（uint[2]：低档 R / 高档 4R 各一格；整数原子和与
//    次序无关 ⟹ 确定性不破）。
//  · RtgiProbeGridPlaneTexel：纹理平面暂存的一 texel（= 一个系数的 rgb + 恒 0 的 a；
//    平面主序映射见本文件头）。a 恒 0 = 打包布局契约（shader 只读 rgb）。
struct RtgiProbeGridHitRec
{
    uint instPlusOne;  // @0
};                     // 4B

struct RtgiProbeGridCounter
{
    uint hits;  // @0
};              // 4B

struct RtgiProbeGridPlaneTexel
{
    float r;  // @0
    float g;  // @4
    float b;  // @8
    float a;  // @12 恒 0
};            // 16B

// 【MASK alpha-test 的数据通路（2026-11-01）】命中处要读顶点池拿 UV，就必须知道该实例的
// 顶点基址/步长——这两样只有装配层知道（TLAS 实例只存变换与 BLAS 地址，customIndex 恒 0）。
// 地址拆两个 uint32：schema/反射只认 32 位标量（同本文件"字段全标量"的纪律），shader 里
// 拼回 `uint64_t` 再转 BDA 指针（slangc 实测可编，SPIR-V 走 PhysicalStorageBuffer）。
// `vertexAddress` 已含 per-primitive 字节偏移（= `MeshAsset::vertexOffset`）。
struct RtgiProbeGridInstance
{
    uint vertexAddressLo;  // @0
    uint vertexAddressHi;  // @4
    uint vertexStride;     // @8  48 = ModelVertex / 24 = builtin Vertex
    uint objectIndex;      // @12 Scene data ObjectDraw 下标（M1a 不消费；M1b 取 alphaCutoff）
};                         // 16B

// 【RtgiProbeGridMask】M1b：逐实例的命中纹理输入（与颜色/几何表同序）。
// `textureId` 直接当纹理段数组索引（绑定 = 纹理段首槽，连续分配 ⟹ 元素 i 就在槽 begin+i）；
// 无纹理 = 0xFFFFFFFF（不进 alpha-test，按不透明算——与光栅的"白纹理回落"不同：白纹理
// alpha=1 也恒不 discard，所以两种落法等价；命中面 albedo 同样按白 texel 回落 factor-only）。
struct RtgiProbeGridMask
{
    uint  textureId;    // @0  baseColorTexture 纹理段 id（命中 albedo rgb + MASK alpha）
    float alphaCutoff;  // @4
    uint  isMask;       // @8  1 = alphaMode == MASK
    uint  ormTextureId; // @12 metallicRoughnessTexture 纹理段 id（0xFFFFFFFF = 无 → 白 (1,1,1)）
};                      // 16B

// TLAS 实例掩码：透射实例（玻璃/灯罩）在 C++ 侧标 `kTlasMaskTransmissive = 0x04`；
// RTGI 次级/可见性射线用 0xFB（bit2=0）在硬件遍历层跳过它们（语义 = 旧软件 tStart 穿透重打）。
static const uint kRtgiRayMaskSkipTransmissive = 0xFBu;

// ── MASK alpha-test 的**唯一共享实现**（零 binding 纯函数/常量）────────────────────────────
//
// 烘焙（`rtgi_probe_grid.comp.slang`）、ReSTIR 次级命中（`restir_init.comp.slang`）与
// final visibility / NEE（`restir_resolve.comp.slang`）三处必须同口径：
//   · 重打上界与 t 前进量是同一个数值地板（8 = 叶簇层数上界；ε = 1e-4 米）；
//   · UV → 最近邻整数 texel 的 wrap/clamp 与无 sampler 的 `Texture2D::Load` 共一条算式；
//   · 二值 alpha-test 判定与光栅 `ObjectDraw::alphaDiscard` 同语义。
// 抄第二份会只在边界上分叉（MASK 边缘多/少一圈像素），不报错也不崩 —— 正是本项目
// 反复登记的「看起来对」形态，故收敛到 `RtgiProbeGridMask` 的声明处（与 `skyCellOf` 同因）。

/// alpha-test 拒绝后的重打上界（超过按 miss/sky 处理，不把「没找到存活表面」当命中）。
static const uint kRtgiMaskMaxAttempts = 8u;

/// 被拒后下一次 `RayDesc::TMin` 的前进量（米；1 mm 级 ε，防同一交点反复命中）。
static const float kRtgiMaskRayEpsilon = 1e-4;

/// 单条射线最多穿过的透射面上界（防多层玻璃/夹层互反射环；超过按 miss/sky 处理）。
static const uint kRtgiTransmissionMaxHits = 8u;

/// UV → 最近邻整数 texel 坐标（wrap + clamp；无 sampler、无过滤，与光栅 wrap sampler
/// 的最近邻读取同口径）。`width/height` 来自 `Texture2D::GetDimensions`。
/// @param uv     命中的插值 UV（任意实数域；先 `frac` 环绕再乘尺寸）
/// @param width  纹理宽（像素） @param height 纹理高（像素）
/// @return 钳到 `[0, dims−1]` 的整数 texel 坐标
int2 rtgiMaskTexel(float2 uv, uint width, uint height)
{
    const float2 wrapped = uv - floor(uv);
    const int2 pix = int2(int(wrapped.x * float(width)), int(wrapped.y * float(height)));
    return clamp(pix, int2(0, 0), int2(int(width) - 1, int(height) - 1));
}

/// 二值 alpha-test 判定（与光栅 `ObjectDraw::alphaDiscard` 同语义）：
/// 非 MASK（`isMask == 0`）或无纹理（`textureId == 0xFFFFFFFF`）按不透明算；
/// 否则 `alpha >= alphaCutoff` 接受。
bool rtgiMaskAccept(RtgiProbeGridMask m, float alpha)
{
    return m.isMask == 0u || m.textureId == 0xFFFFFFFFu || alpha >= m.alphaCutoff;
}

// 【RtgiProbeGridMaskStat】M1b 对拍：逐实例的 alpha-test 记账（与 MASK 表同序）。
//
// 为什么要有它：`counter[3]` 只记全局拒绝次数——那是**分子**，没有分母就判不了比例。
// 逐实例记「判定过几次 / 拒了几次」，才能和 CPU 侧算的贴图透明像素比例逐个对起来
// （纹理索引错位、cutoff 读错字段，全局拒绝次数照样非零，双向锚照样绿）。
// 🔴 只在**真的做了判定**的实例上累加（isMask 且 textureId 有效）：把没判过的也算进分母
// 会把比例稀释，得到"看起来还行"的假读数。
struct RtgiProbeGridMaskStat
{
    uint evaluated;  // @0 判定次数（命中该实例且 consumes alpha-test 的射线尝试数）
    uint rejected;   // @4 其中被判为透明的次数
};                   // 8B

// 【RtgiProbeGridUV】逐射线的 UV 通路记录（落盘 `rtgi_grid_uv_r{R}.bin`；M1a 的判据载体）。
// u/v = 命中三角形按硬件重心坐标插值；baryResidual = |P − (b0·P0+b1·P1+b2·P2)|（米）——
// 抓"读错顶点基址/步长/索引"。instPlusOne = 0 = miss（同 HitRec 的 +1 编码）。
struct RtgiProbeGridUV
{
    float u;             // @0
    float v;             // @4
    float baryResidual;  // @8
    uint instPlusOne;    // @12
};                       // 16B

// 【RtgiSkyBaseFace / RtgiSkyCell】债-172 修法：烘焙 miss 射线的**天空回落表**（均匀多面体，
// 20 个二十面体基面 × 4^level 个细面；level = 3 ⟹ 1280 面）。为什么不是"直接采真图"：
// 1024 条 golden 方向只依赖 i（所有探针共用一组），太阳 0.5° 根本打不中，直接采样 c0 误差
// 72–77% 且**不随射线数收敛**；表把天空按面积压成近等面积的面，miss 射线查所在面的均值。
//
// 契约只有几何事实（三边平面 + 面均值辐亮度），**面数/分组由 push 传**（`skyBaseCount` /
// `skyCellsPerBase`）⟹ 着色器里没有第二份几何常数，改 level 只改 CPU 侧
// `env_sh.cppm::kSkyTableLevel`（单测钉它）。布局 = 纯标量 4B 对齐、零 padding（同本文件
// 其余契约的红线）。
//
// 定位判据（两侧同一条）：方向 d 在面内 ⟺ dot(p_k, d) ≥ -1e-6（p_k = v_k × v_{k+1}）。
// 容差是必需的：二十面体顶点被 5 个面共享，float 下会差 1 ulp（否则覆盖出现针孔）。
struct RtgiSkyBaseFace
{
    float p0x;  // @0   边 (v0→v1) 的平面法线 = v0 × v1
    float p0y;  // @4
    float p0z;  // @8
    float p1x;  // @12  边 (v1→v2)
    float p1y;  // @16
    float p1z;  // @20
    float p2x;  // @24  边 (v2→v0)
    float p2y;  // @28
    float p2z;  // @32
};              // 36B = 9×float

struct RtgiSkyCell
{
    float p0x;    // @0   细面的三条边平面（同上的构造，顶点是归一化后的细分点）
    float p0y;    // @4
    float p0z;    // @8
    float p1x;    // @12
    float p1y;    // @16
    float p1z;    // @20
    float p2x;    // @24
    float p2y;    // @28
    float p2z;    // @32
    float meanR;  // @36  面均值辐亮度（能量加权：Σ(L·dΩ)/ΣdΩ，线性域；建表时已乘 envIntensity）
    float meanG;  // @40
    float meanB;  // @44
};                // 48B = 12×float

// ── 天空表查询（**两侧共用的唯一实现**，实时链 compute pass 档第三刀从
// `rtgi_probe_grid.comp.slang` 逐字搬入）──────────────────────────────────────────
//
// 【为什么搬进这份可 import 的文件】同本文件头的契约理由，但这次承重的是**函数**而不是布局：
// 实时 trace（`restir_init.comp.slang`）的 miss 射线要查同一张天空表，而查表是**几何判据**
// （两级扫描 + 容差 -1e-6 + "取第一个全过的面"的次序约定）。在 trace 里抄一份 = 第二个真相源，
// 且它错起来不报错——两份扫描在绝大多数方向上给出同一个面，只在**面的边界**上分叉，
// 症状是"少数像素的天空偏亮/偏暗"，正是本项目反复登记的"看起来对"的形态。
// 搬入 = 烘焙与实时**结构上不可能各错一半**（与 `scene.slang::octDecode` 从 light.frag
// 抬升为单一来源同因同法，那条的实录在 scene.slang 的段头）。
//
// 🔴 搬移是**纯的**：函数体一个算术 bit 未动，只是把 `push.skyBaseCount` /
// `push.skyCellsPerBase` / `g_skyBase` / `g_skyCells` 四个全局改成形参（烘焙侧传的就是这四个）。
// 判据 = `just gates` 的 rtgi-gate-on 逐位锚（224096bdd848b3cf）——烘焙产物漂了它当场红。
//
// 【为什么表长由参数传而不是写常量】改细分级数只改 CPU 侧 `env_sh.cppm::kSkyTableLevel`
// 一处（着色器里不许有第二份几何常数），这条纪律自债-172 起就在，搬移不改它。

/// 天空定位哨兵（无面命中）。0xFFFFFFFF 与"合法面号"不可能撞（表长 ~10³）。
static const uint kSkyLocateMiss = 0xFFFFFFFFu;

/// 方向 → 天空表细面号（与 `env_sh.cppm::icoSkyCellOf` **逐字同序**：基面 0..B 取第一个三平面
/// 全过，再在该基面的细面里按同序取第一个）。两侧只共享上传上来的两份平面表 ⟹ 分箱与查询
/// 不可能"各错一半还对得上"。容差 -1e-6 是必需的（顶点被 5 面共享，float 下差 1 ulp）。
/// @param d 待查方向（不必归一化——判据是三个 dot 的**符号**，缩放不改符号）
/// @param skyBaseCount 基面数（烘焙侧 = push.skyBaseCount，CPU 传 20）
/// @param skyCellsPerBase 每基面的细面数（烘焙侧 = push.skyCellsPerBase，CPU 传 4^level）
/// @param skyBase 基面表（烘焙侧 = g_skyBase，binding 7）
/// @param skyCells 细面表（烘焙侧 = g_skyCells，binding 8）
/// @return 细面下标；无面命中 = `kSkyLocateMiss`（调用方必须记账，**不许**当 0 用）
uint skyCellOf(float3 d, uint skyBaseCount, uint skyCellsPerBase,
    StructuredBuffer<RtgiSkyBaseFace> skyBase, StructuredBuffer<RtgiSkyCell> skyCells)
{
    for (uint b = 0u; b < skyBaseCount; ++b)
    {
        const RtgiSkyBaseFace f = skyBase[b];
        if (dot(float3(f.p0x, f.p0y, f.p0z), d) >= -1e-6
            && dot(float3(f.p1x, f.p1y, f.p1z), d) >= -1e-6
            && dot(float3(f.p2x, f.p2y, f.p2z), d) >= -1e-6)
        {
            const uint first = b * skyCellsPerBase;
            for (uint k = 0u; k < skyCellsPerBase; ++k)
            {
                const RtgiSkyCell c = skyCells[first + k];
                if (dot(float3(c.p0x, c.p0y, c.p0z), d) >= -1e-6
                    && dot(float3(c.p1x, c.p1y, c.p1z), d) >= -1e-6
                    && dot(float3(c.p2x, c.p2y, c.p2z), d) >= -1e-6)
                    return first + k;
            }
            return kSkyLocateMiss;
        }
    }
    return kSkyLocateMiss;
}
