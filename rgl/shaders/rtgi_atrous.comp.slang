// rtgi_atrous.comp.slang —— 实时 RTGI 链的**空间去噪（à-trous 小波滤波）**（docs/rtgi_realtime_plan.md §6 刀 5 后半）。
//
// ## 这一刀回答的问题
//
// **时域累积之后还剩多少空间噪声、能不能在边缘处不糊。** 时域那一刀的交付形态是「累积后的
// 1 spp 半分辨率 L」直接双线性进交付图：噪声比已压到 0.996（对探针臂），但那是**均值**——
// 逐像素方差仍在（EMA 窗长 ~20 帧 ⟹ 残余方差 ≈ 单样本的 1/20 量级），半分辨率双线性把它
// 带进交付图。本 pass 用**方差引导的 à-trous 滤波**在空间维再压一次：3 轮、step 1→2→4，
// 每轮 5×5 孔洞核（3 轮等效支撑 9×9），深度/法向/亮度三系数边缘停止。
//
// ## 一份 shader、三条 pass（step 走 push，不走三份文件）
//
// 图里有 `rtgi_atrous0/1/2` 三条 compute pass，全部录本 SPV，差别只有 push.step（1/2/4）与
// 输入输出接的是链上哪一格（A→B→`rtgi_diffuse`，装饰器接线）。**纯逐帧**：不读任何跨帧历史
// ⟹ 不需要 history 附件、不需要 commit（时域稳定由上游 temporal 负责，本 pass 是它的消费者）。
// 轮次语义住在装饰器与节点体（谁接谁），shader 只认「step + 我读什么写什么」。
//
// ## 数据产品：与 `rtgi_accum` 同轴（rgb = 辐亮度 L）
//
// 🔴 输入是**累积后的 L**（一阶矩 `rtgi_accum` 与二阶矩 `rtgi_accum2`），输出仍是 L——本文件
// 永远不许出现 π（唯一乘处在消费者 `rtgi.slang::rtgiIrradiance`，与 trace/temporal 同一条契约）。
// 第 3 轮的输出住**稳定名 `rtgi_diffuse`**：消费者 binding 52 从本刀起指它，将来加轮次/换
// 上采样形态只改装饰器内部接线，消费者与烘槽零改动。
//
// ## 方差 = max(0, m2 − m1²)，逐通道
//
// 二阶矩由 temporal 用**同一个 α** 递推（两条矩同帧同权重，`m2 − m1²` 才不会系统性偏负）。
// 本 pass 逐通道算 var.rgb，边缘停止的亮度项吃**亮度加权**的 var（`dot(var, lumaCoef)`）：
// 权重是标量（每 tap 一个），三通道各开一条指数会贵三倍而收益只是"彩色噪声被按通道拆"——
// GI 的彩色噪声本来就来自光照颜色而非噪声颜色，亮度域判据够用。clamp 到 0 是必须的：
// EMA 的 m2 与 m1² 是两条独立递推，fp16/fp32 舍入能让 m2 < m1²（差 ~1e-4 相对量），
// 不 clamp 则 sqrt 出 NaN，NaN 权重**静默污染整轮**（症状 = 一块黑斑随相机漂）。
//
// ## 边缘停止的三项（乘性组合）
//
//  · **深度**：`exp(-Δd² / 2σ_d²)`，σ_d = kSigmaDepth（**相对深度域**的绝对阈值，与
//    `rtgi_temporal.comp.slang` 的 kDepthTol 同量级同口径）。🔴 同那条 🔴：相对深度在远景被
//    投影压缩，同一个 σ 近处严远处松（远处该断的边缘断不掉 = 远景漏光），正确形态是世界空间
//    距离——与 history-fix 一起还，本刀不修。
//  · **法向**：`octDecode`（`scene.slang` 单一来源，与 light/ssr/trace 同一份解码）→
//    `exp(-(1-n·n)² / 2σ_n²)`。
//  · **亮度 × 方差**：`σ_l = K·sqrt(var) + kSigmaLumaEps`，`exp(-ΔL² / 2σ_l²)`。**K 按哪条尾分
//    两档**（`push.lumaSigmaCalibrated` 选）：nrd 尾 = `kSigmaLumaKCalib` = 0.25，legacy 尾与
//    出厂档 = `kSigmaLumaKLegacy` = 1.0（后者是本刀之前的那个数，**一个字没改**）。
//    0.25 是对**这把尺子**的标定，不是画质扫参挑出来的点：σ_l 该比的是"交付到本 pass 的那张
//    图自己还有多少残余起伏"，而 `sqrt(max(0, m2 − m1²))` 量到的是**单样本**尺度 σ_s —— 同一条
//    EMA 的残余只有 ≈`sqrt(α/(2−α))·σ_s ≈ 0.23σ_s`（α=0.1）⟹ 这枚 σ **系统性偏大约 4 倍**
//    （推导 + 实测 `median(k·σ/grad) ≥ 4` 的原文在 `docs/nrd_shape_plan.md` §6.1.0.9 的逐轮
//    scale 诊断，那节还写着"凡拿这枚 σ 当噪声尺度去除以空间量都会偏大 ~4 倍"）。
//    K=1.0 就是拿一把 4 倍长的尺子当"1 个标准差"用 ⟹ 边缘本该设防的地方 σ_l 先把它放过了；
//    **K = 1/4 按的就是这个偏差倍数**，把尺子按回它名义上要量的那个量。四档扫描
//    （2.0/1.0/0.5/0.25，§6.1.0.16 末）只用来核对这条标定对得上画面（DCR 随 K 变小单调升、
//    块 std p99 与火点 p99.9 不动），不用来挑数。两臂三机位的实测读数 → 同文 §6.1.0.17。
//    这是"方差引导"的落点：噪声大的像素 σ_l 大 ⟹ 邻域敢混（该糊的地方糊掉噪声）；已收敛的
//    像素 σ_l → eps ⟹ 只混几乎等亮的（细节保留）。eps 不是零：var 恰好为 0（全黑像素/常数
//    面）时 σ_l = 0 会让任何 ΔL > 0 的 tap 权重下溢成 0，除出来的均值反而不稳。
//
// ## 半分辨率对齐口径（逐字照 trace/temporal）
//
// 线程 = 信号网格 texel；读**渲染网格**资源（depth / gbuffer_normal）一律
// `rtgiSignalFullPix(px)` 取块左上纹素（倍数唯一来源 = `rtgi_signal_grid.slang`），
// `Load` 直取不引入 sampler。本 pass 不重建世界点（不做重投影），所以只吃纹素对齐、不吃
// uv 中心口径——但**两边必须同一个 `px*2`**，否则边缘停止采到的深度与 temporal 遮挡校验
// 判的深度差半个全像素，症状 = 几何边缘一圈滤波半径被深度项悄悄改掉。
//
// ## 递归历史（门 `rtgi.nrd_shape`，`docs/denoiser_mechanism_spec.md` §2）：第 0 轮的输出**跨帧**
//
// 自研尾的第一刀把 temporal 的**颜色历史**从「上一帧的 `rtgi_nrd_accum`」换成「上一帧**本 pass 第 0 轮**
// 的输出」（SVGF 的递归历史：空间滤波的结果进历史，等效空间支撑才随帧累积，而不是每帧重新付一遍）。
// 本文件因此多了一个**跨文件的身份**：第 0 轮输出 = 帧末那条 `rtgi_nrd_commit` 的**源**（配对与"哪一轮"
// 的单一真相源 = `render_graph.cppm::kRtgiNrdRecursionRound`，装饰器与本 pass 的节点体都从它取）。
//
// 🔴 **由此得到一条通道契约：第 0 轮输出的 `.a` 必须是本帧 viewZ，而不是常数 1.0**。
// 那张图跨帧之后就是 temporal 的 `g_history`，而那边**逐字照旧**在用 `prevZ = g_history[prevPx].a`
// 做 disocclusion 的深度判据（`rtgi_nrd_temporal.comp.slang` 的「输出格式」那节）。第 0 轮的输入
// `g_m1` = `rtgi_nrd_accum`，它的 `.a` 正是 temporal 写的本帧 viewZ ⟹ 中心格的 `.a` 原样透出 =
// 历史里那一格的 viewZ 与换历史之前**逐字同一个数**，深度判据一个字都不用改。
// 若这里仍写 1.0：`prevZ` 恒 1.0 ⟹ `prevZ > 0` 全过、相对深度那条全不过 ⟹ **每帧都判"历史不可用"**
// ⟹ 递归静默失效而画面照动（正是本仓反复踩的那类不响亮错）。判据 = 源树锚
// 「nrd 自研尾递归历史源树契约」②（`tests/test_restir_gi.cppm`），反向半边 = 本文件的 push 门。
//
// 🔴 **只改第 0 轮、只改门开档**：`push.outAlphaViewZ` 由节点体按「本轮 == `kRtgiNrdRecursionRound`
// **且** `nrdShape`」给 0/1。门关（legacy 尾与出厂档）恒 0 ⟹ 写回的仍是常数 1.0，`.a` 通道与
// 第 0/1/2 轮的**每一个字节**与本刀之前逐位相同；第 1/2 轮的输出没人跨帧读，所以它们的 `.a`
// 也保持 1.0（不给"顺带统一"留机会：多一处不同就多一处要证的东西）。
//
// ## 确定性
//
// 输入只有 push（尺寸 + step + 上面那枚 `.a` 档）与纹理内容，不读时钟、不用随机设备（同链上纪律：
// 本 pass 的输出直接进交付图，任何非确定输入都会破坏门关逐位锚之外的可比性）。
// ⚠ 门开档的第 0 轮从此**有跨帧后果**（它的输出进历史），但"确定性"这条不变：同一批输入仍出
// 同一批字节，跨帧的因果由 temporal 那一环的历史判据负责，不在本文件。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整段号）
//
//   0 = `rtgi_accum`（一阶矩，SAMPLED_IMAGE；round 0 时**同时**是 g_prev 的来源，见下）
//   1 = `rtgi_accum2`（二阶矩 RGBA32F，SAMPLED_IMAGE）
//   2 = depth（全分辨率 eD32Sfloat，eDepth aspect，`Load` 直取）
//   3 = gbuffer_normal（全分辨率 RG16_SNORM oct，`Load` 直取）
//   4 = `g_prev`（上一轮输出：round 0 = `rtgi_accum` / round 1 = `rtgi_atrous_a` /
//       round 2 = `rtgi_atrous_b`，全 SAMPLED_IMAGE）
//   5 = `RWTexture2D<float4>` 输出（round 0/1 = 中间图 A/B，round 2 = `rtgi_diffuse`）
//
// 🔴 **round 0 的 0 与 4 是同一枚堆槽**（都指 `rtgi_accum` 的采样描述符）：round 0 没有
// "上一轮"，输入就是时域均值本身。两枚描述符指向同一张图**只读**，合法且免费——比给 shader
// 加一个"round 0 走不同分支"的运行时判据便宜，而那个分支会让三条 pass 的 SPV 活性不同、
// compute-access 反射对不上（接口表按 shader 文件建，不按 pass）。

import scene;  // octDecode（G-buffer 法线解码单一来源，与 light/ssr/trace 同一份）
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 8 个 4B 槽、零 padding；尺寸契约单一落点 = `rgl_reflect_compute_push` 生成物
/// （理由逐字同 `rtgi_trace.comp.slang` 那段，不在 shader 里手写 assert）。
struct RtgiAtrousPush
{
    uint  halfW;           // 输出图宽 = dispatch 覆盖的像素宽（越界守卫）
    uint  halfH;           // 输出图高
    uint  fullW;           // 渲染网格宽（半→全纹素换算）
    uint  fullH;           // 渲染网格高
    uint  step;            // 本轮 à-trous 步长（1/2/4，逐轮加倍；节点体按 pass.state 给）
    uint  outAlphaViewZ;   // 输出 `.a` 写什么：0 = 常数 1.0（"有表面样本"，legacy 尾与第 1/2 轮）；
                           // 1 = 中心格 `g_m1.a`（= 本帧 viewZ）。**只**在门开档的第 0 轮给 1，
                           // 那一轮的输出 = 下一帧 temporal 的颜色历史，而那边吃 `.a` 做深度判据
                           // （理由全文 = 文件头「递归历史」那节；单一真相源
                           // `render_graph.cppm::kRtgiNrdRecursionRound`）
    uint  copyOnly;        // M3 缩核（2026-11-16）：1 = 本轮**不滤波**，把 `g_prev` 的中心格逐字节
                           // 抄到 `g_out` 后直接返回。0 = 正常 5×5 孔洞核滤波。
                           // 🔴 **legacy 尾恒 0**（决定点 = `rtgi_realtime_denoise.cppm::
                           //    atrousRoundIsCopyOnly`，那条函数第一行就 `if (!nrdShape) return false;`）
                           //    ⟹ 出厂档与对照臂逐位不变；只有门开档的**最后一轮**给 1。
                           // 为什么"抄一遍"而不是"少发一轮 dispatch"：三轮 à-trous 是同一条接线表
                           // (`kRtgiAtrousStages`) 长出来的图拓扑，摘掉一条 pass 会连带改附件表项数、
                           // 词表、`checkSpec` 对账与逐位锚 —— 那是另一刀的裁决。这一刀只回答
                           // "nrd 臂的第 3 轮（step 4，等效支撑最宽、最容易抹平鹅卵石）值不值得它的花费"，
                           // 所以拓扑不动、只让那一轮退化成拷贝：GPU 侧仍然一读一写（`rtgi_diffuse`
                           // 必须有写者），但 25 抽头的指数权重与 4 张图的采样全省掉。
                           // ⚠ 仍付一次全屏 copy 的带宽；真要去掉这条 pass 要连图拓扑一起裁决。
    uint  lumaSigmaCalibrated;
                            // σ_l 的 K 吃哪一档（**标定档选择位**，不是"要不要标"的开关）：
                            //  0 = `kSigmaLumaKLegacy` = 1.0 ⟹ **legacy 尾与出厂档恒在这一档**；
                            //  1 = `kSigmaLumaKCalib`  = 0.25 ⟹ nrd 尾（`rtgi.nrd_shape` 开）。
                            // 为什么必须分两档、而不是一行改掉常数（2026-11-16 本刀）：本 pass 三轮
                            // **门关档也在跑**（`appendRtgiDenoiseTail` 的 `else` 分支 =
                            // `appendRtgiAtrousOnly`），所以"把 1.0 改成 0.25"会连出厂档一起改掉；
                            // 而 0.25 这把尺子的依据只覆盖了 nrd 尾的**矩来源**（门开读
                            // `rtgi_nrd_accum/accum2`，门关读 `rtgi_fixed/fixed2`，两档不同口径）。
                            // 🔴 唯一决定点 = `rtgi_realtime_denoise.cppm::atrousLumaSigmaCalibrated`，
                            //    它的第一行就是 `if (!nrdShape) return false;` —— 那行是"legacy 逐位
                            //    不变"唯一的机器可验落点（`tests/test_restir_gi.cppm` 的 σ_l 标定档
                            //    源树锚按源文本钉它，与上面 `copyOnly` 同一条纪律）。
                            // ⚠ 0.25 的标定理由不在这里：文件头「边缘停止的三项」+
                            //    `docs/nrd_shape_plan.md` §6.1.0.17（三机位两臂实测读数）。
                            // 布局承重：仍是第 8 格、4B、32B 零 padding（与上一格 `copyOnly` 同宽、
                            // 相邻、都是语义位 ⟹ 串一位 = 把"拷贝档"当"σ_l 档"用，画面照动）。
};

[[vk::binding(0, 0)]] Texture2D<float4> g_m1;
[[vk::binding(1, 0)]] Texture2D<float4> g_m2;
[[vk::binding(2, 0)]] Texture2D<float> g_depth;
[[vk::binding(3, 0)]] Texture2D<float2> g_normal;
[[vk::binding(4, 0)]] Texture2D<float4> g_prev;
[[vk::binding(5, 0)]] RWTexture2D<float4> g_out;

[[vk::push_constant]] RtgiAtrousPush push;

// 天空判据：逐字同 trace/temporal 的 kFarDepth（三方必须同一个数，理由在 temporal 那边）。
static const float kFarDepth = 0.9999;

// ── 边缘停止的三枚 σ / 系数（本刀的调定值；调参判据 = 去噪臂 vs GT + 边缘目视）──
// σ_d：深度项（[0,1] 相对深度域）。0.001 = 与 temporal 遮挡校验 kDepthTol 同量级——两条判据
// 若差一个量级，会出现"历史被拒的像素边缘却不设防"（或反之）的中间带，归因极难。
static const float kSigmaDepth = 0.001;
// σ_n：法向项，吃 (1 − n·n)。0.05 ≈ 18°（cos 0.95）——GI 是低频量，比 SSR 的法向容差宽一档
// 是应该的；真正的硬边由深度项兜住。
static const float kSigmaNormal = 0.05;
// σ_l = K·sqrt(var) + eps：亮度项。**K 按"哪条尾"分两档**（`push.lumaSigmaCalibrated` 选，
// 唯一决定点在节点体 `atrousLumaSigmaCalibrated`）：
//  · `kSigmaLumaKLegacy = 1.0` —— legacy 尾与出厂档，**本刀一个字未改**（SVGF 一脉"按标准差
//    开范围"的整数倍起步，当初的判断是"宁可边缘欠平滑，不要过平滑把读数读成糊得对"）。
//  · `kSigmaLumaKCalib = 0.25` —— nrd 尾，2026-11-16 的 **σ 尺度标定档**。
// 🔴 0.25 是**标定**，不是"扫参扫到的最好看点"。这把尺子的错在量纲上、有名有姓：σ_l 吃的
//    `sqrt(max(0, m2 − m1²))` 量的是**单样本** σ_s，而喂进本 pass 的 `m1` 自己已经过时域 EMA，
//    残余只剩 ≈ `sqrt(α/(2−α))·σ_s ≈ 0.23σ_s`（α=0.1）⟹ 这枚 σ **系统性偏大约 4 倍**
//    （推导与实测 `median(k·σ/grad) ≥ 4` → `docs/nrd_shape_plan.md` §6.1.0.9 的逐轮 scale 诊断）。
//    K=1.0 就是拿"偏大 4 倍的尺子"当"1 个标准差"用 ⟹ 边缘本该设防的地方 σ_l 先把它放过了；
//    取 **1/4** = 把这把尺子按回它名义上要量的那个量。比值由**偏差**定，不由读数定；
//    四档扫描（2.0/1.0/0.5/0.25）只用来核对"这条标定方向对得上画面"（DCR 单调升、块 std p99
//    与火点不动），不用来挑数。两臂三机位的实测读数 → 同文 §6.1.0.17。
// eps = 1e-3（L 域，相对天空 ~400 / 表面 ~1 的工作区间是 3~4 个数量级以下，不会把该混的挡掉，
// 只挡 NaN 与全零退化）。
static const float kSigmaLumaKLegacy = 1.0;
static const float kSigmaLumaKCalib = 0.25;
static const float kSigmaLumaEps = 0.001;

// Rec.709 亮度系数（与量具脚本 rtgi_tools/rtgi_temporal_arm.py（build 目录，未入库）的
// luma_bytes 同一组数——方差、
// 边缘停止、验收读数三者必须在同一个"亮度"定义上，否则"亮度比 ≈ 1"判据与 shader 的 σ_l
// 各说各话）。
static const float3 kLumaCoef = float3(0.2126, 0.7152, 0.0722);

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同 rtgi_trace）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏）。同 trace/temporal 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    // M3：nrd 臂的最后一轮 = 逐字节拷贝（理由见 push.copyOnly 那一段）。
    // 🔴 位置承重：必须在**任何一次 Load 之前**。放在天空分支之后 = 还在读 depth（甚至 normal /
    //   两张矩图），这一轮的"省"就只剩指数与累加，而 4 张图的采样才是大头。
    // 抄的是 `g_prev` 的中心格 = 本轮输入自己 ⟹ 交付值与"上一轮输出"逐位相同；天空/无效格上一轮
    // 已写全零 ⟹ 这里连"天空写零"那条分支都不需要（且 `.a` 的口径自动跟着上一轮：有效格 1.0、
    // 天空 0.0，与 legacy 尾第 2 轮的输出同一套编码）。
    if (push.copyOnly != 0u)
    {
        g_out[px] = g_prev.Load(int3(px, 0));
        return;
    }
    const int2 gpix = rtgiSignalFullPix(px);  // 信号格 → 渲染格：取块左上渲染纹素（倍数的唯一来源 = rtgi_signal_grid.slang）
    const float dC = g_depth.Load(int3(gpix, 0));

    // 天空：与 temporal 的天空分支同值写全零（消费者采到 0 = 无 GI，与上游逐位同判据；
    // 不做"把邻域陆地 GI 滤进天空"——天空没有接收面，那个量没有定义）。
    if (dC >= kFarDepth)
    {
        g_out[tid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    // 中心帧：深度 / 法向 / 一阶矩 / 二阶矩 → 方差（逐通道，clamp 见文件头）。
    const float3 nC = octDecode(g_normal.Load(int3(gpix, 0)));
    const float4 m1C = g_m1.Load(int3(px, 0));
    const float4 m2C = g_m2.Load(int3(px, 0));
    const float3 varC = max(float3(0.0, 0.0, 0.0), m2C.rgb - m1C.rgb * m1C.rgb);
    // 亮度项的 σ 吃**中心**方差（"这块像素自己有多噪"决定它敢不敢混邻居；tap 自己的方差
    // 不参与——那是邻居的噪声水平，不是"能不能混进来"的判据）。
    // K 取哪一档由 push 定（0 = legacy 尾与出厂档 1.0，1 = nrd 尾标定档 0.25；两档的理由与
    // "为什么这是标定不是扫参"见上面常数那一段，唯一决定点在节点体）。
    const float sigmaLumaK = push.lumaSigmaCalibrated != 0u ? kSigmaLumaKCalib : kSigmaLumaKLegacy;
    const float sigmaL = sigmaLumaK * sqrt(dot(varC, kLumaCoef)) + kSigmaLumaEps;
    const float lumaC = dot(m1C.rgb, kLumaCoef);

    const int stepS = int(push.step);
    float3 sum = float3(0.0, 0.0, 0.0);
    float sumW = 0.0;
    // 5×5 孔洞核（à-trous：offset ∈ [-2,2]² × step，逐轮撑大支撑 ⟹ 3 轮等效 9×9）。
    // 中心 tap 的三项全为 0 指数 = 权重恰 1（exp(0) 逐位 = 1，不额外写分支）。
    for (int oy = -2; oy <= 2; ++oy)
        for (int ox = -2; ox <= 2; ++ox)
        {
            // 越界 tap **钳边**（等价 CLAMP_TO_EDGE）：半分辨率图在屏幕边缘没有邻居，
            // 跳过会让边缘一圈只剩中心 = 不滤波（症状 = 交付图贴屏幕边一条 1-2 texel 的噪带）。
            const int2 q = clamp(px + int2(ox, oy) * stepS, int2(0, 0),
                int2(int(push.halfW) - 1, int(push.halfH) - 1));
            const int2 gq = rtgiSignalFullPix(q);  // 同上（tap 自己的格 → 它的渲染纹素）
            const float dQ = g_depth.Load(int3(gq, 0));
            // 深度边缘停止（相对深度域，已知不足见文件头 🔴）。
            const float dd = dQ - dC;
            float w = exp(-(dd * dd) / (2.0 * kSigmaDepth * kSigmaDepth));
            // 法向边缘停止（octDecode 单一来源）。
            const float3 nQ = octDecode(g_normal.Load(int3(gq, 0)));
            const float nd = 1.0 - max(dot(nQ, nC), 0.0);
            w *= exp(-(nd * nd) / (2.0 * kSigmaNormal * kSigmaNormal));
            // 亮度 × 方差边缘停止（比较的是**上一轮输出**的亮度，round 0 = 时域均值）。
            const float4 cQ = g_prev.Load(int3(q, 0));
            const float dl = dot(cQ.rgb, kLumaCoef) - lumaC;
            w *= exp(-(dl * dl) / (2.0 * sigmaL * sigmaL));
            sum += w * cQ.rgb;
            sumW += w;
        }
    // sumW 恒 > 0（中心 tap 权重 1），除法不会炸。`.a` 那一格有**两档**（见文件头「递归历史」）：
    //  · `outAlphaViewZ == 0` → 写 1 表示"有表面样本"（消费者只读 `.rgb`，与 accum 的 a = 历史
    //    长度**不同语义**——diffuse 是逐帧滤波产物，没有长度概念）。legacy 尾与第 1/2 轮恒在这一档
    //    ⟹ 与递归那一刀之前**逐字节相同**。
    //  · `outAlphaViewZ == 1` → 透中心格 `g_m1.a`（门开档第 0 轮 = `rtgi_nrd_accum.a` = 本帧
    //    viewZ）。这一轮的输出跨帧之后就是 temporal 的 `g_history`，而那边 `.a` 一直是 viewZ：
    //    透传 = 历史那一格的 viewZ 与换历史来源之前**同一个数**，disocclusion 的深度判据一字未改。
    //    天空分支在上面已写全零（`.a = 0` 同口径 = 下一帧 `prevZ > 0` 自动拒掉那格历史）。
    const float outA = push.outAlphaViewZ != 0u ? m1C.a : 1.0;
    g_out[tid.xy] = float4(sum / sumW, outA);
}
