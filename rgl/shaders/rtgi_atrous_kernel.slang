// rtgi_atrous_kernel.slang —— à-trous 边缘停止权重的**共享纯函数层**（零绑定、叶子模块）。
//
// ## 为什么这是一条缝（判据 = 同一份判式有两个消费者，而它们必须逐位同）
//
// 深度 / 法向那两项边缘停止原本只住在 `rtgi_atrous.comp.slang` 的滤波循环体里。P4a
// （`docs/denoiser_replay_plan.md` §5.5「参数化尾 + 能力组」）要在 spec 那一路的三轮之后挂一条
// **独立的能力组 pass**（`rtgi_wet_spec_filter`，只作用在湿面），它的邻居权重**必须**与 à-trous
// 用的那一条是同一个式子，理由不是省代码：
//
//  · 对撞可比性。P2a 起两路（diffuse / specular）共用一个 SPV、`static_assert` 钉死逐轮 step
//  相同，为的就是"两路的差里不许掺进核之差"。P4a 的开档 vs 关档也是同一族对撞（同一帧、同一
//  历史、只差这一条 pass）；权重式子若另写一份，两条链的边缘停止强度不同 ⟹ "湿面变干净了"
//  与"用了另一种核"在读数上分不开。
//  · 抄本会漂。本仓对"两份真相"的判据从来没变过：`rtgi_signal_grid.slang`（半→全纹素换算）、
//  `rtgi_nrd_shape.slang`（pack/unpack 的通道语义）都是同一形态的解法。
//
// **不是**把整个滤波循环搬进来：à-trous 的循环还吃 m1/m2/方差引导的亮度项与逐像素 σ_l 尺度档
// （`push.lumaSigmaCalibrated`），而 P4a 那条 pass 今天**不**吃亮度项（spec 那一路的方差住在
// 另一张图上，接它 = 第二刀的裁决）。搬整个循环 = 把两个消费者的参数面强行并成一个，
// 而那正是"什么都能塞的公共工具文件"的起点。共享的边界 = **权重本身**。
//
// ## 逐位不变的前提（改这里的人必读）
//
// 抽取是**纯搬移**：表达式与运算顺序逐字照搬原 à-trous 循环体（`exp(-(dd*dd)/(2σ_d²))` 先算、
// 再 `*=` 法向那一项）。三个 `exp` 的相乘顺序承重（浮点乘法不满足结合律），别"顺手优化"成
// `exp(-(a+b))` —— 那一条改动的后果是三枚门关截图锚当场红，而红的位置离真正的改动很远。
// 判点 = `tests/test_restir_gi.cppm` 的「共享边缘停止核源树契约」（两个消费者各钉一条
// "必须调用本函数、不许在本地再写一份 exp"）。
//
// ## 生命周期
//
// 无状态、同帧、纯函数 ⟹ 与 `rtgi_signal_grid.slang` / `rtgi_units.slang` 同族的**叶子模块**：
// 不 import 任何其它 shader 模块（`octDecode` 由调用方解好再传进来，本层只吃 `float3` 法向），
// 任何着色器 import 它都不引入新的 binding / 依赖边。

// 深度项的 σ_d。**相对深度域**的绝对阈值（与 `rtgi_temporal.comp.slang` 的 `kDepthTol` 同量级
// 同口径）。🔴 已知不足照原样继承：相对深度在远景被投影压缩，同一个 σ 近处严远处松（远景该断
// 的边缘断不掉），正确形态是世界空间距离 —— 与 history-fix 一起还，不在本层修（原文理由 →
// `rtgi_atrous.comp.slang` 文件头「边缘停止的三项」）。
static const float kSigmaDepth = 0.001;

// 法向项的 σ_n（`nd = 1 − max(dot(nQ,nC),0)` 的域上）。
static const float kSigmaNormal = 0.05;

// Rec.709 亮度系数。**P4b（2026-11-19）从 `rtgi_atrous.comp.slang` 搬进来**（纯搬移、同一个数），
// 理由与 `rtgiAtrousEdgeWeight` 同一条：现在有两个消费者要在**同一个"亮度"定义**上比数——
// à-trous 的亮度边缘停止，与湿面后置滤波的**火点判式**（中心 luma ÷ 邻域 luma 中值）。两份系数
// 一旦不同，"这颗是火点"与"这轮该断边"就在两种亮度下各说各话。
// ⚠ `rgl/shaders/ddgi_blend_irradiance.comp.slang` 里还有一份同名系数（`kLuma`，DDGI 那条链
//   自己用）；本层不去"统一全仓"（那是另一刀的射程），只保证**本链**两个消费者同源。
static const float3 kLumaCoef = float3(0.2126, 0.7152, 0.0722);

/// Rec.709 亮度（与量具脚本 `rtgi_tools/rtgi_temporal_arm.py`（build 目录，未入库）的
/// `luma_bytes` 同一组数——方差、边缘停止、火点判式、验收读数四者必须在同一个亮度定义上）。
float rtgiLuma(float3 rgb)
{
    return dot(rgb, kLumaCoef);
}

/// 25 个标量里第 `k` 小（k 从 0 起）的**下标**，并列时取下标最小者。
///
/// 为什么用「数比我小的个数」而不是排序：① 排序要交换两份数组（luma 与它的 rgb 载荷），
/// 两份的并列顺序必须一致，而那正是"看起来对、实际会漂"的地方；② 计数法**不改数组**，
/// 调用方拿到的下标直接对应原始格子（中值要取那一格的 rgb，不能只取值）；
/// ③ 并列时按"同值者取最小下标"定序 ⟹ 与线程/加载顺序无关，仍是确定的（本 pass 的
///   逐位可比前提）。O(25²)=625 次比较，纯标量、无动态内存。
/// ⚠ NaN：所有比较都为 false ⟹ NaN 的 rank = 0 且没有任何格子判成"比它小"，因此
///   `k > 0` 的选择永远选不到 NaN 格（火点判式与截尾都因此不会把 NaN 当中值/成员）。
int rtgiKthSmallestIndex(float v[25], int k)
{
    for (int i = 0; i < 25; ++i)
    {
        int rank = 0;
        for (int j = 0; j < 25; ++j)
            if (v[j] < v[i])
                ++rank;
        for (int j = 0; j < i; ++j)
            if (v[j] == v[i])
                ++rank;
        if (rank == k)
            return i;
    }
    return 0;  // 不可达：25 个格子的 rank 恰好覆盖 0..24
}

/// 一项邻居的**深度 + 法向**边缘停止权重（乘性组合，未含亮度项）。
///
/// @param depthC   中心格深度（相对深度，`worldFromDepth` 那一套口径）
/// @param depthQ   邻居格深度
/// @param normalC  中心格**世界**法向（调用方用 `scene.slang::octDecode` 解好再传 —— 本层不认识
///                 G-buffer 布局，这是它能当叶子模块用、且两个消费者的解码口径仍各自单一来源的前提）
/// @param normalQ  邻居格世界法向
/// @return ∈ (0,1] 的权重；中心格自己（dd=nd=0）时两个 `exp(0)` 逐位 = 1
float rtgiAtrousEdgeWeight(float depthC, float depthQ, float3 normalC, float3 normalQ)
{
    // 深度边缘停止（相对深度域，已知不足见上面 σ_d 那条 🔴）。
    const float dd = depthQ - depthC;
    float w = exp(-(dd * dd) / (2.0 * kSigmaDepth * kSigmaDepth));
    // 法向边缘停止（octDecode 单一来源在调用方）。
    const float nd = 1.0 - max(dot(normalQ, normalC), 0.0);
    w *= exp(-(nd * nd) / (2.0 * kSigmaNormal * kSigmaNormal));
    return w;
}
