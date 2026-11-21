// rtgi_di_reservoir.slang —— ReSTIR DI 的 **reservoir 编码契约 + 流式合并代数**（零绑定 leaf）。
//
// ## 这份文件是什么 / 不是什么
//
// **是**：DI reservoir 的**唯一一份**编码 / 解码 / 有效性 / 合并 / 收尾归一化落点，逐条对齐
// 规格 `docs/restir_spec.md`：
//   · §2.4（逻辑字段与两张 RGBA32_UINT 的通道布局）
//   · §4.1–§4.4（累加、合并、收尾、pairwise 的代数）
//   · §7（退化与边界情形表）
//
// **不是**：不是灯采样（`rtgi_di_light.slang`），不是复用策略（阈值 / 邻域 / 窗长 / 随机数流都住
// 调用点），也不声明任何绑定。
//
// ## 为什么合并代数是一个对象，而不是几条自由函数
//
// 一次 RIS 合并动的始终是**同一份累加状态**（两条账 + 选中样本那四格）。自由函数形态下这份状态
// 由调用点自己声明，"谁能改它"只剩注释在管。这一类算法最容易出的三种错——合并处漏掉一个乘数、
// 选中时只拷一半字段、归一化跑了两遍——全都是"状态在外面"的产物，所以状态收进
// `DiReservoirStream`：它只能经下面几个流入动作变，而**未收尾**的那份（住在 stream 里）与
// **已收尾**的那份（`held` 交出去，才能被别的像素当输入合并）在代码里分得开。
//
// 流入动作的**分工判据只有一条：权重增量与候选数增量从哪来**（选中判据与拷贝语义四边共用
// `Absorb`，所以不可能一处随机一处不随机）：
//
//   | 动作 | 权重增量 | 候选数增量 | 用在 |
//   |---|---|---|---|
//   | `CountCandidate`        | —              | `+1`                    | initial：空槽也要进候选池 |
//   | `MergeRaw`              | `t ÷ p源`       | 调用点给的条数            | initial：本帧刚抽出来的候选 |
//   | `MergeUpstream`         | `t·w·M`        | `+` 上游的 M              | temporal / spatial Basic：已收尾的上游 |
//   | `MergePairwiseNeighbor` | `t·(w·份额)`   | `M·min(两枚候选数因子)`   | spatial 的 pairwise 档 |
//   | `ReweightCenter`        | `t·(w·记账)`   | `+` 中心的 M              | pairwise 收尾前补一次中心样本 |
//
// 收尾三档互斥（同一个像素只走一条）：`Close`（朴素）/ `CloseBiasCorrected`（Basic 两轮）/
// `ClosePairwise`（按邻居数）。混用 = 归一化两次。
//
// ## 🔴 `held.weightSum` 的两种语义
//
// | 阶段 | `weightSum` 的含义 |
// |---|---|
// | initial 的 RIS 累加期间 | **原始权重和** `Σ (target_i / selectionPdf_i)` |
// | 任一收尾动作之后 | **inverse PDF**（reservoir 权重）`rawSum / (targetPdf · M)` |
//
// ## 结构体（规格 §2.4 的 DI reservoir 逻辑字段）
//
//   lightIndex / sampleUV / weightSum / M / targetPdf / age
//
//   · `age` = **样本年龄**：这条样本被首次选中起过了几帧（initial 生成 ⟹ 0；temporal 每
//     跨一帧 +1）。它不携带任何可见性语义 —— final 每帧对选中样本**无条件追一根**射线。
//   · reservoir 里**没有可见性字段**：可见性复用（三通道 6/8 位量化 + 屏幕距离 + 可见性年龄）
//     已按净室口径删除（2026-11-13，判决 = scope cut，规格 §9 第 31 行）。
//   · reservoir 里**也没有 pairwise 的暂存**：那份记账只活在 `DiReservoirStream` 里，判据见
//     下面「Pairwise MIS」那一节。
//
// ## 两张 **RGBA32_UINT** 的通道表（= 规格 §2.4 的布局表）
//
//   ```
//   ── 第一张：样本身份与权重（`DiReservoirBits::sample`）──────────────
//   res0.x = asuint(weightSum)          无损浮点位
//   res0.y = asuint(targetPdf)          无损浮点位
//   res0.z = lightIndex                 0..2^31-1 纯下标（**没有**有效位）
//   res0.w = uvPacked                   u16 | (v16 << 16)；delta 灯恒 0
//
//   ── 第二张：样本计数与年龄（`DiReservoirBits::evidence`）────────────
//   res1.x = M 的 uint32               候选数（整数；不压位）
//   res1.y = age 的 uint32             样本年龄（不压位）
//   res1.z = 0                         保留（恒 0；原可见性距离槽位）
//   res1.w = 0                         保留（恒 0）
//   ```
//
// 名字里的 `sample` / `evidence` 保留自旧布局，但第二组现在只装「候选数 + 样本年龄」：
// 第一组是样本值本身，第二组是**这条样本活了多久、由多少候选加权而来**。第一组全无损
// （`asuint` 往返 + 32 位下标），第二组也全无损（两个 uint32）。
//
// 🔴 附件是 **UINT 图**（`kRtgiDiReservoirFormat = "rgba32_uint"`），不是浮点图：
// 跨帧历史靠帧末 `vkCmdBlitImage` 提交，而浮点图的 blit **不承诺**位保持（NaN/负零/
// denormal 是否被规范化没有契约）。整数图的 NEAREST 同格式 blit 是逐位拷贝 —— 这是
// **格式契约**，不是实测假设。`asfloat/asuint` 的换算**只准**出现在本文件内部（单一入口）：
// 调用点只见 `uint4`，谁也别在别处手抄一处 `asfloat(res0.x)`。
//
// ## 有效性：**没有有效位**，解码后现算
//
//   旧布局在 `lightIndex` 的最高位塞过一枚"有效位"，本仓已删除（没有这样的字段了）：
//   `diReservoirIsValid` 现算 `M > 0 && targetPdf > 0 && weightSum > 0 && lightIndex < maxLights`。
//   四条各自承重：`M`/`targetPdf` 是收尾的分母、`weightSum` 是着色乘数、灯下标无翻译表
//   所以越界必须在读端拒。零初始化的 reservoir ⟹ 前三条即假（"空"与"无效"因此是同一形态）。
//
// ## 编码精度（唯一有损项 = UV 定点）
//
//   · `weightSum` / `targetPdf` → 无损（`asuint`/`asfloat`）；
//   · `lightIndex` / `age` / `M` → 无损（各 32 位；pairwise 档的 `M` 可含小数，按 uint 截断）；
//   · `sampleUV` → 每路 16 位定点（步长 1/65535）。
// 同一帧多写/少写一次 reservoir 因此**可能**逐位相同；判断"某刀没改着色"仍以截图与量化为准，
// 见 `docs/restir_di_plan.md` Stage 4c-2 的读数口径。
//
// ## Pairwise MIS（规格 §4.3 的非默认档）
//
// pairwise 档里中心样本（规格里叫 canonical）会被**重复计入**每一对 MIS：邻居那一步的分母里
// 已经有它了，所以收尾前要用一份**过权记账**把它补流一次（`ReweightCenter`）。这份记账住在
// 累加器里，不进 reservoir。划分判据只有一条：**它进不进那两张 UINT 图** —— 它进不去
// （规格 §4.3 明令不编码、不上历史），所以它不属于那个跨帧携带的形状。
// 🔴 摆在 reservoir 里的实际代价不是"多一个字段"，是**六处注释**：每次把 reservoir 当值搬开的
// 地方（解码 / 两处流入的选中拷贝 / 写回）都得决定"拷不拷它"，而正确答案永远是"不拷"。
// 一条要靠六处一致才成立的规矩，不如一个在那些场合根本拿不到的字段。
//
// 🔴 pairwise 与 Basic 是**两种 mode**，不要同时跑：Basic 用 `pi/piSum` 做一次全局归一化，
// pairwise 用过权记账 + `ClosePairwise(max(1, 合格邻居数))`。默认 `biasCorrectionMode = Basic`
// （规格 §5.1 的默认档）；pairwise 只在配置 `rtgi.di_pairwise = true` 时走。

import rtgi_di_light;  // DiLight / kDiLightType*（与调用点共享的类型与常量）

/// DI reservoir（字段集与语义 = 规格 §2.4 的 DI reservoir）。
///
/// 🔴 这里只放**真正跨帧携带**的字段：六格在两张 UINT 图里各有固定槽位（通道表见文件头）。
/// 所以"只在一条 pass 内活一下"的量一律不许加进来 —— 它要么进不了历史（那它该住在
/// `DiReservoirStream` 里），要么进了历史（那它就是跨帧契约，要连规格 §2.4 一起改）。
///
/// 空 reservoir = **零初始化**（`const DiReservoir empty = {};`），本文件**不**提供填零函数：
/// 规格 §7 的退化表里 `M = 0` 就是无效，而零初始化恰好给出六格全零（有效性四条的前三条即假）。
/// 写一条 `Empty()` = 给"空的定义"开第二个落点。
struct DiReservoir
{
    uint   lightIndex;      ///< DI 灯 buffer 下标（0..maxLights-1；纯下标，无有效位）
    float2 sampleUV;        ///< 面光采样参数；delta 灯恒 0
    float  weightSum;       ///< **FINALIZED**：inverse PDF（`rawSum / (targetPdf · M)`）
    float  M;               ///< 候选数（初始 = 全部灯槽，含空槽）；pairwise 档可含小数
    float  targetPdf;       ///< 被选中样本在当前接收面上的 target
    uint   age;             ///< **样本年龄**：首次被选中起过了几帧（initial 0、temporal +1）
};

/// 两张 RGBA32_UINT 的编码结果（通道表见文件头）。
///
/// 切分判据 = 数据流的两个方向：`sample` 是**样本值 + 身份**（跨帧原样携带），
/// `evidence` 是**候选数与样本年龄**（由 temporal 老化）。
struct DiReservoirBits
{
    uint4 sample;    ///< res0：asuint(weightSum) / asuint(targetPdf) / lightIndex / uvPacked
    uint4 evidence;  ///< res1：M / age / 0 / 0
};

// ── 编码用的小工具（唯一出处；测试按这里的常量对账）──────────────────────────────────────
static const uint kDiUvFixedMax = 0xffffu;

/// reservoir → 两张 RGBA32_UINT（通道表见文件头；两组都无损）。
DiReservoirBits diReservoirEncode(DiReservoir r)
{
    const uint uvPacked = uint(saturate(r.sampleUV.x) * float(kDiUvFixedMax))
        | (uint(saturate(r.sampleUV.y) * float(kDiUvFixedMax)) << 16);

    DiReservoirBits b;
    b.sample = uint4(asuint(r.weightSum), asuint(r.targetPdf), r.lightIndex, uvPacked);
    // `M` 是候选数：Basic 档恒整数、无损；pairwise 档可含小数，按 uint 截断。`age` 是 uint，
    // 原样落位。res1 的后两格是**保留槽**（恒 0）：原可见性距离/可见性打包位已删除。
    b.evidence = uint4(uint(r.M), r.age, 0u, 0u);
    return b;
}

/// 两张 RGBA32_UINT → reservoir（通道表见文件头）。
DiReservoir diReservoirDecode(uint4 sample, uint4 evidence)
{
    DiReservoir r;
    r.weightSum = asfloat(sample.x);
    r.targetPdf = asfloat(sample.y);
    r.lightIndex = sample.z;
    r.sampleUV = float2(float(sample.w & 0xffffu), float(sample.w >> 16))
        / float(kDiUvFixedMax);
    r.M = float(evidence.x);
    r.age = evidence.y;
    return r;
}

/// 有效性（**解码后现算**；四条口径见文件头，差异表 = 规格 §9 第 15 行）。
/// `maxLights` 由调用点给（灯槽数来自 SPV 侧的 buffer 尺寸或 push；本 leaf 不持常量）。
bool diReservoirIsValid(DiReservoir r, uint maxLights)
{
    return r.M > 0.0 && r.targetPdf > 0.0 && r.weightSum > 0.0 && r.lightIndex < maxLights;
}

/// 「这条流里**有多少条候选**」——只问 `M` 一格，样本那四格一个都不看。
///
/// 为什么不能就地用 `diReservoirIsValid` 代替：initial 的遮挡那一档（规格 §4.1）产出一条
/// `M > 0` 而样本四格全 0 的 reservoir，含义是「这块面积本帧数过 16 条候选，只是选中的那条
/// 看不见」。temporal 要的正是这个数：`historyLimit = 窗长 · cur.M` 与 bias correction 的
/// `t̂·cur.M` 都吃候选数，若在这里判"无效"就把这些像素的历史窗口整个塌成 0（2026-11-14 之前
/// 的写法就是这样，见规格 §4.2 那条入口判据）。
/// 🔴 这条**不是** `diReservoirIsValid` 的宽松版、更不是把后者放宽：`targetPdf` / `weightSum`
///   / 灯下标三条各自守着一个消费者（收尾的分母、着色乘数、无翻译表的下标越界），摘掉任何一条
///   都会让 final 拿一条空样本去着色。两条规定的分工由调用面钉死：**temporal 只准问有没有候选
///   数，spatial / final 只准问样本能不能用**（`tests/test_restir_gi.cppm` 的 DI 源树契约：
///   后两条 pass 里连 `diReservoirHasCandidates` 这个名字都不许出现）。
bool diReservoirHasCandidates(DiReservoir r)
{
    return r.M > 0.0;
}

/// 「只有候选数、没有样本」那一档（上面那条规定的**写端**；唯一产出点 = initial 的遮挡分支）。
///
/// 六格里只填 `M`：`lightIndex` 留 0（**不是**"第 0 号灯"——读端一律先过 `diReservoirIsValid`，
/// 那里 `targetPdf > 0` 与 `weightSum > 0` 两条同时为假，这个 0 永远走不到取灯那一步）、
/// `age` 留 0（没有样本就谈不上样本年龄）。
/// ⚠ 它**不是**"填零函数"：文件头那条"不提供 `Empty()`"的规定讲的是**空**的定义（空 = 零初始化，
///   六个字段全 0，`M` 因此为 0）。这一档恰恰是"六个字段不全 0、而样本等于没有"，是一个**有语义
///   的状态**，所以它有名字；写 `uint4(0,0,0,0)` 会把候选数一起抹掉，那正是这一档要保住的东西。
DiReservoir diReservoirCountOnly(float candidates)
{
    DiReservoir r = {};
    r.M = candidates;
    return r;
}

// ── 代数本体（规格 §4.1–§4.3 的可执行形态）─────────────────────────────────────────────

/// 「累加器还是空的，第一条候选必须被收下」时喂给流入动作的那一格随机数
/// （规格 §4.2 / §4.3 里 `Combine(state, cur, 0.5, …)` 的第三参；temporal 吃本帧那一条、
/// spatial 的 Basic 吃中心那一条）。
///
/// 🔴 这不是一枚可调参数。空累加器的 `weightSum` 是 0，选中判据 `u·W < w`（`W` 加完之后比）
/// 当场塌成 `0 < w` ⟹ 只要这条候选的权重增量为正，**任意** `u ∈ [0, 1)` 都判"换它"，
/// 数值上完全等价；只有 `u = 1` 会翻面（`w < w` 恒假 ⟹ 第一条候选永远选不中，整个 reservoir
/// 从此没有身份）。所以这一格要的只是"别让它落空"，写 0.5 是把这条意图写成一个字，
/// 而不是在这里做随机选择 —— 真的随机选择由**后续**那些候选吃（它们吃的是像素/帧哈希流）。
/// ⚠ 值不许动：本仓的逐位判据（同命令、多进程、同帧逐位相同）吃的就是"每个随机数都是一个字"，
///   而两档实验臂的锚都含这两处调用点。要改这条规定就先去改规格 §4.2 / §4.3 的伪码。
static const float kFirstCandidateRandom = 0.5;

/// 收尾分母的下限（规格 §4.1 的 `max(t̂·M, 1e-6)`；`Close` 与 `ClosePairwise` 共用）。
///
/// 两条收尾式原先各写一份 `max(…, 1e-6)`：一份带下限、一份漏了，得到的差别只是"某些像素从
/// `0/0 = NaN` 变成 `0/1e-6 = 0`"，而两种都不会报错 ⟹ 这类下限只能有一个落点。
/// ⚠ 它**不是**"把无效结果改成 0"的开关：无效 reservoir 的 `weightSum` 恒 0，两种分母都乘出 0。
/// 🔴 `CloseBiasCorrected` **不走**这一条：它那一条的分母为 0 时要求结果恰为 0（规格 §4.2），
/// 与"除以 1e-6"是两条不同的规定，合并成一条就把 §4.2 的 0 变成 `0/1e-6` 的巧合。
float diSafeDenominator(float denominator)
{
    return max(denominator, 1e-6);
}

/// pairwise 档的一条样本要挨的**候选数因子**（规格 §4.3 的 `MFactor` 位）。
///
/// 问的是："同一个样本挪到另一块接收面上，还剩下多少重要性？" `reference` = 它在**原来那块面**
/// 上的 target、`other` = 在**另一块面**上的 target。比值超过 1 一律按 1（在别的面上更重要
/// ⟹ 不额外给候选数，这条是**上**收缩）；否则取 8 次方（8 = 规格 §4.3 对"两侧 target 差很多"
/// 的强收缩；`other = 0` 因此给出 0 = 这一对不该带候选数进来）。
/// `reference <= 0` 时"比值"这个问法本身不成立（分母无意义）⟹ 返回 1 = 不缩。
/// ⚠ 8 次方写成 `pow(x, 8.0)`，不许换 `exp2/log2` 或 `x·x·x·x`：那是另一串舍入。
float diCandidateShrink(float reference, float other)
{
    if (reference <= 0.0)
        return 1.0;
    return clamp(pow(min(other / reference, 1.0), 8.0), 0.0, 1.0);
}

/// pairwise 档的**平衡份额**（规格 §4.3 的 balance heuristic）。
///
/// 问的是：两方候选合并成一份之后，**自己这一方**该分到多大的权重 —— 分子"自己这方的候选数 ×
/// 自己的 target"，分母两方之和。份额天然 ∈ [0,1]（分子是分母的一个非负加项），所以这里不
/// `saturate`；两方都是 0（两侧 target 全切向 / 全黑）时份额取 **0**，而不是 `0/0 = NaN`。
/// 🔴 `own*` / `other*` 的先后**就是式子的先后**（`m0·w0 + m1·w1`）；这条式子看着对称，
/// 但浮点上加法不满足结合律，"反正对称所以换一下参数顺序"会改画面。
float diBalanceShare(float ownTarget, float otherTarget, float ownCandidates,
    float otherCandidates)
{
    const float pool = ownCandidates * ownTarget + otherCandidates * otherTarget;
    if (pool <= 0.0)
        return 0.0;
    return max(0.0, ownCandidates * ownTarget) / pool;
}

/// pairwise 一步要吃的四个 target = **两条样本 × 两块接收面**。
///
/// 四格都必须在对应面上**现算**（规格 §4.3 点名：拿 `reservoir.targetPdf` 顶替是它自己记录在案的
/// bug —— 那个值是**别的**面上的，而 pairwise 要的恰恰是"换面之后还剩多少重要性"）。
/// 四格摆进一个结构、而不是四条松散参数：让"哪一格没算"在源码上就看得出来（四条 float 只能靠
/// 调用点参数顺序对账，而顺序是位置性的）。
struct DiPairwiseTargets
{
    float neighborOnNeighbor;  ///< 邻居 reservoir 的样本在**邻居自己那块面**上的 target
    float neighborOnCenter;    ///< 同上，在**当前接收面**（中心那一侧）上的 target
    float canonicalOnNeighbor; ///< 中心样本在**邻居那块面**上的 target
    float canonicalOnCenter;   ///< 中心样本在**当前接收面**上的 target
};

/// 一次 pairwise 合并的全部乘数：邻居怎么流进来，以及中心样本被这一对过权计掉多少。
struct DiPairwiseMerge
{
    float neighborWeight;  ///< 邻居 `weightSum` 要乘的平衡份额（邻居那两格算出来的）
    float candidates;      ///< 这一步计入候选池的 M（邻居的 M × 两枚候选数因子的较小者）
    float centerOvercount; ///< 中心样本被这一对**重复计入**的部分 = `1 − 中心的份额`
};

/// 把四个 target 折成一次 pairwise 合并的乘数（规格 §4.3 里 `w0` / `w1` / `M` 那三行的落点）。
///
/// 两个"方"的候选数：邻居那方按 **`neighbor.M × 本轮邻居数`** 计（规格 §4.3：每个邻居在自己那一
/// 轮里代表 `numNeighbors` 条同等待遇的候选，所以它的份额要在整轮尺度上算），中心那方就是
/// `canonical.M`。
/// 候选数因子取两枚里的**较小者**：这一步同时要求"邻居样本在中心面上成立"与"中心样本在邻居面
/// 上成立"，任何一侧塌了都得收缩，所以是 min 而不是乘或均值。
/// 🔴 这里**只算乘数**，不碰累加状态：四个 target 要回到各自那个面上现算（只有调用点拿得到
/// 邻居/中心的 G-buffer 与灯），把"求值面"与"算乘数"分开，才不至于让 leaf 长出绑定。
DiPairwiseMerge diPairwiseMergePlan(const DiReservoir neighbor, const DiReservoir canonical,
    const DiPairwiseTargets targets, uint numNeighbors)
{
    const float neighborPool = neighbor.M * float(numNeighbors);
    DiPairwiseMerge plan;
    plan.neighborWeight = diBalanceShare(targets.neighborOnNeighbor, targets.neighborOnCenter,
        neighborPool, canonical.M);
    const float centerShare = diBalanceShare(targets.canonicalOnNeighbor,
        targets.canonicalOnCenter, neighborPool, canonical.M);
    plan.centerOvercount = 1.0 - centerShare;
    plan.candidates = neighbor.M * min(diCandidateShrink(targets.neighborOnNeighbor,
        targets.neighborOnCenter), diCandidateShrink(targets.canonicalOnNeighbor,
        targets.canonicalOnCenter));
    return plan;
}

/// DI 的**流式累加器**：一次 RIS（或一次复用）的全部临时状态 + 五个流入动作 + 三种收尾。
///
/// ## 唯一合法顺序
///
/// `DiReservoirStream stream = {};` → 若干次 `CountCandidate` / `Merge*` → **恰好一次**收尾 →
/// 把 `stream.held` 交出去（编码写盘，或当作别的像素的上游再被 `MergeUpstream` 吃进去）。
///
/// 起步**必须** `= {}`：零初始化给的正是"还没有候选"（`held` 六格全零 ⟹ 无效；`canonicalCredit`
/// 0）。`held` 与 `canonicalCredit` 都不许**生产调用点**直接写 —— 前者只有 `Absorb` 与三个收尾
/// 动它，后者只有两个 pairwise 动作动它（反向判据在 `tests/test_restir_gi.cppm` 的 DI 源树契约：
/// 四条 pass 的文件里连 `stream.held =` 都不许出现）。唯一的例外是设备探针 op21
/// （`tests/shaders/restir_gi_algebra.comp.slang`）—— 它要先把基准 reservoir 灌进累加器才能测
/// 单个动作，那是测试的夹具，不是生产通路（GI 链的 `RestirGiStream` 探针同一条写法）。
struct DiReservoirStream
{
    DiReservoir held;    ///< 目前胜出的样本 + 两条账（收尾前后 `weightSum` 语义不同，见文件头）
    float canonicalCredit;  ///< pairwise 的过权记账：不进 reservoir、不进两张字（理由见文件头）

    /// 只往候选池里**记一条候选**：不动权重、不交样本。
    ///
    /// 存在的理由 = 本仓那条与规格默认档不同的口径（规格 §9 第 10 行）：候选数 `M` 必须是**全部**
    /// 灯槽数，因为选择概率的分母是 `1/maxLights`。只数有效灯会让"12 盏灯 + 4 个空槽"的场景
    /// 偏亮 `16/12 = 1.33×`（读数在 `docs/restir_di_plan.md`）。做成一条显式动作，是为了让
    /// "计数"与"交样本"这两件事在调用点上分得开 —— 它们合在一起写时，"空槽到底计不计"只能靠注释。
    [mutating] void CountCandidate()
    {
        held.M += 1.0;
    }

    /// 流进一条**本帧刚抽出来的候选**（规格 §4.1 的 `t·(1/srcPdf)` 与选中判据，一步做完）。
    /// @param target     该候选在**当前接收面**上的 target（现算，不许从别处抄）
    /// @param sourcePdf  抽它时用的源密度；权重 = `target ÷ sourcePdf`，`<= 0` 由 1e-8 兜住，
    ///                   不给 `0/0 = NaN` 留活路
    /// @param candidates 这条候选代表几条（本仓初始 RIS 恒 1：不折叠同方向候选）
    /// @return true = 本次换成了 `src` 的样本
    [mutating] bool MergeRaw(DiReservoir src, float random, float target, float sourcePdf,
        float candidates)
    {
        return Absorb(src, random, target, target / max(sourcePdf, 1e-8), candidates);
    }

    /// 流进一个**已收尾**的上游 reservoir（规格 §4.2 / §4.3 的合并步：本帧的自己、上一帧的历史、
    /// 或同帧邻居的那一份）。
    ///
    /// `权重增量 = targetNew · incoming.weightSum · incoming.M` —— 上游的 `weightSum` 是 inverse
    /// PDF，乘回 `targetPdf · M` 恰好把它自己的原始权重和**还原**出来。
    /// 🔴 这三个乘数是**左结合**（`(t·w)·M`）：它与"调用方自己算好权重再交给 `MergeRaw`"在实数域
    /// 同值、在浮点域**不同值**，而线上数值以这里的写法为准（动结合顺序 = 改画面）。
    /// `targetNew` 用**当前接收面**上的值，不是上游存的那个旧面的值；两条账无论选中与否都累加
    /// （候选数守恒）。
    /// @return true = 本次换成了 `incoming` 的样本
    [mutating] bool MergeUpstream(DiReservoir incoming, float random, float targetNew)
    {
        return Absorb(incoming, random, targetNew,
            targetNew * incoming.weightSum * incoming.M, incoming.M);
    }

    /// 按 pairwise 的乘数流进一个邻居（规格 §4.3 的 pairwise 循环体）。
    ///
    /// `plan` 由 `diPairwiseMergePlan` 算（那边只算乘数、不碰累加状态）。这里顺手把中心样本被
    /// 这一对**重复计入**的量记进 `canonicalCredit`，收尾前由 `ReweightCenter` 一次补回。
    /// 记账与流入两份账互不相干，先后不影响数值，但仍按规格 §4.3 的顺序**先记账**。
    /// @param target 邻居样本在**当前接收面**上的 target（= `plan` 那一步的 `neighborOnCenter`）
    /// @return true = 本次换成了 `neighbor` 的样本
    [mutating] bool MergePairwiseNeighbor(DiReservoir neighbor, DiPairwiseMerge plan,
        float target, float random)
    {
        canonicalCredit += plan.centerOvercount;
        // 🔴 括号是**语义**不是风格：权重 = `target · (weightSum · 份额)`（份额先折进邻居自己的
        // 权重和，再乘 target）。丢掉 target 这一乘 = pairwise 档整轮的尺度全错，而画面不会报错
        // ——当时 `rtgi_di_out` 还没有消费者，这条只能靠判据看（本轮就是靠 SPIR-V 的 FMul 计数
        // 抓到它的）；现在 `light.frag` binding 57 消费直出，但仍不改变这条代数约束。
        return Absorb(neighbor, random, target,
            target * (neighbor.weightSum * plan.neighborWeight), plan.candidates);
    }

    /// 收尾前把**中心样本**按记账补流一次（规格 §4.3 最后那条 `Stream(canonical, …)`）。
    ///
    /// 一个邻居都没计上（`countedNeighbors == 0` ⟹ 记账恒 0）时补流权重取 **1**：规格 §7 的退化行
    /// "中心样本权重归一、不进 MIS"。这条退化原先住在调用点（`if (n <= 0) state.x = 1`），现在
    /// 搬进来 —— 记账的语义与它的退化值是一个整体，分放两处就会有人只改一边。
    /// 🔴 这里**只读**记账（补完不清零）：清零会让"这个像素到底补过没有"在判据里读不出来。
    /// @param countedNeighbors 通过表面/材质判据的邻居数（**无效 reservoir 也计入**，规格 §4.3）
    /// @return true = 本次换成了中心样本
    [mutating] bool ReweightCenter(DiReservoir canonicalSample, float random,
        uint countedNeighbors)
    {
        const float credit = (countedNeighbors == 0u) ? 1.0 : canonicalCredit;
        // 🔴 与 `MergePairwiseNeighbor` 同一条：权重 = 中心样本自己的 target × (它的权重和 × 记账)。
        return Absorb(canonicalSample, random, canonicalSample.targetPdf,
            canonicalSample.targetPdf * (canonicalSample.weightSum * credit), canonicalSample.M);
    }

    /// 朴素收尾（规格 §4.1 的 Finalize：`weightSum /= max(targetPdf · M, 1e-6)`）。
    [mutating] void Close()
    {
        held.weightSum = held.weightSum / diSafeDenominator(held.targetPdf * held.M);
    }

    /// Basic bias correction 的收尾（规格 §4.2 / §4.3 的 `weightSum · pi / (targetPdf · piSum)`）。
    ///
    /// 与 `Close` 是**两条不同的规定**，不是一条式子的两个参数：`pi` / `piSum` 是"这一轮里各个
    /// 接收面贡献之和"，里面**没有** `M`；而分母为 0（候选全黑 / 全切向）时本条规定结果恰为 **0**，
    /// 所以它自己判 0，不走 `diSafeDenominator`（理由见那条的注释）。
    /// @param pi     被选样本在它**自己那一轮所在的**接收面上的 target
    /// @param piSum  本轮所有接收面的加权和（temporal / spatial 各自组装，见那两条 pass）
    [mutating] void CloseBiasCorrected(float pi, float piSum)
    {
        const float denominator = held.targetPdf * piSum;
        if (denominator == 0.0)
        {
            held.weightSum = 0.0;
            return;
        }
        held.weightSum = (held.weightSum * pi) / denominator;
    }

    /// pairwise 档的收尾（规格 §4.3 的 `Finalize(state, 1, max(1, validSpatialSamples))`）：
    /// 分母 = `targetPdf · max(1, 合格邻居数)`，**不是 M**。
    /// 邻居数与 `held.M` 不同源（M 是候选数，这里是"这一轮做了多少对 MIS"），所以它独立成一个
    /// 收尾动作，不当 `Close` 的参数 —— 当成参数就等于允许有人把两个量传成同一个。
    /// @param countedNeighbors 通过表面/材质判据的邻居数（**无效 reservoir 也计入**，规格 §4.3）
    [mutating] void ClosePairwise(uint countedNeighbors)
    {
        held.weightSum = held.weightSum
            / diSafeDenominator(held.targetPdf * float(max(1u, countedNeighbors)));
    }

    /// 四个流入动作**共用**的那一步：收下已经算好的权重增量与候选数增量，再按选中判据决定要不要
    /// 换样本。四个动作的差别全在"两个增量怎么算"，判据与拷贝语义完全相同，所以收成一个落点：
    /// "已收尾的上游"与"原始候选"不可能一处拷 `age` 一处不拷。
    /// ⚠ 调用点**不要**直接吃它（`weightDelta` / `candidates` 得自己算，算错不报错）—— 本仓的
    /// `.slang` 不用访问修饰符：实测在一个无 `module` 声明的 leaf 里给任一成员加 `private` /
    /// `internal`，会把这个模块的**全部**导出变成 "declaration not accessible"（slangc E30600）。
    /// 所以这条不变量由判据守：`tests/test_restir_gi.cppm` 的 DI 源树契约钉住四个动作各在哪个
    /// 调用点出现、次数几条，`Absorb` 在 `rgl/shaders/` 里除本文件外出现 0 次。
    ///
    /// 🔴 选中判据是**严格小于**。它与 GI 链那条 `<=` **不一样**，而这是规格 §1.2 写明的两条链
    /// 有意之差（差别只在"权重恰好为 0 的边界样本会不会被选中"）—— 不许"顺手统一"，也不许因为
    /// "两条链长得一样才对账得动"而改这里。
    /// 🔴 先加 `weightSum`、再用**加完**的值比随机数：反过来会让第一条候选永远选不中。
    /// 样本属性整组随样本走（含 `age`：选中邻居/历史样本时，它的年龄就是那条样本被首次选中起
    /// 过了几帧）。pairwise 的过权记账**不在**这一组里：它是本条流的临时量，不属于样本。
    [mutating] bool Absorb(DiReservoir src, float random, float target,
        float weightDelta, float candidates)
    {
        held.M += candidates;
        held.weightSum += weightDelta;
        if (!(random * held.weightSum < weightDelta))
            return false;
        held.lightIndex = src.lightIndex;
        held.sampleUV = src.sampleUV;
        held.targetPdf = target;
        held.age = src.age;
        return true;
    }
};
