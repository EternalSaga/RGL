// ddgi_trace.comp.slang —— DDGI 每帧流水线的**第一条 pass**：一枚探针的一条射线（docs/ddgi_plan.md §4 第 1 条）。
//
// ## 形态
//
// 一线程 = (探针, 射线)。dispatch 的 x 轴 = 射线号、y 轴 = 探针线性号，输出图 `ddgi_ray_data`
// 的 texel 下标就是这两者（`int3(rayIndex, probeIndex, 0)`），所以 blend 侧不需要第二套索引换算。
// 每线程**必写**一个 texel（三条路径：正面命中 / 背面命中 / 天空），没有「本帧没写 → 下一帧
// blend 读到未初始化」的形态。
//
// ## M1-C：命中着色 = 直接光（含阴影射线） + 递归（上一帧辐照度）
//
// M1-B 的命中辐亮度只有 `baseColor` 一项（等价于「常数发射面」，与现有 SH9 烘焙同档）。本刀换成
// 一条真正的出射辐亮度：
//
//   L_hit = albedo·(1−metallic)/π · Σ_i color_i·max(0, N·L_i)·atten_i·shadow_i      // 直接光
//         + min(albedo, 0.9)/π · E_prev(P + N·normalBias, N)                          // 递归
//
//  · **能量口径逐字同 `pbr.slang::shadeLight` 的漫反射半边**（`diffuse = albedo·(1−metallic)/π`、
//    贡献 = `atten·radiance·NdotL·diffuse`，specular 不要——探针存的是漫反射辐照度）；
//    灯的面读法逐字同 `shadeLights`：`gl.params.y < 0.5` = 定向光（`L = −direction`、无衰减），
//    否则点光（线性衰减 `saturate(1 − dist/range)`）；`readLightCount() == 0` 回落 scene header
//    那枚头单灯（`count=0` 是「没有显式 Light entity」的正常形态，不回落 = 直接光整条消失）。
//  · **阴影** = 从 `P + N·shadowNormalBias` 朝 `L` 发一条 `RayQuery`，命中 = 0、未命中 = 1。
//    TMax：定向光用 `shadowTMaxDir`（= **体积 AABB 的体对角线**，CPU 侧 `ddgiShadowRayTMaxDir`；
//    出厂 3.52，而场景世界半径 1.1626 ⟹ 任意两点距离 ≤ 2.3252 < 它，**够远且不是 1e27**——
//    拿哨兵当远界会让 miss 射线把「打到天空」判成「打到无限远之外的东西」，而那条判据在
//    距离图集那边是要吃 hitT 的）；点光用**到灯的距离**（灯之后的遮挡与本像素无关）。
//  · **递归**读的是**上一帧**的两张 history 图集（`ddgi_irradiance_hist` / `ddgi_distance_hist`，
//    帧末 `ddgi_commit_*` 写入），**绝不读**本帧正在被 blend 写的那两张——同一条 dispatch 里
//    读本帧图集是 UAV 自读（本机 RGBA16F 不报 GENERAL_READ，见 docs/ddgi_plan.md §8.5），
//    跨 pass 读则是「读到的值取决于调度」的时域污染。首帧 / 历史换代那一帧 `historyValid = 0`
//    ⟹ 递归项整项按 0（新图内容未定义，读进来会被 hysteresis 以 0.97 的权重**留在图集里**
//    ~33 帧，那是「画面暗一帧」会变成「暗一秒」的形态）。
//  · `min(albedo, 0.9)` 的能量上限 = 参考实现 `RtgiShading` 那条（RTXGI SDK 的着色示例对探针
//    入射反照率夹 0.9，防递归能量不守恒）；上限值走 push（`albedoClamp`），shader 不写死。
//
// ## 三件**没做**的事（写清，别读成已做）
//
//  · **metallic 恒 0**：实例表（`RtgiProbeGridInstance`）只有顶点地址/步长/objectIndex，
//    `RtgiProbeGridColor` 只有 rgb + pad，**没有** metallic 通道可用 ⟹ 探针不认识金属。
//    接它要往烘焙的实例表里加字段（那是资产面的一刀，不是这里顺手的事）。
//  · **emissive 不加**：同上，颜色表没有自发光通道。出厂 bistro 的自发光本来也全 0。
//  · **阴影射线不做 alpha-test**：烘焙的 `rtgi_probe_grid` 对 MASK 材质会读贴图 discard，
//    本文件的**两条**射线（探针射线与阴影射线）都不做——与 M1-B 的探针射线同一条简化，
//    两条一致比一条精确更重要（树叶在两张表上要么都挡要么都不挡）。
//
// ## 命中几何法向（M1-C 新增，取法逐字同 `rtgi_surface_probe.comp.slang:85-103`）
//
// 从实例表的顶点 BDA + `CommittedPrimitiveIndex()·3·stride` 解出三角形三顶点 → 叉积得局部法向
// → 乘 `CommittedObjectToWorld3x4` 的**线性部分**进世界（场景 scale 均匀，与
// `scene.slang::worldNormal` 同一条假设）→ **翻向射线来向**（`dot(n, dir) > 0` 取反：绕序给的是
// 几何外侧，而探针要的是"射线这一侧的表面朝向"，与 G-buffer 的 frontFace 翻向同义且确定性）。
// ⚠ 这是全仓**第三处**同种取法（前两处 = 上面那份 + `rtgi_probe_grid.comp.slang` M1a 读 UV）。
// 没有抽共享是刻意的：那两处各自带落盘锚（`rtgi_surface_probe` 的记录、`rtgi_grid_hits.bin`），
// 纯搬移要逐位证明无损，而本刀已经带着一条渲染语义变更——两件事混在一起，红了分不清是谁。
// 抽共享的账挂 docs/ddgi_plan.md §9（M1-C 未做清单）。
//
// ## 命中着色与烘焙同源（AGENTS 项目哲学第 1 条）
//
//  · 命中面颜色 = `RtgiProbeGridColor` 颜色表（`RtgiBake::traceSlots()->colors`，**借**烘焙那枚槽）；
//  · 命中面几何 = `RtgiProbeGridInstance` 实例表（同一枚 `traceSlots()`，同样借）；
//  · miss 的天空辐亮度 = `rtgi_probe_grid.slang::skyCellOf` + 两张天空表（同一份两级查表实现）。
//  另建一份 = 第二个真相源，而 GI 是低频项，两份不一致只会让画面「看起来还行」。
//
// ## 🔴 射线方向：前 32 根固定、其余每帧旋转（确定性是判据的前提）
//
// `raysPerProbe` 分成两半，各取一枚 32 点的 Spherical Fibonacci 集（与参考实现
// `DDGIGetProbeRayDirection` 在 relocation 开时的取法同形）：
//  · `[0, numRaysFixed)` = **不旋转**。留给将来的 relocation/classification 做时序稳定的重估；
//  · `[numRaysFixed, raysPerProbe)` = 乘一个**每帧一个**的旋转四元数。
// 旋转由 CPU 侧「固定种子 + 帧号」的整数哈希算出（`ddgi_volume.cppm::ddgiRayRotation`），
// 经 push 进来——本文件**不读时钟**、不用随机设备 ⟹ 同输入逐位同（`just regress` 的口径）。
// 为什么必须旋转：固定方向的集合会「看见」场景的周期性结构（bistro 的地板是规则格），
// 不旋转时探针的误差随帧恒定，hysteresis 收敛到一个**有偏**的值而不是收敛到真值。
//
// ## 数据产品（与 blend 侧的契约，一处改两处要同步）
//
// `float4 = (L.rgb, hitT)`：
//  · 正面命中 → `hitT > 0`，rgb = 上面那条 L_hit；
//  · 背面命中 → `hitT = -原始值 × 0.2`（**结构常数**：负号 = 「这是背面」的标记，0.2 = 参考实现
//    那条「缩短 80% 以减弱探针在几何体内时的影响」）。blend 侧按 `a < 0` 统计背面比例并跳过它；
//    🔴 rgb 写 **0** 而不是继续写 baseColor：两条 blend pass 都不读背面样本的 rgb（辐照度那边
//    `continue`、距离那边只吃 `abs(a)`），写一个没有消费者的着色结果 = 让「这里算过了」看起来成立。
//    0 是「没算」在数据上的样子（要它参与累加的那一天，0 会立刻不对，而 baseColor 会蒙混）。
//  · miss → `hitT = 1e27`（**结构常数**：远大于任何场景距离的哨兵，参考实现同值），rgb = 天空。
//    用 1e27 而不是 0：0 会被当成「贴脸命中」，把距离图集的 mean 拉到 0，于是切比雪夫判据
//    对整枚探针恒判「被遮」——那是本项目登记的「画面只是暗一点」的无声形态。
//
// ## 绑定面（compute 侧独立号段，与 fragment 侧的 36..56 无关）
//
//   0 = TLAS（烘焙持有，**不另建**；阴影射线用的是**同一枚**，见任务书那条）
//   1 = `RtgiProbeGridColor` 颜色表（烘焙持有）
//   2 = `RtgiSkyCell` 天空细面表（烘焙持有）
//   3 = `RtgiSkyBaseFace` 天空基面表（烘焙持有）
//   4 = `RWTexture2D<float4>` 输出 `ddgi_ray_data`（RGBA32F，STORAGE 槽）
//   5 = `RtgiProbeGridInstance` 实例几何表（烘焙持有，M1-C 加：解命中法向的唯一来源）
//   6 = `ddgi_irradiance_hist`（**上一帧**辐照度图集，SAMPLED_IMAGE 槽，递归项读）
//   7 = `ddgi_distance_hist`（同上，切比雪夫可见性用）
//   8 = 探针数据（`StructuredBuffer<DdgiProbeData>`，与两条 blend 同一枚 buffer、各自号）
//  24 = `lights.slang` 的 `lightArray`（灯数组区 UBO 子范围，与 light.frag 同一枚槽）
//  22 = `scene.slang` 的 `sceneHeader`（头单灯回落：`readLightCount() == 0` 时读它）
//  35 = `scene.slang` 的 `rtgiParams`（体积 origin/extent/grid + ddgiShift，**唯一**尺寸来源）
//
// 🔴 22 与 24 是 M1-C **新读**才出现的义务：descriptor heap 的 VU 要求 SPV 接口里**每一个**
// 变量都有 mapping（`VUID-VkShaderCreateInfoEXT-flags-11292`），而「变量在不在接口里」取决于
// 有没有被读到——没读过的 `sceneHeader` 不占号、读过一次就必须给槽（实测不给 = 建 shader object
// 当场 VVL 报错并点名变量名）。
//
// 🔴 体积参数走 scene data 而不是 push：消费者（`ddgi_sample.slang`）读的就是这一份，
// 两条路径吃同一批字节 ⟹ 「探针摆在哪」不可能生产者与消费者各算一份（AGENTS 哲学第 1 条）。
// push 里只留**逐帧变**的（帧号、旋转、historyValid）与**调参/形状**（天空表形状、四枚
// 阴影与能量常数）——后者数值出处 = `ddgi_volume.cppm`，本文件一个调参都不写死。
//
// ## 🔴 取数面为什么是手写的双线性（不是 `SampleLevel`）
//
// 递归项要采样图集，而 compute shader object 经 `makeMappedCompute` **只能映射 resource heap**
// （sampler 描述符在另一座堆、步长不同）。全仓唯一给 compute 烘过 sampler 堆槽的是
// `makePerLevelComputeShader`，它按号直填、不查接口表也不接访问日志（产品代码不要用）。
// 先例 = `rtgi_history_fix`（同一条限制、同一处置）。⟹ 本文件用 4 次 `Load` 的手动双线性，
// 而**三线性/权重那套公式与消费者共用** `ddgi_irradiance_core.slang`（抄两份公式才是错）。
// wrap 语义 = REPEAT，与共享 sampler 的 addressMode 逐字同（`uv = 1` 绕回 0 的行为两侧一致）。
//
// ## 未覆盖（写不出单测的部分与替代判据）
//
// GPU 侧代码，`just test` 那层（零设备）跑不到。可测的对偶都在 CPU 侧且有单测：
// 探针世界位置 / 网格坐标反解 / 球面斐波那契 / 逐帧旋转的确定性 / 阴影远界的场景尺度对账
// = `rgl/ddgi_volume.cppm`。
// **本文件独有**的部分（`RayQuery` 追烘焙那枚 TLAS、正反面判定、miss 查天空表、命中法向解算）
// 没有零设备判据，渲染级验收 = 出图后与 sh9 臂比能量 + 与 M1-B 臂比「直接光有没有进探针」：
//   python3 tools/smoke.py shot --name ddgi_arm --start-frame 64 --set gi_source='"ddgi"'
// 实测读数、区域口径、以及"对照臂为什么要带 `--set realtime=false`" → docs/ddgi_plan.md §8/§9。

import rtgi_probe_grid;      // RtgiProbeGridColor / RtgiProbeGridInstance / 两张天空表 / skyCellOf
import scene;                // RtgiParamsBlock（binding 35）+ readRtgiParams + readSceneLight
import lights;               // GpuLight / readLightCount / readGpuLight（binding 24）
import ddgi_volume;          // ddgiProbeWorldPos（网格坐标 → RT 原点空间的世界位置）
import ddgi_rays;            // ddgiRayDirection（与两条 blend pass **同一份**方向集）
import ddgi_probe_data;      // DdgiProbeData（取数面的 probe 方法要返回它）
import ddgi_irradiance_core; // IDdgiAtlasFetch / ddgiSampleIrradianceAt（递归项的采样核心）

/// push constant。布局契约不在这里：登记进 `rgl_reflect_compute_push` 后由**生成物**自带
/// `sizeof`/逐字段 `offsetof` 的 static_assert（先例 = `RtgiTracePush` 那段文件头说的同一条理由）。
struct DdgiTracePush
{
    uint  frameIndex;       // 帧号（旋转的输入之一，确定性前提）
    uint  probeCount;       // 探针总数（= dispatch y 轴的上界守卫）
    uint  raysPerProbe;     // 每探针射线数（= dispatch x 轴的上界守卫）
    uint  numRaysFixed;     // 其中固定不旋转的前缀长度
    uint  skyBaseCount;     // 天空表基面数（= env_sh::kSkyTableBaseFaces）
    uint  skyCellsPerBase;  // 每基面细面数（= env_sh::kSkyTableCellsPerBase）
    uint  instanceCount;    // 实例几何表长度（法向解算的越界守卫，M1-C）
    uint  historyValid;     // 0 = 首帧 / 历史图换代 ⟹ 递归项整项按 0（M1-C）
    float tMax;             // 探针射线远界（与实时链同一枚占位口径，见节点体那条 ⚠）
    float shadowTMin;       // 阴影射线自交地板（数值出处 = ddgi_volume.cppm）
    float shadowTMaxDir;    // 定向光阴影射线远界 = 体积体对角线（场景尺度，见文件头）
    float shadowNormalBias; // 阴影射线起点沿法向的抬升（与采样用的 normalBias 不同值、不同病）
    float albedoClamp;      // 递归项的反照率能量上限（参考实现同值 0.9）
    float rotationX;        // 每帧旋转四元数 .xyz（CPU 由固定种子 + 帧号算）
    float rotationY;
    float rotationZ;
    float rotationW;
};

[[vk::binding(0, 0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1, 0)]] StructuredBuffer<RtgiProbeGridColor> g_colors;
[[vk::binding(2, 0)]] StructuredBuffer<RtgiSkyCell> g_skyCells;
[[vk::binding(3, 0)]] StructuredBuffer<RtgiSkyBaseFace> g_skyBase;
[[vk::binding(4, 0)]] RWTexture2D<float4> g_out;
[[vk::binding(5, 0)]] StructuredBuffer<RtgiProbeGridInstance> g_instances;
[[vk::binding(6, 0)]] Texture2D<float4> g_irrHist;
[[vk::binding(7, 0)]] Texture2D<float4> g_distHist;
[[vk::binding(8, 0)]] StructuredBuffer<DdgiProbeData> g_probeData;

[[vk::push_constant]] DdgiTracePush push;

// 自交地板：与烘焙 `kGridTMin`、实时链 `kTraceTMin` 同一个 1mm 口径（权威位图在
// rtgi_probe.comp.slang 文件头）。探针常常**就在几何体内**，没有地板会立刻命中自己出发的面。
static const float kTraceTMin = 0.001;
// VkRayFlagsKHR 的 NONE 位（恒 0 = 不赌绕序，同实时链那条）。
static const uint kTraceRayFlagsNone = 0u;
// miss 的距离哨兵（结构常数，含义见文件头「数据产品」那条）。
static const float kMissHitT = 1e27;
// 背面命中的距离缩短系数（参考实现同值；负号本身是标记，0.2 是「减弱」）。
static const float kBackfaceScale = 0.2;
// π：Lambert 的 1/π 与递归项的 1/π 都用它。**不是调参**，是单位换算（E ↔ L）的定义，
// 与 `pbr.slang` 里写死的 `3.14159265` 同一个数（那边是逐字面量，这里也是）。
static const float kPi = 3.14159265358979323846;
// 探针不认识金属：实例表与颜色表都没有 metallic 通道（文件头「没做的三件事」第 1 条）。
// 写成具名常量而不是把 `(1.0 - 0.0)` 消掉，是为了让「这里本该有个通道而今天没有」留在代码里。
static const float kHitMetallic = 0.0;

/// 手动双线性（4 次 `Load`）——本文件的取数面为什么不能是 `SampleLevel` → 文件头那条 🔴。
///
/// 口径与硬件 LINEAR + **REPEAT** 逐字同：纹素中心式 `uv·size − 0.5`、双线性权重 = 小数部分、
/// 越界取模绕回（`uv = 1` 两侧都给「最后一枚与第 0 枚各一半」）。取模前先减后模而不是
/// `saturate` 钳边：钳边会把图集对边两枚纹素混在一起，而 REPEAT 是**绕**过去——两者在
/// `uv` 恰好越界的那半格上给不同的值，这里选硬件那一侧（消费者用硬件，两侧不一致就是
/// 「成片与探针各自解释同一张图」，正是本项目登记的无声形态）。
float4 ddgiBilinearLoad(Texture2D<float4> t, float2 uv)
{
    int2 size;
    t.GetDimensions(size.x, size.y);
    const float2 st = uv * float2(size) - float2(0.5, 0.5);
    const int2 base = int2(floor(st));
    // 变量名不叫 `frac`：那是 Slang/HLSL 的内建函数名，同名局部量会把它遮掉
    //（本函数今天不调 `frac()`，但遮了就是给后来人埋一颗"这里为什么调不到 frac"的雷）。
    const float2 fracW = st - float2(base);
    const int2 q0 = ((base + int2(0, 0)) % size + size) % size;
    const int2 q1 = ((base + int2(1, 0)) % size + size) % size;
    const int2 q2 = ((base + int2(0, 1)) % size + size) % size;
    const int2 q3 = ((base + int2(1, 1)) % size + size) % size;
    const float4 r0 = lerp(t.Load(int3(q0, 0)), t.Load(int3(q1, 0)), fracW.x);
    const float4 r1 = lerp(t.Load(int3(q2, 0)), t.Load(int3(q3, 0)), fracW.x);
    return lerp(r0, r1, fracW.y);
}

/// 递归项的取数面（trace 版）：读**上一帧**的两张 history 图集 + 探针数据。
/// 与消费者的 `DdgiHardwareAtlas` 只差取数方式与读哪张图，公式在核心里只有一份。
struct DdgiHistoryAtlas : IDdgiAtlasFetch
{
    StructuredBuffer<DdgiProbeData> probes;

    float3 irradiance(float2 uv)
    {
        return ddgiBilinearLoad(g_irrHist, uv).rgb;
    }
    float2 distanceMeanMeanSq(float2 uv)
    {
        return ddgiBilinearLoad(g_distHist, uv).rg;
    }
    DdgiProbeData probe(int index)
    {
        return probes[index];
    }
}

/// 命中点的**几何法向**（RT 原点空间，已翻向射线来向）。取法与理由 → 文件头那条。
///
/// @param o2w 命中实例的 object→world，由调用点从 `CommittedObjectToWorld3x4()` 取好传进来——
///        RayQuery 是句柄型局部量，传不进函数，而**矩阵**传得进，所以这里不需要全局变量。
/// @return 退化三角形（叉积 = 0）时返回 (0,0,0)：`normalize` 出 NaN 会顺着
///         `N·L` 把整条射线的辐亮度变成 NaN，而 NaN 不进 VVL、也不进切比雪夫的分母护栏
///         ——它会把一枚探针的图集格子污染掉。返回 0 让这一条射线的直接光整项为 0，
///         递归项因 `octEncode(0)` 退化到 tile 中心，都是「这一条不贡献」而不是「整枚坏掉」。
float3 ddgiHitNormal(uint instanceIndex, uint primitiveIndex, float3 rayDir, float3x4 o2w)
{
    if (instanceIndex >= push.instanceCount)
        return float3(0.0, 0.0, 0.0);  // 实例表长度 = 颜色表长度（装配期对账），越界 = 排布坏了
    const RtgiProbeGridInstance gi = g_instances[instanceIndex];
    const uint64_t vaddr
        = (uint64_t(gi.vertexAddressHi) << 32) | uint64_t(gi.vertexAddressLo);
    const uint stride = gi.vertexStride;
    // 顶点基址 = 池 BDA + primitiveIndex·3·stride（去索引展开，triangleCount·3 顶点，
    // 与 rtgi_probe_grid.comp.slang M1a / rtgi_surface_probe 同一条寻址；顶点是**局部空间**）。
    const uint64_t vb = vaddr + uint64_t(primitiveIndex * 3u) * uint64_t(stride);
    const float3 p0 = *(float3*)(uint64_t(vb));
    const float3 p1 = *(float3*)(uint64_t(vb + uint64_t(stride)));
    const float3 p2 = *(float3*)(uint64_t(vb + 2u * uint64_t(stride)));
    const float3 e1 = p1 - p0;
    const float3 e2 = p2 - p0;
    const float3 nl = cross(e1, e2);
    const float len2 = dot(nl, nl);
    if (len2 <= 0.0)
        return float3(0.0, 0.0, 0.0);  // 退化三角形（先判再除：不赌"资产里没有退化三角形"）
    const float3 inv = rsqrt(len2);
    const float3 nlUnit = nl * inv;
    // 局部 → 世界（RT 原点空间）：只吃实例矩阵的线性部分（行收缩，平移列不参与）。
    float3 nw = o2w[0].xyz * nlUnit.x + o2w[1].xyz * nlUnit.y + o2w[2].xyz * nlUnit.z;
    const float wlen2 = dot(nw, nw);
    if (wlen2 <= 0.0)
        return float3(0.0, 0.0, 0.0);  // 实例矩阵奇异（缩放为 0 的实例）
    nw *= rsqrt(wlen2);
    // 🔴 翻向射线来向：dot > 0 = 法向背对射线来向 ⟹ 取反（与 G-buffer 的 frontFace 翻向同义）。
    if (dot(nw, rayDir) > 0.0)
        nw = -nw;
    return nw;
}

/// 一条从命中点朝光源去的可见性：命中 = 0（被遮），未命中 = 1（可见）。
///
/// 起点抬 `shadowNormalBias` 沿法向 + TMin 地板：命中点**就在**几何表面上，不抬就立刻打到自己。
/// 不做 alpha-test（文件头「没做的三件事」第 3 条：与探针射线一致）。
float ddgiShadowTerm(float3 P, float3 N, float3 L, float farT)
{
    RayDesc sd;
    sd.Origin = P + N * push.shadowNormalBias;
    sd.Direction = L;
    sd.TMin = push.shadowTMin;
    sd.TMax = farT;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_tlas, kTraceRayFlagsNone, 0xFFu, sd);
    q.Proceed();
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : 1.0;
}

/// 命中点的**直接光**出射辐亮度（漫反射半边，能量口径 → 文件头 M1-C 那条）。
///
/// @param P 命中点（**RT 原点空间**，与 TLAS 同原点）
/// @param PForLights 同一个点的**渲染相对**坐标（灯位是渲染相对空间，与 light.frag 同源同口径；
///                   定向光不读它，只有点光要算「到灯的距离」）
/// @param N 已翻向的单位几何法向
/// @param albedo 命中实例的 baseColor（线性域）
float3 ddgiDirectRadiance(float3 P, float3 PForLights, float3 N, float3 albedo)
{
    const float3 diffuse = albedo * (1.0 - kHitMetallic) / kPi;
    float3 sum = float3(0.0, 0.0, 0.0);
    const uint n = readLightCount();
    if (n == 0)
    {
        // 回落 scene header 的头单灯（逐字同 `pbr.slang::shadeLights` 的 count==0 分支：
        // 「没有显式 Light entity」是出厂场景的正常形态，不回落 = 直接光整条静默消失）。
        const SceneLight sl = readSceneLight();
        const float3 L = -sl.direction;
        sum = sl.color * max(0.0, dot(N, L)) * ddgiShadowTerm(P, N, L, push.shadowTMaxDir);
    }
    else
    {
        for (uint i = 0u; i < n; ++i)
        {
            const GpuLight gl = readGpuLight(i);
            float3 L;
            float atten = 1.0;
            float farT = push.shadowTMaxDir;
            if (gl.params.y < 0.5)  // 定向光：照射方向 = -direction，无衰减
            {
                L = -gl.direction.xyz;
            }
            else                    // 点光：指向光源，线性衰减 clamp(1 - dist/range)
            {
                const float3 toLight = gl.position.xyz - PForLights;
                const float dist = length(toLight);
                L = toLight / max(dist, 1e-4);
                atten = gl.params.x > 0.0 ? saturate(1.0 - dist / gl.params.x) : 0.0;
                farT = dist;  // 灯**之后**的遮挡与这条射线无关（远界 = 到灯的距离）
            }
            if (atten <= 0.0)
                continue;
            sum += gl.color.rgb * max(0.0, dot(N, L)) * atten
                 * ddgiShadowTerm(P, N, L, farT);
        }
    }
    return diffuse * sum;
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与装饰器申报的 RgComputeDesc::workgroup 逐字一致
void main(uint3 tid : SV_DispatchThreadID)
{
    // 越界守卫：dispatch 覆盖 (raysPerProbe × probeCount)，两轴都由 CPU 侧按 8 的倍数向上取整
    // 的组数发出（256 与 2048 都是 8 的倍数 ⟹ 今天不触发），守卫是给「换 raysPerProbe 参数」的
    // 将来留的——越界写 storage image 是内存破坏，VVL 未必抓到（同 rtgi_trace 那条理由）。
    if (tid.x >= push.raysPerProbe || tid.y >= push.probeCount)
        return;

    // 探针线性号 → 网格坐标（与图集 tile 铺法同轴，CPU 对偶 = ddgiProbeCoord）。
    const int3 counts = int3(readRtgiParams().grid.yzw);
    const int probeIndex = int(tid.y);
    const int band = counts.x * counts.y;
    const int3 coord = int3(probeIndex % counts.x, (probeIndex / counts.x) % counts.y,
        probeIndex / band);

    // 射线原点 = 探针世界位置（**RT 原点空间**，与 TLAS 同一原点）。口径与消费者逐字同：
    // centerRt = (aabbMin − 渲染原点) + extent·0.5 + (渲染原点 − RT 原点)，spacing = extent/(counts−1)。
    const RtgiParamsBlock g = readRtgiParams();
    const float3 fcounts = g.grid.yzw;
    const float3 spacing = g.extent.xyz / max(fcounts - float3(1.0, 1.0, 1.0), float3(1.0, 1.0, 1.0));
    const float3 centerRt = g.origin.xyz + g.extent.xyz * 0.5 + g.ddgiShift.xyz;
    // 🔴 **M3：射线原点 = 网格位置 + relocation 偏移**（偏移单位 = 一个 spacing，契约
    // → `ddgi_probe_data.slang` 头注释；生产者 = 启动期 `ddgi_relocate.cppm`）。
    // 漏加这一项的形态值得写下来：探针明明被挪出了几何，射线却仍在原来的位置打背面，
    // 而启动日志的 moved 计数**照样非零** ⟹ 症状是"relocation 跑了但没效果"，只有画面
    // 上看得出来的那种错，编译器与 VVL 都不出声。
    const DdgiProbeData probeData = g_probeData[probeIndex];
    const float3 origin = ddgiProbeWorldPos(coord, centerRt, spacing, counts)
        + float3(probeData.offsetX, probeData.offsetY, probeData.offsetZ) * spacing;

    RayDesc rd;
    rd.Origin = origin;
    rd.Direction = ddgiRayDirection(tid.x, push.raysPerProbe, push.numRaysFixed,
        float4(push.rotationX, push.rotationY, push.rotationZ, push.rotationW));
    rd.TMin = kTraceTMin;
    rd.TMax = push.tMax;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_tlas, kTraceRayFlagsNone, 0xFFu, rd);
    q.Proceed();

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        const uint idx = q.CommittedInstanceIndex();
        const float hitT = q.CommittedRayT();
        // 背面命中：只留标记，不做着色（rgb 为什么写 0 → 文件头「数据产品」那条）。
        if (!q.CommittedRayFrontFace())
        {
            g_out[int2(int(tid.x), int(tid.y))] = float4(0.0, 0.0, 0.0, -hitT * kBackfaceScale);
            return;
        }
        // 命中面颜色 = 实例 baseColor（与烘焙同源）。不越界的构造性保证逐字同
        // `rtgi_trace.comp.slang` 那段（实例数组长度 = 颜色表长度），动态实例进 TLAS 时
        // 要连那边一起补上界。
        const float3 albedo = float3(g_colors[idx].r, g_colors[idx].g, g_colors[idx].b);
        const float3 P = rd.Origin + rd.Direction * hitT;
        const float3 N = ddgiHitNormal(idx, q.CommittedPrimitiveIndex(), rd.Direction,
            q.CommittedObjectToWorld3x4());
        // 灯位是**渲染相对**空间（与 light.frag 同一个来源），命中点是 RT 原点空间 ⟹ 换空间。
        const float3 PForLights = P - g.ddgiShift.xyz;
        // 递归项：命中点自己**上一帧**的辐照度（沿法向抬采样用的 normalBias，与消费者同值同病）。
        float3 ePrev = float3(0.0, 0.0, 0.0);
        if (push.historyValid != 0u)
        {
            DdgiHistoryAtlas fetch;
            fetch.probes = g_probeData;
            ePrev = ddgiSampleIrradianceAt(P + N * g.ddgiParams.y, N, fetch);
        }
        const float3 direct = ddgiDirectRadiance(P, PForLights, N, albedo);
        const float3 recursive = min(albedo, push.albedoClamp) / kPi * ePrev;
        g_out[int2(int(tid.x), int(tid.y))] = float4(direct + recursive, hitT);
        return;
    }

    // miss = 天空。查表本体与烘焙/实时链**共用** `skyCellOf`（两级查表只有一份实现）。
    // 定位哨兵按 0 处理（同实时链那条：烘焙侧的硬失败已保证表覆盖全部方向）。
    float3 sky = float3(0.0, 0.0, 0.0);
    const uint cell = skyCellOf(rd.Direction, push.skyBaseCount, push.skyCellsPerBase,
        g_skyBase, g_skyCells);
    if (cell != kSkyLocateMiss)
    {
        const RtgiSkyCell sc = g_skyCells[cell];
        sky = float3(sc.meanR, sc.meanG, sc.meanB);
    }
    g_out[int2(int(tid.x), int(tid.y))] = float4(sky, kMissHitT);
}
