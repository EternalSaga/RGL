// rtgi_upsample.comp.slang —— 实时 RTGI 链的**全分辨率联合双边上采样**
// （docs/rtgi_realtime_plan.md §6 刀 7）。
//
// ## 这一刀回答的问题
//
// **半分辨率 `rtgi_diffuse` 直接双线性放大，几何边缘会不会糊、有没有半像素偏移。**
// 上一刀之后消费者（`rtgi.slang::rtgiIrradiance` 的实时分支）直接 `SampleLevel` 半分辨率图，
// 两个已知后果：
//  ① 边缘处把前景/背景的 GI 混在一起（半分辨率 texel 的 footprint 是 2×2 全像素，双线性
//     不过问深度/法向）；
//  ② 消费者公式 `(pixel * scale + 0.5) / dims` 与 trace 的存储点差 **0.5 个全像素**——trace
//     把半 texel `i` 的值写在它覆盖的 2×2 块的**左上像素** `2i` 上（逐字照 `ssr_trace.frag`
//     的取左上纹素，确定、无过滤），而消费者把它当成块中心。低频 GI 上肉眼不可见，几何边缘上
//     会偏。
// 本 pass 把两件事一起修掉：按**深度/法向引导的联合双边**把半分辨率 L 铺到全分辨率，
// 并**在与 trace 相同的坐标系里**做插值（见下一节）。
//
// ## 对齐契约（0.5 像素偏移的唯一修法）
//
// 信号 texel `i` 的样本**实际位于渲染像素** `i * downscale`（生产侧的 `gpix =
// rtgiSignalFullPix(tid)`，`downscale`
// 由 CPU 从 `kRtgiSignalScale` 现算进 push）。于是在「半 texel 下标」坐标系里：
//   样本位置 = `i`，查询像素 `p` 的位置 = `p / downscale`。
// `p` 为偶数时恰落在某个样本上（tent 权重 1），`p` 为奇数时落在相邻两样本正中（各 0.5）——
// 对称、无偏。**不要**再退化成 `(p + 0.5) * scale` 之类的纹理中心公式：那个式子假设样本在
// 2×2 块中心，与 trace 的存储点差半个全像素，正是本刀要消掉的那个偏移。
//
// ## 权重 = 空间 tent × 世界距离 × 法向
//
//  · **空间**：`max(0, 1 - |q - i|)`（q = `p / downscale`，tent 支撑 = 一个 downscale）。
//    它单独就是双线性；深度/法向只把不该混的邻居权重压下去。
//  · **世界距离**：深度缓冲是 `[0,1]` 非线性域（0 = near、1 = far），同一个 Δd 在近处是厘米、
//    远处是几十米。本 pass 用 `w(d) = 1 / max(1 - d, 1e-4)` 换成**正比于世界距离**的量
//    （透视下 `1 - d ≈ near / distance`，near 是同帧常量），再比**相对差**
//    `|wQ - wC| / wC` ≈ `|distQ - distC| / distC`。σ = `kSigmaRelDepth`（2%）⟹ 判据与场景
//    尺度、相机远近无关。这是任务单里「世界空间距离」在只拿到深度缓冲时的闭式等价物；
//    temporal / à-trous 那两处同源的相对深度判据（`kDepthTol` / `kSigmaDepth`）之后可照这个
//    换过来，本刀只负责上采样这一处。
//  · **法向**：`octDecode`（`scene.slang` 单一来源）→ `exp(-(1-n·n)² / 2σ_n²)`。
//
// 三项都是乘性；中心 tap 空间权重为 1，所以 `sumW > 0` 除非**屏幕最右/最下**那一列/行的
// 奇数像素恰好落在半分辨率网格最后一格之外（`fullW = 2·halfW + 1` 的尾部）。那条路径用
// 最近样本原样输出（`sumW` 兜底），不写第三套插值。
//
// ## 数据产品：全分辨率、仍然是 L
//
// 🔴 本文件**永远不许出现 π**：输入 `rtgi_diffuse` 是 à-trous 输出的辐亮度 L，输出
// `rtgi_diffuse_full` 还是 L；π 的唯一乘处 = 消费者 `rtgi.slang::rtgiIrradiance`。
// 输出 `a = 1`（有表面样本）与 `rtgi_diffuse` 同语义；天空像素整个 texel 写 0。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整段号）
//
//   0 = `rtgi_diffuse`（半分辨率 L，SAMPLED_IMAGE）
//   1 = depth（全分辨率 eD32Sfloat，eDepth aspect，`Load` 直取不占 sampler）
//   2 = gbuffer_normal（全分辨率 RG16_SNORM oct，`Load` 直取）
//   3 = `RWTexture2D<float4>` 输出 `rtgi_diffuse_full`（全分辨率 RGBA16F，STORAGE usage）
//
// ## 确定性
//
// 输入只有 push（尺寸 + downscale）与纹理内容；不读时钟、不用随机设备、不引入 sampler。
// 输出的每一个 texel 都是输入的确定性函数 ⟹ 门开路径的可比性与门关四枚逐位锚都不受新
// 采样路径影响。

import scene;  // octDecode（G-buffer 法线解码单一来源，与 light/ssr/trace/atrous 同一份）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 8 个 4B 槽、零 padding；尺寸契约单一落点 = `rgl_reflect_compute_push` 生成物
/// （理由逐字同 `rtgi_trace.comp.slang` 那段，不在 shader 里手写 assert）。
struct RtgiUpsamplePush
{
    uint  fullW;      // 渲染网格宽 = dispatch 覆盖的像素宽（越界守卫）
    uint  fullH;      // 渲染网格高
    uint  halfW;      // `rtgi_diffuse` 宽（邻居钳边）
    uint  halfH;      // `rtgi_diffuse` 高
    uint  downscale;  // 信号 → 渲染的整数倍（CPU 从 kRtgiSignalScale 派生，= 生产侧换算用的同一个数）
                  // D=1 时本 pass 退化成**逐字节透传**：q = p、i0 = p、i1 的 tent 权重恰 0
    uint  pad0;       // 保留（32B 布局占位）
    uint  pad1;       // 保留
    uint  pad2;       // 保留
};

[[vk::binding(0, 0)]] Texture2D<float4> g_diffuse;
[[vk::binding(1, 0)]] Texture2D<float> g_depth;
[[vk::binding(2, 0)]] Texture2D<float2> g_normal;
[[vk::binding(3, 0)]] RWTexture2D<float4> g_out;

[[vk::push_constant]] RtgiUpsamplePush push;

// 天空判据：逐字同 trace/temporal/atrous 的 kFarDepth（四方必须同一个数，理由在 temporal 那条）。
static const float kFarDepth = 0.9999;

// 世界距离项的 σ（**相对差**，不是深度缓冲域的绝对差）：0.02 = 2% 世界距离。
// 2×2 tent 的空间支撑只有 2 个全像素，同表面邻居的相对距离差通常 <1%；跨轮廓的差远大于它。
static const float kSigmaRelDepth = 0.02;
// 法向项 σ：吃 `1 - n·n`。0.1 与 `rtgi_atrous.comp.slang` 的 kSigmaNormal 同量级（GI 是低频项，
// 法向容差比 SSR 宽一档），真正的几何硬边由世界距离项兜住。
static const float kSigmaNormal = 0.1;

/// 深度缓冲值 → 正比于世界距离的量（`1 - d ≈ near / distance`，near 同帧常量 ⟹ 相对差即世界
/// 距离的相对差）。`1 - d` 的地板由 kFarDepth 那个分支保证（d < 0.9999 ⟹ 分母 ≥ 1e-4）。
float viewDistanceProxy(float d)
{
    return 1.0 / max(1.0 - d, 1e-4);
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同 rtgi_trace）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(full/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏，VVL 未必抓到）。同链上另三条 pass。
    if (tid.x >= push.fullW || tid.y >= push.fullH)
        return;

    const int2 p = int2(tid.xy);
    const float dC = g_depth.Load(int3(p, 0));

    // 天空：与 trace/temporal/atrous 的天空分支同值写全零（天空没有接收面，GI 量没有定义）。
    if (dC >= kFarDepth)
    {
        g_out[tid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    const float3 nC = octDecode(g_normal.Load(int3(p, 0)));
    const float wC = viewDistanceProxy(dC);

    // 查询位置 = **半 texel 下标坐标系**里的 `p / downscale`（对齐契约见文件头）。
    const float2 q = float2(p) / float(push.downscale);
    const int2 halfMax = int2(int(push.halfW) - 1, int(push.halfH) - 1);
    // 2×2 邻域：tent 支撑只到相邻一格，多取第三格只会是权重 0 的读。
    const int2 i0 = clamp(int2(floor(q)), int2(0, 0), halfMax);
    const int2 i1 = clamp(i0 + int2(1, 1), int2(0, 0), halfMax);

    float3 sum = float3(0.0, 0.0, 0.0);
    float sumW = 0.0;
    for (int oy = 0; oy < 2; ++oy)
        for (int ox = 0; ox < 2; ++ox)
        {
            const int2 i = int2(ox == 0 ? i0.x : i1.x, oy == 0 ? i0.y : i1.y);
            // 空间 tent（q 与样本下标 i 都在半 texel 下标域）。
            const float2 dxy = q - float2(i);
            const float wt = max(0.0, 1.0 - abs(dxy.x)) * max(0.0, 1.0 - abs(dxy.y));
            if (wt <= 0.0)
                continue;
            // 候选样本的实际位置 = 全像素 `i * downscale`（trace 的存储点）——深度/法向必须
            // 读**同一个点**，否则边缘权重判的是另一块表面。
            const int2 gq = clamp(i * int(push.downscale),
                int2(0, 0), int2(int(push.fullW) - 1, int(push.fullH) - 1));
            const float dQ = g_depth.Load(int3(gq, 0));
            // 候选是天空而查询像素是表面：世界距离项没有定义（天空没有距离），直接拒。
            if (dQ >= kFarDepth)
                continue;
            const float rel = abs(viewDistanceProxy(dQ) - wC) / max(wC, 1e-6);
            float w = wt * exp(-(rel * rel) / (2.0 * kSigmaRelDepth * kSigmaRelDepth));
            const float3 nQ = octDecode(g_normal.Load(int3(gq, 0)));
            const float nd = 1.0 - max(dot(nQ, nC), 0.0);
            w *= exp(-(nd * nd) / (2.0 * kSigmaNormal * kSigmaNormal));
            if (w <= 0.0)
                continue;
            sum += w * g_diffuse.Load(int3(i, 0)).rgb;
            sumW += w;
        }

    // 尾部兜底（见文件头）：screen 最右/最下的奇数像素可能落在半网格最后一格之外，
    // 四项权重全为 0。取**最近样本**原样输出——不再造第三套插值。
    if (sumW <= 1e-6)
    {
        const int2 nearest = clamp(int2(floor(q + 0.5)), int2(0, 0), halfMax);
        g_out[tid.xy] = float4(g_diffuse.Load(int3(nearest, 0)).rgb, 1.0);
        return;
    }

    g_out[tid.xy] = float4(sum / sumW, 1.0);
}
