// rtgi_temporal.comp.slang —— 实时 RTGI 链的**时域累积**（docs/rtgi_realtime_plan.md §6 刀 4 的前半）。
//
// ## 这一刀只回答一个问题
//
// **上一帧的累积结果接进来之后，噪声降多少、有没有拖影。** 上一刀（单帧消费）的交付形态是
// 「1 spp + 半分辨率双线性」直接进交付图，实测对 GT 均值 4.22 LSB / 相邻像素噪声 5.80 LSB，
// 比探针臂**更噪**（1.267×）。本 pass 把它换成指数移动平均：
//
//   accum = lerp(hist, cur, α)，α = max(1/(历史长度+1), 0.05)   ← α 是**当前帧**的权重
//
// （🔴 α 的语义与 lerp 的参数序是一对红线：写成 `lerp(cur, hist, α)` 就变成"历史越长越不信
// 历史"，时域累积静默消失。这条不是理论洁癖——本刀第一版就是照任务单那个方向写的，
// 由相邻帧残差读数抓到，完整过程与读数 → 任务报告与 `rtgi_temporal.comp.slang` 里 α 的注释）。
//
// 历史 = 上一帧的 `rtgi_accum`（由帧末 `rtgi_commit` blit 提交成 `rtgi_hist`），重投影走
// `scene.slang` 的 TAA 同一套闭式（depth → world → prevViewProj → prevUv），**不**依赖
// `velocity` 附件（§7 第 5 条定案：velocity 只在 aa="fsr" 时存在、且装饰在 light 之后，拿不到）。
//
// 🔴 **本刀刻意不做的一件事**：**探针场先验**。新露出像素的初值来自当前帧样本（α = 1 的
// 退化分支），不拿世界空间探针场补（§5 第 3 条定案：探针场只当"历史修复的先验"，而那条先验
// 要**单独一个 pass** 接——它引入第四个数据源与 E/L 单位转换，混进时域滤波器就没法把
// "时域本身对不对"的读数归因出来；见 docs/rtgi_realtime_plan.md §6 刀 6/刀 8）。
// ✅ 本文件现在的**历史有效性**判据（属于时域自己的职责，不引入新数据源）：
// **世界距离遮挡**——把当前世界点用 prevViewProj 投到上一帧的 NDC z，得到"这个点在上一帧
// 应该有多远"，再与上一帧该像素实际写的深度比**相对世界距离**（`1/(1−depth)` 代理，与上采样
// 的闭式同一个，见 `rtgi_upsample.comp.slang`）；相机自身的运动被 prevClip 吃掉，所以它测的是
// **纯遮挡**，不是"相机动了多少"。
//
// 🔴 **3×3 邻域颜色夹取已删除（2026-11-05 实测）**，别再把它加回来。两代都量过：
//   · 旧 min/max 盒：静态臂 vs GT 2.570 LSB；
//   · 新 `mean ± 1.5σ` 置信区间：2.622 LSB，且平均亮度比无夹取低 **2%**（81.59 vs 83.31）——
//     GI 的 L 是**重尾非负**量，对称裁剪把右尾截掉 ⟹ 系统性偏暗；σ 盒子跨边缘时还会把
//     亮侧拉向暗侧（双峰分布时 `mean±1.5σ` 比 min/max 窄）；
//   · 完全不夹：**2.033 LSB / corr 0.9953**（同一构建，静态臂）。
// 结论：颜色夹取在静态画面上是净损失，而它的鬼影职责已由上面那条**精确的深度遮挡**接走
// （去遮挡 = 期望深度与实际深度不符）——两个机制叠着只会让"到底谁在防鬼影"无法归因。
// ⚠ 已知残余：**同一深度上的不同表面**（薄遮挡物）与**光照变化**（太阳移动）不会被深度判据
// 拒掉，会留下历史滞后；那两类的正解是对象 id / 速度场，不是把颜色盒子加回来。
//
// ✅ **去噪第一刀（§6 刀 5 前半）在本 pass 只加一件事**：第二条输出 `rtgi_accum2` = 与一阶矩
// **同一个 α** 递推的**二阶矩**（`m2 = lerp(m2_hist, cur², α)`），供 à-trous 算方差
// （`var = max(0, m2 − m1²)`，住 `rtgi_atrous.comp.slang`，不在本文件算——本 pass 的产物形态
// 是"矩"，不是"方差"：方差是去噪域的派生量，写在这里就有第二个消费者各算一份的机会）。
// 二阶矩与一阶矩**共用同一个 `valid` / `alpha`**：两条递推若不同判据，历史一新一旧，
// `m2 − m1²` 会系统性偏负（clamp 到 0 后 = 边缘停止失效），所以两端必须同帧同权重。
//
// ## 数据产品：与 `rtgi_signal` 同轴，但 `a` 换了语义
//
// rgb = 时域累积后的入射**辐亮度 L**（🔴 仍然**不是**辐照度：π 的唯一乘处在消费者
// `rtgi.slang::rtgiIrradiance`，本文件永远不许出现 π。契约原文在 `rtgi_trace.comp.slang`
// 文件头那条 ⚠，本 pass 只是把"当前帧的 L"换成"累积后的 L"，量纲一个 bit 不动）。
// a = **历史长度**（1 = 只有本帧样本，2 = 本帧 + 一帧历史，…，上限 64），
// 🔴 **不是**上一刀的"表面/天空"标志——天空像素整个 texel 写 0，`a = 0` 因此同时表示
// "无历史"（消费者不读 a，只有下一刀的 history-fix / variance 读）。
//
// ## 只在当前帧的半分辨率网格上算
//
// dispatch 尺寸来源 = 本 pass 写的 `rtgi_accum`（图侧 `compute.sizeFrom`），线程与
// `rtgi_trace` 的输出一一对应：`px = tid.xy`、`gpix = rtgiSignalFullPix(px)`（取块左上渲染像素，与 trace 的
// 对齐口径**逐字相同**——两边若一个取左上、一个取块中心，重投影就会整体偏半个全分辨率纹素，
// 那条口径的完整理由在 `rtgi_trace.comp.slang` 文件头「半分辨率对齐口径」）。
//
// ## 确定性
//
// 输入只有 push（frameIndex / historyValid / 尺寸）、三张纹理的内容、scene data 的矩阵。
// 🔴 **不读时钟、不用随机设备**：时域累积是递归的，任何逐帧变化的非确定输入都会被累积放大，
// 而"同输入逐位同"是 `just regress burst` 的能量周期读数的前提。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整段号）
//
//   0 = `rtgi_signal`（trace 本帧写的半分辨率 L，SAMPLED_IMAGE）
//   1 = `rtgi_hist`（上一帧的 accum，半分辨率，SAMPLED_IMAGE）
//   2 = depth（全分辨率 eD32Sfloat，eDepth aspect，`Load` 直取不占 sampler）
//   3 = `RWTexture2D<float4>` 输出 `rtgi_accum`（半分辨率 RGBA16F，STORAGE usage）
//   4 = `RWTexture2D<float4>` 输出 `rtgi_accum2`（半分辨率 **RGBA32F**，STORAGE usage；
//       去噪第一刀加的第二条 storageImageWrite 输出，rgb = 递推二阶矩、a = 0）
//   5 = `rtgi_hist2`（上一帧的 accum2，半分辨率 RGBA32F，SAMPLED_IMAGE；与 `rtgi_hist` 同生
//       同死、同一个 `historyValid` 判据——两图同缩放同换代路径，首帧/resize 都按当前帧）
//  22 = `scene.slang` 的 `sceneHeader`（`worldFromDepth` 吃它的 skyInvVP）
//  30 = `scene.slang` 的 `sceneTaa`（`readTaaPrevViewProj` 吃它的 prevViewProj）
//
// 🔴 **2 / 30 两枚的口径与 trace 那两枚不同**：depth 与 trace 读**同一枚**采样槽（装配层复用
// `Resources::ensureDepthSampleSlot()`，不是第二份 view），而 TAA 区是**本 pass 独有**的消费者
// ——`rtgi_trace` 不需要 prevViewProj，它只重建当前帧世界点。
//
// 🔴 **4 号为什么是 RGBA32F 而 3 号仍是 RGBA16F**：二阶矩存的是 **L²**，bistro 天空均值 L ~400
// ⟹ L² ~1.6e5 **超出 fp16 上限 65504**——存进 rgba16f 会被静默夹到 65504，方差在高亮区被系统性
// 低估（症状 = 天空边缘过度平滑且没有任何读数会响）。一阶矩（L 本身）fp16 够用，accum/hist 不动。
// 格式常量的唯一真相源 = `render_graph_contracts.cppm::kRtgiMomentFormat`（CPU 侧规格与 blit 两端吃它）。

import scene;  // worldFromDepth（22）+ readTaaPrevViewProj / mulM（30）
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）
import rtgi_atrous_kernel;  // 取 `rtgiViewDistanceProxy`（世界距离代理的唯一实现，债-207 收口）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 8 个 4B 槽、零 padding。尺寸契约不在这里（slang 没有 `static_assert`），单一落点 =
/// `rgl_reflect_compute_push` 的生成物；登记方式与理由逐字同 `rtgi_trace.comp.slang` 那段。
struct RtgiTemporalPush
{
    uint  frameIndex;      // 帧号（**只进日志与调试读数**，不参与任何算式——本 pass 的样本权重
                           //   来自历史长度而不是帧号，与 trace 的"帧号选方向"不同轴）
    uint  halfW;           // 输出图宽 = dispatch 覆盖的像素宽（越界守卫）
    uint  halfH;           // 输出图高
    uint  fullW;           // 渲染网格宽（半→全纹素换算与 uv 归一化）
    uint  fullH;           // 渲染网格高
    uint  historyValid;    // 1 = 可以用上一帧的历史（0 = 首帧 / resize / 历史图换代）
    uint  pad0;            // 保留（32B 布局的占位；将来接 history-fix 时这里放探针场门位）
    uint  pad1;            // 保留
};

[[vk::binding(0, 0)]] Texture2D<float4> g_signal;
[[vk::binding(1, 0)]] Texture2D<float4> g_hist;
[[vk::binding(2, 0)]] Texture2D<float> g_depth;
[[vk::binding(3, 0)]] RWTexture2D<float4> g_accum;
[[vk::binding(4, 0)]] RWTexture2D<float4> g_accum2;
[[vk::binding(5, 0)]] Texture2D<float4> g_hist2;

[[vk::push_constant]] RtgiTemporalPush push;

// 天空判据：逐字同 `rtgi_trace.comp.slang` 的 kFarDepth（那边 0.9999 = 没写上任何几何）。
// 🔴 **两边必须同一个数**：trace 按它决定"这个 texel 写不写 L"，本 pass 按它决定"这个 texel
// 有没有历史"。两个阈值不同 = 中间那条深度带里 trace 写了值而本 pass 当天空清零（或反之），
// 症状是"某些距离的平面噪得比别处厉害"，极难归因。
static const float kFarDepth = 0.9999;

// 遮挡校验的**相对世界距离**容差（不是深度缓冲域的绝对差）。
//
// 判据 = 当前世界点经 `prevViewProj` 投到上一帧的 NDC z（= 上一帧深度缓冲里的"应有值"）
// 与该像素实际写的深度，各自换成正比的**世界距离代理** `w(d) = 1/max(1−d, 1e-4)`
// （透视下 `1−d ≈ near/distance`，near 同帧常量 ⟹ 相对差即世界距离的相对差，与场景尺度、
// 相机远近无关）。因为期望值本身来自上一帧的投影，**相机运动被消掉**，剩下的差异就是遮挡。
//
// σ = 2%：同一表面点重投影后的距离差通常是浮点噪声量级（<0.1%）；换了一个表面通常 >10%。
// 2% 在两者之间留足余量，同时把旧判据在远景"放过几十米"的漏洞堵掉。
static const float kRelDepthTol = 0.02;

/// 深度缓冲值 → 正比于世界距离的量（**单一来源** = `rtgi_atrous_kernel.slang` 的
/// `rtgiViewDistanceProxy`，与 upsample / à-trous 同一个式子；`1−d` 的地板由"非天空"分支保证）。

// 指数累积的**权重地板**：α = max(1/(len+1), kAlphaFloor)。没有地板时 len 会一路涨到上限、
// 等效窗长无限 ⟹ 静态区域的方差确实趋零，但任何"历史其实已经不对"的像素（缓慢移动的遮挡、
// 深度容差放过的那条带）会**永久**带着旧值。
// 🔴 2026-11-06 从 0.05 降到 0.03（转正后用户报「墙面/地面有随时间流动的水波纹」）。机理 = 稳态
// 残余噪声标准差 ∝ √(α/(2−α))：0.05 时是单帧样本的 16%，0.03 时 12.3%（约 1.3× 更静），而等效
// 窗长 33 帧 ≈ 0.55 s 仍短于「鬼影」被察觉的尺度（去遮挡另有精确的深度遮挡判据兜底，见上）。
// ⚠ 本常量与 `rtgi_trace.comp.slang::kRaysPerPixel` **是一对**：trace 侧抬到 4 spp 把单帧方差
// 压到 1/2，这一侧再把窗口拉长 1.3× —— 两侧各管一个自由度，别只调一边就宣布「噪声没了」。
// 判据 = 静态机位连拍的逐像素时序 std（p99）+ 相邻帧 |Δluma|，不是目视。
static const float kAlphaFloor = 0.03;

// 历史长度上限（写进 `a`）。64 而不是"无限"：a 存进 rgba16f，FP16 在 64 以上整数间隔变 1，
// 再加就**静默不变**（比截断更坏：截断至少是有意的）。同时它给下一刀的 variance 一个明确的
// 二阶矩样本数上界。
static const float kMaxHistoryLen = 64.0;

/// 手工双线性（4 次 `Load` + 下标钳边）。纹理作参数（先例 = `taa.frag.slang` 的
/// sampleCatmullRom/sampleLanczos3）：`rtgi_hist` 与 `rtgi_hist2` 走**同一条**插值，
/// 抄第二份 = 两条历史的颜色对齐承诺漂移的机会（两图必须采同一个 uv）。
///
/// 🔴 **为什么不用 `SampleLevel`**：那要一枚 `SamplerState` 绑定，而本 pass 的采样坐标是
/// **重投影后的连续 uv**、图是**半分辨率**，双线性只是"半个像素的错开"最便宜的补法；为它多
/// 开一枚 sampler = 多一条描述符映射与一份共享采样器的 wrap 模式依赖（`rtgi.slang` 那边
/// 就踩过 REPEAT 绕回采到对侧的坑，见它的注释 ③）。`Load` + 显式钳边把边界行为写死在式子里。
/// 钳到 `[0, dims-1]` 等价 CLAMP_TO_EDGE；越界只发生在屏幕边缘半个 texel 内，摊平后不可见。
float3 bilerpHist(Texture2D<float4> tex, float2 uv)
{
    float2 dims;
    tex.GetDimensions(dims.x, dims.y);
    const float2 s = uv * dims - 0.5;
    const int2 i0 = int2(floor(s));
    const float2 f = s - float2(i0);
    const int2 c0 = clamp(i0, int2(0, 0), max(int2(0, 0), int2(dims) - 1));
    const int2 c1 = clamp(i0 + 1, int2(0, 0), max(int2(0, 0), int2(dims) - 1));
    const float4 t00 = tex.Load(int3(c0, 0));
    const float4 t10 = tex.Load(int3(c1.x, c0.y, 0));
    const float4 t01 = tex.Load(int3(c0.x, c1.y, 0));
    const float4 t11 = tex.Load(int3(c1, 0));
    const float4 a = lerp(t00, t10, f.x);
    const float4 b = lerp(t01, t11, f.x);
    return lerp(a, b, f.y).rgb;
}

/// 历史样本的**长度**（与颜色同一次双线性会混进邻域的短历史，但颜色与长度必须来自同一组
/// 权重，否则"长度说可信、颜色说不可信"）。这里单独再取一次中心 texel 的长度：
/// 颜色用双线性（连续性需要），长度用**最近**（保守性需要——取邻域最大长度会把一个
/// 刚露出的像素当成 30 帧历史用）。
float histLen(float2 uv)
{
    float2 dims;
    g_hist.GetDimensions(dims.x, dims.y);
    const int2 p = clamp(int2(uv * dims), int2(0, 0), max(int2(0, 0), int2(dims) - 1));
    return g_hist.Load(int3(p, 0)).a;
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同 rtgi_trace）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏，VVL 未必抓到）。同 rtgi_trace 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    const int2 gpix = rtgiSignalFullPix(px);  // 信号格 → 渲染格：取块左上渲染纹素（倍数的唯一来源 = rtgi_signal_grid.slang）
    const float d = g_depth.Load(int3(gpix, 0));

    // 天空：没有表面就没有"入射辐照度"这个量，也没有可累积的历史。写**全零**（含 a = 0 =
    // "无历史"），与 trace 的天空分支同值 ⟹ 消费者采到 0、下一帧的历史也是 0，不产生
    // "天空处累积出个非零值"的第三种状态。二阶矩同理（0² = 0，两图同零 = commit2 提交的也是零，
    // 与一阶矩的"天空无历史"逐位同判据）。
    if (d >= kFarDepth)
    {
        g_accum[tid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        g_accum2[tid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    // 当前帧样本（trace 本帧刚写，布局链 trace(eGeneral) → 本 pass 采样已由图保证）。
    const float4 cur = g_signal.Load(int3(px, 0));
    // trace 的天空分支写 a = 0，而本 pass 的深度判据与它**同阈值同深度纹素**，理论上
    // `curValid` 恒真；留着这条判据是因为两者之间还隔着"trace 是否真的跑过这个 texel"
    // （resize 当帧 dispatch 尺寸与守卫逐帧取执行器给的那一份，见节点体的 record）。
    const bool curValid = cur.a > 0.5;

    // ── 重投影：当前帧世界点 → 上一帧的 framebuffer uv ──
    // uv 取**所读 depth 纹素自己的中心**（`(gpix + 0.5) / full`），与 trace 重建 P 时同一个点
    // （理由 → trace 文件头「半分辨率对齐口径」）。两侧不同点 = 历史与当前样本差半个全像素，
    // 静止机位也会累积出方向性偏移。
    const float2 uv = (float2(gpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
    const float3 P = worldFromDepth(uv, d);
    // prevViewProj = **上一帧抖动后**的 proj·view（scene data TAA 区，与 taa.frag 吃同一份）。
    // 🔴 P 是本帧渲染空间的点，先乘 `readTaaMotion()`（ΔO 跳变 + 场景自旋的复合）投到上一帧
    //   渲染空间，再投 prevViewProj，口径才同 `taa.frag` / `velocity.frag` 那一族消费点；天空
    //   在上面的 `d >= kFarDepth` 早退已挡掉，这里不必再判。
    const float4 prevClip = mulM(readTaaPrevViewProj(), mulM(readTaaMotion(), float4(P, 1.0)));
    const float2 prevNdc = prevClip.xy / prevClip.w;
    // y 翻转：`worldFromDepth` 的正向是 ndc.y = 1 − uv.y·2，逆向即 uv.y = 0.5 − ndc.y·0.5。
    // 🔴 写成 `0.5 + ndc.y*0.5` 不会报错、不会崩，只会让历史**上下颠倒**——静止机位下画面
    //   看着仍然"收敛"（每个像素都在跟自己对齐），只有相机移动时才暴露。
    //   变异自检 M2 的读数（`/tmp/opencode/rtgi_mutate_t.out`，WARM=32 / BURST=4）：
    //   空间噪声 4.559 → **5.787** LSB、相邻帧残差 0.334 → **4.259** LSB，即"时域滤波整个失效、
    //   退回 1 spp"的形态（与 M3「α 恒 1 = 完全不累积」的 5.776 / 4.322 同量级）。
    const float2 prevUv = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);

    // ── 遮挡校验（世界距离，见 kRelDepthTol 那条）──
    // 期望深度 = 当前世界点在**上一帧**的 NDC z（Vulkan 深度 = ndc.z ∈ [0,1]，与深度缓冲同域）。
    // 🔴 用它而不是当前的 `d`：相机自身运动造成的"同一点距离变化"必须被消掉，否则移动镜头时
    //    所有像素都会被判成遮挡、历史全程失效（表现为"一走动就退回 1 spp 噪"）。
    const float dExpect = clamp(prevClip.z / prevClip.w, 0.0, kFarDepth);
    bool historyMatches = false;
    if (prevUv.x >= 0.0 && prevUv.x <= 1.0 && prevUv.y >= 0.0 && prevUv.y <= 1.0
        && prevClip.w > 0.0)
    {
        // 上一帧该点的深度，与"应有值"比。取**最近纹素**（`int2()` 截断）而不是双线性：
        // 遮挡判据要的是"那个纹素自己写的是什么"，插值会把边缘两侧的深度混成一个两边都不是的数。
        const int2 q = clamp(int2(prevUv * float2(float(push.fullW), float(push.fullH))),
            int2(0, 0), int2(int(push.fullW) - 1, int(push.fullH) - 1));
        const float dPrev = g_depth.Load(int3(q, 0));
        // 天空 texel 没有"距离"可言：上一帧那里是天空 = 不是同一个表面。
        if (dPrev < kFarDepth)
        {
            const float wExpect = rtgiViewDistanceProxy(dExpect);
            const float wPrev = rtgiViewDistanceProxy(dPrev);
            historyMatches = abs(wPrev - wExpect) / max(wExpect, 1e-6) < kRelDepthTol;
        }
    }

    const bool valid = curValid && push.historyValid != 0u && historyMatches;

    // 历史长度：中心 texel 的 a（保守，见 `histLen` 的注释）。无历史时按 0 算，
    // 于是下面 alpha = 1/(0+1) = 1 = 完全取当前帧——**与"不累积"逐位相同**，
    // 这就是首帧/门关/遮挡三态都不需要额外分支的原因。
    const float len = valid ? max(histLen(prevUv), 0.0) : 0.0;
    // 🔴 **alpha = 当前帧这一票的权重**（running-average 的标准写法），不是历史的权重。
    // 于是 len 越大 ⟹ 新样本权重越小 ⟹ 历史主导（收敛）；len = 0 ⟹ α = 1 ⟹ 只要本帧。
    // ⚠ **这一行是本刀对任务单公式的刻意偏离**：任务单写 `lerp(cur, hist, alpha)`，而
    //   `lerp(a,b,t) = a(1−t) + b·t`，把 α = 1/(len+1) 代进去得到的是「历史权重 1/(len+1)、
    //   当前帧权重 len/(len+1)」——**历史越长越不信历史**，α 触到 0.05 地板后输出几乎恒等于
    //   当前帧，时域累积不存在。
    //   实测抓到它的方式（读数 → `/tmp/opencode/rtgi_temporal_final.out` 与
    //   `/tmp/opencode/rtgi_mutate_t.out`）：门开臂的**相邻帧残差 4.09 LSB**，与"完全不累积"
    //   的形态同量级（M3 把 α 恒置 1 量到 4.32 LSB）；而把 α 恒置 1 换成"只取历史"那一端时残差
    //   掉到 0.10 LSB（画面冻住）⟹ 真值被两头夹住，方向是反的，不是历史没接上。
    //   🔴 **反证 `historyValid` 在场**：若它是 0，α 就恒为 1、输出恒等于当前帧，残差必然是
    //   M3 那个量级；实测 0.333 LSB ⟹ 它从第 1 帧起就是 1（这条判据因此不需要单独的运行期日志，
    //   残差读数就是它的机器证据）。
    //   修正 = **交换 lerp 两端**，α 的定义与地板都不动。
    const float alpha = valid ? max(1.0 / (len + 1.0), kAlphaFloor) : 1.0;

    float3 outRgb = cur.rgb;
    float3 outM2 = cur.rgb * cur.rgb;  // 无历史 = 单样本二阶矩 cur²（与"不累积"逐位同，同 α = 1 那条论证）
    if (valid)
    {
        float3 h = bilerpHist(g_hist, prevUv);
        // 颜色夹取已删除（理由与三组读数 → 文件头那条 🔴）：历史只经深度遮挡校验，
        // 不再被当前帧邻域的颜色范围二次裁剪。
        // 🔴 参数序 = lerp(**历史**, 当前帧, α)，α 是当前帧权重（见上面那条偏离）。
        outRgb = lerp(h, cur.rgb, alpha);
        // ── 二阶矩：与一阶矩**同一个 α、同一个历史有效性** ──────────────────────
        // 两条矩的一致性只靠"同一条 valid/α 递推"保证（valid 现在 = 深度遮挡，不含颜色裁剪；
        // 颜色裁剪删除的读数与理由 → 文件头 🔴）。
        // 数值口径：lerp 两端都是"平方的期望"，线性组合不引入交叉项（**不是** (lerp)²，
        // 写成 `lerp(h2, cur, alpha)²` 就把 E[L²] 递推成了 (E[L])² 递推，方差恒 0）。
        const float3 h2 = bilerpHist(g_hist2, prevUv);
        outM2 = lerp(h2, cur.rgb * cur.rgb, alpha);
    }

    // 长度：有效时 = 上一帧长度 + 1（截到 kMaxHistoryLen），无效时 = 1（"只有本帧样本"）。
    // 天空分支在上面已写全零，不会走到这里。
    const float outLen = valid ? min(len + 1.0, kMaxHistoryLen) : 1.0;
    g_accum[tid.xy] = float4(outRgb, outLen);
    // 二阶矩输出：a 无消费者（长度只有一阶矩那份），写 0 明确"这里没有第二个真相"。
    g_accum2[tid.xy] = float4(outM2, 0.0);
}
