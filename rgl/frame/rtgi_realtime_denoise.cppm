module;
// GMF 归属判据（逐字照 `:impl`）：本分区要 `fmt::format` 拼可归因的装配失败消息，
// 接口 unit 侧一个 fmt 都不碰。
#include <fmt/format.h>
module rtgi_realtime:denoise;

/**
 * 实时 RTGI 链**去噪尾两条节点体**（`RtgiAtrous` ×3 实例 + `RtgiUpsample`）的实现分区。
 * 2026-11-10 第三刀自 `rtgi_realtime:impl` 拆出。
 *
 * ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
 *
 * 三条边界叠在这里，任一条单独都够：
 *  ① **数据流方向 / 生命周期阶段**：留在 `:impl` 的是**生产段**四类（trace / skynee /
 *     temporal / history_fix），它们的产物是 `rtgi_fixed` / `rtgi_fixed2`；本分区是**去噪尾**
 *     两类，消费那两个附件、产出 `rtgi_diffuse_full` 给 light/transparent。方向相反，
 *     中间隔着一条**已经定稿的契约**（「m1 是 L、m2 是它的二阶矩」）。
 *  ② **失效形态不同轴**：生产段的错是「采样/方差/先验/NEE/历史判据错」（GI 能量偏、噪、
 *     去遮挡处糊）；本分区的错是「核半径 / 半→全坐标映射 / **输入图选错**」（边缘糊、GI 平移
 *     半像素、描述符指 A 而图边指 B）。两类没有一条重合。
 *  ③ **本刀改的正是这条边界**：第三刀把 à-trous 的 `g_m2` 从 `rtgi_fixed2` 换成 temporal 的
 *     `rtgi_nrd_accum2`，即"去噪尾读生产段哪张图"这件事第二次被改（第一次是第二刀的 m1）。
 *     而生产段四类一个字没动。
 * ⚠ 触发拆分的实测读数：`rtgi_realtime_impl.cppm` 拆前 **484/500** 代码行（本刀加 m2 选槽
 *     与两个 helper 之前是 457），再混住即超线。上限不是要绕的，是要找缝的（先例 =
 *     `:decorate_rtgi` / `:decorate_rtgi_nrd` 那两次按"链段"拆，与本分区是同一条边界在
 *     图侧与节点体侧的各一半）。
 *
 * ## 为什么是**实现分区**（`module`）而不是接口分区
 *
 * 逐字照 `rtgi_realtime:impl`：六个类的**声明**全住主接口 `rtgi_realtime.cppm`（外部消费者 =
 * `main:gi`），本分区只带它们的**定义**；`refuseRtgiRealtime` 从 `:detail` 拿（两个兄弟分区
 * 共用，先例 = `render_graph:decorate_helpers`）。公开面一个名字都没多。
 *
 * 🔴 **拆区那一步是纯搬移**：本文件 511..778 行逐字搬自 `:impl`，函数体、注释、判据一字未改
 *   （非注释行多重集差 0，证明见第三刀的任务报告）。⚠ 那句"一字未改"只描述**拆区那一步**，
 *   不是描述本文件的现状——第四刀在下面动过（见下）。
 *
 * ## 第四刀（2026-11-10，只改格式，本分区跟着简化）
 *
 * `rtgi_nrd_accum2` / `rtgi_nrd_hist2` 从 rgba16f 改回 `kRtgiMomentFormat`（rgba32_sfloat，
 * 与源 `rtgi_fixed2` 同精度；fp16 上限 65504 装不下天空 L~400 的 L²≈1.6e5）。本分区的连带
 * 变化是**减法**：à-trous 的 `g_m2` 两档（门关 `rtgi_fixed2` / 门开 `rtgi_nrd_accum2`）从此
 * **同格式** ⟹ `ensureAtrousInputSlots` 的 `m2IsMomentFormat` 分叉参数删除、三枚输入收成
 * 「signal 档两枚按名走 `ensureRtgiAtrousSlot` + moment 档一枚走 `ensureRtgiNrdMomentSlot`」。
 * 「两档只差名字」这件事从此由格式常量相同**保证**，不再靠注释——**判据少了一个自由度**。
 */
import rtgi_realtime;
import :detail;   // refuseRtgiRealtime（与 :impl 共用，2026-11-10 拆区）
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;
import render_graph;  // kRtgi* / kRtgiNrd* + resolvedRtExtent + kRtgiAtrousStages
                     // + ensureRtgiAtrousSlot / ensureRtgiFixedSlot / ensureRtgiNrdMomentSlot
                     // + ensureRtgiDiffuseFullSlot
import scene_data;
import shader;
import compute_registry;
import compute_push_types_generated;  // RtgiAtrousPush / RtgiUpsamplePush（反射生成物）

namespace RGL {

// ── rtgi_atrous0/1/2 的节点体（去噪第一刀）──────────────────────────────────────────

namespace {

/**
 * à-trous 第 `round` 轮的**四枚输入读哪四张图**（纯决定，不发 Vulkan 调用）。
 *
 * ## 为什么这是一条缝（抽函数的判据 = 职责，不是"构造函数太长了"）
 *
 * 构造函数的工作是「烘 shader object + 填 push + 发 dispatch」；而「这一轮到底读哪几张图」是
 * **另一个问题**，它有自己的一条不变式与一种独立的失效形态：
 *  ① 不变式 = 前三枚**同进同退**（门开就三枚一起换到 nrd 尾的图上，门关就三枚一起留在旧图上），
 *     第四枚 `len` 只在门开**存在**（门关 = 空串，见下面那条）。第三刀之前这条不变式是**断的**
 *     （m1 换、m2 不换），症状不是崩溃而是白墙逐像素 p99
 *     0.789→1.598——à-trous 算 `var = max(0, m2 − m1²)`，两条矩来自不同口径。摊在构造函数里
 *     的三个分元算子**表达不了**"必须一起"，收成一个函数的三个返回值才表达得了。
 *  ② 失效形态 = 绑错图。不响亮：描述符指 A 而图边指 B，画面照动、compile 照过、VVL 照静默。
 *     （第四刀起"绑错规格档"这一类**结构性消失**了，见下面 m2 那一条。）
 *
 * ## 四枚各自的口径
 *
 *  - `m1`：门关 = `rtgi_fixed`（生产段一阶矩，rgba16f）；门开 = `rtgi_nrd_accum`（temporal 的
 *    一阶矩输出）。⚠ 不是 pack 的 radiance——空间滤波要吃**已经过时域复用**的那一份（与
 *    `restir_spatial` 读 temporal 输出而非 init 输出同一条判据方向）。
 *  - `m2`：门关 = `rtgi_fixed2`；门开 = `rtgi_nrd_accum2`（temporal 的二阶矩输出，第三刀起）。
 *    为什么必须与 m1 一起换：à-trous 算 `var = max(0, m2 − m1²)`，两条矩来自不同口径就是第三刀
 *    要修的病（门开白墙逐像素 p99 0.789→1.598）。
 *    🔴 **两档同格式**（都是 `kRtgiMomentFormat` = rgba32_sfloat）：本图存的是 **L²+var**，
 *    天空 L~400 时 L² ≈ 1.6e5 超过 fp16 上限 65504，所以 accum2 必须与它的源 fixed2 同档
 *    （第四刀，理由全文见 `kRtgiNrdAccum2Name` 声明处）。这条同格式的**推论**是：领槽只需一个
 *    `ensureRtgiNrdMomentSlot` 按名参数化，第三刀那个 `m2IsMomentFormat` 分叉参数整个删除
 *    ——**"两档只差名字"这件事由格式常量相同保证，而不是由注释保证**。
 *  - `prev`：round 1/2 恒是上一轮输出（接线表给的）。round 0 门关 = `rtgi_fixed`、门开 =
 *    `rtgi_nrd_accum`（**与 m1 同图**）：shader 用 m1 算中心亮度 `lumaC`、用 prev 取中心/邻居
 *    颜色 `cQ`，中心 tap 的亮度项是 `exp(-(luma(cQ)-lumaC)²/2σ²)`；只换 m1 不换 prev 会让中心
 *    tap 被一个本不该存在的亮度差压掉 ⟹ 整图变暗（实测 p50 58.5→33.4）。
 *  - `len`（2026-11-16 本刀新增）：σ_l 的逐像素历史长度 `A`，**唯一取值入口 =
 *    `render_graph.cppm::rtgiAtrousLenName`**（门关返回空串）。它不在"三枚同进同退"那条不变式
 *    里——它**是**那条不变式的第四个成员：门开读 temporal 的第三条输出，门关连那张图都没有
 *    （`:decorate_rtgi_nrd` 整段不落地）⟹ 节点体只能把描述符**别名**到本轮 `g_m1`（理由与
 *    自证见 `ensureAtrousInputSlots` 里那条 🔴）。
 */
struct AtrousInputNames {
	std::string_view m1;
	std::string_view m2;
	std::string_view prev;
	std::string_view len;   ///< `g_len`（σ_l 的逐像素历史长度）；**空 = 本档不吃这张图**（门关）
};

/** 上面三条口径的**唯一实现点**（纯映射、可 constexpr；门关三枚全指旧尾，门开全指 nrd 尾）。
 *  🔴 P2a 第 2 步多出来的末位 `specPath`（门 `rtgi.nrd_split_tail`）**只在门开时被读**：门关档
 *  根本没有 specular 那一路，第一道 `if (!nrdShape)` 就把它挡住了 ⟹ 出厂/legacy 三个字节不变。
 *  它把三枚名字换成 `render_graph.cppm::rtgiNrdSignalNames(true)` 那一族 `_spec` 图，其余口径
 *  **逐字同一条**：round 0 的 prev 哨兵换算、两枚矩同进同退、`len` 的存在性都不另开分叉。
 *  两路走同一个 SPV，这里任何"顺手给 spec 路加一条特殊判据"都会让两路的差里掺进滤波器之差，
 *  对撞就失去意义（§4 接线要点）。取值与图侧 `rtgiAtrousPassDesc(stage, depth, m1, m2, len)`
 *  那三条参数**同源**：装配层把同一个 bool 传两边，先例 = 下面 `rtgiAtrousLenName` 那条
 *  「一个事实、两个消费点」。 */
constexpr AtrousInputNames atrousInputNames(std::string_view stagePrevName, bool nrdShape,
	bool specPath) {
	if (!nrdShape)
		return {kRtgiFixedName, kRtgiFixed2Name, stagePrevName, {}};
	const auto names = rtgiNrdSignalNames(specPath);
	return {names.accum, names.accum2,
		stagePrevName == kRtgiFixedName ? names.accum : stagePrevName,
		names.len};
}

// 🔴 两条"len 读哪张"的决定点必须同值：`rtgiAtrousLenName`（图侧发不发边 + 节点体关不关别名，
//   有源树锚钉着它那句 `return kRtgiNrdLenName;`）与上面本函数吃的 `rtgiNrdSignalNames(false).len`。
//   两处**没有**谁调用谁，所以这条一致性只能靠编译期比：漂了的现场 = 图侧按 A 发边而描述符按 B
//   领槽（本仓那条"图边指 A 而描述符指 B"），而那两条锚各自都还是绿的。
static_assert(rtgiAtrousLenName(true) == rtgiNrdSignalNames(false).len
	&& rtgiAtrousLenName(false).empty(),
	"rtgiAtrousLenName 与 rtgiNrdSignalNames(false).len 不同值（门关那侧必须仍是空串）");

/**
 * 本轮输出的 `.a` 要不要**透传中心格 `g_m1.a`（= 本帧 viewZ）**而不是写常数 1.0 ——
 * `rtgi_atrous.comp.slang` 那枚 push 字段 `outAlphaViewZ` 的**唯一决定点**。
 *
 * ## 为什么这也是一条缝（抽函数的判据 = 职责，不是"构造函数又长了"）
 *
 * 「读哪三张图」与「输出的 `.a` 写什么」是**同一个跨文件事实的两半**：自研尾的递归历史
 * （`docs/denoiser_mechanism_spec.md` §2）把 à-trous **第 0 轮**的输出同时变成 ① 第 1 轮的输入
 * 与 ② 帧末 `rtgi_nrd_commit` 的源 = 下一帧 temporal 的 `g_history`。② 带出一条通道契约：
 * temporal 的 disocclusion 深度判据吃 `g_history[prevPx].a` = **上一帧那格的 viewZ**，
 * 所以那张图的 `.a` 不能还是常数 1.0（门开档第 0 轮的 `g_m1` 正是 accum，它的 `.a` 就是 viewZ，
 * 透传中心格 = 历史那一格的 viewZ 与换历史来源之前**同一个数**，那边一个字都不改）。
 *
 * 🔴 两侧都只准吃 `render_graph.cppm::kRtgiNrdRecursionRound` 那一枚常量（装饰器拿它挂 commit 的
 * 源边、这里拿它定 `.a` 的档）。各写一个字面量 `0` 的现场 = 将来加/换轮次时只改一半 ⟹ 进历史的
 * 那张图 `.a` 塌成 1.0 ⟹ `prevZ > 0` 全过而相对深度全不过 ⟹ **每帧都判"历史不可用"、递归静默
 * 失效**，而画面照动、compile 照过、VVL 照静默。判据 = `tests/test_restir_gi.cppm` 的
 * 「nrd 自研尾递归历史源树契约」②（把它换成写死的 `1u`、或把门写死 `true`，都红）。
 *
 * 🔴 两个条件**缺一不可**：
 *  · `nrdShape` 为假 = legacy 尾与出厂档 ⟹ 那条 commit 根本不在图里、`.a` 无人跨帧读 ⟹ 恒写 1.0，
 *    三轮的每个字节与本刀之前**逐位相同**（"legacy 尾与出厂档逐位不变"这条验收的实现处）；
 *  · `round == kRtgiNrdRecursionRound`：第 1/2 轮的输出不跨帧，保持 1.0——"顺手统一"只会让
 *    `.a` 的语义在链上多一处要证的东西，而收益为零。
 */
constexpr bool atrousOutCarriesViewZ(uint32_t round, bool nrdShape) {
	return nrdShape && round == static_cast<uint32_t>(kRtgiNrdRecursionRound);
}

/**
 * `rtgi_atrous.comp.slang` 那枚 push 字段 `copyOnly` 的**唯一决定点**（M3 缩核，2026-11-16）。
 *
 * 门开档（nrd 臂）前 `kRtgiNrdAtrousRounds` 轮真滤波，其后的轮退化成逐字节拷贝；
 * **legacy 尾与出厂档恒 false** ⟹ 那两档的三轮 à-trous 逐位不变（本刀不改它们一个字节）。
 *
 * 🔴 判据写成 `round >= 轮数` 而不是 `round == 2`（硬编码最后一轮的下标）：接线表若加一轮，
 *    硬编码只缩掉原来那三轮里的最后一条，新加的那轮会被当成"照旧滤波"——正是要避免的
 *    "改一处漏一处"。用轮数比较则新轮自动落在拷贝侧，且上限由 render_graph 那条
 *    static_assert 管着。
 * 🔴 `!nrdShape` 这一眼**必须排在最前**（短路的顺序也是判据）：这行就是"legacy 逐位不变"
 *    唯一的机器可验落点，`tests/test_restir_gi.cppm` 的 M3 锚按源文本钉它。
 */
constexpr bool atrousRoundIsCopyOnly(uint32_t round, bool nrdShape) {
	if (!nrdShape)
		return false;
	return round >= static_cast<uint32_t>(kRtgiNrdAtrousRounds);
}

/**
 * `rtgi_atrous.comp.slang` 那枚 push 字段 `lumaSigmaCalibrated` 的**唯一决定点**之一
 * （σ_l 的逐像素尺度档，2026-11-16；另一半 = `render_graph.cppm::rtgiAtrousLenName`）。
 *
 * ## 为什么"吃不吃 1/√A"也要抽成函数（判据 = 职责，不是"成员多一个"）
 *
 * 亮度边缘停止项是 `exp(-ΔL² / 2σ_l²)`，`σ_l = K·sqrt(var)·尺度`，`var = max(0, m2 − m1²)`。
 * 该乘的那个**尺度**不是调出来的：`sqrt(var)` 量的是单样本 σ_s，而喂进来的 `m1` 已过完 A 帧时域
 * 复用、残余只剩 `σ_s/√A` ⟹ 尺度就该是 `1/√A`，A 逐像素读 `rtgi_nrd_len.r`（推导全文在
 * `rtgi_atrous.comp.slang` 那枚常数处与 `docs/nrd_shape_plan.md` §6.1.0.18）。
 * 于是"吃不吃它"跟着的是**矩与历史长度的口径**，而这套口径正是上面 `atrousInputNames` 按
 * `nrdShape` 换掉的那几枚输入：门开读 `rtgi_nrd_accum/accum2/len`（同一条 temporal 的三个输出），
 * 门关读 `rtgi_fixed/fixed2`（另一条口径，且**没有**逐像素历史长度这张图）。判点因此**只有门
 * 这一个自变量**——写进 shader 就变成"两档共用一个判据"，拆成配置键就变成"每次跑图都可以商量的
 * 调参"，两者都不是这件事的形态。
 *
 * 🔴 **门必须排在最前**（`!nrdShape` 直接 return false）：这一行与 `rtgiAtrousLenName` 的空串
 *    合起来是"legacy 尾与出厂档尺度恒 1.0、且一次都不碰 `g_len`"唯一的机器可验落点，与
 *    `atrousRoundIsCopyOnly` 同一条纪律；三枚门关逐位锚在运行时守这件事，源树锚
 *    （`tests/test_restir_gi.cppm`）在改代码时守这件事。
 * 🔴 **不许在这里读配置**：尺度是**推**出来的（`1/√A`），不是扫出来的。开成旋钮 = 把"这把尺子
 *    准不准"重新变成可选档。上一批那个全局 0.25 已由本式取代并**删除**（留两份真相 = 同一个
 *    物理量两个数）。
 * ⚠ 轮次不是它的自变量：门开档真滤波的那 `kRtgiNrdAtrousRounds` 轮吃的是**同一个** var 口径与
 *    同一张 len 图，尺度要么整条尾一起吃，要么都不吃；按轮分档 = 尺度在轮次之间漂移（画面上只是
 *    "某一轮糊一点"，正是最难归因那一类）。
 */
constexpr bool atrousLumaSigmaCalibrated(bool nrdShape) {
	if (!nrdShape)
		return false;
	return true;
}

/**
 * `rtgi_atrous.comp.slang` 的两枚编译产物里选**哪一枚**（法向边缘停止的 σ 吃不吃中心格粗糙度；
 * 2026-11-19 噪点批引入，2026-11-20 B′ 从 push 位改成编译期变体）。
 *
 * ## 🔴 为什么是"选 SPV"而不是"填一位 push"（这一格是本刀的裁决点，写死理由）
 *
 * 第一版（2026-11-19）走的是一枚 push 位 `normalRoughAware`，实测**门不住**：门关 / legacy 两档
 * 虽然一次都不读那张粗糙度图，σ 却已从编译期常量变成运行时值 ⟹ `/(2σ²)` 从"乘折叠倒数"（一次
 * 舍入）变成真除法（两次舍入）⟹ 门关锚差 38 个像素、legacy 锚差 43 个（sRGB 字节域各 1 LSB，
 * 同一构建连跑逐位稳定）。根因的对账与逐枚 SPV 替换表 → `/tmp/opencode/noisefix/impl/README.md`
 * §4.2。**push 位挡不住 slang 的浮点重排**这件事本仓已实测两次：`light.frag` 的 `IZB_CONSUME`
 * （2026-10-02，105401 像素）与 `meshlet.mesh` 的 `MESHLET_DEBUG_OFFSET`。既定解法 = 同一份源
 * 出两枚 SPV（`rgl_shader_defined` 的 `-D`，或 `rgl_shader_specialize` 的泛型特化），逐位那一档
 * 选"新代码连出现在编译单元里都不存在"的那枚。
 *
 * ## 为什么自变量是 `splitTailArm` 而不是 `nrdShape`
 *
 * 本批要治的是**交付面**的噪点，而"门关臂逐位不动"与"legacy 臂逐位不动"是**两枚**截图锚
 * （`93be0118` / `7dc038e7`）。若这一位跟着 `nrdShape` 走，门关臂（`nrd_shape=true` +
 * `split_tail=false`）的三轮 à-trous 就会换核 ⟹ 那枚锚当场红，而它是本仓唯一能证明
 * "分通道那族改动没渗到对照臂"的东西。先例逐字 = 真 mvZ / 置信度加成也挂在 `splitTail` 上
 * （`RtgiNrdTemporalPush.splitTail` 那一节，P3）。
 * ⚠ **分叉的轴是臂，不是路**：同一臂内 diffuse / spec 两路仍共用同一枚 SPV（P2a 那条
 *   「两路不许有不同的 step、共一枚产物」的约束没动，`static_assert` 也不动）。
 *
 * 🔴 **`!splitTailArm` 短路必须排在最前**：这一行与下面两枚 `*SpvPath` 合起来是"门关/legacy
 *    两档的三轮 à-trous 用的是哪枚产物"唯一的机器可验落点（图边**不**按门分叉——附件在每一档
 *    都在；按门分叉的只有"用哪枚编译产物 + 烘不烘那条 mapping"）。
 *    判点 = `tests/test_restir_gi.cppm` 的 B′ 源树锚 + `tests/test_compute_bindings.cppm` 的
 *    B′ 产物锚；运行时判点 = 两枚逐位截图锚。
 * ⚠ 它与 `atrousLumaSigmaCalibrated` 是**两条不同**的门：那一位管 σ_l 吃不吃逐像素历史长度
 *    （`nrdShape` 档，门关也在跑三轮滤波所以它按 nrdShape 分），本位管法向 σ 吃不吃粗糙度
 *    （按交付臂分）。把两者并成一枚 = 要么门关被迫换核（锚红），要么交付臂少一条能单独商量的轴。
 */
constexpr bool atrousNormalRoughAware(bool splitTailArm) {
	if (!splitTailArm)
		return false;
	return true;
}

/**
 * `rtgi_atrous` 的 SPV 路径（= 上面那枚 bool 的**唯一**消费者，节点体里别再出现第三处路径字面量）。
 *
 * `RGL_NORMAL_ROUGH_OFF` 那枚 = 门关 / legacy 两档（逐位锚）用的编译产物：它的源文本（注释剥离后）
 * 与基线 `87e440c8` **逐字相同**，所以产物也**逐字节相同**（sha 对账 + 为什么做得到逐字 →
 * `rgl/shaders/rtgi_atrous_kernel.slang` 那段「编译期两态」与 `/tmp/opencode/noisefix/bprime/README.md`）。
 * ⚠ 文件名不是随手起的：`rgl_shader_defined` 的产物名 = `<主源>.<stage>_<DEFINE>.spv`，而
 *   `computeShaderKey` 按那条约定把 `_<DEFINE>` 切掉 ⟹ 两臂共用同一份按源文件反射的接口表
 *   （表是**交付态**反射出来的并集，含 `g_metalrough`(7)；OFF 臂不映射它 = 合法，少映射不响）。
 */
constexpr std::string_view atrousSpvPath(bool splitTailArm) {
	if (!atrousNormalRoughAware(splitTailArm))
		return "generated_shaders/rtgi_atrous.comp_RGL_NORMAL_ROUGH_OFF.spv";
	return "generated_shaders/rtgi_atrous.comp.spv";
}

/**
 * `rtgi_upsample.comp.slang` 的两枚编译产物里选**哪一枚**。自变量与上面那枚**同一个**
 * `splitTailArm`：两路都是"半分辨率链交给交付面"的一环，σ 的档一边是常量一边是运行时值
 * ⟹ 边缘停止强度在 à-trous 与上采样之间分叉，而交付读数里那部分差会被归因到"核"而不是"信号"
 * （与 `kRtgiAtrousStagesSpec` 钉"两路 step 必须相同"同一条理由）。
 * 🔴 短路在前、"为什么不是 push 位"的全文 → 上面 `atrousNormalRoughAware` 那条（同一条纪律，
 *    不重述）。⚠ 实测上本 pass 是那两枚锚里 **legacy 那一枚的唯一泄漏源**（只把它换回基线，
 *    legacy 锚就命中）——所以两枚路径**各**是一处决定点，缺一即漂。
 */
constexpr bool upsampleNormalRoughAware(bool splitTailArm) {
	if (!splitTailArm)
		return false;
	return true;
}

/** `rtgi_upsample` 的 SPV 路径（= 上面那枚 bool 的唯一消费者；理由逐字同 `atrousSpvPath`）。 */
constexpr std::string_view upsampleSpvPath(bool splitTailArm) {
	if (!upsampleNormalRoughAware(splitTailArm))
		return "generated_shaders/rtgi_upsample.comp_RGL_NORMAL_ROUGH_OFF.spv";
	return "generated_shaders/rtgi_upsample.comp.spv";
}

/**
 * 上面那三枚名字各自的 **SAMPLED_IMAGE 堆槽**（领槽，不做任何选择）。
 *
 * 🔴 与 `atrousInputNames` 拆成两个函数的判据 = **决定 vs 资源**：前者是纯映射（可 constexpr、
 * 可单测、不发调用），后者是三次 ensure + 三条失败出口。混在一起时这个函数认知复杂度 16 超线
 * ——那正是"两件事挤在一个函数里"的机器读数，不是要绕的门槛。
 *
 * 两档规格：`m1` / `prev` 恒为 signal 档（rgba16f 半分辨率），`m2` 恒为 moment 档
 * （rgba32f 半分辨率）——**两枚 ensure 各自按名参数化，门开门关走的是同一枚**，
 * 因为第四刀把 accum2 改回 rgba32f 之后 m2 的两档只差名字、不差规格（见 `atrousInputNames`
 * 的 m2 那一条）。这不是省事：格式失配在 `RenderTargetCache` 那一侧是**重建**而不是报错
 * （每帧 ping-pong + generation 每帧变），所以「m2 两档同规格」是被图侧附件表与
 * `tests/test_render_graph.cppm` 的格式断言两侧各自钉住的**事实**，不是本地约定。
 * @throw std::runtime_error 任一枚 ensure 失败（消息点名是哪一张图、哪一枚 binding）
 */
struct AtrousInputSlots {
	std::array<uint32_t, 4> sampled{};  ///< {g_m1, g_m2, g_prev, g_len}
};

/** 按 `atrousInputNames` 给的几张图领 SAMPLED_IMAGE 堆槽（不做任何选择，选择全在上面那个函数）。 */
AtrousInputSlots ensureAtrousInputSlots(RenderTargetCache& rtCache, vk::Extent2D renderExtent,
		const AtrousInputNames& names) {
	AtrousInputSlots out;
	// m1 与 prev 恒为 signal 档（rgba16f 半分辨率），按名走同一个 ensure。
	for (const auto [i, name] : {std::pair{0u, names.m1}, {2u, names.prev}}) {
		auto target = ensureRtgiAtrousSlot(rtCache, renderExtent, name);
		if (!target)
			refuseRtgiRealtime(fmt::format("{} RT 采样槽失败（à-trous 的 {}）：{}", name,
				i == 0u ? "g_m1" : "g_prev", target.error().describe()));
		out.sampled[i] = target->sampled;
	}
	// m2 恒为 moment 档：门关 `rtgi_fixed2` 与门开 `rtgi_nrd_accum2` 走**同一个**按名 ensure
	// （`ensureRtgiFixed2Slot` 本来就是 `ensureRtgiMomentSlot` 的具名薄壳，二者规格逐字同）。
	auto m2Target = ensureRtgiNrdMomentSlot(rtCache, renderExtent, names.m2);
	if (!m2Target)
		refuseRtgiRealtime(fmt::format("{} RT 采样槽失败（à-trous 的 g_m2）：{}", names.m2,
			m2Target.error().describe()));
	out.sampled[1] = m2Target->sampled;
	// g_len（σ_l 的逐像素历史长度，2026-11-16 本刀）。🔴 **门关不领新槽、别名本轮的 g_m1**：
	// SPV 无条件声明了 binding 6，mapping 就必须覆盖它（少一条 = 采样一枚从未写入的描述符，
	// VVL 当场红），而门关档那一枚 push 位恒 0 ⟹ shader 根本不会 `Load` 它，"指哪张"不影响
	// 一个字节。为什么别名到 g_m1 而不是随便挑一张：**同规格**（g_m1 与 `rtgi_nrd_len` 都是
	// signal 档 rgba16f 半分辨率，见 `:contracts` 的 `kRtgiNrdLenName` 声明处）⟹ 这枚描述符
	// 在类型、维度、尺寸上都自洽，"顺手挑一张"则会多一个失败自由度（选到 moment 档 =
	// 视图格式与 shader 的 float4 采样不符，而它只在门关档发生 ⟹ 出厂档当场红，白付一次启动）。
	// ⚠ 门关档 `rtgi_nrd_len` 这张附件**根本不存在**（`:decorate_rtgi_nrd` 整段不落地），
	//   所以"按名领槽"这条路在门关走不通——判点 = `rtgiAtrousLenName` 的空串（源树锚 ①）。
	if (names.len.empty())
		out.sampled[3] = out.sampled[0];
	else {
		auto lenTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, names.len);
		if (!lenTarget)
			refuseRtgiRealtime(fmt::format("{} RT 采样槽失败（à-trous 的 g_len）：{}", names.len,
				lenTarget.error().describe()));
		out.sampled[3] = lenTarget->sampled;
	}
	return out;
}

}  // namespace

RtgiAtrous::RtgiAtrous(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, uint32_t depthSlot, uint32_t normalSlot, uint32_t metalroughSlot,
	vk::Extent2D renderExtent, uint32_t round, bool enabled, bool nrdShape,
	std::shared_ptr<RtgiDenoiseLive> denoiseLive, bool specPath, bool splitTail) {
	// 🔴 **活值载体不许为空**（逐字同 `RtgiNrdTemporal` 那条）：本类每帧 `record()` 要解引用它填
	// push 的 `sigmaLumaK`，空指针的现场 = 第一帧录制期崩，离真错误（装配层没把 ctx 那份传下来）
	// 隔了一整段启动。判点放在门关早退**之前**：空载体与图门无关，门关档也不该带着它继续跑；
	// 而它只读一个指针、不发任何 Vulkan 调用 ⟹「门关 = 零设备调用」那条构造性保证不受影响。
	if (!denoiseLive)
		refuseRtgiRealtime("RtgiDenoiseLive 活值载体为空——装配层没把 registry.ctx() 里那一份传给"
			"à-trous 节点体（每帧要读它填 push，空指针 = 第一帧录制期解引用）");
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），与同模块另两个类逐字同一条
	// 构造性保证（出厂四枚截图锚的前提，不是"建了但旁路"）。
	if (!enabled)
		return;
	// 接线表 = `render_graph.cppm` 的 `kRtgiAtrousStages` / `kRtgiAtrousStagesSpec`（**唯一真相源**，
	// 装饰器 / 本节 / 装配层三处消费同一份；按档选表只在这里做一次，`rtgiAtrousStages(specPath)`）。
	// 越界 = 装配层与表不同步，硬失败并点名。
	if (round >= kRtgiAtrousStages.size())
		refuseRtgiRealtime(fmt::format(
			"à-trous round={} 越界（接线表只有 {} 轮，加轮次改 kRtgiAtrousStages + 词表 + 装配层的表循环即可）",
			round, kRtgiAtrousStages.size()));
	this->round = round;
	this->specPath = specPath;
	// 输出的 `.a` 写常数 1.0 还是透传 viewZ —— 构造期定一次（决定点与理由 = 上面那枚 constexpr）。
	// 与本类其余决定一样**不发任何 Vulkan 调用**，所以「门关 = 零设备调用」那条判据不受影响。
	outAlphaViewZ = atrousOutCarriesViewZ(round, nrdShape) ? 1u : 0u;
	// M3：本轮是滤波还是拷贝（同上，构造期定一次，不发任何 Vulkan 调用）。
	copyOnly = atrousRoundIsCopyOnly(round, nrdShape) ? 1u : 0u;
	// σ_l 的尺度档（同上，构造期定一次）：门关/出厂档恒 0 = 常数 1.0，只有 nrd 尾吃逐像素 1/√A。
	lumaSigmaCalibrated = atrousLumaSigmaCalibrated(nrdShape) ? 1u : 0u;
	// 法向门的 σ 吃不吃中心格粗糙度 = **选哪枚 SPV**（构造期定一次，不发任何 Vulkan 调用）。
	// 🔴 自变量是 `splitTail` 而**不是** `nrdShape`，而且它**不是**一枚 push 位：理由（运行时门
	// 实测挡不住浮点重排，两枚逐位锚各漂 38 / 43 个 1-LSB 像素）与判点全在
	// `atrousNormalRoughAware` / `atrousSpvPath` 那两条注释里。
	const bool roughAware = atrousNormalRoughAware(splitTail);
	// σ_l 的**亮度系数 K**（配置 `rtgi.denoise.sigma_luma`）：这里只**接住活值载体**（不拷值），
	// `record` 每帧现取。三轮 à-trous 共用同一个载体实例 ⟹ 热载换值当帧三轮同档。
	// 🔴 这里**没有**任何按 `nrdShape` 的分叉：两档共乘同一个 K（门开档只是再乘一个逐像素尺度），
	//    写成 `nrdShape ? … : 1.0f` 就是给同一个物理量开两份真相，也正是本刀要删掉的那种数。
	// ⚠ 四枚里只有本枚**门关也进交付图**（à-trous 门关三轮照跑）⟹ 它的默认值改动会动三枚门关锚。
	// 形参改名 `denoiseLive` 的同一条理由（`RtgiNrdTemporal` 那条注释记着实测读数）：与成员同名
	// ⟹ 本函数后面每次写 `denoise` 都吃**已移空的形参**，而不是成员。
	this->denoise = std::move(denoiseLive);
	fullExtent = renderExtent;
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	const RtgiAtrousStage& stage = rtgiAtrousStages(specPath)[round];
	this->step = stage.step;

	// ── 输入：一阶矩 / 二阶矩 / 上一轮 / 历史长度（四枚**一个决定**，见 `ensureAtrousInputSlots`）──
	// 🔴 绑错的形态是**内容**差一项：门开却读了 fixed ⟹ 整条 NRD 尾白跑，画面与门关逐位相同、
	//   没有任何一条断言会红。（⚠ 别说"格式不符会被 `checkSpec` 咬住"——`checkSpec` 只比
	//   **描述符项数**，格式失配在 RT 缓存那一侧是**重建**：每帧 ping-pong + generation 每帧变。
	//   第四刀把 m2 两档统一到 moment 档之后，本函数内部**只剩名字**这一个自由度，
	//   格式这个自由度已经不存在了，这正是那一改在节点体侧的连带收益。）
	// 与图侧 `rtgiAtrousPassDesc` 挂的那三条输入边**同源**（装配层把同一个 bool 传两边，
	//   不在这里读配置第二次）。
	// 三枚输入：先做**决定**（读哪三张图），再**领槽**。两个函数拆开的理由见各自注释。
	const auto names = atrousInputNames(stage.prevName, nrdShape, specPath);
	const auto inputs = ensureAtrousInputSlots(rtCache, renderExtent, names);
	const uint32_t m1Slot = inputs.sampled[0];
	const uint32_t m2Slot = inputs.sampled[1];
	const uint32_t prevSlot = inputs.sampled[2];
	const uint32_t lenSlot = inputs.sampled[3];   // 门关 = m1Slot 的别名（见 ensureAtrousInputSlots）

	// ── 输出：本轮中间图 / diffuse（storage 槽给 g_out，采样槽留给下一轮/消费者）──
	// ensure 走与执行器逐帧装配同规格的共享函数（rtgiStorageSpec 那一条纪律），storage 槽
	// 取不到 = 规格里没 storage 项 = 规格漂了（同 temporal 那条对照，不重述）。
	auto outTarget = ensureRtgiAtrousSlot(rtCache, renderExtent, stage.outName);
	if (!outTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", stage.outName,
			outTarget.error().describe()));
	const uint32_t outSlot = outTarget->storage;

	// ── shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 🔴 只映射**本臂那枚 SPV 真声明的**那些。`import scene` 只用了 octDecode（纯函数），sceneHeader
	//   等 ConstantBuffer 未被引用即被死代码消除 ⟹ 不给它们烘 mapping（逐字同另两个类的理由）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> baseBindings{
		{"g_m1", HeapSlot{m1Slot}},
		{"g_m2", HeapSlot{m2Slot}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_prev", HeapSlot{prevSlot}},
		{"g_out", HeapSlot{outSlot}},
		{"g_len", HeapSlot{lenSlot}},
	};
	auto bindings = baseBindings;
	// 中心格粗糙度（法向门 σ_eff = σ_n + r⁴）。🔴 **按臂**烘：只有交付态那枚 SPV 声明了 binding 7
	// （OFF 态的编译单元里连这条声明都没有，见 `rtgi_atrous_kernel.slang`「编译期两态」），
	// 所以门关 / legacy 两档**不烘**它。与 `g_len` 那条的区别在方向上：`g_len` 是"SPV 声明了、
	// 门关图里没有" ⟹ 必须别名一个槽；这里是"本臂 SPV 没声明" ⟹ 烘了才是给不存在的 binding
	// 烘 mapping（`resolveComputeBindings` 只咬"映射了表里没有的名字"，反向不响 ⟹ 少烘是安全的，
	// 而多烘的那一侧由产物锚 `spvDeclaredBindings` 钉住）。
	if (roughAware)
		bindings.push_back({"g_metalrough", HeapSlot{metalroughSlot}});
	shader.emplace(makeMappedCompute(device.getDevice(),
		std::string{atrousSpvPath(splitTail)}, bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: realtime atrous{} pass={} half-res {}x{} / workgroup 8x8 / step {}"
			"（m1 {} / m2 {} / prev {}{} → out {} storage slot {}；方差引导边缘停止；"
			"本 pass 自身不读历史，但门开档第 0 轮的**输出**跨帧：outAlphaViewZ={} ⟹ 0 = `.a` 写"
			"常数 1.0（legacy 尾/第 1/2 轮），1 = 透传 viewZ（该输出 = 帧末 rtgi_nrd_commit 的源 = "
			"下一帧 temporal 的颜色历史，递归历史见 docs/denoiser_mechanism_spec.md §2）；"
			"M3 缩核 copyOnly={}（1 = 本轮退化为逐字节拷贝；legacy 尾恒 0，门开档只保留前 {} 轮真滤波）；"
			"σ_l 尺度档 lumaSigmaCalibrated={}（0 = 尺度恒 1.0 且**不读** g_len，legacy 尾/出厂档；"
			"1 = 尺度 = 1/√max(A,1)，A = g_len.r = 本格历史帧数，nrd 尾）；"
			"粗糙度感知法向门 = **编译期变体** spv={}（OFF = 门关 / legacy 档吃的产物：σ 恒为编译期"
			"常数 kSigmaNormal、SPV 里没有 g_metalrough，与基线产物逐字节相同；交付臂 = 默认枚："
			"σ_eff = kSigmaNormal + r⁴，r = 中心格 gbuffer_metalrough.g。这一格不是 push 位："
			"运行时门挡不住浮点重排，理由 → atrousSpvPath 那条注释）；"
			"σ_l 亮度系数 K={}（配置 `rtgi.denoise.sigma_luma` 的**生效值**回声：这族里只有这一枚"
			"门关也进交付图，扫档时先核这一格，它与请求的档不一致 = 键没落到 push。⚠ 本行只打一次"
			"= 回声的是**起跑那一刻**的档；热载换档后的生效值看 `hot_reload: runtime.lua` 那一行）",
			round, stage.passName, halfExtent.width, halfExtent.height, stage.step,
			names.m1, names.m2, names.prev,
			names.len.empty() ? fmt::format(" / g_len 别名 g_m1（{}，门关不读）", names.m1)
			                  : fmt::format(" / len {}", names.len),
			stage.outName, outSlot, outAlphaViewZ, copyOnly,
			static_cast<uint32_t>(kRtgiNrdAtrousRounds), lumaSigmaCalibrated,
			atrousSpvPath(splitTail), denoise->value.sigmaLuma);
}

void RtgiAtrous::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的，理由逐字同另两个类（构造期缓存在 resize 后就是两个真相源）。
	halfExtent = sizeExtent;
	fullExtent = renderExtent;
	const RtgiAtrousPush push{
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		// step 来自接线表（单一真相源；三轮共用一份 SPV 的全部差别就是这个数 + 接哪两张图）。
		// 🔴 取**构造期存下来的那枚**，不在这里再按 round 查一次表：表按档有两张，而 `record`
		//    手上只有 `round`——在这里重查 = 把"选哪张表"的判点复制成第二处（可能选错表）。
		.step = step,
		// 输出的 `.a` 写什么（构造期已定，见 `outAlphaViewZ` 成员）：门开档第 0 轮透传 viewZ，
		// 因为那一轮的输出 = 下一帧 temporal 的颜色历史（递归，机制规格 §2）；其余恒 0 = 常数 1.0。
		.outAlphaViewZ = outAlphaViewZ,
		// M3：拷贝档（legacy 尾与门开档前 kRtgiNrdAtrousRounds 轮恒 0 = 正常滤波）。
		.copyOnly = copyOnly,
		// σ_l 的尺度档（legacy 尾与出厂档恒 0 = 尺度 1.0；门开档吃逐像素 1/√A）。
		.lumaSigmaCalibrated = lumaSigmaCalibrated,
		// 🔴 σ_l 的**亮度系数 K**：**每帧现取活值**后逐字抄进 push（`rtgi.denoise.sigma_luma`，
		//   2026-11-17 起两帧之间可被热载改掉），上面那枚位管的是
		//   **尺度**、这一格管的是**倍率**，两格不同义（把它们填反 = 把"吃不吃 len 图"当"σ_l 大小"
		//   用，画面照动）。出厂 1.0 ⟹ shader 里 `1.0 * x` 逐位 = `x` ⟹ 三枚门关锚不动（硬验收）。
		.sigmaLumaK = denoise->value.sigmaLuma,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

// ── rtgi_upsample 的节点体（全分辨率联合双边上采样，§6 刀 7）────────────────────────

RtgiUpsample::RtgiUpsample(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, uint32_t depthSlot, uint32_t normalSlot, uint32_t metalroughSlot,
	vk::Extent2D renderExtent, bool enabled, bool nrdShape, bool splitTail) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志），与同模块另三个类逐字同一条
	// 构造性保证（出厂四枚截图锚的前提，不是"建了但旁路"）。
	if (!enabled)
		return;
	// 法向门的 σ 吃不吃中心格粗糙度 = **选哪枚 SPV**（构造期定一次，不发任何 Vulkan 调用 ⟹
	//「门关 = 零设备调用」那条构造性保证不受影响）。🔴 自变量与三轮 à-trous 那枚**同一个**
	// splitTailArm（决定点与"为什么不是 push 位"的理由 → 上面 `atrousNormalRoughAware` /
	// `upsampleSpvPath` 那几条注释：两路不同源 = 边缘停止强度在两轮之间分叉，交付读数里掺进
	// "两种核"；而本 pass 实测是 legacy 那枚逐位锚的唯一泄漏源）。
	const bool roughAware = upsampleNormalRoughAware(splitTail);
	fullExtent = renderExtent;
	// 输入图的实际尺寸 = 与执行器逐帧装配同一个函数（resolvedRtExtent），不在这里写第二遍 floor。
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);

	// ── 输入：半分辨率 `rtgi_diffuse`（第 3 轮 à-trous 输出）──
	// 🔴 读哪张 = 构造参数 `nrdShape` 单点决定（开 = unpack 刚抄出来的 `rtgi_nrd_diffuse`），
	// 与图侧 `appendRtgiDenoiseTail` 给本 pass 挂的那条输入边**同源**（理由逐字同 `RtgiAtrous`
	// 那条：图边与描述符是两条独立的路，各写一份迟早漂）。
	const auto diffuseSlot = nrdShape
		? ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiNrdDiffuseName)
		: ensureRtgiDiffuseSlot(rtCache, renderExtent);
	if (!diffuseSlot)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}",
			nrdShape ? kRtgiNrdDiffuseName : kRtgiDiffuseName,
			diffuseSlot.error().describe()));

	// ── 输出：全分辨率 `rtgi_diffuse_full`（采样槽留给消费者，storage 槽给 g_out）──
	auto outTarget = ensureRtgiDiffuseFullSlot(rtCache, renderExtent, /*enabled=*/true);
	if (!outTarget)
		refuseRtgiRealtime(fmt::format("{} RT 创建失败：{}", kRtgiDiffuseFullName,
			outTarget.error().describe()));
	const uint32_t outSlot = outTarget->storage;

	// ── shader object：binding **变量名** → 堆槽（号查构建期接口表，不手抄）──
	// 🔴 只映射**本臂那枚 SPV 真声明的**那些。`import scene` 只用了 octDecode（纯函数），sceneHeader /
	//   sceneTaa 未被引用即被死代码消除 ⟹ 不给它们烘 mapping（逐字同另三个类的理由）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> baseBindings{
		{"g_diffuse", HeapSlot{diffuseSlot->sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_out", HeapSlot{outSlot}},
	};
	auto bindings = baseBindings;
	// 中心查询像素的粗糙度（法向门 σ_eff = σ_n + r⁴）。🔴 **按臂**烘：OFF 态那枚编译单元里
	// 没有 binding 4（也不 import 共享核），所以门关 / legacy 两档不烘它；图侧那条 metalrough
	// 读边仍**恒发**（附件在 deferred 图每一档都在，读不读由"选哪枚产物"决定）。
	if (roughAware)
		bindings.push_back({"g_metalrough", HeapSlot{metalroughSlot}});
	shader.emplace(makeMappedCompute(device.getDevice(),
		std::string{upsampleSpvPath(splitTail)}, bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: realtime upsample full-res {}x{} (half {}x{}) / workgroup 8x8"
			"（输入 {} / depth-normal 引导的联合双边，输出 rtgi_diffuse_full storage slot {}；"
			"消费者 binding 52 从本刀起指它；粗糙度感知法向门 = **编译期变体** spv={}"
			"（OFF = 门关 / legacy 档吃的产物：σ 恒为编译期常数 0.1、SPV 里没有 g_metalrough，"
			"与基线产物逐字节相同——本 pass 是那两枚锚里 legacy 一枚的唯一泄漏源；交付臂 = 默认枚："
			"σ_eff = 0.1 + r⁴，r = 查询像素的 gbuffer_metalrough.g = 三轮 à-trous 那枚决定点的"
			"同一个自变量））",
			fullExtent.width, fullExtent.height, halfExtent.width, halfExtent.height,
			nrdShape ? kRtgiNrdDiffuseName : kRtgiDiffuseName, outSlot,
			upsampleSpvPath(splitTail));
}

void RtgiUpsample::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 尺寸逐帧取执行器给的（理由逐字同另三个类）。输出 = 全分辨率 ⟹ sizeExtent 就是 fullExtent；
	// 半分辨率输入的尺寸按同一个 resolvedRtExtent 口径从本帧渲染网格现算。
	fullExtent = sizeExtent;
	halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	const RtgiUpsamplePush push{
		.fullW = fullExtent.width,
		.fullH = fullExtent.height,
		.halfW = halfExtent.width,
		.halfH = halfExtent.height,
		// 信号 texel i 的样本位于渲染像素 i*downscale（与生产侧换算同一个数）。从单一常量现算，
		// 不在这里写第二个 2。
		.downscale = kRtgiSignalDownscale,
		// 三格保留位恒 0（2026-11-19 那版曾把 `pad0` 升成语义位 `normalRoughAware`，2026-11-20 B′
		// 撤掉：那枚位门不住浮点重排 ⟹ 门关 / legacy 两枚逐位锚各漂 38 / 43 个像素；粗糙度感知
		// 现在由 `upsampleSpvPath(splitTail)` 选编译产物）。
		.pad0 = 0u,
		.pad1 = 0u,
		.pad2 = 0u,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace RGL
