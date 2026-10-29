module;
#include <fmt/format.h>  // 文件名与汇总行拼装
export module rt_gt:dump;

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
 * `docs/rtgi批2_场景TLAS.md` §1.8（刀 4 立的理由，本刀原样继承，不重述）。
 */

import rt_gt;     // clang 不给 partition 单元隐式 import 主接口——必须显式（RtGtInput 经它可见）
import rtgi_probe;  // writeIfChanged / RtgiProbeRay / RtgiProbeHit / ProbeStats / probeInstanceColor
import rlstd;
import rllogger;

namespace RGL {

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
 * @return 失败清单 + 写入/跳过计数 + 两份 bin 的字节数（汇总行要报字节数，不是只报文件名）
 */
GtDumpResult dumpGtOutputs(const std::vector<RtgiProbeRay>& rays,
	const std::vector<RtgiProbeHit>& hits) {
	GtDumpResult out;
	out.raysBytes = static_cast<uint64_t>(asBytes(rays).size());
	out.hitsBytes = static_cast<uint64_t>(asBytes(hits).size());
	// 两件共用一个 changed 出参：每次调用都先被重置，读的是"这一次"的结果，不会串味。
	bool changed = false;
	const auto tally = [&](const char* name, bool ok) {
		if (!ok)
			out.failed += std::string(name) + " ";
		else
			++(changed ? out.written : out.skipped);
	};
	tally("rt_gt_rays.bin", writeIfChanged("rt_gt_rays.bin", asBytes(rays), changed));
	tally("rt_gt_hits.bin", writeIfChanged("rt_gt_hits.bin", asBytes(hits), changed));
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
	auto* logger = RLLogger::getInstance();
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

}  // namespace RGL
