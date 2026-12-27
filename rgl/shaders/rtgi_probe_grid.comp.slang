// rtgi_probe_grid.comp.slang —— RTGI 批 2 刀 5：世界空间 SH9 辐照度探针网格的启动期一次性烘焙。
//
// 一线程一探针：沿 CPU 侧生成并 dump 的射线（决定 B——闭式侧**重放同一批射线**，两条独立实现
// 不许在采样格子上各错一半再对拍抵消）逐条 ray query 追刀 3 的 TLAS，命中亮度 = 命中面的
// **出射辐亮度**（材质 albedo × 命中处实际入射光：太阳 + 灯数组 + ambient；`rtgiHitRadiance`
// 与 ReSTIR init 共用同一份实现），按 `sh9.slang` 的基（决定 A：与 scene.slang::irradianceSH
// 同一约定）累加 radiance 投影系数 `c_l ≈ (4π/R)·Σ L(ω_i)·Y_l(ω_i)`，写回一条 cell。
//
// 🔴 **确定性是判据的前提**（不是风格）：一线程一探针、线程内按射线序串行累加 ⟹ 同一输入
// 逐位同结果（`writeIfChanged` 的"内容没变不重写"才成立；原子/分块归约会破坏它）。
// 探针数 = 网格分辨率（几十~几百），每线程 R~4R 条串行 query：启动期一次性，量级毫秒，
// 不做并行归约（那是逐帧化的事，git:docs/rtgi批2_场景TLAS.md §1.11.1：本刀不碰纳图）。
//
// 两次烘焙共用本入口（误差单调性判据，决定 D）：push.raysPerProbe 取 R 与 4R 各跑一次，
// 4R 那次吃**同一批射线的前 4R 条**（射线缓冲按探针 × 4R 铺，rayStride = 4R；golden 序列的
// 前缀性质 → rtgi_bake.cppm::gridGoldenRay）——"同一探针、射线数 ×4"里"同一探针"的机器形态。
//
// VkRayFlagsKHR 权威位图与 TMin 地板：逐字同 rtgi_probe.comp.slang 的文件头（NONE=0；
// 1mm 防自交地板是本文件私有的数值地板，闭式侧从 t=0 起算的语义差 → rtgi_closed_form.cpp）。

import rtgi_probe;       // RtgiProbeRay（与刀 4 探针同一份射线元素契约——不另造）
import rtgi_probe_grid;  // RtgiProbeGrid* 契约类型 / skyCellOf / kSkyLocateMiss
import rtgi_hit_path;     // C2c-1：共享命中路径（MASK 重打 / UV+tint / 静态材质表 / wet / 出射分支）
import scene;            // sh9Irradiance（辐照度卷积的唯一求值式，与 irradianceSH 同一份）
import sh9;              // sh9Basis（SH 基函数引擎侧唯一声明点）
import scene_radiance_field;  // W-C2b：场坐标/三线性抽头/格点下标的唯一数学（C1 契约，零 binding）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
struct RtgiProbeGridPush
{
    uint  probeCount;    // 网格探针数（dispatch 上界 = 本值；一线程一探针）
    uint  raysPerProbe;  // 本次烘焙每探针吃几条射线（单调性判据：R 与 4R 两档）
    uint  rayStride;     // 射线缓冲的每探针步长（恒 = 4R 档的 R_max；< raysPerProbe = 非法输入）
    uint  instanceCount; // 颜色表长度（命中 instanceIndex ≥ 本值 = 排布坏了，按 miss 计并让
                         //   CPU 侧的 hits 对账出声——不在 shader 里静默借色）
    uint  counterIndex;  // 本档命中计数落在 g_hitCounter 的下标（0 = 低档 R、1 = 高档 4R；
                         //   两档共用一次 buffer 分配，各自读各自的槽位）
    float tMax;          // 射线远界（= camera.lua 的 far，与刀 4 探针同源）
    uint  rayFlags;      // VkRayFlagsKHR 位图（权威值见文件头；恒 0 = NONE，同刀 4 不赌绕序）
    // 债-172：天空回落表的形状**由 CPU 用 push 传**（基面数 / 每基面细面数）⟹ 着色器里
    // 没有第二份几何常数；改细分级数只改 env_sh 的 kSkyTableLevel（单测钉它）。
    uint  skyBaseCount;      // 20（基面扫描上界）
    uint  skyCellsPerBase;   // 4^level（64）
    uint  skyMissIndex;      // 天空定位哨兵计数落在 g_hitCounter 的下标（CPU 传 2）
    uint  maskRejectIndex;   // M1b：MASK alpha-test 拒绝计数落在 g_hitCounter 的下标（CPU 传 3）
    // 命中面着色的场景光照输入（债-195 根因①的修法在 `rtgi_hit_lighting.slang`）。
    // 🔴 为什么走 push 而不是 scene data（binding 22/24/27）：本 pass 是**启动期**离线烘焙，
    //    scene data 的逐帧内容此时还没被 renderListSystem 写过（首帧在渲染循环里），绑它只会
    //    读到全 0 = 静默把 GI 关掉。来源 = 调用点在启动期从 registry / SceneEnv 收集的那份
    //    （与逐帧写入同源：Light 实体 + 头区单灯 + env 强度），不是第二份配置。
    float3 sunDirection;     // 主光照射方向（= 头区 SceneLight.direction，已归一化）
    float3 sunColor;         // 主光颜色 × 强度（= 头区 SceneLight.color）
    float3 ambient;          // 头区 ambient（无环境常值项）
    // ── 多弹射 Neumann 修正段（W-C2b；`fieldIteration == 0` 时整段不读 ⟹ 基准段逐位不变）──
    uint  fieldIteration;    // 0 = 基准单弹射（现行路径）；k ≥ 1 = 第 k 轮修正（C_k = T·C_{k−1}）
    float3 fieldOrigin;      // 网格下角（RT 原点空间 = 与射线/命中点同一空间）
    float3 fieldExtent;      // 网格尺寸（米；与 fieldOrigin 同源 = RtgiGridParams）
    uint3 fieldRes;          // 每维格点数（与 probeCount 同一份参数；C1 的 tap/probeIndex 要吃它）
    uint  probeBase;         // 分块 dispatch 的探针起点（0 = 全量；块内 tid.x 相对它加）
};

// 🔴 尺度裁决 = **米**（0.001 = 1 mm，本意如此；归一前实际是 10 cm）。判定全文与「为什么不改成 sceneRadius 比例」
//    → `rtgi_probe.comp.slang::kProbeTMin` 那条（本族 10 枚 tMin 的权威位）。
static const float kGridTMin = 0.1;  // 同 rtgi_probe.comp.slang 的 kProbeTMin（10cm 口径，出处在那边）

// 天空可见性载荷（g_skyUnocc 尾部，逐格 2 枚 texel）：
//   [kSkyVisPayloadIndex + 2c]     = 该格重心方向 (r,g,b)
//   [kSkyVisPayloadIndex + 2c + 1] = 该格辐亮度 × 立体角 (r,g,b)
// g_skyUnocc[0..8] = 天空表自身的未遮挡 SH9 投影（Σ meanRGB·Ω·Y(dir)）。
// 每格追一根确定性可见性射线，被挡则从总项里减掉该格贡献：
//   全封闭室内（全挡）⟹ 逐项精确相消为 0；全开天空 ⟹ 精确等于表 SH9；无随机减法方差。
static const uint kSkyVisPayloadIndex = 9u;

// C2c-1：命中路径的 8 个 binding（g_tlas/g_colors/g_hitCounter/g_instances/g_masks/
// g_textures/g_maskStats/g_wet，号/名不变）已随共享命中路径（`rtgi_hit_path.slang`）搬走，
// 由 import 带入；本文件只留射线/输出/天空表/场读源/调试输出这 10 条自己的 binding。
[[vk::binding(1)]] StructuredBuffer<RtgiProbeRay> g_rays;
[[vk::binding(3)]] RWStructuredBuffer<RtgiProbeGridCell> g_grid;
[[vk::binding(5)]] RWStructuredBuffer<RtgiProbeGridPlaneTexel> g_planes;   // 纹理平面暂存（**平面
                                                           //   主序**：平面 l 第 p 段 =
                                                           //   (c_l.rgb, 0)，供 buffer→image
                                                           //   连续拷贝，映射见 rtgi_probe_grid.slang）
[[vk::binding(6)]] RWStructuredBuffer<RtgiProbeGridHitRec> g_hitInst;     // 逐射线命中事实（0 = miss，
                                                           //   k+1 = instanceIndex k）：闭式侧的"追交
                                                           //   对不对"判据逐条对拍用（刀 4b-1 的
                                                           //   逐像素形态在网格里 = 逐射线）。
                                                           //   高档写满 4R、低档只写前 R——落盘
                                                           //   发生在两档之后 ⟹ 文件 = 高档全量，
                                                           //   低档判据读它的前缀（同一批射线）。

[[vk::binding(7)]] StructuredBuffer<RtgiSkyBaseFace> g_skyBase;   // 债-172：天空表基面（三边平面）
[[vk::binding(8)]] StructuredBuffer<RtgiSkyCell> g_skyCells;      // 债-172：天空表细面（三边平面 + 面均值）
[[vk::binding(9)]] RWStructuredBuffer<RtgiProbeGridCell> g_gridSurface;  // **只含命中面**的同形 cell
[[vk::binding(10)]] StructuredBuffer<RtgiProbeGridPlaneTexel> g_skyUnocc;  // 未遮挡天空的 SH9（9 条，
                                                           //   rgb = c_l；CPU 从**同一张 HDR 的精确
                                                           //   等距柱状投影**算好，逐探针共享）
                                                           //   （判据的"紧"臂：与闭式侧逐位可比；
                                                           //    total − 它 = 天空项）

[[vk::binding(12)]] RWStructuredBuffer<RtgiProbeGridUV> g_uvDebug;  // M1a：逐射线 UV 通路记录
                                                           //   （落盘判据；u/v + 重心重建残差）
// W-C2b：上一轮场的 cell（修正段唯一新增读源）。基准段（fieldIteration == 0）**从不读它**，
// 所以轮数 0 时它只是一枚合法但未被访问的描述符（宿主仍必须映射它：静态使用由 SPIR-V 决定，
// 与运行期分支无关）。宿主每轮把上一轮产物拷进来，本轮只读它、写 g_grid（不同 buffer ⟹ 无同
// dispatch 读写竞争，确定性 = 一线程一探针 + 线程内射线序串行）。
[[vk::binding(16)]] StructuredBuffer<RtgiProbeGridCell> g_fieldPrev;

[[vk::push_constant]] RtgiProbeGridPush push;

/// 天空定位哨兵（无面命中）与查表本体自实时链 compute pass 档第三刀起住
/// `rtgi_probe_grid.slang`（**烘焙与实时 trace 共用同一份实现**——查表是几何判据，
/// 抄第二份只在面边界上分叉、不报错，正是本项目反复登记的"看起来对"形态；搬移是纯的，
/// 判据 = rtgi-gate-on 逐位锚）。本文件只留一个把 push/全局表接上的薄包装。
/// @return 细面下标；无面命中 = `kSkyLocateMiss`
uint skyCellOf(float3 d)
{
    return skyCellOf(d, push.skyBaseCount, push.skyCellsPerBase, g_skyBase, g_skyCells);
}

/// 把 27 个 float 的累加器写进一条 cell（cell 字段是显式标量，见 rtgi_probe_grid.slang——
/// 这里按 l·3+channel 的闭式下标写，一个字节偏移都不抄生成物之外的数）。
void writeCell(out RtgiProbeGridCell cell, float3 acc[9], float scale)
{
    cell.c0r = scale * acc[0].x; cell.c0g = scale * acc[0].y; cell.c0b = scale * acc[0].z;
    cell.c1r = scale * acc[1].x; cell.c1g = scale * acc[1].y; cell.c1b = scale * acc[1].z;
    cell.c2r = scale * acc[2].x; cell.c2g = scale * acc[2].y; cell.c2b = scale * acc[2].z;
    cell.c3r = scale * acc[3].x; cell.c3g = scale * acc[3].y; cell.c3b = scale * acc[3].z;
    cell.c4r = scale * acc[4].x; cell.c4g = scale * acc[4].y; cell.c4b = scale * acc[4].z;
    cell.c5r = scale * acc[5].x; cell.c5g = scale * acc[5].y; cell.c5b = scale * acc[5].z;
    cell.c6r = scale * acc[6].x; cell.c6g = scale * acc[6].y; cell.c6b = scale * acc[6].z;
    cell.c7r = scale * acc[7].x; cell.c7g = scale * acc[7].y; cell.c7b = scale * acc[7].z;
    cell.c8r = scale * acc[8].x; cell.c8g = scale * acc[8].y; cell.c8b = scale * acc[8].z;
}

// ── 多弹射 Neumann 修正段（W-C2b）────────────────────────────────────────────────────
//
// 基准段（fieldIteration == 0）是现行单弹射估计：天空项由**逐格确定性可见性**给出
// （未遮挡天空表 SH − 被挡格贡献），命中面出射 = albedo/π · (太阳 + 灯数组 + ambient)；
// 命中面不再加未遮挡全天空 env（旧口径会让封闭室内把整片天空当局部环境光漏进来）。
//
// 修正段把它当一个**不动点迭代**（Neumann 级数）：
//     F* = S + T·F*       T = 命中面 Lambert 传输（albedo/π · 场辐照度 · Y(d)）
//                          S = 基准段的一弹射源项（天空经可见性 + 首命中直接光/ambient）
//     Ck = T·C(k−1)（k ≥ 1），  Fk = F(k−1) + Ck = S + T·F(k−1)
// T 只吃**场**在命中点的三线性辐照度，**不加**直接光 / ambient / 天空（那三项已在 S 里）
// ⟹ 每轮是纯间接光增量，不双计。
//
// 归一化与基准同一个 `scale = 4π/R`（均匀球面 MC 的无偏估计量）；轮数是宿主循环的 push 常量，
// 本文件不做收敛判定（宿主读回每轮 maxAbs 修正量并落盘）。
//
// ⚠ 已知残差（C3 的 A/B 要量）：`sh9Irradiance` 末尾的 max(·,0) 对**残差场**是非线性的
//   （C_k 可为负，负辐照度被钳成 0 ⟹ 修正偏亮）。这里不另写一份无钳制卷积：SH 约定只准一处
//   （sh9.slang），为一条修正轮造第二份求值式正是本项目反复登记的漂移形态。

/// 场 cell 的第 l 个系数（l = 0..8，顺序 = sh9Basis/irradianceSH 的同一约定）。
/// cell 字段是显式标量（rtgi_probe_grid.slang 的红线），这里按 l 闭式取，不碰字节偏移。
float3 fieldCellCoeff(RtgiProbeGridCell cell, int l)
{
    if (l == 0) return float3(cell.c0r, cell.c0g, cell.c0b);
    if (l == 1) return float3(cell.c1r, cell.c1g, cell.c1b);
    if (l == 2) return float3(cell.c2r, cell.c2g, cell.c2b);
    if (l == 3) return float3(cell.c3r, cell.c3g, cell.c3b);
    if (l == 4) return float3(cell.c4r, cell.c4g, cell.c4b);
    if (l == 5) return float3(cell.c5r, cell.c5g, cell.c5b);
    if (l == 6) return float3(cell.c6r, cell.c6g, cell.c6b);
    if (l == 7) return float3(cell.c7r, cell.c7g, cell.c7b);
    return float3(cell.c8r, cell.c8g, cell.c8b);
}

/// 场在 (P, N) 的 SH9 **辐照度**：先按 C1 契约的 uvw/tap/probeIndex 做手动三线性
/// （compute shader object 映射不了 sampler heap 的已知限制 → rtgi_volume_field.slang 文件头；
/// 这里与 rtgiVolumeFieldIrradiance 同一口径、同一 sh9Irradiance），再余弦卷积一次。
/// 覆盖外：uvw 的 saturate 把 P 钳到格点边界（C1 的边界语义，这里不发明第二套）。
float3 fieldIrradianceAt(float3 P, float3 N)
{
    const uint3 res = push.fieldRes;
    const float3 uvw = sceneRadianceFieldUvw(P, push.fieldOrigin, push.fieldExtent);
    const SceneRadianceFieldTap tap = sceneRadianceFieldTap(uvw, res);
    // 角序 x 最快、z 最慢（C1 的 tap 权重与 probeIndex 同一条约定）。
    const int3 offsets[8] = { int3(0, 0, 0), int3(1, 0, 0), int3(0, 1, 0), int3(1, 1, 0),
                              int3(0, 0, 1), int3(1, 0, 1), int3(0, 1, 1), int3(1, 1, 1) };
    const float weights[8] = { tap.w000, tap.w100, tap.w010, tap.w110,
                               tap.w001, tap.w101, tap.w011, tap.w111 };
    float3 c[9];
    for (int l = 0; l < 9; ++l)
        c[l] = float3(0.0, 0.0, 0.0);
    for (int k = 0; k < 8; ++k)
    {
        const uint idx = sceneRadianceFieldProbeIndex(tap.base + offsets[k], res);
        const RtgiProbeGridCell cell = g_fieldPrev[idx];
        for (int l = 0; l < 9; ++l)
            c[l] += weights[k] * fieldCellCoeff(cell, l);
    }
    return sh9Irradiance(c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], N);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint probe = push.probeBase + tid.x;
    if (probe >= push.probeCount)
        return;

    // A3c 收尾：湿面调制参数（单元素 buffer；一次读、全线程复用）+ 共用算式参数。
    // C2c-1：读取与逐字段映射搬进 `rtgi_hit_path.slang::rtgiBakeWetRead`（与 C2c-2 共用）。
    const RtgiBakeWet wet = rtgiBakeWetRead();

    // (4π/R)：均匀球面 MC 的无偏归一化（∫_Ω ≈ 4π/R·Σ）。π 的字面量出处 = sh9.slang（对账钉住）。
    const float scale = 4.0 * kSh9Pi / float(push.raysPerProbe);
    float3 accSurface[9];   // **只含命中面**（判据的紧臂；total − 它 = 天空项）
    float3 acc[9];          // 总传输 = 命中面 + 可见天空（确定性格可见性）
    float3 skySH[9];        // 未遮挡天空的 SH9（命中面环境辐照度也吃它：同一张表）
    for (int l = 0; l < 9; ++l)
    {
        accSurface[l] = float3(0.0, 0.0, 0.0);
        // 未遮挡天空先按「除以 scale 之前」的形状进累加器（末尾统一乘 scale 写盘）。
        // 天空表（cells + unocc SH）在建表时已乘一次 envIntensity（唯一收敛点），这里直接用。
        const RtgiProbeGridPlaneTexel u = g_skyUnocc[l];
        skySH[l] = float3(u.r, u.g, u.b);
        acc[l] = skySH[l] / scale;  // 写盘时统一乘 scale ⟹ 这里先除回去
    }

    const uint base = probe * push.rayStride;
    for (uint i = 0u; i < push.raysPerProbe; ++i)
    {
        const RtgiProbeRay r = g_rays[base + i];
        RayDesc rd;
        rd.Origin = float3(r.originX, r.originY, r.originZ);
        rd.Direction = float3(r.dirX, r.dirY, r.dirZ);  // CPU 侧已归一化（golden 序列）
        rd.TMin = kGridTMin;
        rd.TMax = push.tMax;

        // C2c-1：命中路径（MASK alpha-test 重打 + UV/baseColor/ORM 采样 + 静态材质表 + wet 调制 +
        // 出射分支）走共享模块 `rtgi_hit_path.slang`，与 C2c-2 镜面烘焙同一份。
        const RtgiBakeHit bh = rtgiTraceBakeHit(rd, push.rayFlags, push.instanceCount,
            wet.params, wet.anchorXZ, push.maskRejectIndex);

        // 命中面着色（下面接受分支里）：albedo × 命中处入射光；越界 index = 不贡献（按 0 计）。
        //
        // 债-172 的天空项**不在 miss 分支里**（这是一次口径修正，理由写在下面）：把天空写进
        // miss 射线 = 「(4π/R)Σ_miss L̄_cell(d_i)Y_l(d_i)」，而这张 env 的太阳是 0.5°、能量
        // 占全图 13%（最亮 10 texel）——1024 条共用方向里"有没有一条落进太阳面"是 ~Poisson 的
        // （实测 75% 的探针一条都没有、25% 的探针吃到整颗太阳的均值）⟹ 逐探针误差 100%+，
        // 且方向集所有探针共用 ⟹ 误差在探针间**不独立**，聚合也消不掉。
        // 改成**天空 = 未遮挡天空 − 被遮挡部分**（减法契约的同一形状）：
        //   ∫ V·L·Y dω = ∫ L·Y dω − ∫ (1−V)·L·Y dω
        // 第一项**确定性地**给（CPU 从同一张 HDR 的精确投影算好，逐探针共享，`g_skyUnocc`；
        // top-1 亮格另走 NEE，见循环后的确定性可见性射线）；第二项只在**命中**射线上估：
        // 命中方向 = 被挡方向，而太阳在天上、几乎没有命中射线落在那里。全开场景 = 精确的
        // 未遮挡 SH（零噪声），全封闭场景 = 两项相消成 0——两个端点是构造性的。
        float3 Lsurface = float3(0.0, 0.0, 0.0);
        if (bh.hit)
        {
            if (bh.materialValid)
            {
                RtgiBakeHitShadeInput shadeIn;
                shadeIn.diffuseBase = bh.diffuseBase;
                shadeIn.hitN = bh.N;
                shadeIn.hitP = bh.P;
                shadeIn.sunDirection = push.sunDirection;
                shadeIn.sunColor = push.sunColor;
                shadeIn.ambient = push.ambient;
                shadeIn.fieldIteration = push.fieldIteration;
                shadeIn.rayFlags = push.rayFlags;
                shadeIn.instanceCount = push.instanceCount;
                shadeIn.shadowTMax = push.tMax;
                if (push.fieldIteration == 0u)
                {
                    // 基准段：命中面的出射辐亮度 = 材质 albedo × 命中处的实际入射光（债-195
                    // 根因①：不再把 baseColorFactor 当常数发射面）。与 ReSTIR init 同一个函数。
                    // 环境项不在这里加：天空已按探针的逐格可见性计入总传输，若命中面再用
                    // 未遮挡全天空 SH 就等于封闭室内漏天光（未遮挡天空只由 miss/可见性项贡献）。
                    shadeIn.fieldReady = false;
                    shadeIn.envIrradiance = float3(0.0, 0.0, 0.0);
                    shadeIn.fieldIrradiance = float3(0.0, 0.0, 0.0);
                }
                else
                {
                    // 修正段：命中面入射光 = 上一轮**场**的辐照度，出射 = albedo/π·E；
                    // 直接光/ambient/天空一个都不加（推导见本段头注释）。
                    shadeIn.fieldReady = true;
                    shadeIn.fieldIrradiance = fieldIrradianceAt(bh.P, bh.N);
                    shadeIn.envIrradiance = float3(0.0, 0.0, 0.0);
                }
                Lsurface = rtgiShadeBakeHit(shadeIn);
                if (push.fieldIteration == 0u)
                    InterlockedAdd(g_hitCounter[push.counterIndex].hits, 1u);
            }
        }
        RtgiProbeGridHitRec hitRec;
        hitRec.instPlusOne = bh.hit ? bh.instanceIndex + 1u : 0u;
        g_hitInst[base + i] = hitRec;
        {
            RtgiProbeGridUV uvRec;  // 命中 = 最终存活命中；miss = 全零（显式写，不依赖 buffer 初始化）
            uvRec.u = bh.uv.x;
            uvRec.v = bh.uv.y;
            uvRec.baryResidual = bh.baryResidual;
            uvRec.instPlusOne = hitRec.instPlusOne;
            g_uvDebug[base + i] = uvRec;
        }
        const float3 d = rd.Direction;
        for (int l = 0; l < 9; ++l)
            accSurface[l] += Lsurface * sh9Basis(l, d);
    }

    // 修正段：产物只有 accSurface（= (4π/R)Σ L_corr·Y），不写总传输/面/平面/命中表
    //（宿主按轮读回它并累加成 F_k = F0 + C1 + … + Ck；落盘名见 rtgi_bake_dump）。
    if (push.fieldIteration != 0u)
    {
        RtgiProbeGridCell corrCell;
        writeCell(corrCell, accSurface, scale);
        g_grid[probe] = corrCell;
        return;
    }

    // 总传输 = 命中面累加 + 可见天空：未遮挡天空（表 SH×Ω）减去被挡的逐格贡献。
    for (int l = 0; l < 9; ++l)
        acc[l] += accSurface[l];

    // 天空可见性：每格一根确定性可见性射线（方向/权重由 CPU 按天空表算好，逐探针共享）。
    // 放在主循环之后：不改动主循环的 RayQuery 序列；全封闭室全被挡 = 精确相消为 0。
    {
        const uint skyCells = push.skyBaseCount * push.skyCellsPerBase;
        const RtgiProbeRay r0 = g_rays[base];
        const float3 origin = float3(r0.originX, r0.originY, r0.originZ);
        for (uint c = 0u; c < skyCells; ++c)
        {
            const uint pi = kSkyVisPayloadIndex + 2u * c;
            const RtgiProbeGridPlaneTexel info = g_skyUnocc[pi];
            const RtgiProbeGridPlaneTexel w = g_skyUnocc[pi + 1u];
            const float3 dir = normalize(float3(info.r, info.g, info.b));
            RayDesc srd;
            srd.Origin = origin;
            srd.Direction = dir;
            srd.TMin = kGridTMin;
            srd.TMax = push.tMax;
            if (rtgiRayBlocked(srd, push.rayFlags, push.instanceCount))
            {
                const float3 wt = float3(w.r, w.g, w.b);
                for (int l = 0; l < 9; ++l)
                    acc[l] -= wt * sh9Basis(l, dir) / scale;
            }
        }
    }

    RtgiProbeGridCell cell;
    writeCell(cell, acc, scale);
    g_grid[probe] = cell;
    RtgiProbeGridCell cellSurface;
    writeCell(cellSurface, accSurface, scale);
    g_gridSurface[probe] = cellSurface;
    // 平面主序写第二份（纹理平面暂存；映射 = rtgi_probe_grid.slang 文件头：平面 l 每探针一段
    // = (c_l.rgb, 0)，a 恒 0 = "未接消费者"的构造性证据）。
    for (int l = 0; l < 9; ++l)
    {
        RtgiProbeGridPlaneTexel texel;
        texel.r = scale * acc[l].x;
        texel.g = scale * acc[l].y;
        texel.b = scale * acc[l].z;
        texel.a = 0.0;
        g_planes[l * push.probeCount + probe] = texel;
    }
}
