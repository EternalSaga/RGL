// rtgi_wet_spec_filter.comp.slang —— 湿面 spec 后置滤波（P4a 空间滤波 + P4b 全距离火点抑制）
// （门 `rtgi.denoise.wet_spec_filter` / `rtgi.denoise.wet_spec_firefly`，
//  `docs/denoiser_replay_plan.md` §5.5「参数化尾 + 能力组」）
//
// ## 这条 pass 是什么 / 不是什么
//
// **是**：spec 三轮 à-trous 之后、`rtgi_nrd_unpack` 之前的一条独立 compute。它读三轮的输出
// `rtgi_diffuse_spec`，在湿面那一族格子上再压一次空间噪声，权重由 pack 交的 `rtgi_wet_weight`
// 给，非湿面**一格都不动**。
//
// **不是第 4 轮 à-trous**，这是刻意的裁决（不是实现偷懒）：`render_graph.cppm::kRtgiAtrousStagesSpec`
// 那条 `static_assert` 要求两路（diffuse / specular）的**轮数与逐轮 step 逐字相同**，因为对撞
// 读数里不许掺进"核不一样"这一项（`docs/denoiser_replay_plan.md` §4 接线要点）。加第 4 轮 =
// 要么破坏那条判据、要么两路一起加（而 diffuse 那一路并不想要它）。所以"只作用在一条路上、
// 且只对一部分像素起作用"的形态**只能**是能力组：自己的附件、自己的 pass、自己的门。
//
// ## 文件结构 = **按门位分两条完整路径**（不是"一条路径里插三个 if"）
//
// `push.firefly == 0` 那一条从上到下逐字是 P4a 的语句（早退式子、G-buffer 取点、5×5 累加顺序、
// `lerp(center.rgb, filtered, wet)` 的写法、钳边表达式），门开的分支在它**之后**、且那条路径
// 自己 `return`。这不是风格选择，是实测逼出来的：
//   · 第一版把这枚门做成"同一条路径里的三个分支"（早退条件加一项、中心换成 `centerOut`、
//     往 tap 数组里顺手存权重），门关档就与 P4a 归档**不再逐位同** —— `rtgi_diffuse_full` 有
//     15 格差出 1 个 float16 ULP（6.1e-5，值 ~0.1 那一档；15 格全在 `pavement_wet` 掩膜内），
//     传到 8bit 交付面是 3 个像素（最大 |Δbyte| = 67，都在暗部）。两张截图锚（出厂
//     `d540764a96b384c2` / 门关 `93be0118c4c7dadf`）**仍然逐位命中** ⟹ 这类差别只在 raw 面看得见。
//   · 把 tap 数组的写入挪出主循环**不够**（同一批 15 格照样差）；剩下唯一能动的就是"门关那条
//     路径的指令流是否与 P4a 同形"。⟹ 本文件按门位分路径。
//   ⚠ 结论要人来验，不是编译器保证的：**判据 = F0 臂（firefly=false）与 P4a W4 归档逐位比对**
//     （`just gates` 与两张 PNG 锚都抓不到这个级别，别拿它们当"raw 逐位"的证据）。
//
// ## 两枚权重、两件事（P4b，2026-11-19）
//
// pack 在 `rtgi_wet_weight` 里交两格（通道语义的唯一声明处 = 下面 binding 1 那条注释 +
// `rtgi_nrd_pack.comp.slang` 的写点）：
//   · `.x` = roughness 因子 × **距离因子** → 近/中景的**空间滤波**强度（P4a 原样）。
//     距离门是 P4a 第 2 档量出来的：step 8 在远处覆盖的世界尺度太大，mid/far 的 `dcr_rms`
//     掉 43–48% ⟹ 远处**不**该被空间滤波碰。
//   · `.y` = **只** roughness 因子（不乘距离门）→ **火点抑制**强度（P4b）。
//     判式是"中心比它自己的邻域中值亮多少倍"，与远近无关 ⟹ 这一路**全距离**生效。
//     把两件事分开的实测理由：W4（只有 `.x`）把火点摊成邻域 >1 的晕（near `#>1` 12→14）
//     却没压住那颗 103，而远处那颗根本没被碰（距离门 0）——"再加点空间滤波"这条路的读数
//     已经在那儿了，别再走。
//
// ## 门开那一支的顺序（承重，不是风格）
//
// 先**全距离** clamp 中心（① 中值替换）→ 再算近/中的截尾均值（②）→ 最后
// `lerp(centerClamped, trimmed, .x)`；`.a` 恒透中心格。反过来的话，clamp 用的邻域统计会把火点
// 自己也算进均值那一侧（中值对 25 格里的 4 格尖峰鲁棒，**均值**不鲁棒，而近/中那一步正是均值族）。
//
// ## 为什么火点用「中值 / 截尾」而不是「再一轮双边滤波」
//
// 那颗格子的输入是 `rtgi_fixed2` ≈ 31064（半分辨率），交付面 103 —— 它不是"噪声偏大"，是
// **单格能量比邻域高 4~5 个数量级**。平滑核对它的响应是"把它摊到邻域"（W4 的实测症状），
// 而单格尖峰的正解就是先把它**换掉**（中值替换 / 截尾均值：一族鲁棒统计量的标准用法）。
// 正常镜面高光（湿滑地面的太阳反光）在同样窗口里只有局部中值的 2–4 倍 ⟹ 阈值带的下沿取 4
// 就是为了让它**不**被判成火点。
//
// ## 为什么权重住在 pack（而不是本 pass 自己读 G-buffer 现算）
//
// 本 pass 若自己读 `gbuffer_metalrough` 就得自己判天空（否则天空那格的 roughness 是垃圾值），
// 那是把 pack 已经做过一次的判式抄第二份。pack 写 `.x`/`.y`、其余两格写 0（通道语义的单一
// 来源在 `rtgi_nrd_shape.slang` 的 `nrdWetSpecWeight` / `nrdWetRoughnessWeight` /
// `nrdWetDistanceWeight`，那里也写了阈值的标定来历与"换资产要重测"）。
//
// ## 天空 / 无效格 = 透传，本文件**没有**第二份天空判据
//
// pack 在 `d >= kFarDepth` 的格子上写权重 0 ⟹ 两条路径里那条 `!(wet > 0.0)` 早退自动把它们
// 并进"不动"那一支（门关档只看 `.x`；门开档还要 `!(roughWet > 0.0)`，因为 `.y` 不乘距离门）。
// 这样本 pass 一次都不读 depth 来决定"是不是天空"，`kFarDepth` 不在本文件出现（链上那几个同名
// 常量的理由在 trace/temporal 那边，这里加第四个抄本只会让下次改档漏一处）。
// ⚠ 早退写成 `!(x > 0.0)` 而不是 `x <= 0.0`：前者把 **NaN 也**并进透传支（NaN 参与 `>` 恒
//   false），后者会把 NaN 留下当滤波系数——一个 NaN 权重能污染它周围一整块交付像素。
//
// ## 半分辨率对齐口径（逐字照 à-trous，别改）
//
// `gpix = rtgiSignalFullPix(px)` 取**块左上**纹素（倍数唯一来源 = `rtgi_signal_grid.slang`），
// 邻居 tap 也各自换算它**自己的**块左上纹素。越界 tap **钳边**（与 à-trous 同一条：半分辨率图
// 在屏幕边缘没有邻居，跳过会让边缘一圈只剩中心 = 不滤波，症状 = 贴屏幕边一条噪带）。
// 门开档的三个窗口（中值 / 截尾统计 / 截尾累加）用**同一个**钳边式子（同一个越界口径，否则
// 边缘那一圈的统计量与滤波核不同）。
//
// ## 确定性
//
// 输入只有 push（尺寸 + step + firefly 位）与纹理内容：不读时钟、不用随机设备、不引 sampler、
// 不读跨帧历史 ⟹ 同输入跑两遍逐位相同（本 pass 因此可以直接用逐位比对做非湿面回归，不必先
// 固定历史）。分位数用 `rtgiKthSmallestIndex`（不改数组、并列按最小下标定序）⟹ 与加载顺序无关，
// 也不依赖任何 GPU 的排序实现。

import scene;             // octDecode（法向解码单一来源，与 à-trous 同一份）
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体
import rtgi_atrous_kernel;  // 深度 + 法向边缘停止 + `rtgiLuma` + `rtgiKthSmallestIndex`
                            //（🔴 与 à-trous **同一份**，不是同一式子的第二个抄本）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 6 个 4B 槽、零 padding、24B；尺寸契约单一落点 = `rgl_reflect_compute_push` 生成物
/// （理由逐字同 `rtgi_atrous.comp.slang` 那段，不在 shader 里手写 assert）。
struct RtgiWetSpecFilterPush
{
    uint  halfW;     // 输出图宽 = dispatch 覆盖的像素宽（越界守卫）
    uint  halfH;     // 输出图高
    uint  fullW;     // 渲染网格宽（半→全纹素换算）
    uint  fullH;     // 渲染网格高
    uint  step;      // 抽头步长（半分辨率像素；配置 `rtgi.denoise.wet_spec_step`，出厂 4）
                     // ⚠ 它与 à-trous 的逐轮 step（1/2/4）**无关**，也不是同一张表的第 4 档：
                     //   本 pass 只有一轮，步长的意义 = "湿面上要混多远的邻居"（4 = 覆盖 8 个
                     //   全分辨率像素 ≈ 石块尺度），改它不改任何一条 à-trous 的接线。
    uint  firefly;   // P4b 门位（配置 `rtgi.denoise.wet_spec_firefly`，出厂 0 = 关）。
                     // 0 = 走本文件"门关"那条路径（逐字 = P4a，连 `rtgi_wet_weight.y` 都不读）；
                     // 非 0 = 走"门开"那条路径（中值 clamp 中心 + 截尾均值）。
                     // 🔴 它是**门**不是旋钮：阈值与窗口都在本文件，配置里没有第三枚。
};

[[vk::binding(0, 0)]] Texture2D<float4> g_spec;    // `rtgi_diffuse_spec`（三轮 à-trous 的输出）
[[vk::binding(1, 0)]] Texture2D<float4> g_wet;     // `rtgi_wet_weight`：`.x` 近/中滤波强度、
                                                   // `.y` 全距离火点强度（pack 写，其余两格 0）
[[vk::binding(2, 0)]] Texture2D<float>  g_depth;   // 全分辨率深度（边停止用）
[[vk::binding(3, 0)]] Texture2D<float2> g_normal;  // 全分辨率法向（oct 编码）
[[vk::binding(4, 0)]] RWTexture2D<float4> g_out;   // `rtgi_diffuse_spec_wet`
[[vk::binding(5, 0)]] Texture2D<float4> g_metalrough;  // `gbuffer_metalrough`（全分辨率 RGBA8，
    // **只用 `.g`** = 中心格 perceptual roughness；2026-11-19 噪点批，法向门的 σ_eff 吃它）
    // 🔴 为什么本 pass **不**按臂分叉（à-trous / upsample 各出两枚编译产物，见
    //   `rtgi_realtime_denoise.cppm::atrousSpvPath`；这里只有一枚）：
    //   这条 pass 只存在于**交付臂**（图侧门 = 合取 `splitTail && rtgi.denoise.wet_spec_filter`），
    //   门关臂与 legacy 臂里它根本不在图里 ⟹ 没有档需要逐位保护；凭空加一枚只会恒 1 的位 =
    //   多一个可错的自由度（"填了值没人读"与本仓禁的另一半是同一族）。
    // ⚠ 与文件头「为什么权重住在 pack」**不冲突**：那一条说的是**湿面权重**（要吃天空兜底，
    //   pack 已判过一次，重算 = 抄第二份判式）。本枚吃的是**中心格自己**的 roughness，只进共享核
    //   的 σ_eff，不参与"这格算不算湿面"，也不需要判天空（中心天空格在 `!(wet > 0.0)` 那步已早退）。

[[vk::push_constant]] RtgiWetSpecFilterPush push;

// ── 火点判式的三条常数（P4b；**不是配置旋钮**，用户明确要求不再加参数）────────────────────
//
// 判式：`ratio = 中心 luma / max(5×5 邻域 luma 中值, kFireflyLumaEps)`，
//       `强度 = saturate((ratio − kFireflyRatioLo) / (kFireflyRatioHi − kFireflyRatioLo)) × .y`。
//
// 🔴 **Bistro 标定，换资产/换场景要重测**（预飞行读数 → `docs/denoiser_replay_plan.md` §8.8、
//   `/home/robin/program/p4/读数摘要.md`；本刀的读数 → `/home/robin/program/p4/p4b/读数摘要.md`）：
//   下沿 4 的依据 = 湿滑地面上**真**镜面高光（太阳反光）在同一窗口里只到局部中值的 2–4 倍，
//   上沿 8 之内是过渡带（`saturate` 的线性段，权重平滑上升 ⟹ 不在边界上留跳变，与两枚权重都用
//   smoothstep 同一条理由）；要压的那颗火点实测 `rtgi_fixed2` ≈ 31064，比值高出这个带**四个
//   数量级**，带内怎么挪都碰不到它。
// ⚠ `kFireflyLumaEps` 是**除零守卫**而不是第三条阈值，但它有一个可观察后果：邻域中值暗到 1e-2
//   以下时（暗湿面上的一格小反光），任何有限中心都会被判成大比值。取 1e-2 的理由：半分辨率
//   RGBA16F 上 1e-2 线性 ≈ 交付面字节 25（已经看得见的一档），再暗的邻域里"局部极大"与
//   "噪声尖峰"在读数上分不开。⚠ 暗场景（夜景/室内）换进来要重测这一条。
static const float kFireflyRatioLo = 4.0;
static const float kFireflyRatioHi = 8.0;
static const float kFireflyLumaEps = 1e-2;

/// 5×5 窗口的**固定格数**（中值窗口与截尾窗口同一个数，两处共用同一个分位数函数）。
/// 为什么是 25：那颗火点在半分辨率上是 **2×2** 的团（交付面的 4 个像素来自同一个 reservoir），
/// 25 格里它占 4 格 ⟹ 13 分位（中值）仍是正常邻域格；换成 3×3 时团占 4/9 ⟹ 中值被火点吃掉，
/// "clamp 到邻域"等于"clamp 到自己"。
static const int kWetWindowTaps = 25;

// ── 门开档专用的两条纯判式（都只服务本文件的门开路径；抽出来的理由是"两个出口共用"）────────

/// 25 个标量里第 `k` 小的**下标**（k 从 0 起），并列时取最小下标。住在共享层
/// （`rtgi_atrous_kernel.slang`）的理由与调用次数都见那里；本文件调 3 次 = 中值 1 + 截尾上下界 2。
///
/// 中心格 → 它 5×5（**步长 1**）邻域的 luma **中值**那一格的颜色（火点 clamp）。
///
/// 为什么成函数：① 它只被消费**一次**，但两条出口（远处 / 近中）都用得到它的返回值 —— 写在
/// `main` 里会把门开路径的主干拉得比门关路径长一截，而这两条路径的"逐位不变"责任完全不同；
/// ② 窗口、阈值带、钳边式子集中在一处，将来挪阈值只有一个落点。抽的不是"通用工具"，
/// 是本 pass 自己的一条判式（别的 pass 想要它，得先回答"要不要同一个阈值带"）。
///
/// ⚠ 步长取 1 而不是 `push.step`：火点团在半分辨率上是 2×2，窗口必须**覆盖**它才谈得上"用邻域
///   替掉它"；step 4 的 5×5 窗口里 25 个 tap 铺在 17×17 的跨度上，中值会被另一块石板的亮度决定，
///   与"这颗是不是火点"无关。
float3 rtgiWetFireflyClamp(float3 center, float centerLuma, float roughWeight, int2 px,
    int2 halfMax)
{
    float lumas[kWetWindowTaps];
    int tap = 0;
    for (int oy = -2; oy <= 2; ++oy)
        for (int ox = -2; ox <= 2; ++ox)
        {
            const int2 q = clamp(px + int2(ox, oy), int2(0, 0), halfMax);
            lumas[tap] = rtgiLuma(g_spec.Load(int3(q, 0)).rgb);
            ++tap;
        }
    // 25 个里取第 13 小（下标 12）= 中值。并列按最小下标定序 ⟹ 与加载顺序无关。
    const int medianTap = rtgiKthSmallestIndex(lumas, kWetWindowTaps / 2);
    const float medianLuma = lumas[medianTap];
    // 中值那一格的 rgb：下标 → 窗口偏移（与上面收集时同一个 (oy,ox) 展开序）。
    const int2 medianOff = int2(medianTap % 5 - 2, medianTap / 5 - 2);
    const int2 medianPx = clamp(px + medianOff, int2(0, 0), halfMax);
    const float3 medianColor = g_spec.Load(int3(medianPx, 0)).rgb;

    const float ratio = centerLuma / max(medianLuma, kFireflyLumaEps);
    const float amount = saturate((ratio - kFireflyRatioLo)
        / (kFireflyRatioHi - kFireflyRatioLo)) * roughWeight;
    return lerp(center, medianColor, amount);
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同链上其余 pass）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏）。同 à-trous / pack 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    const float4 center = g_spec.Load(int3(px, 0));
    const float wet = g_wet.Load(int3(px, 0)).x;

    // ══ 门关（`push.firefly == 0`）：这一段从早退到 lerp **逐字是 P4a**（改动它 = 改交付锚）══
    // 为什么宁可让门开的代码离它远一点，也不在同一条路径上插分支：见文件头「文件结构」那条实测
    // （三个分支的版本让门关档与 P4a 归档差出 15 格 × 1 个 float16 ULP）。
    if (push.firefly == 0u)
    {
        // 权重为 0（= 非湿面 + 天空/无效格）⟹ **原样搬输入**，四格全带、不进任何乘加。
        if (!(wet > 0.0))
        {
            g_out[px] = center;
            return;
        }

        // 中心格材质（本 pass 只为中心格取一次 G-buffer；tap 各自再取一次，与 à-trous 同形态）。
        // `min` 是防御性 clamp（越界 Load 返回 (0,0,0,1) 会把深度 0 当成贴脸表面），逐字同 pack。
        const int2 gpix = min(rtgiSignalFullPix(px),
            int2(int(push.fullW) - 1, int(push.fullH) - 1));
        const float dC = g_depth.Load(int3(gpix, 0));
        const float3 nC = octDecode(g_normal.Load(int3(gpix, 0)).xy);
        // 中心格 perceptual roughness：共享核的法向项 σ_eff = σ_n + r⁴ 吃它（推导 →
        // `rtgi_atrous_kernel.slang::rtgiNormalEdgeSigma`）。与 dC / nC 同一个 gpix = 同一个世界点。
        const float rC = g_metalrough.Load(int3(gpix, 0)).g;

        const int stepS = int(push.step);
        float3 sum = float3(0.0, 0.0, 0.0);
        float sumW = 0.0;
        // 5×5 孔洞核（与 à-trous 同形状、同"中心 tap 权重恰 1"的写法；只有 step 来自配置而不是轮次）。
        for (int oy = -2; oy <= 2; ++oy)
            for (int ox = -2; ox <= 2; ++ox)
            {
                const int2 q = clamp(px + int2(ox, oy) * stepS, int2(0, 0),
                    int2(int(push.halfW) - 1, int(push.halfH) - 1));
                const int2 gq = rtgiSignalFullPix(q);
                const float dQ = g_depth.Load(int3(gq, 0));
                const float3 nQ = octDecode(g_normal.Load(int3(gq, 0)).xy);
                // 🔴 与 à-trous 同一个函数（`rtgi_atrous_kernel.slang`）：本 pass 的"边缘断在哪"
                //   必须与三轮滤波一致，否则"湿面变干净"里掺进"换了一种核"。
                // ⚠ 本 pass **不**吃亮度项：spec 那一路的方差住在另一张图上
                //   （`rtgi_fixed_variance_spec`），接它 = 本刀多做一项裁决（下一步的可选项）。
                const float w = rtgiAtrousEdgeWeight(dC, dQ, nC, nQ, rC);
                sum += w * g_spec.Load(int3(q, 0)).rgb;
                sumW += w;
            }
        // sumW 恒 > 0（中心 tap 的 dd = nd = 0 ⟹ 两个 exp(0) 逐位 = 1，与 à-trous 同一条不炸的理由）。
        const float3 filtered = sum / sumW;
        // 混合：`.a` 透中心格（à-trous 末轮写的是"有表面样本"的 1.0，本 pass 没有资格改它的语义）。
        g_out[px] = float4(lerp(center.rgb, filtered, wet), center.a);
        return;
    }

    // ══ 门开（P4b 火点抑制）══
    const int2 halfMax = int2(int(push.halfW) - 1, int(push.halfH) - 1);
    // 🔴 这里**才**读 `.y`（门关那条路径连这一格都不加载）：pack 在 `firefly=0` 时照写 `.y`，
    //   所以 `.y` 的内容与 P4a 归档不同 —— 门关路径不读它 ⟹ 那句话对交付面没有影响。
    const float roughWet = g_wet.Load(int3(px, 0)).y;

    // 两枚权重都是 0（= 非湿面 + 天空/无效格）⟹ 原样搬输入。`!(x > 0.0)` 的形式理由见文件头。
    if (!(wet > 0.0) && !(roughWet > 0.0))
    {
        g_out[px] = center;
        return;
    }

    // ① 全距离火点 clamp（`.y > 0` 的格子都做，与远近无关）
    const float3 centerClamped = rtgiWetFireflyClamp(center.rgb, rtgiLuma(center.rgb), roughWet,
        px, halfMax);

    // ② 远处（距离门 = 0 ⟹ `.x == 0`）：只做 ①，**不**做空间滤波（P4a 第 2 档的裁决保留，
    //    理由见文件头「两枚权重、两件事」）。`.a` 仍透中心格。
    if (!(wet > 0.0))
    {
        g_out[px] = float4(centerClamped, center.a);
        return;
    }

    // ③ 近/中景：5×5（步长 = push.step）**截尾均值** = 丢掉 luma 最大/最小各 3 个，余下的按
    //    原来的深度/法向权重加权平均。目的不是"更聪明地摊平"，而是**不让均值把火点摊到邻域**
    //    （P4a 的实测症状 = W near 的 `#>1` 由 12 涨到 14，火点还在，只是糊成一圈晕）。
    //    与 ① 的分工：① 换掉中心格（全距离），③ 保证邻域统计不把那颗尖峰搬回来（近/中景）。
    //
    //    两条循环：第一遍逐 tap 收 luma 与权重，并顺手把**全均值**也累出来（同一套 `w`、同一个
    //    累加序 ⟹ 与门关那条路径的 `sum/sumW` 同式），因为退化情形要能退回它；第二遍只累成员。
    //    ⚠ 成员判定用 `luma ∈ [L3, L21]`（分位数**值**区间），不是"丢掉前 3 个下标"：并列时
    //      成员数可能 > 19，但那几个的**值**彼此相等 ⟹ 结果与并列顺序无关（确定性）。
    //    ⚠ 代价说清楚：本 pass 在 `.x > 0` 的格子上从 25 个 tap 涨到 25（中值）+ 25（收统计）
    //      + ≤25（成员累加），且 depth/normal 各取两遍。半分辨率 + 只作用在湿面，本批没有 GPU
    //      计时读数（要判代价得跑 `just cpu`，不在本刀射程）。
    const int2 gpix = min(rtgiSignalFullPix(px),
        int2(int(push.fullW) - 1, int(push.fullH) - 1));
    const float dC = g_depth.Load(int3(gpix, 0));
    const float3 nC = octDecode(g_normal.Load(int3(gpix, 0)).xy);
    const float rC = g_metalrough.Load(int3(gpix, 0)).g;  // 同上（中心格粗糙度进共享核的 σ_eff）
    const int stepS = int(push.step);

    float tapW[kWetWindowTaps];
    float tapLuma[kWetWindowTaps];
    float3 allSum = float3(0.0, 0.0, 0.0);
    float allW = 0.0;
    int tap = 0;
    for (int oy = -2; oy <= 2; ++oy)
        for (int ox = -2; ox <= 2; ++ox)
        {
            const int2 q = clamp(px + int2(ox, oy) * stepS, int2(0, 0), halfMax);
            const int2 gq = rtgiSignalFullPix(q);
            const float dQ = g_depth.Load(int3(gq, 0));
            const float3 nQ = octDecode(g_normal.Load(int3(gq, 0)).xy);
            tapW[tap] = rtgiAtrousEdgeWeight(dC, dQ, nC, nQ, rC);
            const float4 val = g_spec.Load(int3(q, 0));
            tapLuma[tap] = rtgiLuma(val.rgb);
            allSum += tapW[tap] * val.rgb;
            allW += tapW[tap];
            ++tap;
        }
    const float lumaLo = tapLuma[rtgiKthSmallestIndex(tapLuma, 3)];
    const float lumaHi = tapLuma[rtgiKthSmallestIndex(tapLuma, kWetWindowTaps - 1 - 3)];
    float3 tSum = float3(0.0, 0.0, 0.0);
    float tSumW = 0.0;
    tap = 0;
    for (int oy = -2; oy <= 2; ++oy)
        for (int ox = -2; ox <= 2; ++ox)
        {
            if (tapLuma[tap] >= lumaLo && tapLuma[tap] <= lumaHi)
            {
                const int2 q = clamp(px + int2(ox, oy) * stepS, int2(0, 0), halfMax);
                tSum += tapW[tap] * g_spec.Load(int3(q, 0)).rgb;
                tSumW += tapW[tap];
            }
            ++tap;
        }
    // tSumW **可能**为 0：中心格被截掉（它正是最亮的那几格之一）时成员只剩别处，而极远处硬深度
    // 断边的 tap 权重会 underflow 到 0。退化回全均值（`allW` 恒 > 0：中心 tap 权重逐位 = 1）
    // 比 0/0 出 NaN 好——一个 NaN 会顺着 unpack 进交付面。
    const float3 filtered = tSumW > 0.0 ? tSum / tSumW : allSum / allW;

    // 混合：插值起点是 **① clamp 过**的中心（顺序理由见文件头）；`.a` 恒透中心格。
    g_out[px] = float4(lerp(centerClamped, filtered, wet), center.a);
}
