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
//    `|wQ - wC| / wC` ≈ `|distQ - distC| / distC`。σ 与代理式都住
//    `rtgi_atrous_kernel.slang`（`kSigmaRelDepth` / `rtgiViewDistanceProxy`，2%）⟹ 判据与场景
//    尺度、相机远近无关。temporal 的遮挡校验吃同一个代理（它自己那份 σ 是另一件事：遮挡容差
//    `kRelDepthTol`，与边缘停止的 σ 不同轴）。
//  · **法向**：`octDecode`（`scene.slang` 单一来源）→ `exp(-(1-n·n)² / 2σ_eff²)`。
//    这一项**按臂分两个特化**（`IUpsampleEdgeStop` 的 UpsampleRoughAware / UpsampleBaseline；
//    2026-11-22 起不再用宏，理由与判点 → `rtgi_atrous_kernel.slang` 文件头「两臂差什么」）：
//     · 交付态（默认编译）`σ_eff = kSigmaNormalUpsample + r⁴`，r = **中心查询像素**的
//       perceptual roughness（binding 4 的 `.g`）。为什么加项是 r⁴、为什么它与共享核是**同一个
//       式子** → `rtgi_atrous_kernel.slang::rtgiNormalEdgeSigma`（推导 + 两个消费者的分工写在那份
//       文件头；两边只差下界：本 pass 用 0.1，共享核用 0.05）。
//     · 逐位臂（门关 / legacy 两枚逐位截图锚所在的档）= 本 pass 接进链以来到 2026-11-19 为止的
//       原文：`σ = kSigmaNormal`（编译期常数 0.1，无 binding 4、不 import 共享核）。
//       🔴 那一档**没有**粗糙度感知，是刻意的：σ 变成运行时值会让 `/(2σ²)` 从"乘折叠倒数"变成
//         真除法，1-LSB 级差被时域累积放大（本 pass 是那两枚锚的**唯一**泄漏源：只把本 pass 的
//         产物换回基线，legacy 锚就命中）。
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
//   4 = `gbuffer_metalrough`（全分辨率 RGBA8_UNORM，**只用 `.g`** = perceptual roughness；
//       2026-11-19 噪点批，法向门吃粗糙度）。🔴 **只在交付态编译单元里声明**（上面那条分叉；
//       OFF 态那枚产物里没有这条 binding，节点体的 mapping 也因此按臂分叉——少映射一条不响，
//       `resolveComputeBindings` 只咬"映射了表里没有的名字"那一侧）。附件在每一档的图里都在
//       （deferred G-buffer 契约表），所以不需要 `g_len` 那种描述符别名手法，图读边恒发。
//
// ## 确定性
//
// 输入只有 push（尺寸 + downscale）与纹理内容；不读时钟、不用随机设备、不引入 sampler。
// 输出的每一个 texel 都是输入的确定性函数 ⟹ 门开路径的可比性与门关四枚逐位锚都不受新
// 采样路径影响。

import scene;  // octDecode（G-buffer 法线解码单一来源，与 light/ssr/trace/atrous 同一份）
import rtgi_atrous_kernel;  // 取 `rtgiNormalEdgeSigma`（法向门的 σ_eff）+ `rtgiViewDistanceProxy` /
                            // `kSigmaRelDepth`（世界距离项，债-207 收口后的单一来源）。本 pass 的
                            // 三项与共享核的两项不同轴，所以不调 `rtgiAtrousEdgeWeight`，
                            // 抽的理由与边界 → 那份文件头。零绑定叶子模块：不引入新描述符。
                            // 两臂都 import（2026-11-22 起差别只在"选哪枚 SPV"，不再是 import 分叉）：
                            // 法向项的策略体在交付臂里调它，基线臂里不调（`EdgeStopBaseline` 那条
                            // 常量式）⟹ 未使用的符号不产生代码。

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
                          // ⚠ 2026-11-19 噪点批的第一版把这一格升成语义位 `normalRoughAware`
                          //   （法向门吃不吃粗糙度），**已撤**（2026-11-20 B′）：那枚位门不住浮点
                          //   重排——σ 从编译期常量变成运行时值就把门关 / legacy 两枚逐位截图锚
                          //   各推离 38 / 43 个像素（1 LSB）。现在这件事由**选哪枚 SPV** 决定
                          //   （泛型特化 `UpsampleBaseline` / `UpsampleRoughAware`，见
                          //   `rtgi_atrous_kernel.slang` 文件头 + 节点体 `atrousSpvPath` /
                          //   `upsampleSpvPath`），push 布局两臂逐字相同 ⟹ 反射产物与基线相同。
                          //   ⚠ 保留位仍剩 pad0/pad1/pad2 三格，别把它们当门用。
    uint  pad1;       // 保留
    uint  pad2;       // 保留
};

[[vk::binding(0, 0)]] Texture2D<float4> g_diffuse;
[[vk::binding(1, 0)]] Texture2D<float> g_depth;
[[vk::binding(2, 0)]] Texture2D<float2> g_normal;
[[vk::binding(3, 0)]] RWTexture2D<float4> g_out;
// `gbuffer_metalrough`（**只用 `.g`** = 中心查询像素的 perceptual roughness；`.r` = metallic，
// 本 pass 不读）。🔴 **恒声明 = 恒绑定**（2026-11-22：两臂改成泛型特化后资源接口必须相同）。
// 基线臂的策略体忽略这个值 ⟹ 那次 `Load` 是死值，会被 DCE 掉。
[[vk::binding(4, 0)]] Texture2D<float4> g_metalrough;

[[vk::push_constant]] RtgiUpsamplePush push;

// 天空判据：逐字同 trace/temporal/atrous 的 kFarDepth（四方必须同一个数，理由在 temporal 那条）。
static const float kFarDepth = 0.9999;

// 世界距离项的 σ（**相对差**，不是深度缓冲域的绝对差）：0.02 = 2% 世界距离。
// 2×2 tent 的空间支撑只有 2 个全像素，同表面邻居的相对距离差通常 <1%；跨轮廓的差远大于它。
// 🔴 值与代理函数都**不在这里声明**：单一来源 = `rtgi_atrous_kernel.slang` 的
//    `kSigmaRelDepth` / `rtgiViewDistanceProxy`（à-trous 与 temporal 的遮挡校验吃同一份，
//    债-207 收口）。本 pass 只 import、不抄第二份。
// 法向项 σ 的**下界**（光滑面那一端）：吃 `1 - n·n`。0.1 与共享核
// `rtgi_atrous_kernel.slang::kSigmaNormal = 0.05` 同量级（GI 是低频项，法向容差比 SSR 宽一档），
// 真正的几何硬边由世界距离项兜住。
// 🔴 粗糙面那一端由 `rtgiNormalEdgeSigma(kSigmaNormalUpsample, r)` 抬上去（与共享核**同一个式子**、
//    不同的下界：本 pass 的空间支撑只有 2 个全像素，容差本就宽一档）。r 取中心查询像素自己。
// 🔴 名字带 `Upsample` 后缀**不是**风格：本文件 import 了 `rtgi_atrous_kernel`（取
//    `rtgiNormalEdgeSigma`），而那边有一枚同名 `kSigmaNormal = 0.05` ⟹ 不留后缀就是 slang 的
//    ambiguous reference（编不过，响亮）。两枚数**不合并**：它们量的不是同一件事（见上面那句
//    "容差本就宽一档"），合并 = 上采样的 2×2 tent 支撑被 à-trous 的 9×9 等效支撑的阈值管着。
// 🔴 基线臂的权重体把这一枚当**编译期常量**用：`/(2σ²)` 因此折成 `× (-49.9999962)`（一次舍入）。
//    本 pass 是门关 / legacy 两枚逐位截图锚的**唯一**泄漏源（实测：只把本 pass 的产物换回基线，
//    legacy 锚就命中基线哈希）⟹ 判点 = `tests/test_compute_bindings.cppm` 的「B′ 产物面」。
static const float kSigmaNormalUpsample = 0.1;

/// 本 pass 法向项的**两臂**（2026-11-22 从 `#ifdef RGL_NORMAL_ROUGH_OFF` 换成泛型特化）。
/// 与共享核的 `IEdgeStop` 分开：本 pass 的 σ 下界是 0.1（不是 0.05），而且它的三项里只有法向
/// 这一项来自核（深度项与 tent 都在本文件）⟹ 只借"臂"这一个概念，不借权重函数。
interface IUpsampleEdgeStop
{
    /// 法向项。`nd = 1 − max(dot(nQ,nC),0)`；`roughness` = 中心查询像素的 perceptual roughness
    float normalWeight(float nd, float roughness);
}

/// 交付臂：`σ_eff = kSigmaNormalUpsample + r⁴`（与共享核同一个式子、不同下界）。
/// 🔴 σ_eff 是**运行时值** ⟹ 这一臂的 `/(2σ²)` 是真除法（两次舍入）——这是本批的代价，
///    由"逐位两档走基线臂"兜住。
struct UpsampleRoughAware : IUpsampleEdgeStop
{
    float normalWeight(float nd, float roughness)
    {
        const float sigmaN = rtgiNormalEdgeSigma(kSigmaNormalUpsample, roughness);
        return exp(-(nd * nd) / (2.0 * sigmaN * sigmaN));
    }
}

/// 基线臂（门关 / legacy 两枚逐位截图锚所在的档）：拼死的编译期常数 0.1、无粗糙度感知。
/// 🔴 表达式逐字 = 基线原文；`2.0 * kSigmaNormalUpsample * kSigmaNormalUpsample` 全是编译期
///    常量 ⟹ 折成 `× (-49.9999962)`。改成任何运行时值 → `OpFDiv` → 锚当场红。
struct UpsampleBaseline : IUpsampleEdgeStop
{
    float normalWeight(float nd, float roughness)
    {
        return exp(-(nd * nd) / (2.0 * kSigmaNormalUpsample * kSigmaNormalUpsample));
    }
}

/// 深度缓冲值 → 正比于世界距离的量 —— **单一来源在本 pass 的 import 层**
/// （`rtgi_atrous_kernel.slang::rtgiViewDistanceProxy`，与 à-trous / temporal 同一个式子）。

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同 rtgi_trace）
/// @tparam U 法向项臂（`UpsampleBaseline` = 门关 / legacy 逐位档，`UpsampleRoughAware` = 交付档）。
///           构建侧由 `rgl_shader_specialize` 传 `-specialize <类型>`；两枚产物名见
///           `rgl/frame/rtgi_realtime_denoise.cppm` 的 `upsampleSpvPath`。
void main<U : IUpsampleEdgeStop>(uint3 tid : SV_DispatchThreadID)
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
    const float wC = rtgiViewDistanceProxy(dC);
    // 中心查询像素的 perceptual roughness。**两臂都读这一行**（基线臂的策略体忽略它 ⟹ 死值被
    // DCE；"读不读"不再是编译期分叉，分叉只剩"选哪枚 SPV" = 节点体 `upsampleNormalRoughAware`，
    // 自变量 `splitTail`）。取的是**查询像素 p**（= 本 texel 判据的中心），与 nC / wC 同一个点；
    // 四个样本各自的粗糙度不参与（与共享核"邻居不参与判据"同一条口径）。
    U stop;
    const float rC = g_metalrough.Load(int3(p, 0)).g;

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
            const float rel = abs(rtgiViewDistanceProxy(dQ) - wC) / max(wC, 1e-6);
            float w = wt * exp(-(rel * rel) / (2.0 * kSigmaRelDepth * kSigmaRelDepth));
            const float3 nQ = octDecode(g_normal.Load(int3(gq, 0)));
            const float nd = 1.0 - max(dot(nQ, nC), 0.0);
            // 法向项 = 臂的实现体（基线臂 = 编译期常数 0.1，交付臂 = 0.1 + r⁴）。调用点不分叉。
            w *= stop.normalWeight(nd, rC);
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
