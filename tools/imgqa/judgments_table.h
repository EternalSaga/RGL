#ifndef RGL_IMGQA_JUDGMENTS_TABLE_H
#define RGL_IMGQA_JUDGMENTS_TABLE_H
// 判据契约表（按族分组）—— registeredJudgments() 的组成部分。
//
// 族 = **成立条件的分组**（枚举与理由 → imgqa.h 的 JudgmentFamily）。为什么按族拆：43 条
// 判据曾是一条扁平清单，而两族时域判据的比值口径不同（静止族要求平均视点恒定，运动族的
// 视点真的在动），扁平清单把这件事藏进了 564 行散文里。
//
// 为什么是「两个 .cpp + 本头」而不是一个文件：表体合计 558 代码行 ⟹ 单文件撞 tools/ 侧
// 「单文件 < 500 代码行」；而最大的两族（TemporalStatic 198 / TemporalMotion 269）单函数
// 撞「单函数 < 120 代码行」。于是族内再按语义段切函数（每段 < 120）。
// **拼接顺序只有一处** = judgments_table.cpp 的 registeredJudgments()，= 拆分前的 43 条现序。

#include "imgqa.h"

namespace RGL::imgqa {

/// 地基族（8 条）：可见集 / 逐面闭式解 / 开关影响域 / 恒等式 / 确定性 / 探针 / 影场不变量。
[[nodiscard]] const std::vector<JudgmentInfo>& foundationJudgments();

/// 静止机位族 · 锚点与恒等式（6 条）：闪烁锚 / 抗锯齿存在性 / 抑制比 sqrt(N) / 游动锚 /
/// 零抖动恒等式 / 拟合器锚。
[[nodiscard]] const std::vector<JudgmentInfo>& temporalStaticAnchorJudgments();

/// 静止机位族 · 抖动传递与基空间（7 条）：抖动传递 / 游动像素 / 基空间 / 相位标定（两条）/
/// 判别力 / 抗锯齿覆盖率保真。
[[nodiscard]] const std::vector<JudgmentInfo>& temporalStaticJitterSpaceJudgments();

/// 运动族 · 残余（6 条）：相位折叠 / 锚点 / 抖动关断 / 幅度 / 单调 / 收敛。
[[nodiscard]] const std::vector<JudgmentInfo>& temporalResidualJudgments();

/// 运动族 · 鬼影尾长与长短窗（4 条）：窗抑制保真 / 运动激励 / 对齐 / 消融。
[[nodiscard]] const std::vector<JudgmentInfo>& temporalTailBoostJudgments();

/// 运动族 · 尾长仪器护栏（4 条）：尾零锚 / 尾事件 / 盒载荷 / 尾单调。
/// 四条全绿只说明「尺子有
/// 力气」，**不**构成画质结论（每条正文末尾各写着这句）。
/// 📄 正文在 `judgments_table_tail.cpp`（`temporal-tail-*` 三段同处一文件）。
[[nodiscard]] const std::vector<JudgmentInfo>& temporalTailGuardJudgments();

/// 运动族 · **机位运动**稳态份额（批 13.14a，4 条）：φ 符号标定 / α 非劣性 / 静止塌缩 /
/// gate 断点。与上面两族的差别 = 成立条件不同（spin 下臂 11 的 `gate` 恒 1.0，进不了斜坡区）。
/// 📄 正文在 `judgments_table_tail.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& temporalTailCameraJudgments();

/// 运动族 · **平移阶跃**残影衰减（批 13.15，5 条）：零锚 / 历史存活 / 闭式锚 / 裁剪兑住没有 /
/// 臂 13 修法验收。与上面那条的差别 = **激励带视差**（`frame_yaw` 是原地纯旋转 ⟹ 无去遮挡 ⟹
/// 量不到鬼影），本族是本项目第一条真正量「让开的内容回不来」的判据。
/// 📄 正文在 `judgments_table_tail.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& temporalTailStepJudgments();

/// 运动族 · feedback 与闭式回扣（5 条）：参数活性 / 零态 / 回扣 / 闪烁闭式 / 单应解释。
[[nodiscard]] const std::vector<JudgmentInfo>& temporalFeedbackClosureJudgments();

/// 附件族（3 条）：IZB 消费域 / AO 噪点两条。
[[nodiscard]] const std::vector<JudgmentInfo>& attachmentJudgments();

/// 地基族 · **CSM PCF 核宽单位护栏**（`shadow-kernel-scale`，3 条）：CSM 必须有影 / CSM 的
/// 半影宽度对间隙必须平 / 靶必须分得出 PCSS 的接触硬化（阳性锚点）。族仍是 Foundation
/// （不涉时域比值口径），缝按**仪器**切。📄 正文在 `judgments_table_shadow.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& shadowKernelScaleJudgments();

/// 地基族 · **掠射平坦面自阴影痤疮密度**（`shadow-grain`，2 条）：出厂态密度 ≤ 闭式单缘
/// 刻度 + 裕量 / slope_bias=0 接线阳性锚点（它红时前一条的绿不作数）。族仍是 Foundation
/// （单帧开关对拍），缝按**仪器**切。📄 正文在 `judgments_table_grain.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& shadowGrainJudgments();

/// 地基族 · **MASK 材质的阴影 alpha 镂空**（`shadow-cutout`，3 条）：两张共贴图、只差
/// alphaMode 的卡片在地面落区上的覆盖度之比 ≈ alphaCoverage（主判据）/ OPAQUE 阳性锚点 /
/// 落区外无游离影 + 区域内确有影。族仍是 Foundation（单帧开关对拍），缝按**仪器**切。
/// 📄 正文在 `judgments_table_cutout.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& shadowCutoutJudgments();

/// 地基族 · **透明段消费 RTGI 探针网格**（`transparent-gi`，债-181，3 条）：红度比
/// `redness(pane_blend)/redness(ref_blend) ≥ 0.75`（主判据，0.75 = 吃 GI 的 1.0 与旧形态
/// 1−alpha = 0.5 的中点）/ 两条 ref 都比 neutral 红 ≥ 0.05（阳性锚点）/ 同材质 OPAQUE
/// 板的比值也 ≥ 0.75（同画面对照）。族仍是 Foundation（单帧、无时域比值口径），缝按仪器切。
/// 📄 正文在 `judgments_table_transparent_gi.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& transparentGiJudgments();

/// 地基族 · **相邻级联对阴影的分歧**（`shadow-cascade-seam`，3 条）：LOD 归因的缝台阶增量
/// ≤ 纹素下界的一倍裕量 / 两 force 臂不得逐位相同（阳性锚点，它红时主判据的绿不作数）/
/// D 扫描单调不减且高段饱和。族仍是 Foundation（同机位同帧的纯空间差分），缝按**仪器**切。
/// 📄 正文在 `judgments_table_seam.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& shadowCascadeSeamJudgments();

/// 地基族 · **阴影遮挡体存活率（绝对量）**（`shadow-caster-survival`，2 条）：出厂档小块/近场
/// 接触存活率两条下限（🔴 阈值未定 TODO(债-139)：运行期只出 INFO 不判）/ 本影面积存活率随 D
/// 单调不增（形状判据）。与 shadow-cascade-seam 正交：那条量级间**差分**、本台量相对全量的
/// **绝对量**（对「四级一起变差」结构失明的补位）。族仍是 Foundation，缝按**仪器**切。
/// 📄 正文在 `judgments_table_survival.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& shadowCasterSurvivalJudgments();

/// 地基族 · **影边世界位置绝对尺**（`shadow-edge-*`，3 条）：出厂档 D=5 每板绝对误差（🔴 界
/// 未定：只报数不判）/ 相邻级缝宽（N 未定：只报数）/ 每板 |误差| 随 D 单调不减（容差从
/// 纹素量化推）。与两台参照渲染仪器正交：本台真值 = 闭式算术（对共模错误免疫）。族仍是
/// Foundation，缝按**仪器**切。📄 正文在 `judgments_table_edge.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& shadowEdgeRulerJudgments();

/// `shadow-edge-rebase` 段（相对坐标批 5 第 2 刀：四格对拍的三条判决线），正文与
/// `shadow-edge-ruler` 段同住 `judgments_table_edge.cpp`（缝按命令切，见该文件段注释）。
[[nodiscard]] const std::vector<JudgmentInfo>& shadowEdgeRebaseJudgments();

/// 地基族 · **材质场世界不变性 · 二值半段**（`material-swim`，债-152，4 条）：门开两机位的材质场翻转率
/// 与滑移（主判据，修前红）/ 同机位两跑恰 0（阴性对照）/ 门关地板（堵「算子恒红」）/
/// 注入已知世界偏移必须报出该偏移（区分力守卫，堵「算子恒绿」，修前也红）。与 `swim` 的
/// 关系 = 同一个世界不变性形状从影场推广到材质场，共用 `ground_field_metric` 那一份对拍口径。
/// 🔴 债-154 起这**四条降为辅助**（判据形状与阈值一字未动）：它们只守「滑到跨阈值」那一格，
/// 对「场动了但没跨阈值」结构性失明——补位的是下面那半段。
/// 族仍是 Foundation（静态单帧、无时域比值口径），缝按**仪器**切。📄 正文在
/// `judgments_table_material.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& materialSwimJudgments();

/// 地基族 · **材质场世界不变性 · 连续量半段**（`material-swim`，债-154，4 条）：门关地板 /
/// 门开不坏（🔴 主判据）/ 同机位两跑连续量恰 0 / 🔴 亚阈值可见性（旧判据读绿 + 新判据读红）。
/// 与上一条同属一台仪器，缝在**统计量**上（二值翻转率 vs 连续量 mean/p99）——两半的界来自
/// 不同的实测（33/28270 格 vs 0.272 ‰ 地板），挤在一个函数里会把两种容差推导混成一段散文。
/// 📄 正文在 `judgments_table_material_cont.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& materialSwimContinuousJudgments();

/// 地基族 · **零起伏平地上影场的世界不变性**（`shadow-swim-flat`，债-139 结案批，5 条）：
/// 无地板残差（Q1）/ 阴性对照 / 不坏 / 变好 🔴（Q2）/ 区分力守卫。与 material-swim 的差别不是
/// 「换了个场」而是**换了口径**：像素域 double 搬运 + 影缘侵蚀带——5 cm 世界格 + 格内多数票对
/// 毫米级刀锋影场结构性不可见（实测同一份数据 0.036 % vs 0.256 %，差 7 倍）。
/// 📄 正文在 `judgments_table_swim_flat.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& swimFlatJudgments();

/// 判据契约表 · **垂直接收面**级联接缝干预段（`shadow-swim-wall`，债-139 竖直面对照批，6 条）。
/// 📄 正文在 `judgments_table_swim_wall.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& swimWallJudgments();

/// 地基族 · `shadow-swim-flat` **远工作点段**（2 条：J-F4 变好 / J-F5 区分力守卫）。
/// 缝 = 工作点（出厂 vs 大坐标），不是行数——债-159 换远工作点只动这一段。
[[nodiscard]] const std::vector<JudgmentInfo>& swimFlatFarJudgments();

/// 地基族 · **湿面/SSR 结构差分**（`diffstruct`，2 条）：变暗阳性锚点（减法在不在）/ 域外变暗
/// 恰 0（减法有没有漏出湿区）。族仍是 Foundation（两张静态图，不涉时域比值口径），缝按**仪器**切。
/// 📄 正文在 `judgments_table_ssr.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& ssrDiffStructJudgments();

/// 地基族 · **RTGI 逐像素闭式对拍**（`rtgi-hits`，10 条，RTGI 批 2 刀 4b-1）：正半三条
/// （solid/sphere/miss）+ 非平凡性 + 反半四条（注入必须红且红在那一格）+ 弱模式两条。
/// 容差两条线**不共享常数**（盒 = float32 舍入；球 = 逐像素推导的弦高界）——混用即做坏，
/// 机器判据 = `rtgi-hits-inject-sphere`。族仍是 Foundation（启动期单帧命中事实，不涉时域），
/// 缝按**仪器**切。📄 正文在 `judgments_table_rtgi.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& rtgiHitsJudgments();

/// `rtgi-grid` 段（RTGI 批 2 刀 5，14 条：正半六条 + 非平凡性 + 反半四条 + 敏感性 + 门关）。
/// 正文住 `judgments_table_rtgi_grid.cpp`；拼接顺序只在 `judgments_table.cpp` 一处。
[[nodiscard]] const std::vector<JudgmentInfo>& rtgiGridJudgments();

/// 地基族 · **差异形态判据**（`diffblock`，1 条）：U(r) 恰 0 = 「差异处处够薄，没有整块」
/// （docs/mdi_plan.md §11.2，簇化轴 ★1-a1ii 的 A3/A4 形态闸门）。族仍是 Foundation，缝按
/// **仪器**切。📄 正文在 `judgments_table_block.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& mdiDiffBlockJudgments();

/// 地基族 · **透明合成次序**（`blend-sort`，4 条）：背景区钉显示链尾段 / 两个 α 各钉一次
/// 非预乘 over / 重叠区钉「按 distanceSq 降序逐层合成」（债-132 结案的那条正主）。族仍是
/// Foundation（与机位运动无关、预测 = 闭式解、比较算子 = 逐位相同），缝按**仪器**切。
/// 📄 正文在 `judgments_table_blend.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& blendSortJudgments();

/// 地基族 · **透明段像素贡献**（`blend-lit`，6 条，债-134 的先决）：引擎回显条数 / 反向臂
/// 条数恰 0 / footprint 内确有不同 / footprint 外逐位相同 / `[error]` 计数为 0。
/// 与上一条的分工 = 那边证「画对了」（有闭式），这边证「**有**贡献」（无闭式，刻意）。
/// 族仍是 Foundation（不涉时域比值口径），缝按**仪器**切。📄 正文在 `judgments_table_blend_lit.cpp`。
/// ⚠ 同一台仪器拆成两个函数 = 单函数代码行上限（120）装不下六条完整容差理由，
///   切缝在「条数对」与「像素+过程」之间；两条必须**按序**一起 append（现序 = 条数在前）。
[[nodiscard]] const std::vector<JudgmentInfo>& blendLitDrawCountJudgments();
[[nodiscard]] const std::vector<JudgmentInfo>& blendLitPixelJudgments();

/// 地基族 · **同帧原始回读**（`readback`，4 条）：容器契约 / 工具侧独立投影逐像素对拍
/// （主判据）/ AO 阳性锚点 / 两次请求逐字节相同。族仍是 Foundation（单进程、无时域比值
/// 口径；J4 比的是两次静态请求），缝按**仪器**切。📄 正文在
/// `judgments_table_readback.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& readbackJudgments();

/// 地基族 · **逐像素 SSAO AO vs GT 天空可见度**（`ao-gt`，2 条，report-only）：输入契约 /
/// 阳性锚点。**没有画质阈值**——分布本身是交付；J2 只钉"仪器量到了东西"，不构成画质结论。
/// 📄 正文在 `judgments_table_ao_gt.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& aoGtJudgments();

/// 地基族 · **逐像素辐照度域 L1**（`gi-gt`，2 条，report-only）：输入契约 / 阳性锚点。
/// **没有画质阈值**——relRms / globalRms / 分位数 / 阳性对照 / 天空份额是交付；J2 只钉
/// "仪器量到了东西"，不构成画质结论（债-175 的验收百分比仍待 owner 拍板）。
/// 📄 正文在 `judgments_table_gi_gt.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& giGtJudgments();

/// 地基族 · **同探针两档臂**（`gi-gt` 的 probe 段，4 条，report-only）：体探针档两条
/// （`gi-gt-probe-*`：bistro 体网格点上的纯 SH9 截断）+ 表面探针档两条（`gi-gt-surface-probe-*`：
/// 几何表面点上的纯 SH9 截断，阶段 3 判据）。📄 正文在 `judgments_table_gi_gt_probe.cpp`
/// （从 `giGtJudgments()` 拆出的缝 = 量的对象：逐像素/逐场配对 vs 同探针×同法向配对）。
[[nodiscard]] const std::vector<JudgmentInfo>& giGtProbeJudgments();

/// 地基族 · **2AFC 盲选仪出题端**（`gi-ab`，2 条，债-175 的验收步）：交付物自洽（键与图同源 +
/// 画布几何 + 平衡随机化）/ 两臂阳性锚点（机位真的动了 + 跨进程逐位可复现）。
/// 🔴 两条判的都是「题出得可信吗」，**画质那一票由人投**；`gi-ab-score` 只把票算成命中率
/// + 置信区间，不给通过/不通过。📄 正文在 `judgments_table_gi_ab.cpp`。
[[nodiscard]] const std::vector<JudgmentInfo>& giAbJudgments();

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_JUDGMENTS_TABLE_H
