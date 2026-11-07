// ddgi_irradiance_core.slang —— DDGI 体积采样的**共享核心**：三线性 8 角 + wrap shading + 切比雪夫。
//
// ## 为什么这是一条缝（拆的判据 = 有两个取数面不同的消费者，不是文件余量）
//
// M1-B 时这份公式整段住在 `ddgi_sample.slang`，因为只有**一个**消费者（成片 light/transparent）。
// M1-C 起有了第二个：`ddgi_trace.comp.slang` 的**递归项**要采样**上一帧**的图集
// （`docs/ddgi_plan.md §4` 第 1 条）。两个消费者对「怎么从图集拿一个 texel」的要求不同：
//
//  · 消费者侧 = 图形管线条目，能映射 sampler heap ⟹ 硬件双线性（`SampleLevel` + 共享 LINEAR sampler）；
//  · trace 侧 = **compute shader object**，`makeMappedCompute` 只烘 **resource heap** 的槽
//    （`shader.cppm::createMappedCompute` 里 `heapOffset = slot × descriptorSize` 用的是
//    **资源堆**的槽步长；sampler 描述符在**另一座堆**、步长不同）。全仓唯一给 compute 烘过
//    sampler 堆槽的地方是 `makePerLevelComputeShader`（env_prefilter / mip_gen），它走的是
//    按号直填的私有路径 + `samplerDescriptorSize`，而那条路径**不查接口表、不接访问日志**
//    （`shader.cppm` 头注释明写「产品代码不要用」）。先例 = `rtgi_history_fix`：同一道限制，
//    同一处置（`rtgi_volume_field.slang` 文件头那条「compute shader object 无法映射 sampler
//    heap」+ 它的手动三线性）。
//
// ⟹ 取数方式**必须**是参数，而三线性/wrap/切比雪夫那套权重合成**必须**只有一份：抄两份的
// 后果是两条 GI 路径（成片读的、探针递归的）在权重上分叉，而分叉的表现是「GI 略微不同」——
// 本项目反复登记的无声形态。Slang 的 `interface` + 泛型实参在这里够用（本机 slangc 实测：
// 跨模块的接口一致性检查、把 `Texture2D` 当函数参数、结构体字段持 sampler 全部可编）。
//
// ## 入参口径：已加偏置的 **RT 原点空间**位置
//
// 核心只认「查询点在哪个空间」，不做任何偏置与平移：
//  · 消费者传 `P(渲染相对) + ddgiShift + N·normalBias + cameraToSurface·surfaceBias`；
//  · trace 传 `命中点(RT 原点) + N·shadowNormalBias`（命中点本来就在 RT 原点空间，与 TLAS 同原点）。
// 把偏置留在调用方 = 两个消费者对「抬多少」各有道理（一个治自遮挡、一个治探针贴面自交），
// 而**空间**只有一个真相源（`ddgiShift` 那三个分量）。
//
// ## 返回 E 的换算链与算法逐条（M1-B 原文，权威说明仍在 `ddgi_sample.slang` 文件头）
//
//   图集里的值 = Σ(cosθ·L) / (2·Σcosθ) → 本函数返回 加权均值 × 2π → 净效果 π·余弦加权均值(L) = E
//   ① 三线性 8 角（`ddgiBaseProbeCoords` 已钳到 `[0, counts−2]`）
//   ② 每角权重顺序即契约：wrap shading → 切比雪夫 → 保底 → 非零下界 → 小权重压碎 → 三线性
//   ③ 切比雪夫只在 `v > 0`（被遮）时打折；距离图集存**原始** mean/mean²，这里不乘 2
//   ④ 探针偏移与状态**按存在的形态读**（本段 CPU 侧恒写 (0,0,0,ACTIVE) ⟹ 两项恒等/全通过）
//
// ## 未覆盖
//
// GPU 侧代码，`just test`（零设备）跑不到；它的纯算术对偶（八面体、tile 铺法、三线性系数、
// 探针线性号）住 `rgl/ddgi_volume.cppm` 并有单测。渲染级判据 = 两条消费者各自出图对照
// （口径与命令 → `ddgi_sample.slang` / `ddgi_trace.comp.slang` 的文件头 + docs/ddgi_plan.md §8.1）。

import scene;            // RtgiParamsBlock / readRtgiParams
import ddgi_octahedral;  // ddgiOctEncode（方向 → 八面体坐标）
import ddgi_volume;      // ddgiBaseProbeCoords / ddgiProbeWorldPos / ddgiProbeUv
import ddgi_probe_data;  // DdgiProbeData / kDdgiProbeStateInactive

/// 图集取数面：两个实现（消费者 = 硬件 `SampleLevel`，trace 递归 = 手动双线性 `Load`），
/// 差别只在**怎么拿 texel**、以及**读哪一张图**（消费者读本帧图集，trace 读上一帧的 history），
/// 不在权重合成。UV 口径两侧同一条：图集全局 UV（`ddgiProbeUv` 的返回值，已 saturate）。
///
/// 🔴 `probe` 也在接口里，不是凑数：探针数据是**同一枚 buffer**，但两个消费者用的是**各自的
/// binding 号**（55 / 8）——heap 映射按 binding 号烘，号不同就是不同的资源声明。把它留在核心
/// 里写死一个号 = 逼着 trace 也去映射 55 号，而那条 binding 在 trace 的 SPV 里根本没声明过。
interface IDdgiAtlasFetch
{
    /// 辐照度图集（RGBA16F 线性）在 `uv` 处的值
    float3 irradiance(float2 uv);
    /// 距离图集（RG16F）在 `uv` 处的 (mean, mean²)
    float2 distanceMeanMeanSq(float2 uv);
    /// 探针数据（relocation 偏移 + 状态），按探针线性号取
    DdgiProbeData probe(int index);
}

/// 切比雪夫分母的 0/0 护栏。只在「被遮且 variance 恰为 0」时起作用（v>0 时 variance+v² 已 > 0），
/// 取 1e-4 与参考实现同量级——它是**结构常数**，不是调参。
static const float kChebyshevEps = 1e-4;
/// wrap shading 的地板（参考实现同值）。0.2 而不是 0：全背对时权重不归零，否则薄物体背面全黑。
static const float kWrapFloor = 0.2;
/// 「没有任何探针可见」时的兜底权重（参考实现同值）。
static const float kVisibilityFloor = 0.05;
/// 权重的非零下界：压碎那一步要吃 `w³`，w = 0 会让它变成 0/0 形态的退化。
static const float kWeightEps = 1e-6;
/// 小权重压碎的阈值与压碎式（`w *= w³/threshold²` 在阈值处**连续**，直接 `w *= w²` 会断）。
static const float kCrushThreshold = 0.2;

/// 探针线性号 ↔ 网格坐标的**唯一**映射（与图集 tile 铺法同轴，CPU 对偶 =
/// `ddgi_volume.cppm::ddgiProbeIndex`，两边同式的理由在那边）。图集 V 轴 = `x + y·countsX`
/// 是一带内的行号、U 轴 = z 是带号 ⟹ 线性号 = 行号 + 带号·(countsX·countsY)。
int ddgiSampleProbeIndex(int3 coord, int3 counts)
{
    return coord.x + coord.y * counts.x + coord.z * counts.x * counts.y;
}

/// **RT 原点空间**、已加偏置的查询点 `biasedPRt` + 单位法向 `N` → DDGI 体积给的**辐照度 E**。
///
/// @param biasedPRt 查询点（RT 原点空间，与 TLAS / 探针位置同原点；偏置由调用方加，理由见文件头）
/// @param N 单位法向。既当 wrap shading 的判据，也当辐照度图采样方向（`octEncode(N)`）。
/// @param fetch 取数面（消费者 = 硬件双线性，trace 递归 = 手动双线性）
/// @return 辐照度 E（线性、未除 π）。体积外被钳到边界探针（`ddgiBaseProbeCoords` 那条），
///         全探针不可见时返回 0（`sumW` 为 0 的早退）。
float3 ddgiSampleIrradianceAt<F : IDdgiAtlasFetch>(float3 biasedPRt, float3 N, F fetch)
{
    const RtgiParamsBlock g = readRtgiParams();
    const float3 counts = g.grid.yzw;
    const int3 countsI = int3(counts);
    // 体积中心（RT 原点空间）：scene data 的 origin 是 `aabbMin − 渲染原点`，加回 shift
    // （渲染原点 − RT 原点）就换到 RT 原点空间。spacing 由 extent/(counts−1) 现算——
    // 与 CPU 侧 `makeDdgiVolumeDesc` 同式，但**吃的是同一份 scene data**（origin/extent/grid），
    // 不是第二个数值来源；改网格只改配置，两侧一起走。
    const float3 spacing = g.extent.xyz / max(counts - float3(1.0, 1.0, 1.0), float3(1.0, 1.0, 1.0));
    const float3 centerRt = g.origin.xyz + g.extent.xyz * 0.5 + g.ddgiShift.xyz;

    float3 alpha;
    const int3 base = ddgiBaseProbeCoords(biasedPRt, centerRt, spacing, countsI, alpha);

    // 辐照度图的采样方向对每一角都一样（= N），但 **UV 不一样**（每角一枚 tile）
    // ⟹ 八面体坐标提到循环外、`ddgiProbeUv` 留在循环内（参考实现两次都重复算，前者是纯冗余）。
    const float2 octIrr = ddgiOctEncode(N);

    float3 sumE = float3(0.0, 0.0, 0.0);
    float sumW = 0.0;
    for (uint i = 0u; i < 8u; ++i)
    {
        // bit0 = x、bit1 = y、bit2 = z（与参考实现同序；顺序变了 = 浮点累加序变了）
        const int3 off = int3(int(i), int(i) >> 1, int(i) >> 2) & int3(1, 1, 1);
        const int3 coord = base + off;
        const DdgiProbeData probeData = fetch.probe(ddgiSampleProbeIndex(coord, countsI));
        if (probeData.state == kDdgiProbeStateInactive)
            continue;

        // 探针位置 = 格点位置 + relocation 偏移（本段恒 0，形态按 M3 的样子写）
        const float3 probePos = ddgiProbeWorldPos(coord, centerRt, spacing, countsI)
            + float3(probeData.offsetX, probeData.offsetY, probeData.offsetZ) * spacing;
        const float3 posToProbe = probePos - biasedPRt;
        const float dist = length(posToProbe);
        const float3 unitToProbe = posToProbe / max(dist, 1e-6);

        // ②-a wrap shading：背对探针不整枚剔除，只打折（小细节会把「剔除法」逼到零探针）
        const float wrap = (dot(unitToProbe, N) + 1.0) * 0.5;
        float weight = wrap * wrap + kWrapFloor;

        // ②-b 切比雪夫可见性：距离图集按「探针 → 表面」方向查该方向的遮挡距离
        const float2 octDist = ddgiOctEncode(-unitToProbe);
        const float2 uvDist = saturate(ddgiProbeUv(coord, octDist, int(g.ddgiTexels.z),
            int(g.ddgiTexels.w), countsI.x, countsI.y, countsI.z));
        const float2 meanMeanSq = fetch.distanceMeanMeanSq(uvDist);
        if (dist > meanMeanSq.x)
        {
            const float v = dist - meanMeanSq.x;
            const float variance = abs(meanMeanSq.x * meanMeanSq.x - meanMeanSq.y);
            float chebyshev = variance / max(variance + v * v, kChebyshevEps);
            chebyshev = chebyshev * chebyshev * chebyshev;  // 立方增对比
            weight *= max(kVisibilityFloor, chebyshev);
        }

        // ②-c 小权重压碎：对数感知下「一点点可见」也会显形，压掉但保持阈值处连续
        weight = max(kWeightEps, weight);
        if (weight < kCrushThreshold)
            weight *= (weight * weight * weight) / (kCrushThreshold * kCrushThreshold);

        // ②-d 三线性权重（`max(0.001, ...)`：退化到 0 的轴不能让整角消失）。
        // `select(test, a, b)` = test ? a : b（Slang 的参数序），off 的分量只有 0/1 两态。
        const float3 trilinear = max(float3(0.001, 0.001, 0.001),
            select(float3(off) > float3(0.0, 0.0, 0.0), alpha,
                float3(1.0, 1.0, 1.0) - alpha));
        weight *= trilinear.x * trilinear.y * trilinear.z;

        // 辐照度 UV 按**这一角**的 tile 定位（每角一枚 tile，八面体方向才是恒量）
        const float2 uvIrr = saturate(ddgiProbeUv(coord, octIrr, int(g.ddgiTexels.x),
            int(g.ddgiTexels.y), countsI.x, countsI.y, countsI.z));
        // 🔴 **候选修法（本刀实验，未定案）**：整枚 tile 全 0 = 「没有数据」，不是「辐照度是 0」。
        // 主动跳过它，而不是让它以 0 参与加权平均。
        // 为什么这条与上面的 `state == INACTIVE` 剔除**不是重复**：relocation 只把探针挪出几何或
        // 判死，仍有探针是 **ACTIVE 却整枚没写出**（`probeInGeometry` 跳过 = 保持历史，而首帧
        // 初始化之后历史从 0 起 ⟹ 保持 0 = 永久 0）。上一阶段的对照证明**枚数不是驱动量**：
        // 把上限从 0.45² 放宽到 1.0² 让全 0 探针 82→54，屏幕黑带 8.27%→8.32% 不动，
        // 而「ACTIVE 且全 0」的枚数 44→46 基本没变 ⟹ 要治的是**采样侧把它当 0 平均**。
        // ⚠ 八枚**全**为零时 `sumW <= 0` 那条早退返回 0，与改前（sumE=0 / sumW>0 → 0）**同值**
        //   ⟹ 本改动不会新增「整块黑」的形态，只在「部分角为零」时停止把均值往下拖。
        const float3 E = fetch.irradiance(uvIrr);
        if (all(E == float3(0.0, 0.0, 0.0)))
            continue;
        sumE += weight * E;
        sumW += weight;
    }
    if (sumW <= 0.0)
        return float3(0.0, 0.0, 0.0);

    // 归一化后 ×2π：图集存的是「除过 2·Σw 的余弦加权均值」，乘回半球面积才是辐照度（文件头）。
    // 🔴 外面套一层 `ddgiSanitizeIrradiance`（债-189，**兜底，不是根因**）：辐照度按定义非负，
    // 而这里读的是图集——图集脏时 `sumE` 直接就是负值。消费端也要兜的**理由**是这条返回值有
    // 两个消费者、坏的方向不同：light.frag 拿它做 GI（负值 = **减光**，实测把帧 64 均值从
    // 「采样恒 0」的 67.1083 压到 38.0402），trace 的递归拿它做 `ePrev`（脏值回灌图集并被
    // hysteresis 0.97 钉住）。根因侧的护栏在 `ddgi_blend_irradiance` 的写回处（同一个函数），
    // 本行只保证「即使上游又脏了，也不会把画面推到比没有 GI 还暗」。
    // 来源定位读数 → `docs/ddgi_plan.md` §8.13。
    return ddgiSanitizeIrradiance((sumE / sumW) * (2.0 * 3.14159265358979323846));
}
