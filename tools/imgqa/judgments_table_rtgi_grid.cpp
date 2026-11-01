// 判据契约表 · **RTGI SH9 探针网格闭式对拍段**（`rtgi-grid`，19 条，RTGI 批 2 刀 5 + 刀 5b 浅臂）。
//
// 缝按**仪器**切（先例 = judgments_table_rtgi.cpp 等各段）：本台的判据族是「世界空间 SH 系数
// 的闭式第二实现 vs GPU 烘焙产物」。族全部是 **Foundation**：启动期一次性事实、不涉时域比值
// 口径；成立条件 = 「给定引擎 dump 的射线与逐射线命中事实，网格系数与独立第二实现一致」。
// ⚠ 拼接顺序只在 `judgments_table.cpp` 的 registeredJudgments()。
//
// 容差分层的三条硬话（§1.11.2 决定 D，逐条**不许**含糊成「都是解析解」）：
//  ① 紧层（accum）两侧吃同一批射线 + 同一份 GPU 命中 ⟹ 追交被消元，只剩 float32 累加，
//     容差 = 4π·u₃₂·maxL·maxY·R×4（不假设相消的最坏情形），公式只有一份（rtgi_grid.h 的
//     `rtgiGridTightTol`，注入器共用——两边各写一遍就会漂，而「注入 40×tol 必越界」全靠它）。
//  ② 统计层（exact-l01）是 MC 估计量 vs 真闭式 ⟹ 3·|S_4R−S_R|（同一 golden 序列两层嵌套
//     估计之差；**不是** 独立样本口径的 5σ̂/√R——点列不独立，σ̂/√R 系统性低估，实机首跑
//     按它红 735/3072 格而 GPU 与重放逐位相符）+ 缝隙带偏置 + 不可判区间宽度（均推导）。
//  ③ 参考层（ref-l2）的参考实现自己由 l=0 精确值钉住（ref-self），所以它不会与 GPU 侧一起错。
//
// ⚠ 正文里不用 ASCII 双引号包中文（字符串字面量会断）；需要引用时用「」。
#include "judgments_table.h"

namespace RGL::imgqa {

/// **正半 · 闭式对拍六条**（判「算得对不对」：逐射线追交 → 紧累加 → 精确闭式 → 单调性 → 参考求积 → 参考自检）。
const std::vector<JudgmentInfo>& rtgiGridClosedFormJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"rtgi-grid-hit", JudgmentFamily::Foundation,
            "逐射线判据：GPU 报的 instanceIndex 必须落在闭式解析的**候选集**里（含双方都 miss）。\n"
            "· 缝隙带（理想球 b ∈ (R−G, R)，网可漏射线）**豁免**——那里「打到谁」本就未定，硬判"
            "会假红；豁免条数打进读数，不是静默跳过。\n"
            "· 「命中了更远的候选」只计信息位 orderTie：共面贴合处（盒底 y=0 与地面顶面 y=0）单条"
            "并列是合法事实，逐条判会假红；遮挡序的**系统性**错由 exact-l01 那一层兜。",
            {"docs/rtgi批2_场景TLAS.md §1.11.2 决定 B（闭式侧重放 dump 的射线，不另采样）",
             "tools/imgqa/selftest_rtgi_grid_replay.cpp::testRtgiGridRayClass：合成两枚前后盒 + 空方向 + "
             "掠射内接网格球，逐条断言 badHit/orderTie/uncertain/hits 四个计数各落在哪"
             "（含「低档只判前缀」）"}},
        {"rtgi-grid-accum", JudgmentFamily::Foundation,
            "紧层（决定 D 的第一层）：GPU cell vs **同一份 GPU 命中**的重放累加 ⟹ 追交被消元，"
            "差只剩 GPU 的 float32 串行累加 + 逐条 Y 求值 + π 字面量截断。容差 = 4π·u₃₂·maxL·maxY·R"
            "×4（u₃₂=2⁻²⁴；×4 覆盖 Y 求值的常数因子；不假设任何相消）。R=1024、maxL=1 → 1.9e-3，"
            "而 l=0 系数量级 ≈1 ⟹ 相对 2e-3。maxL 从数据档算，不假设 1。\n"
            "· 两档（R 与 4R）各判一次；变异 ①（l=1 分量换序）②（π 漏乘）与全部注入红在这一层。",
            {"docs/rtgi批2_场景TLAS.md §1.11.2 决定 D（精度分层原文）",
             "tools/imgqa/selftest_rtgi_grid_replay.cpp：容差公式随 R/maxL 单调 + 「注入 40×tol 必越界」"
             "的数值验证（注入器与比较算子共用同一公式的性质锚）"}},
        {"rtgi-grid-exact-l01", JudgmentFamily::Foundation,
            "l=0/l=1 是**真闭式**（∫dω 与 ∫ω dω 只依赖区域边界 ⟹ 球面多边形有闭式：扇形 atan2 "
            "立体角 + ½Σθ_e·n̂_e 边界矩；推导在 rtgi_grid_sh.cpp 头注）。被判的是 MC 重放累加，"
            "容差 = 3·|S_4R−S_R|（同一 golden 序列两层嵌套估计之差；**不是** 5σ̂/√R：点列不独立，"
            "σ̂/√R 系统性低估——实机首跑按它红 735/3072 格，而同一格 GPU 与重放逐位相符 ⟹ 错的"
            "是容差模型不是几何。×3 由 mono 判据的 ≥1.5 降幅钉住：收敛阶 p ≥ 0.29 ⟹ 细层残差/嵌套差"
            "≤ 2.6，不是拟合参数）"
            "+ 缝隙带偏置 Σ_球(G/r)·vis0·max|Y_l|（重放吃理想球、精确吃网格）+ 明示余量 "
            "1e-4·|exact|+1e-5（double 矩计算的数值底，**不是**推导量——写清它是余量）。\n"
            "· 深度序判不出序的那块**不整格跳过**，而是按面积换成一个有界区间加进容差（"
            "ambBound），区间非退化的探针数打进读数；「这块仪器钉住了多少天空」由 exactFloor 守卫判。",
            {"docs/rtgi批2_场景TLAS.md §1.11.2 决定 D（l=0/l=1 精确、l=2 参考的分工）",
             "tools/imgqa/selftest_rtgi_grid.cpp：八分球 (π/4)(1,1,1) / 球冠 πsin²α 两个闭式锚 + "
             "原点对称场景奇数 l 恒 0（只依赖对称性）+ 精确闭式 vs 参考求积（地面+坐其上的盒）"}},
        {"rtgi-grid-mono", JudgmentFamily::Foundation,
            "误差单调性（决定 D 的「×4 射线」那半）：同一探针（golden 序列的**前缀性质** ⟹ 低档 "
            "R 条就是高档 4R 条的前 R 条，比较的才是同一批方向上的噪声收敛）、与 l=0 精确值的 "
            "RMS 偏差严格下降且降幅 ≥ 1.5×。阈值不写死 2.0：MC 噪声按 1/√N 给理论 2.0，但 GPU 的 "
            "float32 噪声不随 N 下降，会把 2.0 吃掉零头——写死 2.0 会把「噪声底到了」读成失败。\n"
            "· 判据同时要求**严格下降**，所以 1.5 不是「放宽」：不降就是没在收敛。",
            {"docs/rtgi批2_场景TLAS.md §1.11.2 决定 D（单调性判据原文）+ §1.11.4 验收",
             "tools/imgqa/selftest_rtgi_grid_replay.cpp::testRtgiGridMonoLine：纯 1/√N 降幅恰 2.0；叠一档"
             "常数噪声底后降幅落进 [1.5, 2.0) 判绿；噪声底再大一档（1.44）判红 ⟹ 1.5 这条线"
             "**卡在两个形态之间**，不是调到能过"}},
        {"rtgi-grid-ref-l2", JudgmentFamily::Foundation,
            "l=2 没有只依赖边界的闭式（∫ω_iω_j dω 依赖区域内部）⟹ 判据载体换成**确定性参考求积**"
            "（经纬 Gauss–Legendre，48×96 / 96×192 两档；与烘焙的 golden 序列完全无关的独立采样格，"
            "决定 D 要求参考实现独立于被判的采样方式）。容差 = 3·|S_4R−S_R| + 3·|hi−lo|（双分辨率差保守"
            "覆盖 O(1/n) 收敛）+ 缝隙带项 + 同一条明示余量。\n"
            "· 按 stride 抽探针（≥64 枚，覆盖三个轴向）；抽样正当性 = 每探针判据独立，读数行写抽样比。",
            {"docs/rtgi批2_场景TLAS.md §1.11.2 决定 D（l=2 用参考实现钉，不许硬编码 2.0）",
             "tools/imgqa/selftest_rtgi_grid.cpp：参考求积与精确闭式在合成遮挡场景上逐系数对拍（l≤1 相对差 "
             "< 2%）+ 参考自检①②在同场景成立；基正交性另由 ∫Y_lY_m=δ_lm（独立 3 点 GL × 16 点中点"
             "梯形，机器精度）钉住——**参考的 GL 节点本身没有独立锚**，它错了由 ref-self ① 撞精确值抓"}},
        {"rtgi-grid-ref-self", JudgmentFamily::Foundation,
            "参考实现**自己**也要被独立判据钉住（决定 D 的硬要求：否则「与参考一致」= 与另一个"
            "猜测一致）。两条常驻自检：① 参考的 l=0 必须等于**精确** l=0（容差 3·|hi−lo|+余量）"
            "——参考算错了会当场红，不会与 GPU 侧一起错；② 收敛性要求 errEst ≤ 0.05·scale+1e-4，"
            "因为 ① 的容差随 errEst 变大而漏红，② 从另一边关门（采样数被改坏时的红点）。\n"
            "· ② 逐探针判，不用全局最大值（那会让别的探针替它背红、也替它背绿）。",
            {"docs/rtgi批2_场景TLAS.md §1.11.2 决定 D（参考实现自身由 l=0 精确值钉住）",
             "变异实跑 M4（参考求积两档分辨率各改成 1×1）：本条红——读数见 docs/rtgi批2_场景TLAS.md §1.11"}},
        {"rtgi-grid-sky", JudgmentFamily::Foundation,
            "债-172：烘焙的**天空项**（total − surface）vs 闭式侧从 env HDR **独立**求的天空投影"
            "（工具自己的等距柱状双线性取值，不 import env_sh——只改烘焙不改对岸 = 把「抄 0」换成"
            "「抄表」，一个数都不会红）。比较域 = 10 法向辐照度（债-175：系数域近零分量做分母会"
            "放大 1e-9），逐探针取 RMS 相对误差，判全局最大。\n"
            "· 容差 = 表示误差上界 **10.56%**（债-173 ①g：均匀多面体 1280 面在烘焙自己的估计器下、"
            "5° 太阳锥的半球误差）×2.4（逐探针×10 法向×3 通道的最坏格余量）。它是有偏项不是噪声，"
            "加射线消不掉——所以必须显式写成容差。\n"
            "· 另有两条**结构**判据（零容差）：有 miss 的探针里天空项恒 0 = 债-172 复发的直接读数；"
            "全场无 miss = 判据恒真，点名不通过。",
            {"docs/还债总账.md 债-172（修法四条）与债-173（10.56% 的出处）",
             "tools/imgqa/selftest_rtgi_grid_replay.cpp：合成两探针（真天空投影已知）正例绿 + "
             "把烘焙天空项清零必红（「miss 回落成黑」这个形态的现场）"}},
        {"rtgi-grid-gt-sky-visibility", JudgmentFamily::Foundation,
            "GT 天空项（刀 6-C）的**独立可见性**：吃 GT 落盘的采样表（方向 + contrib）与探针坐标，用"
            "`rtgiExpectHit` 的盒/理想球解析追交判可见性，按**同一张表**累加 SH，与 GPU 天空 cell 对拍。"
            "两侧同一张表 ⟹ 求积噪声在差里相消，判的只有「可见性 + 累加」；容差 = R·u·Σ|contrib|·maxY·4"
            "（float32 串行累加的最坏情形）+ 缝隙带上界（理想球 vs 内接网格，逐样本 |contrib|·max|Y_l|）。\n"
            "· 这条补的是「闭式侧只覆盖常数辐亮度的面项」那个缺口——天空的**球面可见集**由独立几何实现判。",
            {"docs/rtgi_gt_参考路径追踪.md §6d（一期缺的独立可见性）",
             "tools/imgqa/selftest_rtgi_grid.cpp：合成盒/球场景逐样本对拍（盒 blocked/visible 点值、"
             "球缝隙带只进上界）"}},
    };
    return kPart;
}


/// **反半 · 字节注入四条**（判「这台仪器有没有牙」：每条注入必须恰红在预期那一格并点名系数/通道）。
const std::vector<JudgmentInfo>& rtgiGridInjectJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"rtgi-grid-cellbound", JudgmentFamily::Foundation,
            "逐格**统计界**（与聚合 RMS 成对，主 agent 裁决新增）：聚合把单格灾难按 1/√K 稀释"
            "（K=3072 时单格要错到约 166 倍容差才顶红聚合），所以另设一张逐格网。\n"
            "· 界 = 6·σ̂ + 缝隙带偏置 + 不可判区间 + 明示余量；σ̂ = √N·sigma，其中 sigma 是"
            "**逐样本贡献** f_i = (4π/N)·Y_l·L_c 的无偏样本 σ（4π 已在 f_i 内，再乘一次就放大"
            " 12.6 倍——第一版按 k·s/√N 实现就踩了，实测比值掉到 1e-3 量级形同不判）。\n"
            "· 🔴 本条**只抓单格灾难**：界比聚合层逐格容差松约两个数量级，10% 量级的单格偏差"
            "它抓不到（那是 accum 零松弛 float32 界 + 反半四条的职责）。拿它的「绿」读成"
            "「每格都准」就是本表反复防的那种误读。",
            {"docs/rtgi批2_场景TLAS.md §1.11.2 决定 D + 主 agent 对本刀的裁决（聚合与逐格成对）",
             "⚠ **σ̂ 的 √N 口径没有独立闭式锚**（它是估计量方差的推导，不是可闭式对拍的几何量）。"
             "它错了会表现为本条大面积红（除多了）或全绿且比值 ≪1（乘多了），读数本身可核。"
             "它判的那个量「cell = Σf_i」由 selftest_rtgi_grid_replay.cpp 的「fromGpu 重放 == "
             "手工独立实现（低档/高档）」钉住；「sigma 是逐样本 σ、不是逐格 σ」由「样本 σ 非零」"
             "「全 miss 场景的 σ ≡ 0」两条钉住方向。实机比值表 → docs/rtgi批2_场景TLAS.md §1.11"}},
        {"rtgi-grid-inject-coeff", JudgmentFamily::Foundation,
            "反半（§1.11.3 判据成对，本批第四次）：把一个探针的一个系数挪 +40×紧容差，断言判据"
            "**恰红在那一格**且归因点名到系数与通道。幅度 40× 的推导 = 注入后偏差 ≥ 40tol − tol"
            "（基线本身在容差内）= 39tol，越界一个数量级，不靠运气。\n"
            "· 注入器自带「字节确实改了」的自检（恒等注入 = 红，识破「注入器停用」形态）；选格"
            "门槛 = 40×tol（同一个推导量，不写 0.01 这类场景常数）。",
            {"docs/rtgi批2_场景TLAS.md §1.11.3（反半必须红且点名探针/系数）",
             "tools/imgqa/selftest_rtgi_grid_replay.cpp：四条注入端到端 + 恒等注入必须被识破 + 选格门槛"
             "随容差公式联动（改 tol 口径时门槛跟着动，不会一边松一边紧）"}},
        {"rtgi-grid-inject-dc", JudgmentFamily::Foundation,
            "把一个探针的 DC（l=0）r 分量**翻号**：判 l=0 的符号承重——「取绝对值比」或「平方比」"
            "这类做坏在 CoeffBump 上照样绿（挪幅度它也跟着动），只有翻号能暴露。\n"
            "· 容差同 accum（同一个公式）；翻号后的偏差 = 2|DC| ≥ 80tol（选格门槛 40tol）。",
            {"docs/rtgi批2_场景TLAS.md §1.11.3（反半四条之一）",
             "tools/imgqa/selftest_rtgi_grid_replay.cpp::testRtgiGridOperatorTeeth：DC 翻号被真算子抓到，而"
             "「取绝对值比」的做坏算子**漏掉**它（⟹ 符号确实承重，不是顺带红）"}},
        {"rtgi-grid-inject-zero", JudgmentFamily::Foundation,
            "把一个探针的 27 个分量整体置零：判「逐探针」承重——把判据做坏成「网格平均一下差不多"
            "就行」（一个聚合量比较）在本条红，因为平均几乎不动而单格全红。\n"
            "· 首个红系数不限（整格都被抹），但红探针集合必须恰为注入的那一枚。",
            {"docs/rtgi批2_场景TLAS.md §1.11.3（反半四条之一）",
             "tools/imgqa/selftest_rtgi_grid_replay.cpp::testRtgiGridOperatorTeeth：置零 ⟹ 27 格全部越界。"
             "⚠ 本条**不**判系数归因（首个红系数只是最先扫到的那个）；原写的「比均值做坏算子」口径"
             "经实算不成立（抹掉 1/256 枚摊薄后仍 5.9× 容差），已按实测改掉"}},
        {"rtgi-grid-inject-swap", JudgmentFamily::Foundation,
            "把两枚探针的 cell **互换**：判格点序承重——x/y/z 换序、row-major 写反这类「网格整体"
            "看着像对的」形态，只有逐格对拍抓得到（刀 4b-1「对账伙伴模块判据必须钉序/映射」的同族）。"
            "选对 = L∞ 差最大的一对（差只比容差大一点点时互换不构成可判的错，会假红）。\n"
            "· 判据 = 红探针集合恰为这两枚（互换是对称的，两格都必须红）。",
            {"docs/rtgi批2_场景TLAS.md §1.11.3（反半四条之一）+ §1.11.2 落盘顺序 = gridProbeIndex",
             "tools/imgqa/selftest_rtgi_grid_replay.cpp::testRtgiGridOperatorTeeth：两系数互换被真算子抓到，"
             "而「排序后再比」的做坏算子**漏掉**它（⟹ 格点序确实承重）"}},
    };
    return kPart;
}


/// **非平凡性与两条对照臂三条**（判「这次到底测没测到东西」：空集上的绿 / 两侧一起错 / 门关不拢）。
const std::vector<JudgmentInfo>& rtgiGridArmJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"rtgi-grid-uv", JudgmentFamily::Foundation,
            "M1a：命中处的**顶点池访问**这套机器接对了（MASK alpha-test 的数据通路前提）。"
            "判据 = 记录数 = 探针×4R、命中记录的重心重建残差 |局部交点 − 三顶点重心组合| ≤ 1mm、"
            "miss 记录全零。读错顶点基址/步长/三角形索引时残差会从 1e-6 跳到米级（实测 5.7e-6 m）；"
            "⚠ 不判 UV 内容（那要纹理），只判访问与插值。",
            {"2026-11-01 M1a 实测：proc_scene 262144 条射线 / 命中 125352 / 残差 max 5.70e-06 m / "
             "UV ∈ [0,1] 无越界；口径 → rgl/shaders/rtgi_probe_grid.comp.slang 命中分支"}},
        {"rtgi-grid-nontrivial", JudgmentFamily::Foundation,
            "反「空集上的绿」（本批点名的假绿形态）：hits 必须**既有命中又有落空**（proc 场景上空"
            "= §1.11.4 第一条真实读数）、l=1 方向性分量必须非零（全各向同性 = 追交没分辨方向）、"
            "紧累加参与判据的格数必须 > 0 且最大 偏差/容差 ≪ 1（比值贴着 1 说明判据在容差边缘走路，"
            "不是对拍有信息）。\n"
            "· 本条不判「对不对」，判「这台仪器这次有没有在测东西」。",
            {"docs/rtgi批2_场景TLAS.md §1.11.4 验收（非平凡性三条）",
             "本条是**编排层**守卫（`judgeNontrivial` 不导出、无独立闭式锚）：它三个输入的口径分别由 "
             "selftest_rtgi_grid_replay.cpp 的「解析重放全 miss」「命中计数读数对」「fromGpu == 手工实现」 "
             "钉住；实机读数（hits 125352/262144、方向性=是、最大比值 0.0087）→ qa/log/imgqa_calls.jsonl"}},
        {"rtgi-grid-sensitivity", JudgmentFamily::Foundation,
            "输入敏感性（本刀特有，防「两侧一起错」）：改 build 副本数据档里 wall 预设的 baseColor.r "
            "→ 重烘 → 预测差 Δc_l = (4π/R)·Δρ·Σ_{命中 ground} Y_l(d_i)。🔴 这个预测是**精确**的："
            "两次烘焙吃同一批射线（先字节对字节验 hits 逐位相同，不成立就抛）⟹ 右边不含随机量，"
            "容差只剩两次 float32 累加各一次舍入 = 2×紧容差。g/b 通道必须**逐位**不动（Δρ 只动 r，"
            "float3 三通道独立累加）。\n"
            "· 非空性：至少一格 |预测| > 10×tol（注入用 40× 因为那是要**制造**越界；本臂只需分开「颜色"
            "进了着色器」与「没进」），否则「全绿」是测不到的绿。数据档逐字节还原（析构兜底）。",
            {"docs/rtgi批2_场景TLAS.md §1.11.3（输入敏感性判据原文：改预设色 ⟹ 按预测方向与幅度变）",
             "变异实跑 M3（命中辐照度恒取第一枚预设）：本条红——读数见 docs/rtgi批2_场景TLAS.md §1.11"}},
        {"rtgi-grid-gate-off-zero", JudgmentFamily::Foundation,
            "门关零命令（红线，同 rtgi_probe）：rtgi.enabled=false 起跑 ⟹ 五件产物**不得出现** + "
            "日志**不得有**烘焙行。产物在起跑前删除 ⟹ 在场就是本次跑出来的，不是上一次的残留"
            "（「文件还在」这种证据法在刀 4 就被否过一次，口径同 rtgi-hits 守卫 ①）。\n"
            "· 本条与三张截图锚逐位不变是同一件事的两个面：锚证明像素没变，本条证明**根本没发命令**。",
            {"docs/rtgi批2_场景TLAS.md §1.11.1（零消费者 + 门关零 Vulkan 调用）+ §1.11.4 验收",
             "tools/imgqa/rtgi_grid_arms.cpp::runGridGateOffArm（起跑前 deleteGridArtifacts 是本条"
             "唯一可靠证据的构造处）"}},
    };
    return kPart;
}

/// **浅臂四条**（刀 5b，债-167 的修法本体；判据原文 = docs §1.12.2）。族内两条「不许」是
/// brief 钦定要**出现在本表正文**的（不是只给实现者看）：① 不许判命中率上界或区间；
/// ② 不许把浅臂读数读成「bistro 的 GI 验过了」。逐条正文末尾还挂排查顺序句（与
/// `rtgi_grid_weak.cpp::kWeakAabbHint` 的运行时红文本**逐字相同**——改一边必须改另一边，
/// 两处各一份是刻意的：红了的人第一眼读 stdout，不该指望他先跑 check）。
const std::vector<JudgmentInfo>& rtgiGridWeakJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"rtgi-grid-weak-artifact", JudgmentFamily::Foundation,
            "浅臂判据 1（产物互推）：probes.bin 尺寸必须是 12 的非零整数倍，且 探针数×{4R×24, "
            "4R×4, 108, 108} 与 rays/hits/两档 cells 的文件尺寸逐件相符，探针数 == 日志回显。\n"
            "· 🔴 互推基准 = **日志回显**而不是配置：出厂 `configs/runtime.lua` 的 `grid = {}` "
            "语义是「用引擎默认」，默认值唯一真相源在引擎侧（rgl/rtgi_bake.cppm::RtgiGridParams），"
            "闭式侧抄一份 = 第二个来源（rtgi_scene_facts.cpp::loadGridParams 的裁决原文）。"
            "配置 grid 在场（proc 场景跑浅臂）时**额外**对账 res 乘积/rays == 回显并跑格点阵"
            "（guardLattice，与强臂同一公式）。\n"
            "· 🔴 浅臂只判「烘焙跑了 + 产物不是垃圾」，**不判数值正确性**（闭式对拍在 glb 上"
            "设计性不可用），**也不判 AABB 合理性**——本臂读数不许被读成「bistro 的 GI 验过了」。\n"
            "· 抓：落盘布局漂 / 写一半 / 格式与声明处不一致（债-167 静默失败链的第一环）。",
            {"docs/rtgi批2_场景TLAS.md §1.12.2 判据 1 + §1.12.3 决定 H（浅臂在默认 AABB 下跑）",
             "tools/imgqa/selftest_rtgi_grid.cpp::testRtgiGridWeak：正常组合 → 空串（阳性锚点）+ "
             "五处尺寸各扰动一处、点名该处（互推不是「只数 probes」的摆设）",
             "rgl/rtgi_bake_dump.cppm::dumpGridOutputs（五件的写侧；文件名含 R/4R，倍率漂了第一"
             "现场 = 本工具读不到文件大声抛）"}},
        {"rtgi-grid-weak-nonzero", JudgmentFamily::Foundation,
            "浅臂判据 2（九系数非全零）：两档 cells 各自的全部 float 的 max|·| 必须**严格** > 0"
            "（两档**各判**——一档全零就是烘焙坏，不许「另一档救」。本条 = 债-167 案发态"
            "「烘焙恒零而没机器红」的直接判据）。\n"
            "· 🔴 不判数值上界或区间：全零是垃圾，「非零」不对正确性做任何承诺（浅臂只判"
            "「烘焙跑了 + 产物不是垃圾」，不判 AABB 合理性，读数不是「bistro 的 GI 验过了」）。\n"
            "· 🔴 本条红有两种可能：烘焙/装配坏了，或 AABB 落到了几何之外（债-168）；"
            "后者不是烘焙 bug，排查顺序 = 先核 AABB 再怀疑烘焙。",
            {"docs/rtgi批2_场景TLAS.md §1.12.2 判据 2（严格 > 0 的原文）+ 债-167",
             "tools/imgqa/selftest_rtgi_grid.cpp::testRtgiGridWeak：全零字节 → 0 / 单点 −2.5 → "
             "2.5（绝对值与严格性的逐条回读）",
             "rgl/rtgi_bake_dump.cppm::logGridHealth（引擎侧同族 WARN「整网格全零」——WARN 只出声"
             "不判红，本条才是机器红点；变异 ① 的红点之一）"}},
        {"rtgi-grid-weak-hits", JudgmentFamily::Foundation,
            "浅臂判据 3（命中率 > 0 且存在命中探针）：hits.bin（u32/射线，0 = miss，k+1 = 命中"
            "实例）非零计数 ≥ 1、至少一枚探针自身命中数 > 0，且**文件计数 == 日志回显 hitsHigh**"
            "（GPU 计数器与落盘字节是同一事实的两份声明，不符 = 写一半 / 命中了颜色表越界的实例"
            "——计数器只在 idx < instanceCount 时加，shader 里可查）。\n"
            "· 🔴 **不判命中率的上界或区间**：出厂默认盒只占 bistro 包围球 0.35%（§1.12.1 实测），"
            "该 AABB 下命中率**没有**合理区间可写，硬写 = 把当前状态当标准发合格证。\n"
            "· 🔴 本条红有两种可能：烘焙/装配坏了，或 AABB 落到了几何之外（债-168）；"
            "后者不是烘焙 bug，排查顺序 = 先核 AABB 再怀疑烘焙。\n"
            "· 抓：TLAS 没装 / 射线一条没中而系数仍非零（= 系数来源不是命中）。",
            {"docs/rtgi批2_场景TLAS.md §1.12.2 判据 3 + §1.12.1（0.19% 命中率不是 bug——本条的"
             "设计前提，判据必须与 AABB 无关）",
             "tools/imgqa/selftest_rtgi_grid.cpp::testRtgiGridWeak：合成 hits 三计数精确值 / "
             "全零 → total 0（反向用例）",
             "rgl/shaders/rtgi_probe_grid.comp.slang（k+1 编码与 InterlockedAdd 的相加条件 = "
             "「文件计数 ≠ 回显 ⟹ 红」的推导出处）"}},
        {"rtgi-grid-weak-direction", JudgmentFamily::Foundation,
            "浅臂判据 4（方向性）：高档 cells 的 ‖l=1‖/‖l=0‖ > 1e-3（l=1 = 系数 1..3；能量 = "
            "全探针 × rgb 的平方和）。🔴 **相对判据，不许定绝对阈值**——信号强度随场景/AABB 变，"
            "绝对阈值要么形同虚设要么假红。l=0 能量为 0 时比值**无定义**按红处理（「跳过」就是"
            "空集上的绿，本批点名的假绿形态）。\n"
            "· 抓：高阶被丢 / 全向同性化（例如误把 l=0 广播到九格——那形态 ‖l=1..8‖ 里 l=1 为 0）。"
            "浅臂不判数值正确性、不判 AABB 合理性；本条红先按判据 3 的排查顺序句走（先核 AABB "
            "再怀疑烘焙，债-168），读数不是「bistro 的 GI 验过了」。",
            {"docs/rtgi批2_场景TLAS.md §1.12.2 判据 4（「相对判据，不许定绝对阈值」原文）",
             "tools/imgqa/selftest_rtgi_grid.cpp::testRtgiGridWeak：只填 l=0 → ratio 0（「高阶被丢」"
             "形态的阳性锚点）/ 构造 c0=c1=1 → 闭式比值 1",
             "变异实跑（刀 5b 验收 ⑤-②：SH 截到只剩 l=0）：本条红——读数见本刀报告（主 agent 收账）"}},
        // 🔴 **原判据 5「通道区分度」已撤下（2026-10-28 刀 5b 交付时实测，设计错误）**。
        // 它要求「至少一枚探针 l=0 的 rgb 三通道不全同」，但浅臂唯一要跑的场景类型（glb）
        // **结构性没有 factor 色**：bistro 的 132 枚材质没有一枚写 `baseColorFactor`
        // （解析 glb 的 JSON chunk：出现 0 次，全走 glTF 隐式默认 [1,1,1,1]），而 132 枚全带
        // `baseColorTexture` ⟹ 决定 C 的发射色恒白 ⟹ 三通道逐位相同 ⟹ **永不为真**。
        // 判据本体有牙（proc 上 256/256 绿、变异「rgb 强制灰」恰红），错的是**适用范围**。
        //
        // 🔴 **撤下后必须记的账**：「颜色没吃命中实例」这个失效形态，在浅臂的场景类型上
        // **没有任何判据覆盖**——强臂的 `rtgi-grid-sensitivity` 只吃 proc 预设，glb 上设计性
        // 不可用。这件事已开 **债-169**（glb 的 GI 发射色恒白 = 出厂场景间接光无色，
        // 且既没声明也没判据）。**别把浅臂四条读成「浅臂管颜色」，它管不了。**
        // 全文 → docs/rtgi批2_场景TLAS.md §1.12.2。
    };
    return kPart;
}

const std::vector<JudgmentInfo>& rtgiGridJudgments()
{
    // 拆成三族的触发点：一张 13 条的表在单个函数里到 127 代码行（工具侧单函数上限 120）。
    // 🔴 缝 = **判据回答的问题**（正半「对不对」/ 反半「有没有牙」/ 对照臂「测没测到东西」/
    // 浅臂「出厂场景上烘焙到底跑没跑」），不是「哪里有空位」——各族的失效形态与排查路径本来
    // 就不同，读判据时也是分着读的。拼接顺序 = cmdRtgiGrid 里的求值顺序（正半 → 反半 →
    // 对照臂；浅臂四条只在 --weak 会话求值，注册顺序跟在对照臂后 = 台账阅读顺序）。
    static const std::vector<JudgmentInfo> kAll = [] {
        std::vector<JudgmentInfo> v;
        for (const auto* part : {&rtgiGridClosedFormJudgments(), &rtgiGridInjectJudgments(),
                &rtgiGridArmJudgments(), &rtgiGridWeakJudgments()})
            v.insert(v.end(), part->begin(), part->end());
        return v;
    }();
    return kAll;
}

}  // namespace RGL::imgqa
