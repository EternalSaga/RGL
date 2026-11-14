// rtgi_nrd_temporal.comp.slang —— RELAX-like 去噪尾的**时域累积**（逐像素 history length 爬坡
// + 简化 disocclusion；第三刀起一阶矩与二阶矩**共用同一条 EMA**，第六刀起连爬坡也共用同一个 n）。
//
// ## 这一刀回答的问题
//
// 第二刀问的是「把 pack 交出来的四张半分辨率图接成一条有时域的状态，画面会不会稳定下来、以及
// 哪些地方会错」。第三刀接着回答第二刀留下的那个反问：**只平滑一阶矩够不够。**
// 答案由读数给出：不够（低频 W8 变好、白墙逐像素 p99 反升，见下面「数据产品」那节）。
//
// 形态 = 一份 EMA：`out = lerp(本帧, 历史, 1 − alpha)`，alpha = `max(alphaBase, 1/n)`，其中
// `alphaBase` 由 confidence 缩放后钳进一个区间、`n` 是**逐像素**的历史长度（第六刀起）；
// 历史按 motion 重投影到上一帧，再用两条 disocclusion 判据（深度相对差、法向夹角）决定敢不敢混。
// **两条矩走同一条式子、同一个 alpha、同一个 n、同一组判据**（那是本文件的契约，不是巧合）。
//
// 🔴 重投影的**原点 = 样本点，不是半 texel 中心**（`nrdHalfSampleUv` + `nrdHalfTexelAt`；
// 2026-11-14 修掉的一处 0.5 全像素错位，口径与判据 → `rtgi_nrd_shape.slang`）。这一格错位
// 静态读不出来（mv=0 时两种写法逐位相同），所以它既不动静态读数也不动三枚锚。
//
// ## 🔴 这是**最小** RELAX-like temporal，不是标准 NRD，也不是标准 RELAX
//
// 下面每一条都是**今天已知没接**的东西，逐条写清"缺什么、症状是什么"，别把它们读成实现细节：
//
//   · **真 confidence 未接**：alphaBase 乘的是 `g_guides0.z`，而 pack 今天在那格写**假 1.0**
//     （见 `rtgi_nrd_pack.comp.slang` 文件头那张真/假表）⟹ `alphaBase` 今天恒等于 `kAlphaScale`。
//     这条乘法是**接口形状**，不是已生效的自适应。（⚠ 它**不再**让整条 alpha 恒等于 0.1：
//     第六刀起 alpha = `max(alphaBase, 1/n)`，爬坡那一段与 confidence 无关。）
//   · **上一帧法向未接**：`nPrev` 取的是**当前帧** guides1 在 `prevPx` 处的法向，不是上一帧的法向。
//     标准做法要一张历史法向图（或从历史深度图重建）。本刀这条只用来**防重投影落到明显不同的
//     表面上**（同一条边的两侧、前后两个面），它**挡不住**"表面自己转过去了但位置没变"。
//   · **mvZ 未接**：`g_motion.z` 是假 0，本 pass 也**没读**它。缺的那个量其实已经在手边——
//     本 pass 的输出 `.a` = 本帧 viewZ，`g_history.a` = 上一帧 viewZ，所以 `mvZ = h.a − viewZ`
//     今天就算得出来；不接是因为当前两条 disocclusion 判据还没消费它（先接消费者再加通道，
//     避免又开一个没有判据的自由度）。
//   · **邻域 clamp 已接（2026-11-14 B 刀，见下面「B 刀」那节）**：历史在混进来之前会被钳进
//     **本帧 5×5 空间邻域**在 YCoCg 里的逐通道包围盒。
//   · **颜色校正（color space correction / history color correction）未接**：钳完之后盒的中心
//     与 `cur` 的偏差没有拿去做"把整段历史搬一格"的补偿，所以本刀只回答"邻域盒能不能当历史的
//     否决票"这一件事（判它成立与否的读数 → `docs/nrd_shape_plan.md` §0.5「B」那节）。
//   · **方差裁剪（variance clip）未接，而且是**试过两次都退掉**的**：A 刀用 `m2 − m1²` 反解 σ、
//     A′ 刀把 σ 换成 `restir_resolve` 直接写的单一来源方差，两刀的读数都是"代价是实的、目标
//     （拖影）读不出"。死因不是"clamp 这个概念不行"，是**那个 σ 的定义**：它是「本帧 K 条候选
//     彼此的散布」，不是「交付值的跨帧散布」⟹ 恰恰在最需要历史的像素上 σ≈0、盒塌成一点。
//     B 刀的界因此换了来源 = **空间邻域**。逐条读数 → 同一节。
//
// ## 已接（第六刀）：history length 爬坡，且**只改爬坡、不改稳态**
//
// 标准 RELAX 按逐像素历史计数 `n` 走 `alpha = max(1/n, alphaMin)`：新建立的历史先重信本帧、
// 逐步变信历史。本 pass 现在的式子是 `alpha = max(alphaBase, 1/n)`，`alphaBase` 就是上面那条
// confidence 缩放 + 钳位（今天恒 0.1），`n` 存在 `g_outLen.r` 里逐帧 ping-pong。
//
// 🔴 **稳态与第六刀之前逐位相同**，这是本刀唯一的可归因性保证，靠两个数咬出来：
//   `kMaxHistoryLength = 10` ⟹ `n` 饱和在 10 ⟹ `1/n = 1/10`，而 `1.0f/10.0f` 舍入到的那个 float
//   与字面量 `0.1f`（= `kAlphaScale`）**是同一个数** ⟹ `max` 的两侧相等 ⟹ 静态长跑（历史一路
//   活到 10）的读数应当**逐位不变**。会变的地方只有：门刚开的前 10 帧、换代帧、以及运动/去遮挡
//   处（那两处 `n` 被重置成 1，`alpha = max(0.1, 1.0) = 1.0` ⟹ 输出纯本帧，与第六刀之前的
//   「判据不过就不混」那条透传分支同形）。
// ⚠ 所以本刀**没有**引入第二个自由度：`kMaxHistoryLength` 取 30 会把稳态 alpha 拉到 0.033
//   （= 改稳态），那是另一刀的事，不在这一刀里顺手做。
//
// ## 已接（B 刀，2026-11-14）：邻域包围盒 = 历史的**否决票**
//
// 混历史之前，把重投影回来的那一格历史钳进**本帧 5×5（半径 2）空间邻域**的逐通道包围盒：
// 邻居取自 `g_radiance`（与 `cur` 同一张图），坐标先 `clamp` 进 `[0, half-1]²`，**天空/无效邻居
// 不并盒**（`g_guides0.w <= 0.5`），盒与历史都在 **YCoCg** 里逐通道求 min/max 与钳位，转回线性
// 之后才进那条 `lerp`。盒的**算式**在 `rtgi_nrd_shape.slang`（`nrdYccBoxFrom/Merge/Clamp`），
// 采样形状在这里（只有本 pass 有纹理和 `push.halfW`）。
//
// 🔴 **界为什么必须换来源**：A 刀（`m2 − m1²` 反解 σ）与 A′ 刀（σ 换成 `restir_resolve` 写的
// 单一来源方差）都退掉了，两笔账都在 `docs/nrd_shape_plan.md` §0.5。共同的病根是**那个量的定义**
// = 「本帧 K 条候选彼此的散布」，它不是「交付值的跨帧散布」⟹ 在最需要历史的像素上 σ≈0 ⟹ 盒塌成
// 一点 ⟹ 那格每帧被钉成本帧（读数形状与此吻合：p50 几乎不动、尾部与低频炸）。空间邻域的散布
// 与本帧候选散布**不同源**，这才是"遮挡边缘拖影"的正主界。
//
// 🔴 **这一刀只回答一个问题**："邻域盒能不能当历史否决票"。所以
//   · **颜色校正不接**（盒中心与 `cur` 的偏差没拿去做历史搬运）；
//   · **空间核不动**（à-trous / upsample 一个字没改）；
//   · **`alpha` / `n` / `kAlphaScale` / `kMaxHistoryLength` / 两条 disocclusion 阈值 / 二阶矩那条
//     `lerp` 一律不动**——盒只改"混进来的那个历史值"，不改"混多少"，也不改 m2 的口径
//     （m2 若跟着钳，`var = m2 − m1²` 会被自己钳小，p99 的读数就掺两件事，见下面那条红线）。
// `kAabbGamma`（盒的宽窄档，在 shape 那边）取 **1.0 = 不缩放**，同样是"只留一个自由度"：
// 那一档先钉在恒等，这一刀的读数才只归因"盒在不在"。（**本仓第一档，不是标准默认**。）
//
// ## 为什么 alpha 的**稳态**仍然写死（第六刀之后这条还成立）
//
// 不是为了"先跑起来"。固定 `alphaBase` 让每一刀只有**唯一**一个可归因的自由度：读数变了就只可能
// 是这一刀动的那一件事。第六刀动的是「历史刚建立的那几帧信多少」，稳态那格一字未动 ⟹ 静态长跑
// 读数应当逐位不变（真变了就是本刀写错了，不是"画质变了"）。同时接 alpha 调度 + 邻域 clamp 的话，
// 任何一条的错都会被另一条的调参空间吸收掉（本项目反复踩的"按下葫芦浮起瓢"）。
//
// ## 数据产品：一阶矩 + 二阶矩，两个矩输出（第三刀起）+ 一枚历史计数输出（第六刀起）
//
// 🔴 本文件**永远不许出现 π**：输入 radiance 是 pack 交出来的入射 L，输出还是同一个量、同一个
// 单位。时域混合是**线性**运算，乘不乘 π 与它无关，但换算只能住一处（`rtgi_units.slang` 是 π 的
// 唯一出处、`rtgi_nrd_shape.slang::nrdToOutgoing` 是 demodulate 的唯一落点）。
//
// 第三刀起本 pass **同时累积二阶矩**（`g_moments` = 本帧 `rtgi_fixed2`、`g_history2` = 上一帧的
// `rtgi_nrd_accum2`、`g_out2` = `rtgi_nrd_accum2`）。存在理由不是"顺手做全"，而是一条实测读数：
// 第二刀只累积 m1 之后，用户机位 64 帧 burst 的低频 W8 从 0.726→0.260（变好），但白墙逐像素
// p99 从 0.789→**1.598**（变差）。à-trous 的方差项吃的是 `var = max(0, m2 − m1²)`
// （`rtgi_atrous.comp.slang`），m1 是**时域平滑过**的、m2 是**瞬时**的，两者不同口径 ⟹ 那个差
// 里混进了「本帧 L 相对其时域均值的偏离」这一项，白墙这种大面积低频面上就被系统性放大。
// 本刀把 m2 走**同一条 EMA、同一个 alpha、同一组 disocclusion 判据**，让两条矩同口径。
//
// 🔴 **不许**给 m2 单独立一个 alpha 或一条判据：那样「m1 混了多少帧」与「m2 混了多少帧」变成
// 两个独立自由度，p99 的读数就说不清是哪一条改的（本仓反复踩的"按下葫芦浮起瓢"）。两条矩共用
// 同一个 `if (mvOk && depthOk && normalOk)` 块与同一个 `alpha` 是本文件的**契约**，不是巧合。
//
// 🔴 **两条矩各自的精度档（这一条改过两次，写清楚）**：本 pass 的两条输出**与自己的源同档**——
// `g_out`（accum）= `kRtgiSignalFormat`（rgba16_sfloat），源是 pack 的 radiance（L 本身，fp16 够）；
// `g_out2`（accum2）= `kRtgiMomentFormat`（rgba32_sfloat），源是 `rtgi_fixed2`（**L²+var**）。
// 二阶矩**必须**是 fp32：本场景天空 L~400 ⟹ L² ≈ 1.6e5，而 fp16 上限是 65504 ⟹ 存 fp16 会直接
// 溢出成 inf（`docs/nrd_shape_plan.md` §1 记的「RELAX 内部 FP16 二阶矩，HDR 天空 L~400 有溢出
// 风险」就是同一条）。第三刀第一版曾按 rgba16f 存 accum2（理由是"与 nrd 尾其余各张同格式"），
// 复测 p99 前改回 rgba32f —— 否则 p99 的差里同时掺着「m2 是否累积」与「fp16 是否溢出」两件事，
// 读数无法归因。**格式住在图侧附件表里，本文件不声明它**（shader 两侧都是 `float4`，
// 精度由宿主图的 format 决定），所以这一条对本文件**没有**可钉的判据，只有可读的口径。
//
// ## 输出格式 = 历史图格式（ping-pong 同一张规格）
//
// 主输出 `g_out`（`rtgi_nrd_accum`）：
//   `.rgb` = 本帧混完的累积 L；`.a` = **本帧 viewZ**（不是 hitDist、不是 confidence、不是 alpha）。
// 下一刀接图时历史就是"上一帧的本输出"，两张同规格轮换。`.a` 存 viewZ 是为了让深度判据那句
// `prevZ = g_history[prevPx].a` 成立——**这是本 pass 自己和自己约定的通道**，别把这张图当 radiance
// 图喂给任何按 `.w` 读 hitDist 的消费者（那是 pack 的 radiance，另一张）。
// 第二输出 `g_out2`（`rtgi_nrd_accum2`）：**沿用 `rtgi_fixed2` 的通道约定**，`.rgb` = 逐通道的
// `L² + var`、`.a` = 0（写者 `restir_resolve` 就写 0，本 pass 的 lerp 两边都是 0 所以仍是 0）。
// 🔴 本 pass **不**把 viewZ 塞进 `g_out2.a`：那张图的历史只服务方差项，塞进去会让"这一格到底是
// 什么量"在两张图之间不一致，而 à-trous 是逐通道读 `.rgb` 的，多一个语义就多一处可错。
// 第三输出 `g_outLen`（`rtgi_nrd_len`，第六刀）：**只用 `.r`** = 本帧的历史长度 `n`（1..10），
// `.gba` 写 0。它是本 pass 自己和自己的第二个 ping-pong（`g_historyLen` = 上一帧的它），
// **没有任何图外的消费者**——à-trous / upsample / commit 之外的 pass 都不该读它。
// ⚠ 天空/无效像素写 **0** 而不是 1：那格连"这个像素的 GI"这个量都没有，写 1 会让下一帧把它当成
//   一格"有一帧历史"的活像素（虽然深度判据 `prevZ > 0` 也会拒掉它，但两个通道说反话本身就是债）。
//   0 存进 rgba16f 精确，`n ≤ 10` 的整数也**逐个精确**（fp16 能精确表示 2048 以内的全部整数），
//   所以这张图不需要 moment 档。
//
// ## 绑定面（本 pass 不 import scene，0..10 全自由）
//
//   0 = radiance（pack 的半分辨率输出，`.rgb` = 入射 L）
//   1 = guides0（pack；`.x` = viewZ、`.y` = roughness、`.z` = confidence、`.w` = valid）
//   2 = guides1（pack；`.xyz` = 世界法向）
//   3 = motion（pack；`.xy` = UV 位移、`.w` = 有效位）
//   4 = history（上一帧的本输出，半分辨率）
//   5 = `RWTexture2D<float4>` 输出（半分辨率，格式见上一节）
//   6 = moments（**本帧**二阶矩 = `rtgi_fixed2`，`.rgb` = L²+var）
//   7 = history2（上一帧的 `g_out2`，半分辨率）
//   8 = `RWTexture2D<float4>` 输出二阶矩（`rtgi_nrd_accum2`）
//   9 = historyLen（上一帧的 `g_outLen`，`.r` = 上一帧的 n；第六刀）
//   10 = `RWTexture2D<float4>` 输出历史长度（`rtgi_nrd_len`，`.r` = 本帧的 n；第六刀）
//
// 🔴 6/7/8 三枚**必须与 0/4/5 走同一条 if**（同一个 prevPx、同一组判据、同一个 alpha）；
//    9/10 两枚也走同一条 if——`n` 与 `alpha` 是**同一个判据算出来的同一个量**，把 9 的读取挪到
//    那条 if 之外（哪怕只是"提前读好备用"）就会让"历史拒了但 n 还在涨"成为可写出的形态，
//    症状是去遮挡处 alpha 仍然只有 0.1（拖影），而没有任何一条断言会红。
// 少接一张的失效形态与 restir 那族逐字相同：那条通道指到别的图的 storage 槽，画面照动、
// compile 照过、VVL 照静默。
//
// 🔴 本 pass **不 import scene**：它不重建世界点（viewZ 由 pack 算好交过来），也不读上一帧矩阵
// （重投影吃的是 pack 已经换算成 UV 的位移）。少一份 import = 少一份绑定面：SPV 里没有
// sceneHeader(22)，节点体的 mapping 表就少一条，而"多映射一条没声明的描述符"是 VVL 会响的那类错。
//
// ## 确定性（这一条与同链其余 pass **不同**，写清楚）
//
// 本 pass **有跨帧状态**（history），所以它不像 pack / à-trous 那样"同输入逐位同"：同一份场景
// 跑两遍只有在"历史也逐位相同"时才逐位相同。⟹ 它的验收判据不是逐位锚，而是**统计读数**
// （时域方差、边缘保持、拖影长度）；门关（不在图里）时出厂锚仍逐位不变，那条保证来自
// 「门关 = 装饰器不插这条 pass」的结构性旁路，不来自本文件。

// 邻域包围盒的**算式**（`nrdYccBox*` 三条）+ YCoCg 正反变换的唯一出处。**零绑定**：
// 这个 import 不给本 pass 添任何描述符（`rtgi_nrd_shape.slang` 里没有纹理/缓冲区声明），
// 所以绑定面那张 11 条的表不变（`test_compute_bindings` 会盯住它）。
import rtgi_nrd_shape;

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 4 个 4B 槽、零 padding、16B；尺寸契约单一落点 = `rgl_reflect_compute_push` 生成物
/// （理由逐字同 `rtgi_trace.comp.slang` 那段，不在 shader 里手写 assert）。
struct RtgiNrdTemporalPush
{
    uint  halfW;         // 输出图宽 = dispatch 覆盖的像素宽（越界守卫、UV 归一化）
    uint  halfH;         // 输出图高
    uint  historyValid;  // 0 = 没有可用历史（首帧 / resize / 门刚开）：退化成"只写本帧"
    uint  pad0;          // 保留（16B 布局占位）。⚠ 第六刀的 history length **没**用这一格：
                         // 它是逐像素量，只能住纹理（`g_historyLen`/`g_outLen`），push 是整趟
                         // dispatch 共享的一份，一格装不下一张图。
};

[[vk::binding(0, 0)]] Texture2D<float4> g_radiance;
[[vk::binding(1, 0)]] Texture2D<float4> g_guides0;
[[vk::binding(2, 0)]] Texture2D<float4> g_guides1;
[[vk::binding(3, 0)]] Texture2D<float4> g_motion;
[[vk::binding(4, 0)]] Texture2D<float4> g_history;
[[vk::binding(5, 0)]] RWTexture2D<float4> g_out;
// ── 第三刀新增：二阶矩那一条（6/7/8 与 0/4/5 一一对应，走同一条 if）──
[[vk::binding(6, 0)]] Texture2D<float4> g_moments;    // 本帧 rtgi_fixed2（.rgb = L²+var）
[[vk::binding(7, 0)]] Texture2D<float4> g_history2;   // 上一帧的 g_out2
[[vk::binding(8, 0)]] RWTexture2D<float4> g_out2;     // rtgi_nrd_accum2
// ── 第六刀新增：逐像素 history length 那一条（9/10 与 4/5 走同一条 if，见文件头绑定面那节）──
[[vk::binding(9, 0)]] Texture2D<float4> g_historyLen;  // 上一帧的 g_outLen（.r = 上一帧的 n）
[[vk::binding(10, 0)]] RWTexture2D<float4> g_outLen;   // rtgi_nrd_len（.r = 本帧的 n）

[[vk::push_constant]] RtgiNrdTemporalPush push;

// ── 混合权重（**稳态**这一档本刀不动，理由见文件头「为什么 alpha 的稳态仍然写死」）──
// alpha = 本帧权重。0.1 是**我们自己**取的整数档（≈ 等效 10 帧窗口），不是任何外部默认值：
// 本刀没有"哪一档对"的读数，而扫出来的"最干净的一档"永远是过平滑换来的，读数会说不出
// "糊是对的还是错的"。接真 confidence 之后这枚常数才降级成一个尺度因子。
static const float kAlphaScale = 0.1;
// 钳位区间：confidence 将来接真数据后可能到 0（本帧完全不可信 → alpha 0.05 = 几乎全信历史）
// 也可能远大于 1（多 spp 的富余 → 上限 0.25 = 最多等效 4 帧窗口，不让单帧噪声直接上屏）。
// 上下限**同时**存在才是"钳"：只写 min 的话 confidence=0 会退化成完全冻结历史（拖影不消失）。
static const float kAlphaMin = 0.05;
static const float kAlphaMax = 0.25;
// ── 第六刀：history length 的上限（爬坡的右端点）──
// 🔴 **取 10 而不是标准 RELAX 那种 30/100，是为了让本刀只动爬坡、不动稳态**：稳态时
// `n = kMaxHistoryLength` ⟹ `1/n = 1/10`，而 float 的 `1.0f/10.0f` 与字面量 `0.1f`
// （= 上面的 `kAlphaScale`）**舍入到同一个数** ⟹ `max(alphaBase, 1/n)` 在稳态处与第六刀之前
// 逐位相同（静态长跑读数因此应当不变，见文件头「已接（第六刀）」）。
// ⚠ 取 30 会把稳态 alpha 拉到 0.0333 —— 那是**同时改了稳态**（第二个自由度），
//   读数就说不清是爬坡改的还是权重改的。要加长等效窗口是独立的一刀，得先有那刀的判据。
static const float kMaxHistoryLength = 10.0;

// ── disocclusion 两判据的阈值 ──
// 深度相对容差：`|prevZ − curZAtPrev| ≤ 0.1 · max(curZAtPrev, kDepthEps)`。用相对量纲（不是绝对米数）
// 是因为 viewZ 的工作区间跨三个数量级（0.1m 桌面到 100m 远景），绝对阈值只能在其中一档成立。
// ⚠ 数值与 `restir_temporal` 的 `kDepthThreshold = 0.1`（规格 §5.2 的默认值）相同，但**两条链
// 不共用判据**：ReSTIR 那条吃规格 §3.2 的 `ValidNeighbor`（线性视深相对差），本文件吃
// 自己的 disocclusion 近似式；两处接受率不可直接对比，改一处不要顺手改另一处。
static const float kDepthRelTol = 0.1;
static const float kDepthEps = 1e-3;  // 防 curZAtPrev → 0 时把判据退化成"prevZ 必须为 0"
// 法向夹角阈值 0.9（≈ 25.8°）。⚠ ReSTIR 两段已对齐规格默认 0.6（§5.2 的 `restir_temporal` /
// `restir_spatial`），本文件仍取 0.9，理由不是"更保守更好"，而是这条 `nPrev` 取的是
// **当前帧**法向（见文件头 🔴）——判据本身是近似的，近似判据配松阈值 = 两个方向的误差
// 叠加到同一个读数上。真接上历史法向之后，这一档要重新对表。
static const float kNormalThreshold = 0.9;

// ── B 刀（2026-11-14）：邻域包围盒的**采样半径**（半径 2 ⟹ 5×5 = 25 格）──
// 为什么是 5×5 而不是 3×3：本尾是**半分辨率**，而这条链要压的是低频噪声——3×3 在半分辨率上
// 只有 1.5 个全分辨率像素的跨度，盒的上下界基本由噪声自己定（= 把单帧噪声当"真散布"读，
// 与 A/A′ 两刀同一个病）。25 格是本仓第一档，**不是任何标准默认**（标准 RELAX 的邻域盒跟着
// 变半径走，那是空间核那一刀的东西，不在本刀）。
// ⚠ 半径与"盒宽窄"是两件事：半径改的是**界从哪些格来**（采样面），宽窄是 `kAabbGamma`
//   （算式那一档，在 `rtgi_nrd_shape.slang`）。本刀两档都取"最保守的在场档"：25 格 + 不缩放。
// 🔴 它**必须 > 0**：半径 0 的盒 = 中心那一格自己 ⟹ 上下界重合 = 把历史钉成本帧 ⟹ 时域累积
//   作废，而那与"没接盒"的区别只在画面更噪——正好是 A 刀那批读数的形状，判据要能拦住它。
//   判据 = `tests/test_restir_gi.cppm` 的「nrd 自研尾邻域盒源树契约」⑤。
static const int kAabbRadius = 2;

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同链上其余 pass）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏）。同 pack / atrous / upsample 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    const float2 halfSize = float2(float(push.halfW), float(push.halfH));

    // 没有表面就没有"这个像素的 GI"这个量：写**全零**（含 `.a = 0`），逐字同 trace / skynee /
    // à-trous 的天空分支。`.a = 0` 还额外让下一帧的深度判据 `prevZ > 0` 自动拒掉这格历史，
    // 不产生"天空处累积出个非零值"的第三种状态。
    // 🔴 第三刀起**两张矩输出都要写**、第六刀起**三张都要写**（accum2 与 len 也写全零）：storage
    //   image 不逐帧清，天空那格若留着上一帧的 L²，下一帧 `g_history2` 就在一个 `.w = 0` 的格子上
    //   拿得到一个非零二阶矩——而本 pass 的天空早退只看 guides0.w，不看 history2，那条脏值会一路
    //   活到 à-trous。len 同理：留着上一帧的 n 就等于承认那格有历史（见文件头「输出格式」）。
    const float4 g0 = g_guides0.Load(int3(px, 0));
    if (g0.w <= 0.5)
    {
        g_out[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_out2[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_outLen[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    const float3 cur = g_radiance.Load(int3(px, 0)).rgb;
    // 二阶矩（本帧）：`.rgb` = 逐通道的 L²+var、`.a` = 0（写者 `restir_resolve` 就写 0）。
    // 整条 float4 一起 lerp 而不是只 lerp `.rgb`：`.a` 两边都是 0，lerp 之后仍是 0，
    // 少写一个分量选择器就少一处可错（而 `.a` 今天无人读，见文件头「输出格式」那节）。
    const float4 m2Cur = g_moments.Load(int3(px, 0));
    const float viewZ = g0.x;
    // 默认形态 = 本帧原样透传（无历史 / 越界 / 判据不过，三种情况都落在这里）。
    // 🔴 两条矩的默认形态**必须同生同死**：一新一旧会让 var = m2 − m1² 混进"两条矩来自不同帧"
    //   这一项，那正是本刀要消掉的东西，只是换了个方向再犯一遍。
    float4 accum = float4(cur, viewZ);
    float4 accum2 = m2Cur;
    // 第六刀：历史长度 `n` 的默认值 = **1**（本帧从头开始，无历史 / 越界 / 判据不过三种情况都落在这里）。
    // 🔴 它与上面两条透传默认形态**同生同死**：判据没过却把 n 记成"接着涨"，症状是去遮挡处
    //   alpha 仍只有 0.1（该重信本帧的地方继续信历史 = 拖影），而画面照动、没有任何断言会红。
    //   n = 1 ⟹ `alpha = max(alphaBase, 1/1) = 1.0` ⟹ 本帧权重拉满，与那条透传分支同形。
    float historyLen = 1.0;

    if (push.historyValid != 0u)
    {
        // 重投影：pack 的 `.xy` 已是 **UV 位移**（prev−cur，已按全分辨率归一），所以这里直接加在
        // 当前 UV 上，不再除一次分辨率。半分辨率 UV 与全分辨率 UV 是**同一个无量纲量**，
        // 这一步不引入 2 倍误差；引入 2 倍的地方在 pack 除分辨率那一处。
        // 🔴 `.w` 是 `velocity.frag` 的有效位（第四刀起 pack 写真 MV 后才有意义）：上一帧相机
        // 背后 / 非有限兜底时 `.w = 0`，那些像素的位移是 0 —— 但"位移 0"不等于"没动"，直接按
        // 0 位移混历史会把本像素当前帧的值当成上一帧混一遍（拖影的一种隐蔽形态）。所以 `.w`
        // 和两条 disocclusion 判据一样是**否决票**，不是提示位。
        const float4 mvSample = g_motion.Load(int3(px, 0));
        const float2 mv = mvSample.xy;
        const bool mvOk = mvSample.w > 0.5;
        // 🔴 原点必须是**样本点**的 UV（`nrdHalfSampleUv`），不是半 texel 的中心：本格的 radiance
        //   / guides / velocity 说的全是「块左上全纹素 `px*2` 的中心」那**一个**世界点（口径与
        //   来龙去脉 → `rtgi_nrd_shape.slang` 的「半分辨率信号网格的对齐口径」那段）。旧写法
        //   `(px + 0.5)/halfSize` 是块中心假设 ⟹ 原点比数据所在的位置偏 0.25 半纹素（= 0.5 个
        //   全像素），`prevPx` 的换格阈值跟着偏（负向从 0.5 全像素推到 1.0）。静态 mv=0 时两条
        //   都回到 `px` ⟹ 静态读数不动，只有动的时候才有反应。落点量化同理走 `nrdHalfTexelAt`。
        const float2 prevUv = nrdHalfSampleUv(px, halfSize) + mv;
        const int2 prevPx = nrdHalfTexelAt(prevUv, halfSize);

        // 越界**必须**显式守卫，不是防御性写法：按 SPIR-V 附录（Image OOB access），Fetch 越界返回
        // **不存在的纹素 = (0,0,0,1)** ⟹ `.a = 1` 会被当成"上一帧这格的 viewZ = 1.0"，它**过**
        // `prevZ > 0` 这一条，只在相对深度那条上"恰好"被拒（而 curZAtPrev 真落在 1.0 附近时
        // 就拒不掉，症状是屏幕边缘混进一格凭空的"1 米历史"）。
        // 🔴 第三刀起这条守卫**同时**护着三条历史（history / history2 / historyLen）：它们同
        //   extent、同 prevPx，所以不需要第二条守卫——但也就此**绑死**了「三张历史必须同 extent、
        //   同换代」，节点体那侧的 generation 判据因此是**三枚一起判**（任一代变都算换代）。
        if (all(prevPx >= int2(0, 0)) && prevPx.x < int(push.halfW) && prevPx.y < int(push.halfH))
        {
            const float4 h = g_history.Load(int3(prevPx, 0));
            const float prevZ = h.a;
            // curZAtPrev = **当前帧**在 prevPx 这格的 viewZ。两条相减问的是"上一帧存在这格的那个
            // 表面，现在还在不在同一个深度上"——这正是 disocclusion 的定义，也是本刀唯一一条
            // 真正有效的遮挡判据（法向那条只能算近似，见文件头）。
            const float curZAtPrev = g_guides0.Load(int3(prevPx, 0)).x;
            const bool depthOk = prevZ > 0.0
                && abs(prevZ - curZAtPrev) <= kDepthRelTol * max(curZAtPrev, kDepthEps);

            // 法向近似校验：两侧都取**当前帧**的 guides1（`nPrev` 不是上一帧法向，缺的是历史法向图，
            // 见文件头 🔴 那一节）。它挡不住"表面自己转过去"，只挡"重投影落到了另一个面上"。
            const float3 nCur = g_guides1.Load(int3(px, 0)).xyz;
            const float3 nPrev = g_guides1.Load(int3(prevPx, 0)).xyz;
            const bool normalOk = dot(nCur, nPrev) >= kNormalThreshold;

            // 🔴 这一个 if 块**同时**混两条矩、同时更新 history length。别把它拆成两个（哪怕只是
            //   把 m2 那条挪出去配一个自己的判据）：拆了之后「m1 混了几帧」与「m2 混了几帧」变成
            //   两个独立自由度，p99 的读数就说不清是哪一条改的。第六刀起 `n` 也住在这里——
            //   「混了几帧」这个数与「混的时候信多少」本来就是同一个量，分成两处判就能对不上。
            if (mvOk && depthOk && normalOk)
            {
                // 第六刀：历史计数**只在三条判据全过时才接着涨**（任一条没过就留在上面的默认 1）。
                // 读的是 `prevPx` 那一格的上一帧 n（与两条矩同一次重投影、同一个 prevPx）。
                // 钳到 `kMaxHistoryLength` 有两个作用：① 让稳态权重有界（不随长跑继续变钝）；
                // ② 让稳态恰好等于第六刀之前的 `kAlphaScale`（见那枚常量的注释）。
                historyLen = min(g_historyLen.Load(int3(prevPx, 0)).r + 1.0, kMaxHistoryLength);
                // g0.z = confidence（今天假 1.0 ⟹ alphaBase 恒 = kAlphaScale，这条乘法是接口形状）。
                const float alphaBase = clamp(kAlphaScale * g0.z, kAlphaMin, kAlphaMax);
                // 爬坡 = `max(alphaBase, 1/n)`：n 小（历史刚建立）时 `1/n` 大于 alphaBase，本帧拿大权重；
                // n 涨到上限 10 时 `1/n` 与 alphaBase（confidence=1 时 = 0.1f）**是同一个 float**，
                // `max` 交回 alphaBase ⟹ **稳态逐位不变**（n 不会超过 10，所以也不存在"越过之后更小"）。
                // 用 max 而不是标准 RELAX 的 `alphaMin` 那枚独立下限：本刀的"下限"就是那条 confidence
                // 钳位，再引一枚独立常数就是给同一件事开第二个真相源。
                const float alpha = max(alphaBase, 1.0 / historyLen);

                // ── B 刀（2026-11-14）：邻域包围盒 = 历史的**否决票**（在混之前，不是混之后）──
                // 三步：① 5×5 邻域建盒（YCoCg 逐通道 min/max，天空/无效格不并盒）② 历史转 YCoCg
                // 钳进盒 ③ 转回线性。**混多少**（上面那个 alpha）一个字没动，动的只有"混进来的
                // 那个历史值"。盒的算式在 `rtgi_nrd_shape.slang`（探针 op22 吃同一份），这里只
                // 有采样形状。
                // 🔴 顺序红线：**盒必须在 lerp 之前**。挪到 lerp 之后就变成"钳一个已经混过历史的结果"
                //   = 第二条递推（每帧被盒拽一次、又被 EMA 拽一次），而本刀只回答"盒能不能否决历史"。
                //   判据 = 源树锚点 ①②（`tests/test_restir_gi.cppm`）。
                // 🔴 盒的起点 = `cur` 自己（中心格），于是盒**恒非空**：中心格过了上面的天空早退，
                //   25 格里至少有一格有效。空盒只能拿 ±inf 或 0 起底，两种都会静默给出一个"看起来
                //   像钳位"的钳位（前者钳出 inf、后者把历史钉黑）。
                NrdYccBox box = nrdYccBoxFrom(nrdLinearToYCoCg(cur));
                // 🔴 越界坐标**夹回图内**，不是防御性写法：`Load` 越界按 SPIR-V 附录返回不存在的
                //   纹素 = (0,0,0,1) —— 那既不是天空（`.w` 反而是 1 = "有效"）也不是真值，会把一条
                //   凭空的 0 **并进盒**、把下界拉到 0，与"天空不并盒"这一条恰好对撞（症状 = 屏幕
                //   边缘一圈的盒形同虚设）。夹回 = 重复采边缘那一格，盒只因此略微变窄，不会变黑。
                const int2 boxHiBound = int2(int(push.halfW), int(push.halfH)) - 1;
                for (int dy = -kAabbRadius; dy <= kAabbRadius; ++dy)
                {
                    for (int dx = -kAabbRadius; dx <= kAabbRadius; ++dx)
                    {
                        const int2 nb = clamp(px + int2(dx, dy), int2(0, 0), boxHiBound);
                        // `.w` = pack 写的有效位：天空/无效格的 radiance 是**写出来的 0**，并进来
                        // 会把下界拉到 0（门洞机位天空占掩膜 21% ⟹ 大片像素的盒变成 [0, max]）。
                        // 判"有效"吃 guides0.w 而不是"radiance 非零"：黑表面的真 GI 就是接近 0，
                        // 拿亮度当有效性会把该保的邻居踢出盒。
                        box = nrdYccBoxMerge(box,
                            nrdLinearToYCoCg(g_radiance.Load(int3(nb, 0)).rgb),
                            g_guides0.Load(int3(nb, 0)).w);
                    }
                }
                // 历史 → YCoCg → 钳进盒 → 回线性（`nrdYccBoxClamp` 内部就是这三步，见那枚函数）。
                // 钳完才进 lerp；`.a`（本帧 viewZ）不吃钳位——它不是颜色，被钳等于深度判据作废。
                const float3 hClamped = nrdYccBoxClamp(box, h.rgb, kAabbGamma);
                // lerp(cur, hist, 1−alpha) = alpha 的本帧 + (1−alpha) 的历史。写成这个方向而不是
                // `cur * alpha + hist * (1 − alpha)`：前者在 alpha = 0/1 两端逐位退化。第六刀用得上
                // 退化到 1 那一端——上一帧那格 n = 0（天空/无效）时本帧 n = 1 ⟹ alpha = 1 ⟹ 逐位
                // 等于"纯本帧"，与判据不过时走的那条透传分支同形（两种"不用历史"的形态同形）。
                // 🔴 历史那一路吃的是 `hClamped`（盒钳过的），**二阶矩那条不吃**（下面那行仍是
                //   `g_history2.Load(...)`）：m2 跟着钳会把 `var = m2 − m1²` 自己钳小，p99 的读数
                //   就掺两件事。判据 = 源树锚点 ⑥。
                accum.rgb = lerp(cur, hClamped, 1.0 - alpha);
                // 二阶矩吃**同一个** alpha：`var = max(0, m2 − m1²)` 要成立，两条矩必须是
                // **同一条递推**混出来的（各自 alpha 的话，稳态下 m2 与 m1² 的等效窗口长度不同，
                // 差里就留下一个与窗口比有关的系统偏项）。第六刀的爬坡同样共用，不给 m2 单独的 n。
                accum2 = lerp(m2Cur, g_history2.Load(int3(prevPx, 0)), 1.0 - alpha);
            }
        }
    }

    // 每个**有效**像素必写三条输出（天空分支在上面已写零）。
    g_out[px] = accum;
    g_out2[px] = accum2;
    // 第六刀：`.r` = 本帧的 n，`.gba` 写 0（这张图只有这一个量，别顺手塞第二个语义进去——
    // 它的唯一读者就是下一帧的自己，多一格就多一处"两张图说的不是同一件事"）。
    g_outLen[px] = float4(historyLen, 0.0, 0.0, 0.0);
}
