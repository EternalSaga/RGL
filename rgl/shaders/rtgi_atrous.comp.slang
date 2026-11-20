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
//  · **亮度 × 方差**：`σ_l = K·sqrt(var)·尺度 + kSigmaLumaEps`，`exp(-ΔL² / 2σ_l²)`。**尺度按哪条
//    尾分两档**（`push.lumaSigmaCalibrated` 选）：nrd 尾 = 逐像素 `1/√max(A,1)`，A = `rtgi_nrd_len.r`
//    （本格历史帧数，1..12）；legacy 尾与出厂档 = **恒 1.0 且不读那张图**（后者是本刀之前的那个形态，
//    **一个字没改**）。
//    为什么尺度是 `1/√A`：`sqrt(max(0, m2 − m1²))` 量到的是**单样本**散布 σ_s，而喂进本 pass 的
//    `m1` 自己已经过了 A 帧时域复用 ⟹ 它的残余起伏 ≈ `σ_s/√(2A−1)`（帽饱和后的递推是**真 EMA**，
//    等效噪声窗是 `2A−1`，**不是** A；推导与独立数值复核 → `docs/nrd_shape_math_review.md` F1/F5）。
//    🔴 已知偏差：按 `1/√A` 取尺度时，这把尺子比真实残余宽约 `√(2(2A−1)/A)`（A=12 时 1.96 倍）；
//    再叠加同一篇 F3 的方差双重计数（`E[var]≈2σ²`）后合计约 2 倍。本文件**不改**这一档：先修
//    方差来源（F3/F4）再重标，`docs/nrd_shape_math_review.md` §5 的排序理由。
//    写者 `rtgi_nrd_temporal` 的 `historyLen = min(prev+1, 12)` 与 α = 1/n 爬坡是同一事实的两个
//    通道）。所以"该乘多少"由**每个像素自己的历史**给，而不是由一枚全局常数给：A=1（去遮挡/新露出）
//    拿 1.0 = 尺子最松（那里噪声确实最大），A=12 拿 0.289。上一批的全局 0.25 是"稳态那一档"替
//    整条曲线打工，且比**任何**像素该有的尺度都紧（0.25 ↔ 等效窗长 ~19，而本链上限 12），本批
//    **删掉**那个常数、不留第二份真相。逐条推导 + 为什么必须 clamp 到 1 + 为什么不用 `rsqrt`
//    → 上面那枚常数的注释；两臂三机位的实测读数 → `docs/nrd_shape_plan.md` §6.1.0.17（全局 0.25）
//    与 §6.1.0.18（逐像素 1/√A，含"远景糊是核足迹还是半分辨率网格"的那条诊断腿）。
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
//   6 = `rtgi_nrd_len`（**只用 `.r`** = 本格历史帧数 A，1..12；SAMPLED_IMAGE 半分辨率，
//       写者 = 同尾的 `rtgi_nrd_temporal` 的第三条输出。**只**在 `push.lumaSigmaCalibrated != 0`
//       时被 `Load` 一次；门关档那张图在图上**不存在**，节点体把本枚描述符**别名**到本轮
//       `g_m1` 的采样槽 —— 见下面那条 🔴 的同一手法）
//   7 = `gbuffer_metalrough`（全分辨率 RGBA8_UNORM，**只用 `.g`** = perceptual roughness；
//       2026-11-19 噪点批）。🔴 这条声明**只在交付态编译单元里存在**（宏 `RGL_NORMAL_ROUGH_OFF`
//       在函数签名上分叉，见 `rtgi_atrous_kernel.slang` 那段「编译期两态」）：门关 / legacy 两档
//       选的是另一枚 SPV，里面连这条 binding 都没有 ⟹ 节点体的 mapping 也按臂分叉（基线态
//       少映射一条 = 合法，`resolveComputeBindings` 只咬"映射了表里没有的名字"那一侧）。
//       与 binding 6 的另一半**不同**：附件本身在每一档的图里都在（deferred G-buffer 契约表
//       `kGBufferAttachments` 的 `[3]`），所以不需要"别名描述符"那套手法，图读边也照旧恒发。
//
// 🔴 **round 0 的 0 与 4 是同一枚堆槽**（都指 `rtgi_accum` 的采样描述符）：round 0 没有
// "上一轮"，输入就是时域均值本身。两枚描述符指向同一张图**只读**，合法且免费——比给 shader
// 加一个"round 0 走不同分支"的运行时判据便宜，而那个分支会让三条 pass 的 SPV 活性不同、
// compute-access 反射对不上（接口表按 shader 文件建，不按 pass）。
// ⚠ **门关档的 6 与 0 也是同一枚堆槽**，理由同上一条的另一半：SPV 无条件声明 binding 6，
//   mapping 就得覆盖它（少一条 = 采样一枚从未写入的描述符，VVL 当场红），而门关那一档既没有
//   这张图也永远不读它 ⟹ 别名到同规格（signal 档）的 `g_m1` 是**唯一**自洽的处置。
//   判点 = `render_graph.cppm::rtgiAtrousLenName`（门关返回空串）+ 节点体
//   `ensureAtrousInputSlots` 的那条 `if (names.len.empty())`；源树锚 ①④ 各钉一边。

import scene;  // octDecode（G-buffer 法线解码单一来源，与 light/ssr/trace 同一份）
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）
import rtgi_atrous_kernel;  // 深度 + 法向两相边缘停止（**与湿面后置滤波 pass 同一份判式**，抽的理由在那份文件头）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 9 个 4B 槽、零 padding、36B；尺寸契约单一落点 = `rgl_reflect_compute_push` 生成物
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
                            // σ_l 要不要吃**逐像素历史长度** `g_len.r`（尺度档，判点全文见文件头
                            // 「亮度 × 方差」那一条）：
                            //  0 = 尺度恒 **1.0**，且**一次都不 `Load` `g_len`** ⟹ **legacy 尾与
                            //     出厂档恒在这一档**：σ_l = `push.sigmaLumaK`·sqrt(var) + eps，
                            //     与本刀之前逐字节同（三枚门关截图锚的前提）；
                            //  1 = σ_l = `push.sigmaLumaK`·sqrt(var)·(1/√max(A,1)) + eps，
                            //     A = `rtgi_nrd_len.r`（1..12）⟹ nrd 尾（`rtgi.nrd_shape` 开）。
                            // 为什么这一位**必须**留着（2026-11-16 上一批立、本批沿用）：本 pass 三轮
                            // **门关档也在跑**（`appendRtgiDenoiseTail` 的 `else` 分支 =
                            // `appendRtgiAtrousOnly`），而门关档连 `rtgi_nrd_len` 这张图都不存在
                            // （`:decorate_rtgi_nrd` 整段不落地）⟹ 没有"顺手统一"这条路，
                            // 也没有"让门关也读 len"这条路（读一张不存在的图）。
                            // 🔴 两侧各有一枚唯一决定点，缺一即漂：
                            //    · `rtgi_realtime_denoise.cppm::atrousLumaSigmaCalibrated`（本位的值，
                            //      第一行 `if (!nrdShape) return false;`）；
                            //    · `render_graph.cppm::rtgiAtrousLenName`（门关返回**空串** = 不发
                            //      图边、不领新槽，节点体把 `g_len` **别名**到本轮 `g_m1` 已有的
                            //      采样槽 —— mapping 必须覆盖 SPV 声明的每一条 binding）。
                            //    两行合起来是"legacy 尾逐位不变"唯一的机器可验落点；
                            //    `tests/test_restir_gi.cppm` 的 σ_l 源树锚按源文本钉它们。
                            // ⚠ 本位的语义在 2026-11-16 换过一次：上一批它是"吃 0.25 还是吃 1.0"，
                            //    本批 0.25 被逐像素 `1/√A` 取代并**删除**（同一个物理量不许留两份
                            //    真相）。读数与推导 → `docs/nrd_shape_plan.md` §6.1.0.17 / §6.1.0.18。
                            // 布局承重：仍是第 8 格、4B、零 padding（与上一格 `copyOnly` 同宽、
                            // 相邻、都是语义位 ⟹ 串一位 = 把"拷贝档"当"σ_l 档"用，画面照动）。
    float sigmaLumaK;    // σ_l 的**亮度系数** K（配置 `rtgi.denoise.sigma_luma`，出厂 **1.0**）。
                         // σ_l = `push.sigmaLumaK` · sqrt(亮度加权 var) · 尺度 + `kSigmaLumaEps`，
                         // 尺度那一支由上面的 `lumaSigmaCalibrated` 选（门关恒 1.0）。
                         // 🔴 2026-11-17 之前它是本文件的 `static const float kSigmaLumaKLegacy = 1.0`
                         //   （**两档共用**同一个 K，差别只在乘不乘 `1/√A`）。搬进 push 的理由与另三枚
                         //   同：它是这个尾上能脱离图拓扑单独商量的数值，留在 shader 里 = 每次扫档都要
                         //   `just reflect` + 重编译。出厂值 1.0 ⟹ `1.0 * x` 逐位 = `x` ⟹ 三枚门关
                         //   逐位锚不动（这条是硬验收）。
                         // ⚠ 它**不是** σ_l 本身，是 σ_l 的**倍率**：真正的 σ_l 还带 sqrt(var) 与尺度，
                         //   字段名因此带 K 后缀（叫 `sigmaLuma` 会被读成"可以直接给一个绝对数"）。
                         //   值域（> 0 且有限）在解析期点名拒绝，判点 = `runtime_config:failfast`
                         //   的 `readRtgiDenoiseBlock`；本文件不夹、不兜底（同一判据两份真相）。
};

[[vk::binding(0, 0)]] Texture2D<float4> g_m1;
[[vk::binding(1, 0)]] Texture2D<float4> g_m2;
[[vk::binding(2, 0)]] Texture2D<float> g_depth;
[[vk::binding(3, 0)]] Texture2D<float2> g_normal;
[[vk::binding(4, 0)]] Texture2D<float4> g_prev;
[[vk::binding(5, 0)]] RWTexture2D<float4> g_out;
[[vk::binding(6, 0)]] Texture2D<float4> g_len;   // `rtgi_nrd_len`（**只用 `.r`** = 本格历史帧数 A）
#ifndef RGL_NORMAL_ROUGH_OFF
// 中心格 perceptual roughness（`.r` = metallic，本 pass 不读）。🔴 **只在交付态编译单元里声明**
// （2026-11-20 B′：门关 / legacy 两档吃 `rtgi_atrous.comp_RGL_NORMAL_ROUGH_OFF.spv`，那份产物里
// 连这条 binding 都没有 ⟹ 节点体的 mapping 也按臂分叉）。两态的分界与理由 →
// `rtgi_atrous_kernel.slang` 那段「编译期两态」。
[[vk::binding(7, 0)]] Texture2D<float4> g_metalrough;
#endif

[[vk::push_constant]] RtgiAtrousPush push;

// 天空判据：逐字同 trace/temporal 的 kFarDepth（三方必须同一个数，理由在 temporal 那边）。
static const float kFarDepth = 0.9999;

// ── 边缘停止的三项（深度 / 法向两项已抽到 `rtgi_atrous_kernel.slang`，那里写了抽的理由与逐位
//    不变的前提；本文件只留**亮度项**，因为它吃本 pass 独有的 m1/m2/σ_l 尺度档）──
// σ_d / σ_n 的取值与来历（为什么 0.001、为什么 0.05 ≈ 18°）→ `rtgi_atrous_kernel.slang`。
// 🔴 本文件**不许**再出现第二份 `exp(-Δd²/…)`：那是 P4a 之后第二个写这条判式的地方，
//    而开/关档的对撞读数里会掺进"核不一样"这一项（同一条纪律在 `kRtgiAtrousStagesSpec` 的
//    step 判据上写作 static_assert，在这里只能靠源树锚 + 本行）。

// σ_l = K·sqrt(var)·尺度 + eps：亮度项。**K 从 push 来（配置 `rtgi.denoise.sigma_luma`，出厂
// 1.0，唯一声明处 = `rgl/base/runtime_config.cppm` 的 `RtgiDenoiseTuning::sigmaLuma`）；尺度按
// "哪条尾"分两档**（`push.lumaSigmaCalibrated` 选，唯一决定点在节点体 `atrousLumaSigmaCalibrated`
// + `rtgiAtrousLenName`）：
//  · 门关（legacy 尾与出厂档）= `push.sigmaLumaK`（出厂 1.0）× 尺度 **1.0**，**且一次都不读 `g_len`**
//    ——这一档与本刀之前逐字节同（SVGF 一脉"按标准差开范围"的整数倍起步，当初的判断是"宁可边缘
//    欠平滑，不要过平滑把读数读成糊得对"）。
//  · 门开（nrd 尾）= `push.sigmaLumaK` × 逐像素 `1/√max(A,1)`，A = `rtgi_nrd_len.r`（1..12，
//    上限由配置 `rtgi.denoise.slow_history` 给）。
// 🔴 **为什么是 1/√A，而不是一个全局常数**（2026-11-16 本刀；上一批那个 0.25 已被本式**取代并删除**）：
//    σ_l 要量的是"喂进本 pass 的这张图自己还剩多少起伏"。`sqrt(max(0, m2 − m1²))` 量到的是
//    **单样本**散布 σ_s（一帧一个样本的方差），而 `m1` 自己已经过了 A 帧时域复用 ⟹ 它的残余噪声
//    ≈ `σ_s/√(2A−1)`（帽饱和后的递推是真 EMA，等效噪声窗 `2A−1` 而不是 A；`docs/nrd_shape_math_review.md`
//    F1/F5 的推导与数值复核）。所以"该乘多少"不是标定出来的常数，而是**每个像素
//    自己的历史长度**：A=1（去遮挡/刚露出）尺度 = 1.0 = 尺子最松，那里噪声确实最大；A=12 → 0.289。
//    ⚠ 上一批的全局 0.25 就是在拿"稳态那一档"替整条曲线打工，而且偏得太狠：0.25 = 1/4 对应
//    等效窗长 ~19 帧（α=0.1 的 EMA 残余比 ≈0.23），而本链的历史**上限是 12**（1/√12 ≈ 0.289）
//    ⟹ 全局值比**任何**像素该有的尺度都紧，A=1 的格尤其被错待（该糊的没糊）。逐像素式既给得
//    出 A=1 处该有的宽松，也给得出稳态处该有的收紧，所以那个全局数**不留在**这里当兜底 ——
//    同一个物理量有两个数就是第二份真相。
//    两臂三机位的实测读数 → 同文 §6.1.0.17（全局 0.25）/ §6.1.0.18（逐像素 1/√A）。
// 尺度式的两个细节都是判点（源树锚 ②③ 各钉一条）：
//  · `max(A, 1.0)`：天空/无效格写者那边写 **0**（`rtgi_nrd_temporal` 的 `.r` 语义），而 `1/√0` =
//    inf 会把 σ_l 抬成 inf ⟹ 权重全塌成 1 = 整幅**无差别糊掉**（不响亮，画面照动）。clamp 到 1
//    同时给出"A=1 退化成尺度 1.0"这条退化：`1/√max(1,1)` = 1.0 **逐位**等于门关那一档的尺度。
//  · `1.0 / sqrt(...)` 而不是 `rsqrt(...)`：后者在驱动里是近似指令，会把"逐位可复现"这条底线
//    交给实现细节（本 pass 的输出直接进交付图，同文件头「确定性」那节）。
// eps = 1e-3（L 域，相对天空 ~400 / 表面 ~1 的工作区间是 3~4 个数量级以下，不会把该混的挡掉，
// 只挡 NaN 与全零退化）。
// ⚠ 这里**没有** K：2026-11-17 之前它曾是 `static const float kSigmaLumaKLegacy = 1.0`（两档共用
//   同一个数），现在它是 push 字段 `sigmaLumaK` ← 配置 `rtgi.denoise.sigma_luma`（出厂 1.0）。
//   搬走的不是"这一档好不好"的判断，而是"扫它要花一次重编译"的成本；出厂值逐字不变，
//   三枚门关逐位锚因此不动（`1.0 * x` 逐位 = `x`）。值域判点在解析期，本文件不再兜底。
static const float kSigmaLumaEps = 0.001;

// Rec.709 亮度系数：P4b（2026-11-19）搬进 `rtgi_atrous_kernel.slang`（纯搬移、同一个数、
// 同一条 `dot`），因为湿面后置滤波的火点判式（中心 luma ÷ 邻域 luma 中值）现在也要在**同一个
// "亮度"定义**上比数。本文件从此经 `rtgiLuma()` 取，不再留第二份系数。
// ⚠ 系数与量具脚本 rtgi_tools/rtgi_temporal_arm.py（build 目录，未入库）的 luma_bytes 同一组数：
//   方差、边缘停止、火点判式、验收读数四者必须在同一个亮度定义上，否则"亮度比 ≈ 1"判据与
//   shader 的 σ_l 各说各话。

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
#ifndef RGL_NORMAL_ROUGH_OFF
    // 法向边缘停止的 σ 那一端吃**中心格粗糙度**（2026-11-19 噪点批；2026-11-20 B′ 起这段只在
    // **交付态编译单元**里存在 —— 门关 / legacy 两档换的是另一枚 SPV，不是这个位）。
    // 唯一决定点 = 节点体 `atrousNormalRoughAware`，自变量 = 交付分通道臂 `splitTail`；
    // 推导 → `rtgi_atrous_kernel.slang::rtgiNormalEdgeSigma`；为什么不能用运行时门（第一版就是这么
    // 做的，门关 38 / legacy 43 个像素各差 1 LSB，根因 = σ 从编译期常量变成运行时值，与这条边
    // 无关）→ 同文件那段「编译期两态」。
    // ⚠ 取**中心格** `gpix`（与 nC / dC 同一个世界点）；邻居各自的粗糙度不参与判据 —— 判据问的
    //    是"这块中心敢不敢混邻居"，与亮度项吃**中心**方差同一条口径。
    const float rC = g_metalrough.Load(int3(gpix, 0)).g;
#endif
    const float4 m1C = g_m1.Load(int3(px, 0));
    const float4 m2C = g_m2.Load(int3(px, 0));
    const float3 varC = max(float3(0.0, 0.0, 0.0), m2C.rgb - m1C.rgb * m1C.rgb);
    // 亮度项的 σ 吃**中心**方差（"这块像素自己有多噪"决定它敢不敢混邻居；tap 自己的方差
    // 不参与——那是邻居的噪声水平，不是"能不能混进来"的判据）。
    // 尺度分两档，由 push 选（0 = 门关/出厂档：恒 1.0 且**不读** `g_len`；1 = 门开/nrd 尾：
    // `1/√max(A,1)`，A = 本格历史帧数）。为什么是 1/√A、为什么 clamp 到 1、为什么用 `1.0/sqrt`
    // 而不是 `rsqrt` ⟹ 上面那枚常数的注释；两侧的唯一决定点 = 节点体
    // `atrousLumaSigmaCalibrated` 与 `render_graph.cppm::rtgiAtrousLenName`。
    // 🔴 这条 `if` 的**存在**本身也是判点（源树锚 ④）：门关不许碰 `g_len`——那一档这张图根本
    //   没有（节点体把描述符别名到本轮 `g_m1`），读它 = 读一阶矩自己，画面照动而尺度错得看不见。
    float lumaSigmaScale = 1.0;
    if (push.lumaSigmaCalibrated != 0u)
        lumaSigmaScale = 1.0 / sqrt(max(g_len.Load(int3(px, 0)).r, 1.0));
    const float sigmaL = push.sigmaLumaK * lumaSigmaScale * sqrt(rtgiLuma(varC))
        + kSigmaLumaEps;
    const float lumaC = rtgiLuma(m1C.rgb);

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
            // 深度 + 法向两相边缘停止 = **共享纯函数**（`rtgi_atrous_kernel.slang`）。
            // 🔴 不在这里重写一遍：P4a 的湿面后置滤波 pass 用的是**同一条**判式，两份式子的差
            //   会混进"开档 vs 关档"的对撞读数里（与两路 à-trous 不许有不同的 step 同一条理由）。
            const float3 nQ = octDecode(g_normal.Load(int3(gq, 0)));
#ifdef RGL_NORMAL_ROUGH_OFF
            // 🔴 这一行 = 基线原文（4 参调用）：核在 OFF 态就是 4 参签名，**OFF 态的整份文本**
            //   与基线逐字相同，所以那枚 SPV 与基线产物逐字节相同（对账表 →
            //   `/tmp/opencode/noisefix/bprime/README.md`）。多一个实参都不许写在这里。
            float w = rtgiAtrousEdgeWeight(dC, dQ, nC, nQ);
#else
            // F10（2026-11-20，用户动态目检通过）：交付态深度项走 upsample 那条
            // 世界距离相对差代理（法向 / 亮度两项一字未动）。OFF 态仍走上面那行
            // 4 参基线调用 ⟹ 那枚产物逐字节不变（门关 / legacy 两枚逐位锚的前提）。
            float w = rtgiAtrousEdgeWeight(dC, dQ, nC, nQ, rC, true);
#endif
            // 亮度 × 方差边缘停止（比较的是**上一轮输出**的亮度，round 0 = 时域均值）。
            const float4 cQ = g_prev.Load(int3(q, 0));
            const float dl = rtgiLuma(cQ.rgb) - lumaC;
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
