export module render_graph:decorate_rtgi_nrd;

import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
                      // + RgGraphDesc / kRtgiNrd* / kRtgiFixedName / kGBufferNormalName …
import rlstd;

// NRD 形状去噪尾（门 `rtgi.nrd_shape`）的**图声明**：十四张附件 + 三条 compute pass + 四条帧末
// commit blit。2026-11-10 第二刀自 `render_graph:decorate_rtgi` 拆出（拆前实测该文件 463/500
// 代码行，本刀要再加 5 附件 + 2 pass + 1 commit ≈ +50 行，混住即超线——上限不是要绕的，是要找缝的）。
//
// ⚠ 上面那三个数随刀长在变，别拿它当现状读（现状 = 本文件里那三张表各自的条数）：
//   P2a 起附件表分两张（尾自身十四张 + 分通道档专有的若干张），commit 表分两张（diffuse 四条
//   + spec 四条），compute 从三条涨到六条（spec 那一路的 pass 名在隔壁 `:decorate_rtgi` 插）。
//   🔴 本文件再加一档若逼近 500 代码行，**先按"哪一路"拆**（`_spec` 的表与循环自成一份），
//      别靠挪注释压数——那正是本仓登记的"把结构问题藏起来"。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 三条边界叠在这里，任一条单独都够：
//  ① **一条门 vs 两条臂**：本分区的全部内容住在同一个合取 `restir && nrdShape` 之下，门关上
//     时**一个字节都不落图**；而 `:decorate_rtgi` 剩下的部分（两条臂的生产段 + à-trous 三轮 +
//     upsample + 消费者边）是**无条件**的图骨架。把「只在门开时存在」与「恒存在」混在一个文件里，
//     判「门关逐位不变」就要逐行读 if——分开之后本文件整个可以按「门关 = 不被调用」读。
//  ② **一条自成一体的子链 vs 链上的一个环节**：pack → temporal →（à-trous 在隔壁）→ unpack →
//     commit 是一个**有自己历史契约**的闭环（`rtgi_nrd_hist` 的写者只在本文件的 commit 里，
//     读者只在本文件的 temporal 里）。`:decorate_rtgi` 里的 à-trous 没有这种闭环（纯逐帧、无
//     commit），两条臂的历史闭环则各自住在 `appendRtgiLegacyAttachments` /
//     `appendRestirAttachments` + `restirCommits`——**每条链的历史闭环各占一处**是本模块既有的
//     形态，本分区只是新增第三条，不是给已有文件找地方。
//  ③ **失效形态不同轴**：本分区的错只有两类——「接错图」（描述符指 A 而图边指 B，画面照动、
//     compile 照过、VVL 照静默）与「历史闭环断了」（`history=true` 无人写 = 编译期⑤当场拒）。
//     而 `:decorate_rtgi` 的错是「插入下标漂了」（去噪段落到 light 之后）与「臂选错了」。两类
//     没有一条重合。
//
// ## 为什么是**接口分区**（`export module`）而不是实现分区
//
// 逐字先例 = `render_graph:decorate_helpers` / `render_graph:usage`：这几个函数只被兄弟分区
// `:decorate_rtgi` 消费，主接口 `render_graph` 里没有它们的声明 ⟹ 外部模块 import 不到，
// 公开面一个名字都没多。写成实现分区就得把声明抬进主接口，那是为了搬文件而扩大 API。
//
// 🔴 **第二刀不是纯搬移**：pack 从「一入一出」变成「一入四出 + 三张全分辨率 G-buffer」，
// 并新增 temporal 与 commit。搬移部分（附件循环、unpack 描述符）与非搬移部分在下面的注释里
// 各自点名。
// 🔴 **第三刀**（本文件在此基础上加）：temporal 变成**两出七入**（多 accum2 输出 + fixed2 与
// hist2 两条输入）、附件从七张涨到九张、commit 从一条涨到两条（收进 `kRtgiNrdCommits` 三元组
// 表）、à-trous 的 m2 输入名改为由调用点单点传入。alpha / 阈值 / 历史语义一字未动。
// 🔴 **第四刀**（只改格式，不改任何接线）：`rtgi_nrd_accum2` / `rtgi_nrd_hist2` 从 rgba16f
// 改回 `kRtgiMomentFormat`（rgba32f，与源 `rtgi_fixed2` 同档）。附件表因此从「名字数组」
// 变成 `(名字, 格式, 是否历史)` 三元组数组，申报循环体里不再出现任何格式常量；并新增
// 「每条 commit 源/目的同格式」的 static_assert。pass 数、附件数、输入输出边、alpha、阈值
// **全部不变**（图形态与第三刀逐字同，只有两行的 format 变）。
// 🔴 **第六刀**（逐像素历史帧数计数）：temporal 变成**三出八入**（多 `rtgi_nrd_len` 输出 +
// `rtgi_nrd_hist_len` 输入）、附件从九张涨到十一张（len 是 storage、hist_len 是 history）、commit
// 从两条涨到三条。缝与第三刀那条**同一条**：本尾每接一条跨帧状态就多一张 storage + 一张 history +
// 一条 blit，三样都由同一张 `(名字, 格式, 是否历史)` 表与 `kRtgiNrdCommits` 三元组表长出，装饰器
// 侧不新增任何判点。
// M2（2026-11-15 全机制批次，`docs/denoiser_mechanism_spec.md` §4.1 双速历史）沿同一条缝长：
// temporal 多一条 g_historyFast 输入与一条 g_outFast 输出、附件从十一张涨到十三张（fast 是
// storage、hist_fast 是 history）、commit 从三条涨到四条。**又一次零新增判点**——十三张全走那张
// 表、四条全走那张三元组表，所以本文件在 M2 里改的是**数据行**，不是判据；唯一的例外是那条
// 「history 行与 `kRtgiNrdHistNames` 同数同序」的 static_assert 自动多比一行。alpha 的**稳态值**、三条 disocclusion 阈值、mvZ/confidence **一字未动**
// （第六刀当时只在 `n < 10` 时抬高本帧权重，稳态 `max` 两侧相等 ⟹ 静态长跑逐位不变。
//   ⚠ M2 之后这句只属历史：alpha 已是线性的 `1/A`、帽子 12（M2b，曾 32），稳态**已改**，见上面 M2 那段）。

// 🔴 **P1（2026-11-17 真 hitDist）**沿同一条缝长：附件从十三张涨到十四张（`rtgi_hitdist`，signal 档、
// 非历史），pack 多**一条**输入边（第 9 条，顺序有判据），**零新增 pass、零新增 commit**。与 M2 那句
// 「改的是数据行，不是判据」的唯一实质区别：这张的**写者不在本链**（隔壁分区的 `restir_resolve`），
// 所以上面「写者都在本链」那条判据现在只对十三张成立，例外点名在附件表那一行的注释里。判据仍是一
// 个合取 `restir && nrdShape`（`rtgiHitDistName`），所以两档附件差值从 +13 变 +14 由那条既有的
// 「差值恰好等于这张表」断言自动接住，不新增判点。

namespace RGL {

/**
 * NRD 形状尾的**十四张附件表**（接线 = 数据，先例 = `kRestirReservoirNames`；第四刀起**格式进表**）。
 *
 * 顺序 = 链上的先后（pack 的四张输出 = `kRtgiNrdPackOutputNames` → **P1 的 `rtgi_hitdist`** →
 * temporal 的 accum、accum2、len、fast → unpack 的 diffuse → 四张跨帧历史）。
 * 🔴 `rtgi_hitdist` 的写者（`restir_resolve`）在 pack **之前**，按「链上的先后」本应排第 0 行；它排在
 *    pack 四张之后是因为 rows[0..3] 被下面那条与 `kRtgiNrdPackOutputNames` 对账的 static_assert 钉住。
 *    申报顺序在这里不参与建图与接线（附件按名解析），所以让位给那条锁。装饰器按这张表申报附件、节点体按
 * `kRtgiNrdPackOutputNames` 那半张 + 各自的具名常量 ensure 槽；漏一项的现场不是崩溃，是
 * 「装饰器说写四张、节点体只烘三张 mapping」——画面照动、compile 照过、VVL 照静默。
 *
 * 🔴 **为什么格式是表里的一列，而不是循环体里的一枚常量**：本尾有**两个格式族**——十二张
 * `kRtgiSignalFormat`（rgba16f，存 L / guides / 打包后的 diffuse / 两条历史长度（第六刀的 len 与
 * M2 的 fast））与两张 `kRtgiMomentFormat`（rgba32f，存 **L²+var**）。第三刀第一版九张同走
 * rgba16f，那时「一个循环 + 一枚常量」是对的；第四刀把两张矩改回 rgba32f（fp16 上限 65504 装不下
 * 天空的 L²≈1.6e5），若仍共用常量就是把两种格式**藏**成一种。格式写进数据后，循环体里没有任何
 * 一处还写着格式名，藏不了。缩放则十四张**全部**同一个 `kRtgiSignalScale`（同一个 texel 网格这条
 * 对十四张都成立）。
 *
 * 🔴 前四项**必须**与 `kRtgiNrdPackOutputNames` 逐字同（下面的 static_assert 是那把锁）；
 *    四张 history 行**必须**与导出的 `kRtgiNrdHistNames` 同序同数（另一条锁，见下）。
 */
struct RtgiNrdAttachmentRow {
	std::string_view name;    ///< 附件名（吃 `kRtgiNrd*Name`，不写字面量）
	std::string_view format;  ///< `kRtgiSignalFormat` 或 `kRtgiMomentFormat`
	bool history;             ///< true = 跨帧历史（写者是帧末 blit，不给 storage 档）
};

constexpr std::array<RtgiNrdAttachmentRow, 14> kRtgiNrdAttachmentRows{{
	{kRtgiNrdRadianceName, kRtgiSignalFormat, false},
	{kRtgiNrdGuides0Name, kRtgiSignalFormat, false},
	{kRtgiNrdGuides1Name, kRtgiSignalFormat, false},
	{kRtgiNrdMotionName, kRtgiSignalFormat, false},
	// P1（2026-11-17 真 hitDist）：原始命中距离（米）。🔴 写者**不在本链** = `restir_resolve` 的第三条
	// 输出（`.x` 存米、`.gba` = 0，天空 / 空 reservoir / 未命中的哨兵 = `push.tMax`），唯一读者 = pack
	// 的 binding 9。存原始米制而不是归一化值的理由见 `rtgiHitDistName` 函数头（归一化参数是消费者侧的
	// 决定）；判点仍是尾那个合取 `restir && nrdShape`，所以门关档这张图根本不存在。
	{kRtgiHitDistName, kRtgiSignalFormat, false},
	{kRtgiNrdAccumName, kRtgiSignalFormat, false},
	// 二阶矩那一档：与它的源 `rtgi_fixed2` 同格式，理由见 `kRtgiNrdAccum2Name` 声明处。
	{kRtgiNrdAccum2Name, kRtgiMomentFormat, false},
	// 第六刀：慢历史的帧数那一档（`.r` = n，1..12；M2 曾 1..32、M2b 收回）。signal 档就够——fp16 精确表示 2048 以内的
	// 全部整数，判据见 `kRtgiNrdLenName` 声明处（不是"顺手跟大多数"）。
	{kRtgiNrdLenName, kRtgiSignalFormat, false},
	// M2：快历史那一档（`.rgb` = C_f、`.a` = 它的帧数 1..6）。同一条"整数逐个精确"的理由，
	// 而 `.rgb` 本来就是 L ⟹ 两半共用 signal 档没有折衷（判据见 `kRtgiNrdFastName` 声明处）。
	{kRtgiNrdFastName, kRtgiSignalFormat, false},
	{kRtgiNrdDiffuseName, kRtgiSignalFormat, false},
	{kRtgiNrdHistName, kRtgiSignalFormat, true},
	{kRtgiNrdHist2Name, kRtgiMomentFormat, true},
	{kRtgiNrdHistLenName, kRtgiSignalFormat, true},
	// M2：第四张历史。**排在最后**与 `kRtgiNrdHistNames` 的序一致（那条按名逐个比的对账吃顺序）。
	{kRtgiNrdHistFastName, kRtgiSignalFormat, true}}};

// （不用 std::equal：rlstd 没导出它，为一个 static_assert 去扩 rlstd 的可用面不划算）
static_assert(kRtgiNrdAttachmentRows[0].name == kRtgiNrdPackOutputNames[0]
	&& kRtgiNrdAttachmentRows[1].name == kRtgiNrdPackOutputNames[1]
	&& kRtgiNrdAttachmentRows[2].name == kRtgiNrdPackOutputNames[2]
	&& kRtgiNrdAttachmentRows[3].name == kRtgiNrdPackOutputNames[3],
	"kRtgiNrdAttachmentRows 的前四项必须与 kRtgiNrdPackOutputNames 逐字同"
	"（前者申报附件、后者挂输出边与烘 mapping，两份名单漂一处就是那条静默错）");

/**
 * 真 NRD（门 `rtgi.nrd_external`）额外申报的**四张半分辨率 aux 图**。
 *
 * 只在 `nrdTail && nrdExternal` 时追加；门关 = 这四行不发生（图里附件项数与自研尾逐字同）。
 * 格式：viewZ / YCoCg / NRD 输出走 signal 档；normal+roughness 是 NRD ABI 的
 * R10G10B10A2（词表 `r10g10b10a2_unorm`，由 adapter 写、NRD 采）。
 */
constexpr std::array<RtgiNrdAttachmentRow, 12> kRtgiNrdExternalRows{{
	// pack 的四张（adapter 的输入；motion 也是 NRD 的 IN_MV）
	{kRtgiNrdRadianceName, kRtgiSignalFormat, false},
	{kRtgiNrdGuides0Name, kRtgiSignalFormat, false},
	{kRtgiNrdGuides1Name, kRtgiSignalFormat, false},
	{kRtgiNrdMotionName, kRtgiSignalFormat, false},
	// P1：`rtgi_hitdist`。**两张表都要有它**（上面那张表在 `!external` 支、这张在 `external` 支，
	// 二者互斥），因为**写者与读者两条尾共用**：写者 = `restir_resolve`（与尾无关，只要尾在），
	// 读者 = `rtgi_nrd_pack`（也在两条尾里都注册）。只加一张的现场 = 外部尾档图编译报
	// `pass 'restir_resolve' references unknown attachment 'rtgi_hitdist'`（实测过，响亮）。
	{kRtgiHitDistName, kRtgiSignalFormat, false},
	// adapter 的 NRD ABI 四张 + NRD 两路输出
	{kRtgiNrdViewZName, kRtgiSignalFormat, false},
	{kRtgiNrdNormalRoughnessName, kRtgiNrdNormalRoughnessFormat, false},
	{kRtgiNrdYCoCgName, kRtgiSignalFormat, false},
	{kRtgiNrdSpecularYCoCgName, kRtgiSignalFormat, false},
	{kRtgiNrdExternalOutName, kRtgiSignalFormat, false},
	{kRtgiNrdSpecularOutName, kRtgiSignalFormat, false},
	// external_unpack 的输出（upsample 的输入）
	{kRtgiNrdDiffuseName, kRtgiSignalFormat, false}}};

// ── P2a 第 1/2 步 + P2b 第 1/2 步（门 `rtgi.nrd_split_tail`，自研尾**内**再分档）多申报的十四张 ──
// 第 0..1 行 = `restir_resolve` 的第四、第五条输出（**两路各自的**方差，P2b 起不共享）；
// 第 2..9 行 = **specular 那一路**的整条逐帧链（P2a 第 2 步）：pack 的本路 radiance → temporal 的
// accum/accum2/len/fast → à-trous 两张中间图 → 末轮输出（unpack 的 `g_specular`）；
// 第 10..13 行 = specular 那一路的**四张跨帧历史**（P2b 第 2 步，本表里唯一的 history 行）。
//
// **单独一张表**而不并进 `kRtgiNrdAttachmentRows`：那张表的条数被两处判据钉着（「两档附件差值
// 恰好等于这张表」的门控用例、以及下面那条 history 行与 `kRtgiNrdHistNames` 同数同序的
// static_assert），而本表**只在尾内部再分档**时存在——并进那张表 = 让「尾在不在」与「尾内哪个
// 档」两个问题共用一个计数，门关档的锚就没法用「差值等于表长」这条判据了。
//
// 格式与它顶掉/配套的图同档：两张方差与 accum2 走 `kRtgiMomentFormat`（rgba32f，天空的 L²≈1.6e5
// 装不进 fp16 → `kRtgiNrdAccum2Name` 那条），其余走 `kRtgiSignalFormat`（rgba16f，与 diffuse 那
// 一路的对应图**逐张同档**——两路走同一个 SPV，视图格式不同 = 同一个 shader 两种读法）。
// 🔴 本表**有** history 行（P2b 起四张），所以申报循环那条 `storageImage = !history` 与
//    「history 行必须与 `kRtgiNrdHistSpecNames` 同数同序」那条锁一起覆盖它（下面两条）。
constexpr std::array<RtgiNrdAttachmentRow, 15> kRtgiNrdSplitTailRows{{
	{kRtgiFixedVarianceName, kRtgiMomentFormat, false},
	// P2b 第 1 步：spec 那一路的方差（同格式、同缩放，只差一张图；理由 → contracts 声明处 1️⃣）
	{kRtgiFixedVarianceSpecName, kRtgiMomentFormat, false},
	{kRtgiNrdRadianceSpecName, kRtgiSignalFormat, false},
	{kRtgiNrdAccumSpecName, kRtgiSignalFormat, false},
	{kRtgiNrdAccum2SpecName, kRtgiMomentFormat, false},
	{kRtgiNrdLenSpecName, kRtgiSignalFormat, false},
	{kRtgiNrdFastSpecName, kRtgiSignalFormat, false},
	{kRtgiAtrousASpecName, kRtgiSignalFormat, false},
	{kRtgiAtrousBSpecName, kRtgiSignalFormat, false},
	{kRtgiDiffuseSpecName, kRtgiSignalFormat, false},
	// P3（2026-11-18）：**本帧线性视深**。写者 = `rtgi_nrd_pack`（binding 12），读者 = 两路
	// temporal（binding 13，共读这一张 —— 它是几何量，与"哪一路"无关，第二张 = 两份真相）。
	// 🔴 与外部臂那张 `kRtgiNrdViewZName` **同名同格式、不同写者**：两档互斥（`nrd_external` 与
	//    `nrd_split_tail` 同时开 = 拒启动），所以这张图任何时刻只有一个写者；名字只有一个常量。
	//    为什么不用 `rtgi_nrd_radiance` 的 `.a` 之类"顺手挤一格"：那张图的 `.a` 没有定义，
	//    而"同一张图两种语义"正是本仓反复登记的悬空指针形态。
	{kRtgiNrdViewZName, kRtgiSignalFormat, false},
	// P2b 第 2 步：四张跨帧历史。**排在最后**、顺序与 `kRtgiNrdHistSpecNames` 逐字对齐（下面那条
	// 按名逐个比的对账吃顺序），格式与 diffuse 那四张**逐张同档**（同一份 temporal SPV）。
	{kRtgiNrdHistSpecName, kRtgiSignalFormat, true},
	{kRtgiNrdHist2SpecName, kRtgiMomentFormat, true},
	{kRtgiNrdHistLenSpecName, kRtgiSignalFormat, true},
	{kRtgiNrdHistFastSpecName, kRtgiSignalFormat, true}}};

// ── P4a 能力组（合取 `splitTail && rtgi.denoise.wet_spec_filter`）多申报的两张 ─────────────────
// **第三张独立表**的理由与上面那张同一条（`docs/§8.2` 那段的原话）：把"能力组建不建"并进
// "分通道档在不在"那张表 = 让两个问题共用一个计数，门关档的「差值恰好等于表长」那条判据就废了。
// 两张都是 signal 档（rgba16f + 半分辨率 + storage 写/采样读）：
//   · `rtgi_wet_weight` = pack 写的权重（`.x`），唯一读者 = 下面那条 pass；
//   · `rtgi_diffuse_spec_wet` = 那条 pass 的输出，唯一读者 = `rtgi_nrd_unpack`。
// ⚠ 两张**同生同死**：只申报一张的现场 = 那条 pass 有一条边指向不存在的附件（compile 期响亮拒），
//   或者 unpack 读一张没人写的图（静默）。一条表 + 一个循环不给漏的机会。
constexpr std::array<RtgiNrdAttachmentRow, 2> kRtgiNrdWetSpecRows{{
	{kRtgiWetWeightName, kRtgiSignalFormat, false},
	{kRtgiDiffuseSpecWetName, kRtgiSignalFormat, false}}};

// 🔴 与上面两张表同一条编译期锁：附件的**存在判据**（`rtgiWetWeightName`）与本表的行必须同名，
//   且关档必须返回空串。判点与申报表分家 = "附件按 A 申报、输出边按 B 挂"那类漂移的入口。
//   ⚠ 第二张（`rtgi_diffuse_spec_wet`）**故意没有**同型的 `...Name(bool)` 判点：它的"在不在"
//   由 `rtgiNrdSpecFilteredName(wet)` 的返回值表达（那张函数两档都返回**非空**名字，语义是
//   "unpack 读哪张"，不是"这张在不在"），所以这里钉的是它与该函数开档分支同名。
static_assert(rtgiWetWeightName(true) == kRtgiNrdWetSpecRows[0].name
		&& rtgiWetWeightName(false).empty(),
	"rtgiWetWeightName 的返回值必须与 kRtgiNrdWetSpecRows 那张同名、且关档为空串"
	"（判点与申报表分家 = 附件按一个名字申报、pack 的输出边按另一个名字挂）");
static_assert(rtgiNrdSpecFilteredName(true) == kRtgiNrdWetSpecRows[1].name
		&& rtgiNrdSpecFilteredName(false) == kRtgiDiffuseSpecName,
	"rtgiNrdSpecFilteredName 开档必须指向申报出来的那张 `_wet`、关档必须指回 `rtgi_diffuse_spec`"
	"（这两支任何一支漂了 = unpack 的图边与节点体描述符指两张不同的图，或读一张没人写的图）");

// 🔴 存在判据与申报表**必须同名**，且门关档必须返回空串（否则门关也申报 = 逐位锚红）。
// 这条锁在编译期：装饰器按 A 申报附件、按 B 挂输出边那类漂移，图编译只会报"unknown
// attachment"（响在运行期启动时），而这里让它**编不过**（AGENTS 项目哲学第 4 条）。
static_assert(rtgiFixedVarianceName(true) == kRtgiNrdSplitTailRows[0].name
	&& rtgiFixedVarianceName(false).empty(),
	"rtgiFixedVarianceName 的返回值必须与 kRtgiNrdSplitTailRows 那一张同名、且门关档为空串"
	"（判点与申报表分家 = 附件按一个名字申报、输出边按另一个名字挂）");
// 🔴 同一条锁的第二半（P2b）：spec 那张方差由**同一个** bool 决定在不在，而名字是另一个常量。
static_assert(rtgiFixedVarianceSpecName(true) == kRtgiNrdSplitTailRows[1].name
	&& rtgiFixedVarianceSpecName(false).empty(),
	"rtgiFixedVarianceSpecName 的返回值必须与 kRtgiNrdSplitTailRows 那一张同名、且门关档为空串"
	"（两张方差图共用一个判点，但名字各一处；漂了就是 spec 的 temporal 读到 diffuse 的方差）");

/**
 * 按名查本尾附件的格式（**唯一**的「名字 → 格式」映射，查不到返回空串）。
 *
 * 存在的理由只有一个：让下面那条「每条 commit 的源与目的**同格式**」的 static_assert 吃的是
 * 上面那张表，而不是再抄第三份格式清单。它不参与运行期，也不被节点体用（节点体按名字选
 * `ensureRtgi*Slot`，规格住在 rtslot 那一侧）。
 *
 * 🔴 三张表都要扫（P2b 起）：spec 那一路的四条 commit 的源/目的**全部**住在第三张表里
 *   （`rtgi_atrous_a_spec` 这张 à-trous 中间图由本表申报，不像 diffuse 那张那样跨尾），
 *   少扫一张 = 那条同格式判据对 spec 四条**恒真**（查不到 → 两个空串相等），也就是这条
 *   判据在新增的那一半上静默失效——上面那条注释里"退化成恒真"的反向半边就在这。
 * 🔴 递归那一刀的**源**（`rtgiNrdRecursionOutName` = à-trous 第 0 轮输出）不在本尾的两张表里：
 * 那张附件由 `:decorate_rtgi` 的 `appendRtgiAttachments` 申报（三条 à-trous 图一个循环、格式写
 * `kRtgiSignalFormat`），本尾只是**跨尾去读**它。所以这里给它一条**具名**回退，而不是把那张图
 * 抄进本尾的附件表（抄进来 = 一张图两处申报 = `checkSpec` 项数对账那条漂移）。
 * ⚠ 这条回退与那边的申报循环之间**没有**编译期判据（跨分区、且那张表不住在能被 import 的位置），
 *   两边走岔的机器判据在 `tests/test_render_graph.cppm`：那里按**编出来的图**查这两枚附件的实际
 *   format 并逐条比（`attFormatOf`），而不是比这里的常数——所以它同时挡住"回退写错"与"申报改档"。
 */
constexpr std::string_view rtgiNrdFormatOf(std::string_view name) {
	for (const auto& row : kRtgiNrdWetSpecRows)
		if (row.name == name)
			return row.format;
	for (const auto& row : kRtgiNrdAttachmentRows)
		if (row.name == name)
			return row.format;
	for (const auto& row : kRtgiNrdExternalRows)
		if (row.name == name)
			return row.format;
	for (const auto& row : kRtgiNrdSplitTailRows)
		if (row.name == name)
			return row.format;
	// 跨尾那条源（à-trous 第 0 轮输出）：与它要写进的历史同档，理由见上面那段 🔴。
	if (name == rtgiNrdRecursionOutName())
		return kRtgiSignalFormat;
	return {};
}

/**
 * 某张附件表里 `history=true` 的行是否**按序**等于那张路的历史名单（数量与顺序一起判）。
 *
 * 🔴 history 行必须与名单同数、同序：那张表是节点体 `RtgiNrdTemporal` 领采样槽、记 generation
 *    的名单，而本表是装饰器申报附件的名单。两边各抄一份 = 可以漂（多一张少一张、或顺序换一下），
 *    而漂了之后**换代判据会去比错的那枚 generation**——不崩、不报错，只是某一张历史的失效被记
 *    到了另一张头上。
 * 🔴 P2b 起这条判据**两条路各判一次**（入参 = 表 + 那张表对应的名单）：写死一张表 = spec 那四张
 *    历史行完全在判据之外，而它恰好是新增的、最容易漏登记的那一半。
 * ⚠ 判据刻意写成「按名逐个比 + 计数」而不是 `[7]/[8]/[9] 必须是 hist/hist2/hist_len`：第六刀把行
 *   从九涨到十一，硬编码下标每加一张就要跟着改（而**忘了改**的那次，断言仍然绿——它只是换了一批
 *   行去比）。按名比则新增一张历史时若忘了登记进名单，当场红。
 *
 * 只用于下面两条 static_assert，不参与运行期，也不被节点体用。返回 false 的三种形态：
 * 多出一行未登记的 history、名字对不上、少一行（`seen != size`）。
 */
template <size_t kRows, size_t kNames>
constexpr bool rtgiNrdHistRowsMatchNames(
	const std::array<RtgiNrdAttachmentRow, kRows>& rows,
	const std::array<std::string_view, kNames>& names) {
	size_t seen = 0;
	for (const auto& row : rows) {
		if (!row.history)
			continue;
		// 多出来的 history 行（表里没有对应的名字）与名字对不上，两种都算漂。
		if (seen >= names.size() || row.name != names[seen])
			return false;
		++seen;
	}
	return seen == names.size();  // 少一行的形态在这里红
}

static_assert(rtgiNrdHistRowsMatchNames(kRtgiNrdAttachmentRows, kRtgiNrdHistNames),
	"kRtgiNrdAttachmentRows 里 history=true 的行必须与 kRtgiNrdHistNames **同数同序**"
	"（节点体按那张表领槽与记 generation，两边数量或顺序不同就是换代判据错位）");
static_assert(rtgiNrdHistRowsMatchNames(kRtgiNrdSplitTailRows, kRtgiNrdHistSpecNames),
	"kRtgiNrdSplitTailRows 里 history=true 的行必须与 kRtgiNrdHistSpecNames **同数同序**"
	"（spec 那一路的四张历史与 diffuse 那四张共用同一套下标，顺序错 = 两条链互比 generation）");

/**
 * NRD 形状尾的**十四张附件**（门 `rtgi.nrd_shape` 且 `restir` 时由 `appendRtgiAttachments` 调；
 * `rtgi.nrd_external` 再追加四张 ABI aux）。
 * ⚠ P2a 起本函数还有一条**档内**分支：`!external && splitTail` 时多申报**十四张**
 *   （表 = `kRtgiNrdSplitTailRows`：两张方差 + specular 那一路的七张逐帧图 + 四张跨帧历史，
 *   存在理由与格式判据在它的声明处）。
 *   条数因此不再是"表长"一个数：门关（默认）档 = 表长，与 P2a 之前逐字同。
 *
 * 九张 storage（pack 的四张输出 + temporal 的 accum / accum2 / len / fast + unpack 的 diffuse）
 * + 四张 history（`rtgi_nrd_hist` / `hist2` / `hist_len` / `hist_fast`，最后那张是 M2）。规格三件套（**逐行格式** +
 * `kRtgiSignalScale` + storage/history 分工）的**逐条理由住在 `kRtgiNrd*Name` 那族常量的声明处**，
 * 本函数只登记，不复述。
 *
 * 🔴 十四张必须**一起**申报：少一张 = 装饰器说 pack 写四张、节点体却按四张烘 mapping，
 * 现场是「那条通道指到隔壁那张图的 storage 槽」——画面照动、compile 照过、VVL 照静默。
 * 一张表 + 一个循环在结构上不给漏的机会（先例 = `kRestirReservoirNames`）。
 *
 * 🔴 **门关（含「门开但 restir 关」）= 本函数根本不被调**，图里的附件项数与出厂态逐字相同
 * （`checkSpec` 的项数对账与逐位锚共同守着这条）。不申报而不是「申报了没人读」：后者只会在
 * checks 里响一条 never-used 警告，而警告会被当成门关噪声忽略掉（spatial 那四张实测过同型形态）。
 */
export void appendRtgiNrdAttachments(RgGraphDesc& desc, bool external, bool splitTail,
	bool wetSpecFilter) {
	// 一个循环吃完整张表：格式与 history 档都来自行本身，循环体里**不出现任何格式常量**
	// （出现了就等于回到"两种格式藏成一种"）。写者 = 对应的 compute（storage 档）或帧末 blit
	// （history 档），SRO ↔ eGeneral 全靠图上的先后序。
	// 🔴 `storageImage = !history` 这条等式对本尾两张表成立，且被上面那两条「history 行与各自
	//    的名单同数同序」的 static_assert 与整张表一起钉住：本尾没有「既非 storage 又非 history」
	//    的附件（那种形态在 `kRtgiHistName` 那族里存在，在这里不存在）。
	// ⚠ `rtgi_nrd_diffuse` 与 pack 那四张同三件套是**刻意**的：unpack 是逐字节拷贝，
	//    缩放/格式不同 = 恒等这个前提直接不成立。
	auto appendRows = [&](const auto& rows) {
		for (const auto& row : rows)
			desc.attachments.push_back(RgAttachmentDesc{
				.name = std::string{row.name}, .kind = RgAttachmentKind::offscreen,
				.format = std::string{row.format},
				.extentScale = kRtgiSignalScale,
				.history = row.history,
				.storageImage = !row.history});
	};
	// 两条尾的附件集合**互斥**：自研尾要 14 张（含四张 history）；真 NRD 尾只要 pack 四张 +
	// hitdist + ABI 四张 + diffuse（没有 accum/accum2/len，也没有 commit 目标）。两条表都是静态数据，
	// 循环体里没有格式常量（理由逐字同上）。
	if (external)
		appendRows(kRtgiNrdExternalRows);
	else
		appendRows(kRtgiNrdAttachmentRows);
	// 🔴 P2a 分通道档那一张**只在自研尾追加**（`!external && splitTail`）：真 NRD 尾里
	//   `rtgi_fixed2` 是 specular + normHitDist、`.a` 的读者在 adapter 那侧，没有"把矩搬走"这件
	//   事。调用方传进来的 `splitTail` 已含 `!nrdExternal`（折点 `decorateRtgiTracePass`），所以
	//   本行的 `!external` 在正常调用路径上**不可达** —— 它是刻意留的防御，不是漏删的重复：
	//   本函数的两个入参是两个**独立**的档，函数体的正确性不该依赖"上游永远折得对"
	//   （`appendRtgiAttachments` 里 `skyNee && !restir` 同一条纪律）。机器护栏 = 源树锚点
	//   （tests/test_restir_gi.cppm 的 P2a 那条 ⑥：这句判据被删/被改成 `if (splitTail)` 即红），
	//   行为级判据够不着本函数（它不住在 render_graph 的对外接口上，测试只能从
	//   `decorateRtgiTracePass` 进，而那条路已被折点挡住）。
	if (!external && splitTail)
		appendRows(kRtgiNrdSplitTailRows);
	// 🔴 P4a 能力组那两张**只在合取为真时**追加（`!external && splitTail && wetSpecFilter`）：
	//   `wetSpecFilter` 已由折点折成 `splitTailArm && 配置位`，所以这里的三段合取在正常路径上
	//   前两段恒真——**照写不省**，理由逐字同上面那行 `!external` 的防御（函数体的正确性不依赖
	//   "上游永远折得对"）。关档 = 两张都不在图里 = 四档逐位锚与出厂态一个字节都不差。
	if (!external && splitTail && wetSpecFilter)
		appendRows(kRtgiNrdWetSpecRows);
	// 🔴 **history=true 而 storageImage=false**（自研尾的四张历史）：本帧第一手读它们的是
	// `rtgi_nrd_temporal`，读的是上一帧留下的内容（读前置豁免 + 帧首 barrier 的 src 提到
	// AllCommands/MemoryWrite，语义 → `RgAttachmentDesc::history`）；而「帧内必须至少有一个 pass
	// 写它」那条编译期校验由帧末四条 commit 分别满足。它们不被任何 compute 写（写者是 blit），
	// 所以不给 storage 档——给了就是多要一个 STORAGE usage + 多一枚描述符。
}

/** 一批输出边（全是 storageImageWrite）——pack 的四张共用一份，避免四段字面量各写一遍 usage。 */
std::vector<RgPassAttachment> rtgiNrdStorageOutputs(std::span<const std::string_view> names) {
	std::vector<RgPassAttachment> out;
	out.reserve(names.size());
	for (const auto name : names)
		out.push_back(RgPassAttachment{.attachment = std::string{name},
			.usage = RgUsage::storageImageWrite});
	return out;
}

/**
 * `rtgi_nrd_pack` 的图声明（第二刀起：**一入四出**，另加三张全分辨率 G-buffer）。
 *
 * 输入序 = barrier 发射序：depth（geometry 刚写，按现有口径 load+store）、normal、metalrough
 * （geometry 刚写，幂等声明）、`rtgi_fixed`（生产段本帧刚写）、**`velocity` 排最后**——它是
 * 本帧最新的一次写（velocity pass 被 `decorateVelocityPass` 插在本 pass 之前），而且 pack
 * 的 motion 输出**必须**读本帧速度场：漏这条边时图不报错（velocity 附件另有写者），但 pack
 * 会在 velocity pass 之前执行，NRD 拿到的是**上一帧**的 MV —— 相机一动就按旧位移重投影。
 * 四张输出同一次 dispatch 写（pack 已经在读 G-buffer，再拆 pass = 第二份半→全纹素口径）。
 *
 * 🔴 三条 G-buffer 边**不按门分叉**：pack 的 SPV 恒声明 `g_depth`/`g_normal`/`g_metalrough`，
 * 图边也恒在。图边与描述符各写一份 = 本仓实测过的那条静默错（描述符指 A 而 barrier 按 B 转）。
 * @param depthName 按角色反查到的 depth 附件名（「认角色不认名字」纪律，同 trace/temporal）
 * @param splitTail P2a 第 2 步（门 `rtgi.nrd_split_tail` 的合取，由 `decorateRtgiTracePass` 折好）。
 *        true = 多挂**四条**边：读 `rtgi_fixed2`（= resolve 本帧写的 `specularDemod`）、写
 *        `rtgi_nrd_radiance_spec`（specular 那一路进滤波器的入口）、读 `rtgi_nrd_hist`（P3：
 *        confidence 要的上一帧线性视深）、写 `rtgi_nrd_viewz`（P3：本帧线性视深，两路 temporal
 *        共读）；false = 一条都不挂。
 *        🔴 与节点体那侧**同一个 bool** 决定领不领这四枚描述符：SPV 无条件声明 binding 10/11/12/13，
 *        门关档把描述符**别名**到已有的两张同规格图（`g_fixed` / `g_outRadiance`）并保证一次
 *        都不读写它们 —— 「边在而没人读」与「描述符在而图边不在」都是本仓登记的假绿形态，
 *        所以两边同进同退（判据 = 附件条数 + 绑定面计数的门控用例，各含反向半边）。
 *        ⚠ P3 那条**读** `rtgi_nrd_hist` 的边是跨帧读：历史附件的"本帧没人写过就读"豁免只能由
 *        这条边给（漏它 = 图编译期当场拒，响亮）。它的写者仍是帧末那条 commit，与本 pass 无关。
 */
export RgPassDesc rtgiNrdPackPassDesc(const std::string& depthName, bool splitTail,
	bool wetSpecFilter) {
	RgPassDesc pass{
		.name = std::string{kRtgiNrdPackPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiNrdPackPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_nrd_pack.comp.slang 的 [numthreads(8,8,1)] 逐字一致
			.sizeFrom = std::string{kRtgiNrdRadianceName},
		},
		// 四张输出**一起**接（名单 = `kRtgiNrdPackOutputNames`，与节点体烘 mapping 同一份）。
		// precheck 只要求 sizeFrom 命中其一。
		.outputs = rtgiNrdStorageOutputs(kRtgiNrdPackOutputNames),
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kGBufferMetalRoughName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiFixedName},
				.usage = RgUsage::sampleRead},
			// 🔴 本帧速度场（全分辨率 RGBA16F；`.xy` = prev−cur 像素、`.z` = 有效位）。
			// 排最后 = 它是最新的一次写；漏这条边时图仍能编译（附件另有写者），但 pack 会排在
			// velocity pass **之前**，motion 输出整帧滞后一帧（静态机位看不出来，一动就拖）。
			RgPassAttachment{.attachment = std::string{kVelocityName},
				.usage = RgUsage::sampleRead},
			// P1：`rtgi_hitdist`（resolve 本帧刚写的原始米制命中距离）→ pack 归一化后进 radiance.w。
			// 🔴 承重的是**这条边在不在**，不是它排在第几位：pack 节点体按**变量名**烘 mapping
			//   （`makeMappedCompute` 查构建期接口表拿 binding 号，不按下标），所以换序不指错图。
			//   漏这条边的现场才是本仓那条静默错：resolve 写它之后、pack 读它之间**没有 barrier**，
			//   pack 读到的是上一帧那张图（画面照动、compile 照过、VVL 照静默，只有动起来才看得出来）。
			// 排最后 = 与上面 velocity 那条"最新写在末"的发射序注释保持相邻；⚠ 它的写者其实在
			//   resolve（更早），所以这里不主张"最新"，只是不让输入表读起来跳。
			RgPassAttachment{.attachment = std::string{kRtgiHitDistName},
				.usage = RgUsage::sampleRead}}};
	if (splitTail) {
		// 分通道档多挂的四条（读 specularDemod / 写本路 radiance / 读上一帧历史 / 写本帧视深）。
		// 写者 `restir_resolve` 与另一条 `rtgi_fixed` 是同一次 dispatch，所以布局链靠既有的先后序
		// 成立，不需要额外声明。
		pass.inputs.push_back(RgPassAttachment{.attachment = std::string{kRtgiFixed2Name},
			.usage = RgUsage::sampleRead});
		pass.outputs.push_back(RgPassAttachment{.attachment = std::string{kRtgiNrdRadianceSpecName},
			.usage = RgUsage::storageImageWrite});
		// ── P3（2026-11-18）两条 ──
		// 🔴 `rtgi_nrd_viewz` 的写者与读者都在本档内（pack 写、两路 temporal 读）；**外部臂那张
		//    同名附件与本档无关**（写者是 adapter，两档互斥）。声明成 storageImageWrite：漏这条
		//    边 = 图不知道有人写它 ⟹ 读者拿到的是上一帧那张图（与 pack 读 velocity 漏边同一种错，
		//    静态读不出来，一动就慢一帧）。
		pass.outputs.push_back(RgPassAttachment{.attachment = std::string{kRtgiNrdViewZName},
			.usage = RgUsage::storageImageWrite});
		// 🔴 这条**读**边同时是那张 `history=true` 附件的读前置豁免：本 pass 排在帧末 commit 之前，
		//    没有这条边时图编译按"本帧没人写过它就读"当场拒（响亮，不是静默读到垃圾）。
		// ⚠ 排在 specularDemod 那条**之后**不承重（节点体按变量名烘 mapping），承重的只有"在不在"。
		pass.inputs.push_back(RgPassAttachment{.attachment = std::string{kRtgiNrdHistName},
			.usage = RgUsage::sampleRead});
	}
	// ── P4a 能力组（合取 `splitTail && wet_spec_filter`）：多一条**输出**边 ──
	// pack 在同一次 dispatch 里多写一张 `rtgi_wet_weight`（`.x` = 权重）。漏这条边的现场不是
	// "少一张图"而是布局链断：图不知道 pack 写它 ⟹ 读者 `rtgi_wet_spec_filter` 与它之间没有
	// barrier，读到的是上一帧那张（静态读不出来，动起来才偏一帧）。
	if (wetSpecFilter)
		pass.outputs.push_back(
			RgPassAttachment{.attachment = std::string{kRtgiWetWeightName},
				.usage = RgUsage::storageImageWrite});
	return pass;
}

/**
 * `rtgi_wet_spec_filter` 的图声明（P4a 能力组，合取 `splitTail && wet_spec_filter`）。
 *
 * 四条读边 + 一条写边，尺寸来源 = 自己的输出（与 à-trous / pack 同一条 `sizeFrom` 口径），
 * workgroup 与 SPV 的 `[numthreads(8,8,1)]` 逐字一致。
 *
 * 🔴 输入 `g_spec` 的名字**不写在这里**，走 `rtgiNrdSpecFilteredName(wetSpecFilter)`——但注意
 *   方向：那条函数答的是"**unpack** 读哪张"，本 pass 读的**恒**是三轮的输出 `rtgi_diffuse_spec`
 *   （它就是那条 pass 的上游），写出的才是 `_wet`。所以这里用 `kRtgiDiffuseSpecName` 常量，
 *   而 `_wet` 这个名字只从选择函数来（下面那条输出边）。
 * ⚠ 深度/法向是**幂等声明**的 sampleRead（geometry 刚写、链上多个读者），与 à-trous 同一手法；
 *   `sampleRead` 不带 load/store（那是 depth 作为"本帧最后一个动它的人"时才需要，见 pack 那条）。
 */
export RgPassDesc rtgiWetSpecFilterPassDesc(const std::string& depthName) {
	return RgPassDesc{
		.name = std::string{kRtgiWetSpecFilterPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiWetSpecFilterPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 SPV 的 [numthreads(8,8,1)] 逐字一致
			.sizeFrom = std::string{rtgiNrdSpecFilteredName(/*wetSpecFilter=*/true)},
		},
		.outputs = {RgPassAttachment{
			.attachment = std::string{rtgiNrdSpecFilteredName(/*wetSpecFilter=*/true)},
			.usage = RgUsage::storageImageWrite}},
		.inputs = {
			// 三轮 à-trous 的输出 = 本 pass 的"中心"，也是它唯一允许读的 spec 图。
			RgPassAttachment{.attachment = std::string{kRtgiDiffuseSpecName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiWetWeightName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead},
			// 中心格粗糙度 → 共享核的法向门 σ_eff = σ_n + r⁴（2026-11-19 噪点批）。本 pass 的门是
			// 合取 `splitTail && wet_spec_filter`，**只在交付臂存在** ⟹ 这条边不需要按门分叉，
			// shader 侧也没有第二枚 push 位（没有档需要逐位保护 → 那份文件的 binding 5 注释）。
			RgPassAttachment{.attachment = std::string{kGBufferMetalRoughName},
				.usage = RgUsage::sampleRead}}};
}

/**
 * `rtgi_nrd_temporal` 的图声明：读 pack 的四张 + 本帧二阶矩 + **四张历史**，写 accum / accum2 /
 * len / fast（M2 双速历史：慢历史与快历史）。
 *
 * 输入序 = barrier 发射序：pack 本帧刚写的四张（radiance / guides0 / guides1 / motion）→
 * `rtgi_fixed2`（生产段本帧刚写，与 fixed 同一个写者）→ **四张历史排最后**（跨帧读，逐字照
 * `decorateTaaPass` / `insertRestirTemporalPass` 那条；四张相邻排一起，同生同死）。
 * 🔴 这四条边是各自那条 `history = true` 附件的**读前置豁免**的唯一来源：漏一条 = 编译期按
 * 「本帧没人写过它就读」报错（响亮失败，不是静默读到垃圾）。
 *
 * 🔴 **四条输出必须一起接**（accum + accum2 + len + fast）：shader 里两条矩共用同一个 `if` 块、
 * 两条帧数计数也在同一个块里更新，只接其中一条的现场是「那条通道指到别的图的 storage 槽」，而画面
 * 照动、compile 照过、VVL 照静默。M2 之后这条比第六刀更硬：`fast` 是**唯一**能给慢历史划界的图，
 * 它漏接（或烘错槽）时快历史每帧被写成别的东西 ⟹ 界每帧重算 ⟹ 症状恰好是 M2 想治的那个滞后，
 * 而静态读数几乎不动（§6.1.0.14：只有动的时候才有反应）。
 *
 * 本 pass **不读** depth/normal/G-buffer：viewZ 由 pack 算好交过来、重投影吃的是 pack 已换算成
 * UV 的位移（`rtgi_nrd_temporal.comp.slang` 文件头「绑定面」那节）。多声明一条边不红，只是多
 * 一条 barrier，而「temporal 不认识 G-buffer」这条边界本身就是它的契约——别顺手加。
 * ⚠ `rtgi_fixed2` 是**例外**：它是生产段的产物而不是 G-buffer 通道，本 pass 读它读的是「本帧的
 *   二阶矩」这个数据产品，与读 pack 的四张同类。
 * @param momentsName 本帧矩源读哪张（门关 = `rtgi_fixed2` / 分通道档 diffuse 路 =
 *        `rtgi_fixed_variance` / spec 路 = `rtgi_fixed_variance_spec`）。
 *        🔴 取值只准来自 `render_graph.cppm::rtgiNrdMomentsName(splitTail, specPath)`：节点体按
 *        **同一个**返回值领采样槽、shader 按同一档的 push 位解释它（三者各写一份 = 把方差当
 *        二阶矩减，σ_l 塌成 eps 而画面照动）。本函数内**不判门**，先例 = 上面 `rtgiAtrousPassDesc`
 *        那三条参数。
 * @param specPath P2a 第 2 步：true = **specular 那一路**的那一条（pass/state 名 = `rtgi_nrd_temporal_spec`，
 *        读写 `rtgiNrdSignalNames(true)` 那四张 `_spec` 图）。false = diffuse 路（既有形态逐字不变）。
 *        🔴 **同一份 SPV、同一次 shader**：两路只差"接的附件不同"，这是 §4 接线要点里"不许复制
 *        shader"的落地；也因此两路共用 guides0/guides1/motion。
 *        ⚠ P2b 起两路**不再共用矩源**（`momentsName` 按路取），四张历史也按路取
 *        （`rtgiNrdHistNames(specPath)`）：P2a 那两处"共享"都是近似，而 spec 那一路的
 *        交付除过 `F0`，共享方差 = σ_l 被压低 1/F0 倍不敢混邻居（实测 = 阳性锚两格 1242/292）。
 *        两路的 `historyValid` 判式**同一条**（换代 / 首帧 / 相机跳切与"哪一路"无关），
 *        两路读的 confidence 也**是同一个几何量**（pack 写一次进 `rtgi_nrd_guides0.z`，两路共读；
 *        🔴 **不是**"spec 有自己的一张 confidence 图"）。P3 起两路**确实各自成套**的是两件：
 *        ① 慢历史帽的加成键（`rtgi.denoise.confidence_extra` vs `confidence_extra_spec`，
 *           经 push 的 `confidenceExtra` 逐实例填）；② 深度判据用哪条式子（push 的 `specPath`
 *           位：diffuse 吃 mvZ 预测=视角无关可跨视角复用，spec 吃"跨帧同屏幕格"的线性视差检验
 *           =视角相关不领那份情）。`alpha = 1/historyLen` 两路同一条，谁都没有第二套权重式。
 * @param splitTail P3（2026-11-18）：true = 多挂**一条**读 `rtgi_nrd_viewz` 的边（pack 写的本帧
 *        线性视深；两路**共读同一张**，几何量与路无关）。false = 不挂（门关档那张附件不在图里，
 *        挂了 = 图编译报 unknown attachment）。🔴 与节点体那侧领不领那枚描述符**同一个** bool。
 */
export RgPassDesc rtgiNrdTemporalPassDesc(std::string_view momentsName, bool specPath,
	bool splitTail) {
	const auto names = rtgiNrdSignalNames(specPath);
	const auto passName = specPath ? kRtgiNrdTemporalSpecPassName : kRtgiNrdTemporalPassName;
	RgPassDesc pass{
		.name = std::string{passName}, .kind = RgPassKind::compute,
		.state = std::string{passName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_nrd_temporal.comp.slang 的 [numthreads(8,8,1)] 一致
			// sizeFrom = 自己的一阶矩输出（precheck 只要求命中一条 storageImageWrite；四张同 extent）。
			.sizeFrom = std::string{names.accum},
		},
		// 四条输出**一起**接（名单 = `kRtgiNrdTemporalOutputNames` 的同型 `_spec` 版，
		// 与节点体烘 mapping 同一份 = `rtgiNrdSignalNames`）。
		.outputs = {RgPassAttachment{.attachment = std::string{names.accum},
			.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{names.accum2},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{names.len},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{names.fast},
				.usage = RgUsage::storageImageWrite}},
		// 五条"本帧"输入在前（pack 刚写的四张 + 矩源），**四条历史边排最后**（跨帧读，逐字照
		// `decorateTaaPass` / `insertRestirTemporalPass` 那条），顺序 = `rtgiNrdHistNames` 的序
		// （= 节点体领采样槽与记 generation 的序）。
		.inputs = {
			RgPassAttachment{.attachment = std::string{names.radiance},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiNrdGuides0Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiNrdGuides1Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiNrdMotionName},
				.usage = RgUsage::sampleRead},
			// 本帧矩源（门关 = rtgi_fixed2 / 分通道档 = 本路那张方差，判点在参数上）。
			RgPassAttachment{.attachment = std::string{momentsName},
				.usage = RgUsage::sampleRead}}};
	// ── P3（2026-11-18）：本帧线性视深那条读边（`rtgi_nrd_viewz`，写者 = pack）──
	// 🔴 **只在分通道档挂**（判点 = 参数 `splitTail`，与节点体领不领那枚描述符**同一个** bool）：
	//   门关档那张附件**根本不存在**（它只进 `kRtgiNrdSplitTailRows`），多挂 = 图编译报
	//   unknown attachment（响亮）；反过来"节点体领了真槽而图边不在"= 布局不转换（要设备才看见）。
	// 🔴 两路 temporal **共读这一张**（几何量与"哪一路"无关）：给 spec 另来一张 = 同一份几何
	//   两份真相，两路的深度判据会各信各的。
	if (splitTail)
		pass.inputs.push_back(RgPassAttachment{.attachment = std::string{kRtgiNrdViewZName},
			.usage = RgUsage::sampleRead});
	// 🔴 **四张历史按路领**（P2b，2026-11-18）：spec 那一路读自己的四张 `_spec` 历史，
	//   与 diffuse 那四张**不同名、不共用图**（共用 = 两条链互相覆盖历史，动起来的拖影会串味，
	//   而 compile 照过、VVL 照静默）。名单只有一个来源 = `rtgiNrdHistNames(specPath)`；
	//   这里循环而不是写四条字面量，是因为**顺序**也要同源（节点体按同一个下标记 generation）。
	// 🔴 这四条边是各自那条 `history = true` 附件的**读前置豁免**的唯一来源：漏一条 = 编译期按
	//   「本帧没人写过它就读」报错（响亮失败，不是静默读到垃圾）。
	// ⚠ `hist_fast` 与 `hist_len` 不是"两枚计数所以可以省一枚"：hist_fast 的 `.rgb` 是慢历史
	//   裁剪的**界来源**，漏这条边同样当场红。
	for (const auto histName : rtgiNrdHistNames(specPath))
		pass.inputs.push_back(RgPassAttachment{.attachment = std::string{histName},
			.usage = RgUsage::sampleRead});
	return pass;
}

/**
 * `rtgi_nrd_adapter` 的图声明（门 `rtgi.nrd_external`）：pack 的三张 + depth → NRD ABI 三张。
 *
 * 输入 `rtgi_nrd_radiance` / `guides0` / `guides1` 是 pack 本帧刚写的 (eGeneral)，adapter 用
 * 标准 sampled descriptor（SRO）读 ⟹ 图侧声明 `sampleRead`。三张输出是 storage（eGeneral）。
 * depth 是 geometry 刚写的全分辨率深度，按角色反查名传入（同 pack/trace 的纪律）。
 */
export RgPassDesc rtgiNrdAdapterPassDesc(const std::string& depthName) {
	return RgPassDesc{
		.name = std::string{kRtgiNrdAdapterPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiNrdAdapterPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_nrd_adapter.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRtgiNrdViewZName},
		},
		.outputs = {
			RgPassAttachment{.attachment = std::string{kRtgiNrdViewZName},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRtgiNrdNormalRoughnessName},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRtgiNrdYCoCgName},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRtgiNrdSpecularYCoCgName},
				.usage = RgUsage::storageImageWrite}},
		.inputs = {
			RgPassAttachment{.attachment = std::string{kRtgiNrdRadianceName},
				.usage = RgUsage::sampleRead},
			// 两路出射 radiance：combined（O）在 radiance，specular 在 fixed2（外部尾把
			// `splitSpecular` 置 1，fixed2 写原始 specular 而不是二阶矩）。
			RgPassAttachment{.attachment = std::string{kRtgiFixed2Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiNrdGuides0Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiNrdGuides1Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store}}};
}

/**
 * `rtgi_nrd_external` 的图声明（门 `rtgi.nrd_external`）：一条图 pass 内部发 NRD 的多条
 * dispatch。输入用 `storageImageRead`（= eGeneral）而不是 `sampleRead`：NRD 的 descriptor-set
 * 后端按 GENERAL 声明 sampled/storage 两种绑定，图侧必须与它同布局；motion 是 NRD 会写回的
 * 可写输入，声明成 storageImageWrite（图只需保证 pack 的写先于本 pass）。
 */
export RgPassDesc rtgiNrdExternalPassDesc() {
	return RgPassDesc{
		.name = std::string{kRtgiNrdExternalPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiNrdExternalPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 节点体忽略 groups（NRD 自己的 grid 由 DispatchDesc 给）
			.sizeFrom = std::string{kRtgiNrdExternalOutName},
		},
		.outputs = {
			RgPassAttachment{.attachment = std::string{kRtgiNrdExternalOutName},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRtgiNrdSpecularOutName},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{kRtgiNrdMotionName},
				.usage = RgUsage::storageImageWrite}},
		.inputs = {
			RgPassAttachment{.attachment = std::string{kRtgiNrdViewZName},
				.usage = RgUsage::storageImageRead},
			RgPassAttachment{.attachment = std::string{kRtgiNrdNormalRoughnessName},
				.usage = RgUsage::storageImageRead},
			RgPassAttachment{.attachment = std::string{kRtgiNrdYCoCgName},
				.usage = RgUsage::storageImageRead},
			RgPassAttachment{.attachment = std::string{kRtgiNrdSpecularYCoCgName},
				.usage = RgUsage::storageImageRead}}};
}

/**
 * `rtgi_nrd_external_unpack` 的图声明（门 `rtgi.nrd_external`）：NRD 的 YCoCg 输出 → 线性 L，
 * 写 `rtgi_nrd_diffuse` 给 upsample。形态与自研 unpack 同（一入一出、半分辨率）。
 */
export RgPassDesc rtgiNrdExternalUnpackPassDesc() {
	return RgPassDesc{
		.name = std::string{kRtgiNrdExternalUnpackPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiNrdExternalUnpackPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},
			.sizeFrom = std::string{kRtgiNrdDiffuseName},
		},
		.outputs = {RgPassAttachment{.attachment = std::string{kRtgiNrdDiffuseName},
			.usage = RgUsage::storageImageWrite}},
		.inputs = {
			RgPassAttachment{.attachment = std::string{kRtgiNrdExternalOutName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiNrdSpecularOutName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kGBufferAlbedoName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kGBufferMetalRoughName},
				.usage = RgUsage::sampleRead}}};
}

/**
 * `rtgi_nrd_unpack` 的图声明：把第 3 轮 à-trous 的输出 `rtgi_diffuse` 逐字节抄进
 * `rtgi_nrd_diffuse`，给 `rtgi_upsample` 的 `g_diffuse` 读。
 *
 * 形态与第一刀逐字相同（一入一出、半分辨率、workgroup 8×8、不读 depth/normal）——本刀改的是
 * pack 与新增的 temporal，unpack 仍是那条恒等锚的出口端。
 */
/**
 * `rtgi_nrd_unpack` 的图声明。
 * @param splitTail 门合取（同节点体那个入参）。true = 多挂**三条**读边（`rtgi_diffuse_spec` =
 *        specular 那一路 à-trous 末轮的输出、`gbuffer_albedo`、`gbuffer_metalrough` = 重建出射要按
 *        块左上乘回材质）；false = 一条都不挂 —— 门关档那张 shader 分支根本不进这三条输入，
 *        多挂 = 三条白 barrier，而"边在而没人读"正是本仓登记的假绿形态（附件条数的门控用例因此
 *        有反向半边）。
 *        🔴 三条的写者都在本 pass 之前（`rtgi_diffuse_spec` 由 `rtgi_atrous2_spec` 写、G-buffer 由
 *        geometry 写），所以布局链靠图上的先后序成立，不需要额外声明。
 */
export RgPassDesc rtgiNrdUnpackPassDesc(bool splitTail, bool wetSpecFilter) {
	RgPassDesc out{
		.name = std::string{kRtgiNrdUnpackPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiNrdUnpackPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_nrd_unpack.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRtgiNrdDiffuseName},
		},
		.outputs = {RgPassAttachment{.attachment = std::string{kRtgiNrdDiffuseName},
			.usage = RgUsage::storageImageWrite}},
		.inputs = {RgPassAttachment{.attachment = std::string{kRtgiDiffuseName},
			.usage = RgUsage::sampleRead}}};
	if (splitTail) {
		// 顺序 = SPV 里的 binding 2/3/4（specular → albedo → metalrough），与节点体那张按名烘的
		// mapping 各自独立但同源（号不承重、**在不在**承重，逐字同 pack 的 hitdist 那条注释）。
		// 🔴 第 2 步之前这一枚指的是 `rtgi_fixed2`（= resolve 本帧写的、**未过滤**的 specularDemod），
		// 那时两路滤波还没接上，出口先把口径做对（能判"有没有双乘 albedo 的暗边"）。现在两路都过了
		// à-trous，读的是**本路末轮的输出** `rtgi_diffuse_spec`；`rtgi_fixed2` 在本档的读者只剩 pack。
		// 🔴 specular 那一路读哪张 = `rtgiNrdSpecFilteredName(wetSpecFilter)`（**唯一**选名点，
		//   节点体 `RtgiNrdUnpack` 领槽吃同一个返回值）。能力组开 = 读后置滤波的输出，
		//   关 = 读三轮的输出。这里再写一份 `wetSpecFilter ? ... : ...` 就是第二个真相源。
		for (const auto name : {rtgiNrdSpecFilteredName(wetSpecFilter),
				std::string_view{kGBufferAlbedoName}, std::string_view{kGBufferMetalRoughName}})
			out.inputs.push_back(RgPassAttachment{.attachment = std::string{name},
				.usage = RgUsage::sampleRead});
	}
	return out;
}

/**
 * 帧末**四**条历史提交（`atrous0 输出 → hist`、`accum2 → hist2`、`len → hist_len`、
 * `fast → hist_fast`；第三条是第六刀，第四条是 M2）。
 *
 * 🔴 **第一条的源在递归那一刀（2026-11-15，`docs/denoiser_mechanism_spec.md` §2）从 `rtgi_nrd_accum`
 * 换成了 `rtgiNrdRecursionOutName`（= à-trous 第 0 轮的输出）**：temporal 的**颜色历史**从此读
 * "上一帧已经过一轮空间滤波的那一份"，而**矩历史（第二条）照旧读未滤波的 `rtgi_nrd_accum2`**
 * （SVGF 的矩历史 = 未滤波积分矩）。三张**目的端**都没换 ⟹ `kRtgiNrdHistNames` 与节点体那三枚
 * generation 判据**一字未改**（"历史同生同死"这条不变；M2 把它从三枚涨到四枚，见下面那条表）。
 * 源为什么落在一张**两条尾共用**的附件上：第 0 轮的输出既要喂第 1 轮、又要跨帧，给它换名 =
 * 三轮 outName 与 round 1 的 prevName 全要跟着分叉，而那三条 pass 是两条尾共用的（一份 SPV，
 * `denoiser_completion_plan.md` §1 结构事实 1）。"哪一轮"的唯一落点 =
 * `render_graph.cppm::kRtgiNrdRecursionRound`，装饰器与节点体各自从它取值，两侧不许再各写一个 0。
 *
 * 放图末使本帧所有对三张输出的读（à-trous 三轮读 accum；accum2 今天只有 hist2 读；len 今天只有
 * hist_len 读）先于提交完成；下一帧的跨帧读由 history 的帧首 barrier 建立依赖。两端同格式、
 * 同半分辨率 ⟹ `recordBlitPass` 走 1:1 拷贝（不是缩放，缩放就不是「提交历史」了）。逐字照
 * `kRtgiCommitPassName` / `kRtgiCommit2PassName` 那一对的形态。
 *
 * 🔴 配对关系由 `RgHistoryCommit` 这个**三元组**表达（pass 名 + 源 + 目的住同一个元素），而不是
 * 两段字面量 —— 第二刀只有一条时错位无从发生，第三刀涨到两条之后，「commit 把 accum2 提交进
 * hist」这种错位**不会崩、不会报错**，只会让 m2 的历史变成 accum 的历史（一个 L 的 EMA 去喂
 * L² 的差），而画面照动。三元组 + 一个循环在类型上不给这个机会（先例 = `kRestirCommits`）。
 *
 * ⚠ 第六刀把表涨到三条之后多了一种**新**的错位形态：`len → hist2`（把整数计数提交进二阶矩的历史）。
 * 它**不会**被编译期⑤拒（hist2 仍有写者）、也不会被 VVL 拦（同 extent），只会在 1:1 blit 时按
 * 两端各自的格式解释那 16 位——所以下面那条「每条 commit 源/目的同格式」的 static_assert 是这条
 * 错位唯一的机器判据（len 与 hist2 分属 signal / moment 两档，一错就红）。
 *
 * 🔴 **blit 档不进 pass 词表**（与 `rtgi_commit` / `rtgi_commit2` / `restir_commit*` /
 * `ddgi_commit_*` 同一条纪律）：词表管的是 compute/draw 的 state 名，blit 不查它。
 */
constexpr std::array<RgHistoryCommit, 4> kRtgiNrdCommits{{
	{kRtgiNrdCommitPassName, rtgiNrdRecursionOutName(), kRtgiNrdHistName},
	{kRtgiNrdCommit2PassName, kRtgiNrdAccum2Name, kRtgiNrdHist2Name},
	{kRtgiNrdCommitLenPassName, kRtgiNrdLenName, kRtgiNrdHistLenName},
	// M2 的第四条：快历史 → 它自己的跨帧存档。**排在最后**，与 `kRtgiNrdHistNames` 的序一致。
	// 它存在本身就是「快历史是一条独立支线」的证据：省掉它（让快历史每帧从本帧重起）会让
	// `rtgi_nrd_hist_fast` 变成「history=true 却本帧没人写」⟹ 编译期那条读前置校验直接红。
	{kRtgiNrdCommitFastPassName, kRtgiNrdFastName, kRtgiNrdHistFastName}}};

// 🔴 **每条 commit 的源与目的必须同格式**（第四刀起才有这条，因为第四刀才有两种格式）。
// 1:1 blit 的前提就是两端同格式同 extent：不同格式时 `recordBlitPass` 要么走缩放路径、
// 要么由驱动做隐式格式转换 —— 那已经不是「提交历史」，而是「每帧给历史重编码一次」。
// 而这件事**不会**在运行期响（VVL 对同 size 的 format-conversion blit 只在 VK_EXT_
// extended_dynamic_state3 之类的前提下才管），只会让累积值每帧被量化一遍，症状是"历史
// 收敛但抖"。判据吃的是上面那张表，所以新增一档若忘了写格式，这里立刻红。
// 查不到名字时 `rtgiNrdFormatOf` 返回空串 —— 两条空串相等会让本判据**恒真**，故同一条
// 断言里先要求两端都查得到（反向半边，不是防御性写法）。
static_assert(std::ranges::all_of(kRtgiNrdCommits, [](const RgHistoryCommit& c) {
	const auto src = rtgiNrdFormatOf(c.source);
	const auto dst = rtgiNrdFormatOf(c.destination);
	return !src.empty() && !dst.empty() && src == dst;
}),
	"kRtgiNrdCommits 每条的源与目的必须**同格式**（1:1 blit 的前提），且两个名字都必须在 "
	"kRtgiNrdAttachmentRows 里申报过（否则本判据退化成恒真）");

/**
 * specular 那一路的**四**条历史提交（P2b 第 2 步，门 `rtgi.nrd_split_tail`）。
 *
 * 与上面那张表**同型、同序、不同名**（四对源/目的各自成三元组，判据同一条：错位不崩不报错，
 * 只会让 spec 的颜色历史里装 diffuse 的滤波结果）。第一条的源同样从 `kRtgiNrdRecursionRound`
 * 那一轮取（两路同一个轮次，理由见 `rtgiNrdRecursionOutSpecName`）。
 *
 * 🔴 **分成第二张表**而不并进 `kRtgiNrdCommits`：那张表四条恒发（只要尾在），本表四条只在
 *    分通道档发——并进一张就得让循环体判门，而"循环体里判门"正是 `:decorate_rtgi_nrd` 头注释
 *    第 ① 条要避开的形态（判「门关逐位不变」要逐行读 if）。条数与源/目的的名字都由
 *    `kRtgiNrdSplitTailRows` 那四张 history 行推出来，两侧不许各写一份。
 * ⚠ 本表**不共用** diffuse 那四条的目的端：共用 = diffuse 的历史每帧被 spec 写两次。
 */
constexpr std::array<RgHistoryCommit, 4> kRtgiNrdCommitsSpec{{
	{kRtgiNrdCommitSpecPassName, rtgiNrdRecursionOutSpecName(), kRtgiNrdHistSpecName},
	{kRtgiNrdCommit2SpecPassName, kRtgiNrdAccum2SpecName, kRtgiNrdHist2SpecName},
	{kRtgiNrdCommitLenSpecPassName, kRtgiNrdLenSpecName, kRtgiNrdHistLenSpecName},
	{kRtgiNrdCommitFastSpecPassName, kRtgiNrdFastSpecName, kRtgiNrdHistFastSpecName}}};

// 🔴 同一条「源与目的同格式 + 两个名字都查得到」的判据，本表**单独判一次**（上面那条只覆盖
//    diffuse 四条）。反向半边尤其承重：本表的名字全部住在第三张附件表里，那条判据若在
//    `rtgiNrdFormatOf` 少扫一张表时静默退化，这里就是它唯一的落点。
static_assert(std::ranges::all_of(kRtgiNrdCommitsSpec, [](const RgHistoryCommit& c) {
	const auto src = rtgiNrdFormatOf(c.source);
	const auto dst = rtgiNrdFormatOf(c.destination);
	return !src.empty() && !dst.empty() && src == dst;
}),
	"kRtgiNrdCommitsSpec 每条的源与目的必须**同格式**，且两个名字都必须在 "
	"kRtgiNrdSplitTailRows 里申报过（否则本判据退化成恒真）");

/**
 * 把 NRD 历史提交追加到图末（门 `rtgi.nrd_shape` 且 `restir` 时由 `appendRtgiDenoiseTail` 调，
 * 位置在 `restirCommits()` 那七条**之后**）。
 *
 * 🔴 它们**不在** `restirCommits()` 那张表里，是刻意的：那张表按 `spatial` 换源、七条同生同死
 * （都是 ReSTIR reservoir 面），而这**四**条由**另一枚门** `rtgi.nrd_shape` 决定、源是去噪尾的
 * accum / accum2 / len / fast。并进那张表 = 「spatial 换档」与「nrd 开关」两件不相干的事共用一个判点，
 * 而 nrd 尾的 accum 在 spatial 换档时**不该**跟着换。
 * @param splitTail P2b 第 2 步：true = 再追加 specular 那一路的**四**条（同一条 1:1 形态、
 *        源与目的都换 `_spec` 那张）。false = 一条都不加（门关/外部/出厂三档的图末与 P2a 逐字同）。
 *        🔴 判点与 `appendRtgiNrdAttachments` 的 `splitTail` **同一个值**（同一个折好的合取）：
 *        附件申报了而 commit 没发 = 「history=true 本帧没写者」⟹ compile 当场拒（响亮）；
 *        反过来 commit 发了而附件没申报 = 图编译报 unknown attachment（也响亮）。两种都堵得住，
 *        所以这里真正要防的是第三种：**目的端接错路**（spec 的 commit 写进 diffuse 的 hist），
 *        那个由上面那条 static_assert + 表本身的三元组形态堵。
 */
export void appendRtgiNrdCommits(RgGraphDesc& desc, bool splitTail) {
	auto appendAll = [&](const auto& commits) {
		for (const auto& c : commits)
			desc.passes.push_back(RgPassDesc{
				.name = std::string{c.passName}, .kind = RgPassKind::blit,
				.outputs = {RgPassAttachment{.attachment = std::string{c.destination},
					.usage = RgUsage::transferWrite}},
				.inputs = {RgPassAttachment{.attachment = std::string{c.source},
					.usage = RgUsage::transferRead}}});
	};
	appendAll(kRtgiNrdCommits);
	if (splitTail)
		appendAll(kRtgiNrdCommitsSpec);
}

}  // namespace RGL
