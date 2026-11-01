module;
#include <glm/glm.hpp>   // glm::dvec3（narrowPositions 的入参形态）
#include <fmt/format.h>  // 文件名与汇总行拼装
export module rtgi_bake:dump;

/**
 * rtgi_bake 的**产物落盘与可观测性分区**（接口分区，仅兄弟分区 `:impl` import；外部
 * import rtgi_bake 拿不到，公开面一个名字都不多——先例 = rt_assembly:core 的拆法）。
 *
 * 🔴 这条缝按**职责边界**切，不是按行数找空位：本分区回答的问题是"烘焙产物怎么变成
 * 磁盘上的判据载体 + 人读的行"（失效形态 = IO 失败 / 文件名拼错 / 汇总口径漂），而
 * `:impl` 回答的是"GPU 上怎么把网格烘出来"（失效形态 = 分配/barrier/提交）。两侧红了
 * 的排查路径完全不同；`rtgi_bake_impl.cppm` 拆前 542 代码行撞 500 红线是**症状**，
 * 这两件事住一个文件才是病因。落盘契约（文件名/记录布局）的原文在
 * `shaders/rtgi_probe_grid.slang` 与本模块接口头注释，本分区只是它的执行者。
 */
import rtgi_bake;   // clang 不给 partition 单元隐式 import 主接口——必须显式（RtgiGridParams）
import rtgi_probe;  // writeIfChanged（刀 4 落地的"内容变了才换文件"，不另造第二份）
import rtgi_probe_grid_types_generated;  // RtgiProbeGridUV（M1a 的 UV 通路记录）
import rlstd;
import rlvk;        // vk::DeviceSize（汇总行的显存账口径）
import rllogger;

namespace RGL {

namespace {

/** 把一块 POD 数组按字节看（五件 bin 落盘共用；布局由反射生成物两侧同源钉死）。 */
template <typename T>
std::span<const std::byte> asBytes(const std::vector<T>& v) {
	return {reinterpret_cast<const std::byte*>(v.data()), v.size() * sizeof(T)};
}

/** 探针坐标 dvec3 → 3×float32（probes.bin 的记录形态；收窄在**落盘边界**发生，与 rays 同规）。 */
std::vector<float> narrowPositions(const std::vector<glm::dvec3>& probes) {
	std::vector<float> out;
	out.reserve(probes.size() * 3);
	for (const auto& p : probes) {
		out.push_back(static_cast<float>(p.x));
		out.push_back(static_cast<float>(p.y));
		out.push_back(static_cast<float>(p.z));
	}
	return out;
}

}  // namespace

/** 一次落盘的成果（进汇总行；同探针 ProbeDumpResult 的形态）。 */
struct GridDumpResult {
	std::string failed;   ///< 失败文件名串（空格分隔），空 = 全部成功
	uint32_t written = 0; ///< 内容变化 ⟹ 真的换了文件的件数
	uint32_t skipped = 0; ///< 逐字节相同 ⟹ 旧文件原样保留的件数
};

/**
 * 落八件（全走 `writeIfChanged` = 内容变了才换文件；为什么"哈希输入跳过"不行 → rtgi_probe_impl
 * 的 writeIfChanged 头注释，§1.8 的因果只写那一份）。文件名里的 R/4R 是**判据可读性**的一部
 * 分：闭式侧按配置 rays_per_probe 与 kGridRayMultiplier 推出两个文件名，对不上 = 大声抛。
 * 第八件 `rtgi_grid_uv_r{4R}.bin` = M1a 的 UV 通路记录（只取高档全量，与 hits 同序）。
 */
GridDumpResult dumpGridOutputs(const RtgiGridParams& p,
	const std::vector<glm::dvec3>& probes, const std::vector<RtgiProbeRay>& rays,
	const std::vector<uint32_t>& hitInst, const std::vector<RtgiProbeGridUV>& uv,
	const std::vector<float>& cellsA, const std::vector<float>& cellsSurfaceA,
	const std::vector<float>& cellsB, const std::vector<float>& cellsSurfaceB) {
	GridDumpResult out;
	bool changed = false;
	const auto tally = [&](const std::string& name, bool ok) {
		if (!ok)
			out.failed += name + " ";
		else
			++(changed ? out.written : out.skipped);
	};
	const std::string nameA = fmt::format("rtgi_grid_cells_r{}.bin", p.raysPerProbe);
	const std::string nameB = fmt::format("rtgi_grid_cells_r{}.bin",
		p.raysPerProbe * kGridRayMultiplier);
	// 债-172：只含命中面的同形 cell（判据紧臂）。有它，"命中面项仍然逐位可对拍"这条性质
	// 在 miss 回落到天空之后依然成立——否则闭式侧拿 total 去对"面项闭式"必然对不上。
	const std::string nameSA = fmt::format("rtgi_grid_cells_surface_r{}.bin", p.raysPerProbe);
	const std::string nameSB = fmt::format("rtgi_grid_cells_surface_r{}.bin",
		p.raysPerProbe * kGridRayMultiplier);
	// 🔴 探针坐标必须先**具名持有**再取 span：`asBytes(narrowPositions(probes))` 直接把
	// asBytes 的返回值存进 auto 变量，会让那个 vector 临时量在语句结束就析构，span 悬空到
	// 后面的调用点——实机第一跑就中招（probes.bin 头 36 字节变成两个被复用的指针，格点阵
	// 对账守卫当场报「probes.bin 格点 [0.0] = -0.000000 ≠ 配置 AABB 现算 -3.5」）。
	// 其余四件的入参本来就是调用方持有的左值，没有这个问题。
	const std::vector<float> probePositions = narrowPositions(probes);
	const auto probesBytes = asBytes(probePositions);
	tally("rtgi_grid_probes.bin", writeIfChanged("rtgi_grid_probes.bin", probesBytes, changed));
	tally("rtgi_grid_rays.bin", writeIfChanged("rtgi_grid_rays.bin", asBytes(rays), changed));
	tally("rtgi_grid_hits.bin",
		writeIfChanged("rtgi_grid_hits.bin", asBytes(hitInst), changed));
	const std::string nameUV = fmt::format("rtgi_grid_uv_r{}.bin",
		p.raysPerProbe * kGridRayMultiplier);
	tally(nameUV, writeIfChanged(nameUV.c_str(), asBytes(uv), changed));
	tally(nameA, writeIfChanged(nameA.c_str(), asBytes(cellsA), changed));
	tally(nameB, writeIfChanged(nameB.c_str(), asBytes(cellsB), changed));
	tally(nameSA, writeIfChanged(nameSA.c_str(), asBytes(cellsSurfaceA), changed));
	tally(nameSB, writeIfChanged(nameSB.c_str(), asBytes(cellsSurfaceB), changed));
	return out;
}

/**
 * 坏形态出声（NaN = 求交/归一化坏了；全零 = 追交/加权没跑——落一份"看起来新鲜"的坏网格
 * 正是 §1.8 点名的最贵错法，WARN 必须比文件先到人眼）。从 run 抽出来 = 认知复杂度红线，
 * 也让"落盘前必过的健康检查"在函数名上显式存在。
 */
void logGridHealth(const std::vector<float>& cellsHigh, uint32_t probeCount, uint32_t hitsHigh) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	const auto bad = gridScanIssues(cellsHigh, probeCount);
	if (bad.nanCount > 0u)
		logger->warn("rtgi: grid 烘焙结果含 {} 个 NaN/Inf 分量——射线方向没归一 / 求交炸了 / "
			"颜色表越界读，网格不可用", bad.nanCount);
	if (bad.allZeroProbes == probeCount)
		logger->warn("rtgi: grid 烘焙**整网格全零**（hits={}）——即便有命中，SH 投影也全为 0 "
			"说明加权或归约没跑", hitsHigh);
}

/**
 * 打汇总行（INFO，恒打——本行是刀 5 的主要可观测产物）+ 场景无关的坏形态 WARN
 * （门关冒烟要求 warnings=0 的同一口径，先例 logProbeSummary）。
 *
 * 🔴 **格式能力读数（决定 E）是本行的第一等公民**：本机 `vulkaninfo` 不列 per-format 属性
 * （主 agent 2026-10-28 实测 `grep -c VK_FORMAT_` = 0），"RGBA32SF 能否硬件线性过滤"不许猜、
 * 不许写死成"能"——启动期现查现报，选了哪条采样路径打进日志。本刀零消费者，这条只是**把事实
 * 测出来记进日志**，真正的采样路径留给接消费者那一刀（形态先例 = 刀 3 首次读出三条设备上限）。
 */
void logGridSummary(const RtgiGridParams& p, uint32_t probeCount, uint32_t hitsA,
	uint32_t hitsB, uint32_t maskRejects, bool filterLinear, double msA, double msB,
	vk::DeviceSize rayBytes,
	vk::DeviceSize cellBytes, vk::DeviceSize planeBytes, const GridDumpResult& dumped,
	bool emitRgbCycle) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	const uint64_t totalA = static_cast<uint64_t>(probeCount) * p.raysPerProbe;
	const uint64_t totalB = totalA * kGridRayMultiplier;
	logger->info("rtgi: grid bake {} 探针 ({}x{}x{}) / 射线 {}→{} 每探针（高档共 {} 条）/ "
		"hits {} → {}（MASK 拒绝 {}）/ RGBA32SF filterLinear={} → 采样路径 {} / 显存: rays {:.2f}MB "
		"cells {:.1f}KB planes {:.1f}KB 纹理 9×{:.1f}KB / 耗时 A {:.2f} ms B {:.2f} ms / "
		"落盘：写入 {} / 内容未变跳过 {}（文件名见 dumpGridOutputs）{}",
		probeCount, p.resX, p.resY, p.resZ, p.raysPerProbe,
		p.raysPerProbe * kGridRayMultiplier, totalB, hitsA, hitsB, maskRejects, filterLinear,
		filterLinear ? "硬件三线性（消费者可直接 sampler3D linear）"
		             : "手工 8 角点插值（RGBA32SF 不可硬件线性过滤）",
		rayBytes / 1048576.0, cellBytes / 1024.0, planeBytes / 1024.0,
		planeBytes / kGridPlaneCount / 1024.0, msA, msB, dumped.written, dumped.skipped,
		// 🔴 注入态必须打进汇总行：否则"三通道分开"的注入读数会被当成交付读数（刀 5b 实测
		// 出厂态是 0/256 非灰，两者只差这一行标注）。浅臂解析本行，见 rtgi_grid_engine。
		emitRgbCycle ? " / 🔴 发射色 = 注入的红绿蓝循环（rtgi.debug_emit_rgb_cycle，"
			 "验证通道）**本行读数不是交付态**" : "");
	if (hitsB == 0u)
		logger->warn("rtgi: grid 烘焙**全空**（{} 条射线一条不中）——射线没打出去 / TLAS 是空的 / "
			"探针 AABB 罩在场景外，网格会全零而画面照样'看着像对的'，目检骗不过这条", totalB);
}

}  // namespace RGL
