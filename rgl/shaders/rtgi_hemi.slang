// rtgi_hemi.slang —— 余弦加权半球采样的**唯一实现**（可 import 的叶子模块）。
//
// ## 为什么这是一条缝（不是"顺手抽个函数"）
//
// 同一个方向序列被**两条**生产链消费：
//  - `rtgi_trace.comp.slang`（现有实时链，每像素 `kRaysPerPixel` 条）；
//  - `restir_init.comp.slang`（ReSTIR spike，每像素 K 条候选）。
//
// 两侧必须取**同一条低差异序列的同一批点**，否则「ReSTIR 臂 vs trace 臂」的读数差里混着
// 「换了方向集」这一项，那条对比就不成立（而"复用对波纹有没有效"正是这个 spike 唯一要答的问题）。
// 在 restir 里再抄一份 `cosineHemiDir` = 第二个真相源：改一侧忘另一侧不报错，症状是"两条链的
// 噪声量级差一点，说不清是算法还是采样"。先例逐字 = `rtgi_probe_grid.slang::skyCellOf`
// （查表本体从 trace 抽出来给烘焙与实时两家共用，trace 文件头那条 ⑥ 记的就是这次搬移的理由）。
//
// 🔴 **本文件是纯搬移，一个算术 bit 未动**（从 `rtgi_trace.comp.slang` 逐字迁来：`hashU` /
// `u01` / `cosineHemiDir` 与 R2 三枚常数）。无损性的机器证据 = 出厂实时档逐位锚
// `a7f66306a94ffb6e…`（`rtgi.realtime=true` + `rtgi.restir=false`，`--start-frame` 口径）
// 在搬移前后逐位相同——锚红即搬错，**不许**重立锚。
//
// ## 叶子模块纪律（逐字照 `rtgi_units.slang`）
//
// 不 import 任何其它 shader 模块 ⟹ 消费者不会因本文件引入新的绑定/依赖边。
// 本文件**不出现 π**（余弦采样的 pdf = cosθ/π，而 π 的相消发生在权重侧，不在方向侧；
// 契约原文 → `rtgi_trace.comp.slang` 文件头那条 ⚠）。

// R2 低差异序列（Roberts 2018，plastic constant ρ = 1.3247179572447460 的有理无关幂）：
// α = 1/ρ、β = 1/ρ²。与 `rtgi_bake.cppm::gridGoldenRay` 用的是**同一对无理数**——那边是 Kronecker
// 序列的二维版，两侧共用同一组常数意味着"烘焙的方向集"与"实时的方向集"在同一个序列上取点，
// 拿烘焙值做时域先验时不必再证一次两套方向的可比性。
static const float kR2Alpha = 0.75487766624669276f;
static const float kR2Beta  = 0.56984029099805323f;
static const float kTwoPi   = 6.283185307179586476925286766559;

/// 整数哈希 → [0,1)（Cranley–Patterson 旋转的每像素随机平移源）。
/// 纯整数运算 ⟹ 逐位确定（跨驱动/跨机器同值；浮点的 hash 会把确定性交给编译器的融合策略）。
uint hashU(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

/// Jenkins 整数 hash（规格 §5.1/§5.2 的 `uniformRandomNumber = JenkinsHash(frameIndex)`）。
///
/// 消费者 = DI temporal 的 **permutation sampling**：`uniformRandomNumber =
/// jenkinsHash(frameIndex)`（规格 §4.2 / §5.1 的 `uniformRandomNumber`）。
/// 逐位确定性（纯整数），与本文件的 `hashU` 是**两条不同**的流（一个喂采样序列、一个喂
/// permutation 地址），不要互相替换。
uint jenkinsHash(uint a)
{
    a = (a + 0x7ed55d16) + (a << 12);
    a = (a ^ 0xc761c23c) ^ (a >> 19);
    a = (a + 0x165667b1) + (a << 5);
    a = (a + 0xd3a2646c) ^ (a << 9);
    a = (a + 0xfd7046c5) + (a << 3);
    a = (a ^ 0xb55a4f09) ^ (a >> 16);
    return a;
}

/// uint → [0,1)。除以 2^32 而不是 4294967295：分子上界取不到，结果恒 < 1（frac 的输入域）。
float u01(uint h)
{
    return float(h) * (1.0 / 4294967296.0);
}

/// 法向半球上的**余弦加权**单位方向（Frisvad ONB + R2 + 每像素 Cranley–Patterson 旋转）。
///
/// 余弦加权采样下 pdf = cosθ/π，被积函数里的 cosθ 与之相消 ⟹ 1 spp 的估计量就是 L 本身
/// （再乘 π 才是辐照度，见 trace 文件头那条 ⚠）。
///
/// 确定性：输入只有 `frameIndex` 与像素下标。Cranley–Patterson = 给低差异点加一个每像素常量
/// 平移再取 frac——它保持序列的整体均匀性（每个像素各自遍历同一条 R2），只把像素之间的样本
/// **去相关**（不平移的话全图每帧取的是同一个方向，1 spp 的误差会呈现为整幅同色的系统偏置）。
float3 cosineHemiDir(float3 N, uint pixelIndex, uint frameIndex)
{
    const float2 rot = float2(
        u01(hashU(pixelIndex * 2u)),
        u01(hashU(pixelIndex * 2u + 1u)));
    // 帧号 + 0.5：第 f 帧取序列第 f 个点（1 spp）。0.5 偏移让 f = 0 不落在 rot 这个整值点上。
    const float n = float(frameIndex) + 0.5;
    const float2 xi = frac(float2(n * kR2Alpha, n * kR2Beta) + rot);

    // 余弦加权球面点（标准参数化）：r = √ξ2、z = √(1−ξ2)、φ = 2πξ1。
    const float r = sqrt(xi.y);
    const float z = sqrt(max(0.0, 1.0 - xi.y));
    const float s = sin(kTwoPi * xi.x);
    const float c = cos(kTwoPi * xi.x);

    // 分支无关正交基（Duff et al., "Building an Orthonormal Basis, Revisited"）：N 平行于 +z 时
    // 常见的 cross(N, (0,1,0)) 退化在这里不出现，而分支会让相邻像素走不同代码路径（波前发散）。
    const float sn = copysign(1.0, N.z);
    const float a = -1.0 / (sn + N.z);
    const float b = N.x * N.y * a;
    const float3 T = float3(1.0 + sn * N.x * N.x * a, sn * b, -sn * N.x);
    const float3 B = float3(b, sn + N.y * N.y * a, -N.y);

    return T * (r * c) + B * (r * s) + N * z;
}
