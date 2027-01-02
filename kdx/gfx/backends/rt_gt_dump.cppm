module;
export module rt_gt:dump;
import kdxfmt;
import kdxglm;

/**
 * rt_gt 的**产物落盘与可观测性分区**（接口分区，仅兄弟分区 `:impl` import；外部 import rt_gt
 * 拿不到，公开面一个名字都不多——先例 = rtgi_bake:dump 的拆法）。
 *
 * 🔴 这条缝按**职责边界**切，不是按行数找空位：本分区回答的问题是"命中事实怎么变成磁盘上的
 * 判据载体 + 人读的一行"（失效形态 = IO 失败 / 文件名拼错 / 汇总口径漂），而 `:impl` 回答的是
 * "GPU 上怎么把命中追出来"（失效形态 = 分配 / barrier / SBT / pipeline 创建）。两侧红了之后的
 * 排查路径完全不同，把两件事写在一个文件里的代价是"红了之后先要读两百行才知道该往哪边看"。
 *
 * ## 落盘契约（本分区是它的唯一执行者，契约本身在别处）
 *
 * 两份 bin 与探针**逐字节同布局**，这是本刀判据成立的前提：
 *  · `rt_gt_hits.bin` = `RtgiProbeHit` 数组的 dump，**与 `rtgi_probe_hits.bin` 同布局**
 *    ⟹ 现成的闭式判据 `imgqa rtgi-hits` 原样吃，不需要新写一份判据消费者；
 *  · `rt_gt_rays.bin` = `RtgiProbeRay` 数组，与 hits **成对同序**（闭式侧要吃"命中事实 +
 *    对应射线"，逐像素的 dirY 是算闭式距离的输入）。
 * 结构体直存，不写文本格式——布局由反射生成物两侧同源钉死（`sizeof` / 逐字段 `offsetof` 的
 * `static_assert` 在生成物里自带），再抄一份文本格式就是给同一个契约开第三个真相源。
 *
 * 🔴 两件全走 `writeIfChanged`（**内容变了才换文件**，不加"要不要落盘"的开关）：门开态每次启动
 * 都跑到这里，而重复启动内容本就相同 ⟹ 静默跳过，磁盘与 mtime 都不动。完整因果 →
 * `git:docs/rtgi批2_场景TLAS.md` §1.8（刀 4 立的理由，本刀原样继承，不重述）。
 */

import rt_gt;     // clang 不给 partition 单元隐式 import 主接口——必须显式（RtGtInput 经它可见）
import rtgi_probe;  // RtgiProbeRay / RtgiProbeHit / ProbeStats / probeInstanceColor（IO 走 file_io）
import rt_gt_sky_math;                 // GtSkyStats / gtSkyCellFloats（天空项的自洽读数）
import rt_gt_sky_types_generated;      // RtGtSkySample（采样表落盘，独立可见性参考的输入）
import rtgi_probe_grid_types_generated;  // RtgiProbeGridCell（天空项 cell 与烘焙同布局）
import kdxstd;
import file_io;   // 文件 IO 唯一出口（内容变了才换文件 / 整读）
import kdxlogger;

namespace Knodax {

namespace {

/** 把一块 POD 数组按字节看（两份 bin 走 `writeIfChanged` 用；布局由反射生成物两侧同源钉死）。 */
template <typename T>
std::span<const std::byte> asBytes(const std::vector<T>& v) {
	return {reinterpret_cast<const std::byte*>(v.data()), v.size() * sizeof(T)};
}

}  // namespace

/** 一次落盘的成果（进汇总行：让人一眼看出这次是真写了还是内容没动）。 */
struct GtDumpResult {
	std::string failed;     ///< 失败文件名串（空格分隔），空 = 全部成功
	uint32_t written = 0;   ///< 内容变化 ⟹ 真的换了文件的件数
	uint32_t skipped = 0;   ///< 内容逐字节相同 ⟹ 旧文件原样保留（mtime 不动）的件数
	uint64_t raysBytes = 0; ///< `rt_gt_rays.bin` 的字节数（**本次要写的量**，与是否换文件无关）
	uint64_t hitsBytes = 0; ///< `rt_gt_hits.bin` 的字节数（同上）
};

/**
 * 落两份原始事实（rays + hits）。🔴 文件名与探针那两份**只差前缀**，布局逐字节相同——
 * 对拍判据吃的就是"同布局、不同派发路径"这两份东西。
 *
 * 债-164：GPU 吃的是 RT 原点空间的射线；本函数在落盘边界把 `rtOrigin` 加回射线原点
 * （double 相加后收窄），使 `rt_gt_rays.bin` 与 `rtgi_probe_rays.bin` / `rtgi_grid_rays.bin`
 * 的坐标契约保持一致（都是绝对层）。方向与 distanceT 平移不变。
 * @param rtOrigin RT 原点（= `RtGtInput::rtOrigin`）
 * @return 失败清单 + 写入/跳过计数 + 两份 bin 的字节数（汇总行要报字节数，不是只报文件名）
 */
GtDumpResult dumpGtOutputs(const std::vector<RtgiProbeRay>& rays,
	const std::vector<RtgiProbeHit>& hits, const glm::dvec3& rtOrigin) {
	GtDumpResult out;
	out.raysBytes = static_cast<uint64_t>(asBytes(rays).size());
	out.hitsBytes = static_cast<uint64_t>(asBytes(hits).size());
	std::vector<RtgiProbeRay> absoluteRays = rays;
	for (auto& ray : absoluteRays) {
		ray.originX = static_cast<float>(static_cast<double>(ray.originX) + rtOrigin.x);
		ray.originY = static_cast<float>(static_cast<double>(ray.originY) + rtOrigin.y);
		ray.originZ = static_cast<float>(static_cast<double>(ray.originZ) + rtOrigin.z);
	}
	// 两件共用一个 changed 出参：每次调用都先被重置，读的是"这一次"的结果，不会串味。
	bool changed = false;
	const auto tally = [&](const char* name, bool ok) {
		if (!ok)
			out.failed += std::string(name) + " ";
		else
			++(changed ? out.written : out.skipped);
	};
	tally("rt_gt_rays.bin", file_io::writeIfChanged("rt_gt_rays.bin", asBytes(absoluteRays), changed));
	tally("rt_gt_hits.bin", file_io::writeIfChanged("rt_gt_hits.bin", asBytes(hits), changed));
	return out;
}

/**
 * 打汇总行（INFO，恒打）+ 两条场景无关的 WARN。
 *
 * 🔴 **这一行是本刀的主要可观测产物**：本项目里"加了东西但没人看得见"等于没加，所以它必须
 * 能在日志里 grep 到（前缀 `rtgt:`，与探针的 `rtgi: probe` 区分开——两条派发路径各自的读数
 * 混在一行里，对拍时反而分不清是谁的）。行的内容按"判据要读什么"排：射线数 / 命中 / miss /
 * 两份落盘文件的**名字与字节数** / 耗时。
 *
 * WARN 只在**场景无关**的坏形态上响（门开冒烟要求 warnings=0，恒响的警告等于没有警告）：
 *  ① 全空 = 射线根本没打出去 / SBT 接错 / TLAS 是空的（目检一张"全是背景"的图骗得过人，
 *     骗不过这条）；
 *  ② 命中的 instanceIndex 越出实例数组 = TLAS 排布或句柄接错。
 * 闭式对拍**不做成 WARN**（"y=0 是地面"是 proc_scene 的场景事实，出厂 bistro 档不成立）：
 * 读汇总行 + 直方图对账，期望值的出处住在 `probePlaneDistance`（相机配置 + 地面平面的解析式）。
 * 与探针同一条口径，两条派发路径的读数因此可以并排读。
 * @param s 统计量（接口纯函数 `analyzeProbeHits` 的产物，与探针**同一个函数**）
 * @param instanceCount TLAS 实例数（越界判据的上界）
 * @param elapsedMs 本次 run 的耗时（毫秒）
 * @param dumped 落盘成果（文件名与字节数进本行）
 */
void logGtSummary(const ProbeStats& s, uint32_t instanceCount, double elapsedMs,
	const GtDumpResult& dumped) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	logger->info("rtgt: GT {} rays / hits={} miss={} / 落盘 rt_gt_rays.bin {} B + "
		"rt_gt_hits.bin {} B（与 rtgi_probe_hits.bin 同布局，可对拍）/ 写入 {} / 内容未变跳过 {}"
		" / 耗时 {:.2f} ms",
		s.total, s.hits, s.misses, dumped.raysBytes, dumped.hitsBytes,
		dumped.written, dumped.skipped, elapsedMs);
	// 与探针同口径的对账读数（闭式 + 直方图）：两条派发路径的 center / planeMatch 应当**逐位相同**，
	// 这一行就是拿来并排比的那两个数。miss 的 instanceIndex 是 0xFFFFFFFF 哨兵（不进直方图）。
	logger->info("rtgt: GT center idx={} t={:.4f}m 闭式y0={} Δ={:.4f}m / planeMatch={} (distinct idx={})"
		" / dominant={} ({} 像素) / distinct idx={}",
		s.centerInstance, s.centerMeasured,
		s.centerExpectedValid ? fmt::format("{:.4f}", s.centerExpected) : std::string("不适用"),
		s.centerExpectedValid ? std::abs(s.centerMeasured - s.centerExpected) : 0.0f,
		s.planeMatches, s.planeMatchDistinct, s.topIndex, s.topCount, s.histogram.size());
	if (s.hits == 0u)
		logger->warn("rtgt: GT 命中**全空**（{} 条射线一条不中）——SBT 接错 / pipeline 追的是空的 "
			"TLAS / 射线没打出去，而画面照样能'看着像一片背景'，目检骗得过、这条骗不过", s.total);
	if (s.outOfRange > 0u)
		logger->warn("rtgt: GT 有 {} 条命中的 instanceIndex 越出 TLAS 实例数组（上界 {}）——"
			"决定 A 的稠密排布被破坏，或 closest-hit 的 InstanceIndex() 语义与探针不一致",
			s.outOfRange, instanceCount);
}

// ─────────────────────────────────────────────────────────────────────────────
// 刀 6-B：探针天空项的三份产物
// ────────────────────────────────────────────────────────────────────────────

/** 天空项落盘的成果（进汇总行；字段口径同 `GtDumpResult`，只是多了第三份 bin）。 */
struct GtSkyDumpResult {
	std::string failed;       ///< 失败文件名串（空格分隔），空 = 全部成功
	uint32_t written = 0;     ///< 内容变化 ⟹ 真的换了文件的件数
	uint32_t skipped = 0;     ///< 内容逐字节相同 ⟹ 旧文件原样保留（mtime 不动）的件数
	uint64_t probesBytes = 0; ///< `rt_gt_sky_probes.bin` 的字节数
	uint64_t cellsBytes = 0;  ///< `rt_gt_sky_cells.bin` 的字节数
	uint64_t unoccBytes = 0;  ///< `rt_gt_sky_cells_unocc.bin` 的字节数
	uint64_t hitsBytes = 0;   ///< `rt_gt_sky_hits.bin` 的字节数
	uint64_t samplesBytes = 0; ///< `rt_gt_sky_samples.bin` 的字节数
	uint64_t analyticBytes = 0; ///< `rt_gt_sky_analytic.bin` 的字节数
};

/**
 * 落三份天空项产物。🔴 文件名与烘焙那三份**只差前缀**：
 *  · `rt_gt_sky_probes.bin` ↔ `rtgi_grid_probes.bin`（12B/探针，可直接逐记录对读）；
 *  · `rt_gt_sky_cells*.bin`  ↔ `rtgi_grid_cells_r*.bin`（108B/探针，同一 `RtgiProbeGridCell`）。
 * 于是"GT 的天空项"与"烘焙漏掉的天空项"之间的比较不需要任何格式转换——那正是本刀要出的读数。
 * @param probes 探针坐标展平（3×float32 每枚，调用方保证长度 = 探针数×3）
 * @param cells 真实遮挡通路的 cell（逐探针）
 * @param unocc 全 miss 自证通路的 cell（逐探针）
 * @return 失败清单 + 写入/跳过计数 + 三份 bin 的字节数
 */
GtSkyDumpResult dumpGtSkyOutputs(const std::vector<float>& probes,
	const std::vector<RtGtSkySample>& samples, const std::vector<float>& analytic,
	const std::vector<RtgiProbeGridCell>& cells, const std::vector<RtgiProbeGridCell>& unocc,
	const std::vector<uint32_t>& hitInst) {
	GtSkyDumpResult out;
	out.probesBytes = static_cast<uint64_t>(probes.size() * sizeof(float));
	out.cellsBytes = static_cast<uint64_t>(asBytes(cells).size());
	out.unoccBytes = static_cast<uint64_t>(asBytes(unocc).size());
	out.hitsBytes = static_cast<uint64_t>(asBytes(hitInst).size());
	out.samplesBytes = static_cast<uint64_t>(asBytes(samples).size());
	out.analyticBytes = static_cast<uint64_t>(analytic.size() * sizeof(float));
	// 三件共用 changed：每次调用都被 writeIfChanged 重置，读的是"这一次"的结果。
	bool changed = false;
	const auto tally = [&](const char* name, bool ok) {
		if (!ok)
			out.failed += std::string(name) + " ";
		else
			++(changed ? out.written : out.skipped);
	};
	tally("rt_gt_sky_probes.bin", file_io::writeIfChanged("rt_gt_sky_probes.bin", asBytes(probes), changed));
	tally("rt_gt_sky_cells.bin", file_io::writeIfChanged("rt_gt_sky_cells.bin", asBytes(cells), changed));
	tally("rt_gt_sky_cells_unocc.bin",
		file_io::writeIfChanged("rt_gt_sky_cells_unocc.bin", asBytes(unocc), changed));
	tally("rt_gt_sky_hits.bin", file_io::writeIfChanged("rt_gt_sky_hits.bin", asBytes(hitInst), changed));
	// 采样表（全探针共用）：闭式侧/独立可见性参考要**同一张表**才能把"求积噪声"消掉，
	// 只留下可见性这一项可判（判据 → tools/imgqa 的 gt-sky-visibility）。
	tally("rt_gt_sky_samples.bin",
		file_io::writeIfChanged("rt_gt_sky_samples.bin", asBytes(samples), changed));
	// 解析天空 SH9（9 系数 × RGB，27 float）：L1 辐照度域读数要用它算 GT 自己的求积误差
	// （无遮挡臂 vs 精确积分），那是 L1 阈值的下界。调用方已展平（本分区不碰 glm 类型）。
	tally("rt_gt_sky_analytic.bin",
		file_io::writeIfChanged("rt_gt_sky_analytic.bin", asBytes(analytic), changed));
	return out;
}

/**
 * 打天空项汇总行（INFO，恒打）+ 四条坏形态 WARN。
 *
 * 🔴 这一行是本刀交付的主要可观测产物：它同时给出**物理读数**（遮挡后天空 c0 的 min/mean/max
 * 与无遮挡值、逐探针比值区间）与**仪器自检**（GPU 自证臂 vs CPU 同表、CPU 同表 vs 解析积分）。
 * 前者是债-172 的第一个读数，后者决定这个读数能不能信。
 *
 * WARN 只在"不看就知道坏了"的形态上响（门开冒烟要求 warnings=0）：
 *  ① 自证臂与 CPU 同表的偏差 > 1e-3（归一化到 c0）——上传/索引/SH 基/写格接错；
 *  ② 遮挡后/无遮挡 c0 的比值 > 1——权重或"命中当天空"这类符号错（物理上不可能）；
 *  ③ 该比值**全部** ≈ 1——TLAS 没接上或射线全被当 miss（本刀的正向锚点：proc 场景的探针
 *     下方有几何，天空项必然被遮掉一部分）；
 *  ④ cell 里出现 NaN/Inf。
 * @param s 自洽统计（`rt_gt_sky_math` 的纯函数产物）
 * @param samples 每探针样本数 R（进日志，便于和落盘 cell 文件名/采样器参数对账）
 * @param quadMaxRel CPU 同表 vs 解析 `projectRadianceSH9` 的最大相对偏差（归一化到 c0）
 * @param c0Sampled CPU 同表累加的 c0 亮度（**无遮挡**；与解析值并排读 = 求积误差的方向与量级）
 * @param c0Analytic `projectRadianceSH9` 的 c0 亮度（无遮挡；独立实现的对照值）
 * @param dumped 落盘成果
 * @param elapsedMs 本次 run 的耗时（毫秒）
 */
void logGtSkySummary(const GtSkyStats& s, const GtSkyReplayStats& replay, uint32_t samples,
	double quadMaxRel, double c0Sampled, double c0Analytic, const GtSkyDumpResult& dumped,
	double elapsedMs) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	logger->info("rtgt sky: 探针 {} / 样本 R={} / 落盘 probes {} B + samples {} B + cells {} B + "
		"unocc {} B + hits {} B + analytic {} B / 写入 {} / 内容未变跳过 {} / "
		"自证(GPU 全miss vs CPU 同表) max rel={:.2e} / "
		"遮挡重放(CPU 吃 GPU 命中事实) max rel={:.2e}（miss {} / hit {} 样本）/ "
		"求积误差(CPU 同表 vs 解析) max rel={:.2e} / 无遮挡 c0 解采样={:.4f} 解析={:.4f} / "
		"c0 遮挡后 min/mean/max={:.4f}/{:.4f}/{:.4f}（无遮挡 {:.4f}，比值 {:.4f}..{:.4f}）/ "
		"全零 cell={} / 耗时 {:.2f} ms",
		s.probes, samples, dumped.probesBytes, dumped.samplesBytes, dumped.cellsBytes,
		dumped.unoccBytes, dumped.hitsBytes, dumped.analyticBytes, dumped.written, dumped.skipped,
		s.selfCheckMaxRel, replay.maxRel,
		replay.missSamples, replay.hitSamples, quadMaxRel, c0Sampled, c0Analytic, s.c0Min,
		s.c0Mean, s.c0Max, s.unoccC0, s.ratioMin, s.ratioMax, s.zeroCells, elapsedMs);
	if (s.probes == 0u) {
		logger->warn("rtgt sky: 读回与统计的探针数为 0——dispatch 没跑 / cell 读回长度不对 / "
			"探针网格配置是空，本行之外的读数都不可用");
		return;
	}
	if (s.selfCheckMaxRel > 1e-3)
		logger->warn("rtgt sky: **自证臂没对上**——GPU 全 miss 的 cell 与 CPU 对同一张采样表的累加"
			"最大相对偏差 {:.2e}（阈值 1e-3，归一化到 c0）。查上传/索引/SH 基/写格，"
			"这一条红了就不是浮点噪声", s.selfCheckMaxRel);
	if (replay.probes == 0u || replay.maxRel > 1e-3)
		logger->warn("rtgt sky: **遮挡臂重放没对上**——CPU 吃 GPU 交出的命中事实重算天空项，与 GPU "
			"cell 的最大相对偏差 {:.2e}（阈值 1e-3；probes={}）——命中判定/实例下标/遮挡后权重"
			"有一段错了，这一条红了不是浮点噪声", replay.maxRel, replay.probes);
	if (s.ratioMax > 1.0 + 1e-4)
		logger->warn("rtgt sky: 遮挡后 c0 / 无遮挡 c0 的最大比值 {:.4f} > 1——遮挡只会减能量，"
			"越界说明权重或'命中当天空'的判据错了", s.ratioMax);
	if (s.ratioMin >= 1.0 - 1e-6)
		logger->warn("rtgt sky: 全部探针的遮挡后 c0 都等于无遮挡 c0（比值 {:.6f}）——TLAS 没接上、"
			"射线全 miss、或命中被当成了天空；本刀的正向锚点是'探针下方有几何 ⟹ 必然有遮挡'",
			s.ratioMin);
	if (s.badCells > 0u)
		logger->warn("rtgt sky: {} 枚探针的 cell 含 NaN/Inf 分量——求交/归一化坏了，"
			"别把它当'值很小'读", s.badCells);
}

// ─────────────────────────────────────────────────────────────────────────────
// 刀 6-C：命中面项（单次弹射）的三份产物
// ────────────────────────────────────────────────────────────────────────────

/** 命中面项落盘的成果。 */
struct GtBounceDumpResult {
	std::string failed;       ///< 失败文件名串（空格分隔），空 = 全部成功
	uint32_t written = 0;     ///< 内容变化 ⟹ 真的换了文件的件数
	uint32_t skipped = 0;     ///< 内容逐字节相同 ⟹ 旧文件保留的件数
	uint64_t cellsBytes = 0;  ///< `rt_gt_bounce_cells.bin` 的字节数
	uint64_t hitsBytes = 0;   ///< `rt_gt_bounce_hits.bin` 的字节数
	uint64_t totalBytes = 0;  ///< `rt_gt_cells.bin`（命中面 + 天空）的字节数；0 = 没天空可加
};

/**
 * 落三份（天空 cell 给了才落总传输）：`rt_gt_bounce_cells.bin` / `rt_gt_bounce_hits.bin` /
 * `rt_gt_cells.bin`。全部 `writeIfChanged`（内容不变不重写）。
 * @param cells 命中面 cell（逐探针）
 * @param hits 逐样本命中事实（探针主序 × R）
 * @param total 命中面 + 天空（逐探针同序）；空 = 不落总传输
 * @return 失败清单 + 写入/跳过计数 + 三份 bin 的字节数
 */
GtBounceDumpResult dumpGtBounceOutputs(const std::vector<RtgiProbeGridCell>& cells,
	const std::vector<uint32_t>& hits, const std::vector<RtgiProbeGridCell>& total) {
	GtBounceDumpResult out;
	out.cellsBytes = static_cast<uint64_t>(asBytes(cells).size());
	out.hitsBytes = static_cast<uint64_t>(asBytes(hits).size());
	out.totalBytes = static_cast<uint64_t>(asBytes(total).size());
	bool changed = false;
	const auto tally = [&](const char* name, bool ok) {
		if (!ok)
			out.failed += std::string(name) + " ";
		else
			++(changed ? out.written : out.skipped);
	};
	tally("rt_gt_bounce_cells.bin",
		file_io::writeIfChanged("rt_gt_bounce_cells.bin", asBytes(cells), changed));
	tally("rt_gt_bounce_hits.bin", file_io::writeIfChanged("rt_gt_bounce_hits.bin", asBytes(hits), changed));
	if (!total.empty())
		tally("rt_gt_cells.bin", file_io::writeIfChanged("rt_gt_cells.bin", asBytes(total), changed));
	return out;
}

/**
 * 打命中面项汇总行（INFO，恒打）+ 四条坏形态 WARN。
 *
 * 这一行同时给出**物理读数**（命中面 c0 的 min/mean/max）与**两条自检**：
 *  ① CPU 吃 GPU 命中事实重放 vs GPU cell（紧累加；抓"取错颜色/取错方向/命中当 miss"）；
 *  ② 与烘焙高档 cells 的跨路径对账（同一批方向/颜色/归一化，差别应只有浮点求和）。
 * @param s 重放读数
 * @param samples 每探针方向数 R
 * @param instanceCount 颜色表长度
 * @param bakeMaxRel 与烘焙高档 cells 的最大相对偏差；< 0 = 没找到对照文件（跳过）
 * @param dumped 落盘成果
 * @param elapsedMs 本次 run 的耗时（毫秒）
 */
void logGtBounceSummary(const GtBounceStats& s, uint32_t samples, uint32_t instanceCount,
	double bakeMaxRel, const GtBounceDumpResult& dumped, double elapsedMs) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	const std::string bakeText = bakeMaxRel < 0.0 ? std::string("未找到对照（跳过）")
		: fmt::format("{:.2e}", bakeMaxRel);
	logger->info("rtgt bounce: 探针 {} / 方向 R={} / 实例颜色 {} / 落盘 cells {} B + hits {} B + "
		"总传输 {} B / 写入 {} / 内容未变跳过 {} / 重放 max rel={:.2e}（miss {} / hit {} / 越界 {}）"
		" / 与烘焙高档 surface cells max rel={} / c0 min/mean/max={:.4f}/{:.4f}/{:.4f} / 耗时 {:.2f} ms",
		s.probes, samples, instanceCount, dumped.cellsBytes, dumped.hitsBytes,
		dumped.totalBytes, dumped.written, dumped.skipped, s.maxRel, s.missSamples, s.hitSamples,
		s.outOfRange, bakeText, s.c0Min, s.c0Mean, s.c0Max, elapsedMs);
	if (!dumped.failed.empty())
		logger->warn("rtgt bounce: 落盘失败（{}）——判据没东西可读，检查 CWD 可写", dumped.failed);
	if (s.probes == 0u) {
		logger->warn("rtgt bounce: 重放探针数为 0——dispatch 没跑 / cell 读回长度不对 / 网格为空，"
			"本行之外的读数都不可用");
		return;
	}
	if (s.maxRel > 1e-3)
		logger->warn("rtgt bounce: **重放没对上**——CPU 吃 GPU 命中事实重算命中面项，与 GPU cell 的"
			"最大相对偏差 {:.2e}（阈值 1e-3）——取错颜色/取错方向/命中当 miss，这一段错了不是"
			"浮点噪声", s.maxRel);
	if (bakeMaxRel >= 0.0 && bakeMaxRel > 1e-3)
		logger->warn("rtgt bounce: **与烘焙高档 cells 不一致**（最大相对偏差 {:.2e}，阈值 1e-3）"
			"——同一批方向/颜色/归一化下，差异应当只有浮点求和；差这么多说明方向序、颜色表或"
			"命中事实与烘焙不是同一份", bakeMaxRel);
	if (s.outOfRange > 0u)
		logger->warn("rtgt bounce: {} 条命中样本的实例下标越出颜色表（上界 {}）——TLAS 排布或"
			"颜色表长度坏了", s.outOfRange, instanceCount);
	if (dumped.totalBytes == 0u)
		logger->warn("rtgt bounce: 没落 `rt_gt_cells.bin`（天空 cell 为空或长度不符）——GT 一期的"
			"**总传输**缺了天空项，别把它当完整读数");
}

}  // namespace Knodax
