export module rt_gt_probe_math;

/**
 * rt_gt_probe_math —— GT **同探针 direct** 落盘文件里**不碰设备**的那一段（kdxbase）。
 *
 * ## 为什么单独一个模块（可测逻辑必须住进库，AGENTS「引擎四库分层」）
 * `RtGtProbe::run` 追完射线后要落一份 `rt_gt_probe_direct.bin`：头（magic/version/计数/长度）
 * + payload。头写错的形态是"工具读到错位的 payload 还在出 RMS"——与逐像素 direct 的
 * `rt_gt_pixel_math` 同一条理由，这些都能在 `just test` 里毫秒级钉住（判据 =
 * `tests/test_rt_gt_probe.cppm`；工具侧的读入守卫 = `tools/imgqa/gi_gt_probe_direct.cpp`，
 * 两侧按同一份布局各自实现，互不 import）。
 *
 * ## 与逐像素版（KDXGTD1）的差别
 *  · 逐像素 = width×height 个像素、每像素 3 float（总 E）；
 *  · 同探针 = probeCount×normalCount 对、每对 **6 float**（E_sky 3 + E_bounce 3）——
 *    分量都落，工具才能把「天空子场的 SH9 截断」与「总传输的 SH9 截断」分开读。
 * normals **不落盘**：两侧都吃共享模块 `rtgi_l1_normals`（数值与顺序的唯一出处），落一份
 * 副本反而给"文件里那份与引擎用的那份是不是同一份"留问题。
 *
 * ## 两份落盘、一个格式（`GtProbeSource`）
 * 体探针（`rt_gt_probe_direct.bin`）与表面探针（`rt_gt_probe_direct_surface.bin`）共用本模块的
 * 头/payload 契约与统计——同一把尺子量两个位置集，格式若分叉，工具侧就得写第二套统计。
 *
 * ## 射程
 * 只做纯数据 → 字节 + 字节 → 读数；不碰 GPU、不写文件（写盘仍在 `rt_gt:probe`）。
 */

import kdxstd;
import rt_gt_sky_types_generated;  // RtGtProbeDirect（payload 元素，布局由反射生成物自带断言）

namespace Knodax {

/** 落盘 magic（8 字节，含末尾 NUL；消费方按前 7 字符 "KDXGTP1" 比较）。 */
export inline constexpr std::array<char, 8> kGtProbeFileMagic{
	'K', 'D', 'X', 'G', 'T', 'P', '1', '\0'};

/** 落盘格式版本（改字段/语义时 +1，消费方按它决定怎么读）。 */
export inline constexpr uint32_t kGtProbeFileVersion = 1u;

/** 每对的 float 数：E_sky RGB + E_bounce RGB（总 E = 两者相加，工具侧现算）。
 * @parallel_group gt_probe_file_contract —— 与 `tools/imgqa/gi_gt_probe_direct.h` 的
 * `kGiGtProbeFloatsPerPair` 刻意平行：引擎写侧 / 工具读侧按同一份布局各自实现，互不 import
 * （本文件头「两侧按同一份布局各自实现」）。 */
export inline constexpr uint32_t kGtProbeFloatsPerPair = 6u;

/**
 * 同探针 direct 的**探针集来源**（输入来源开关；配置门 = `rtgi.reference && rtgi.surface_probes`
 * 在装配层判，本枚举只决定落盘名）。
 *
 * 两枚来源 = **同一把尺子的两次测量**（同 pipeline / 同 SBT / 同采样表 / 同 10 法向，只差探针坐标
 * 与落盘文件）：`Volume` 是既有判据 `gi-gt` 同探针臂的输入，`Surface` 是「表面位置上的纯 SH9
 * 截断」的输入。🔴 两条各写各的文件——覆盖体探针那份会让既有读数静默变味（AGENTS 哲学第 1 条
 * 的失效形态：判据消费者按固定路径读，读到的却是另一批探针的产物）。
 */
export enum class GtProbeSource : uint8_t { Volume, Surface };

/**
 * 来源 → 落盘文件名（引擎侧**唯一**出处；工具侧按同名常数独立读，互不 import）。返回
 * `const char*` 是因为落盘入口 `writeIfChanged` 吃的就是 C 字符串（两处字面量都静态存活）。
 * 穷尽 switch 不写 default（`-Wcovered-switch-default`）；switch 后返回 nullptr = 不可达哨兵——
 * 哪天加一档忘了映射，空文件名会在 `writeGtProbeFile` 处当场报错，而不是静默写进体探针那份。
 * @param source 探针集来源
 * @return 相对引擎 CWD（= build/kdx）的文件名；未映射档 = nullptr（哨兵，调用方必炸）
 */
export inline constexpr const char* gtProbeOutputFile(GtProbeSource source) {
	switch (source) {
	case GtProbeSource::Volume:
		return "rt_gt_probe_direct.bin";
	case GtProbeSource::Surface:
		return "rt_gt_probe_direct_surface.bin";
	}
	return nullptr;
}

/**
 * 同探针 direct 落盘的头（32B，小端、宿主 ABI；两份文件 `gtProbeOutputFile` 共用此布局）。
 *
 * 布局：
 * ```
 *  0  char[8]  magic         = "KDXGTP1\0"
 *  8  u32      version       = 1
 * 12  u32      probeCount
 * 16  u32      normalCount   (= 共享模块 kRtgiL1NormalCount，当前 10)
 * 20  u32      floatsPerPair (= kGtProbeFloatsPerPair = 6)
 * 24  u64      payloadBytes  (= probeCount*normalCount*floatsPerPair*4)
 * 32  payload：probeCount × normalCount × RtGtProbeDirect（24B/对，(probe, normal) 主序，
 *              normal 序 = 共享模块 kRtgiL1Normals 的下标序）
 * ```
 */
export struct GtProbeFileHeader {
	char magic[8];         ///< kGtProbeFileMagic
	uint32_t version;      ///< kGtProbeFileVersion
	uint32_t probeCount;   ///< 探针数
	uint32_t normalCount;  ///< 法向数（共享模块的条数，落盘自证）
	uint32_t floatsPerPair;///< = kGtProbeFloatsPerPair
	uint64_t payloadBytes; ///< = probeCount*normalCount*floatsPerPair*4
};
static_assert(sizeof(GtProbeFileHeader) == 32,
	"rt_gt_probe_direct.bin 的头必须恰好 32 字节（工具侧按它读）");

/** 同探针 direct 的输出读数（进日志；非有限/负值/全零计数 > 0 一定不是浮点噪声）。 */
export struct GtProbeStats {
	uint32_t pairs = 0;        ///< 参与统计的对数（probeCount×normalCount）
	uint32_t nonFinite = 0;    ///< 任一分量 NaN/Inf 的对数
	uint32_t negative = 0;     ///< 任一分量 < 0 的对数（辐照度物理上非负）
	uint32_t zeroPairs = 0;    ///< 六个分量全零的对数（全零 = dispatch 没写 / 表空）
	double minLuminance = 0.0; ///< 总 E 三通道均值亮度的 min/mean/max
	double meanLuminance = 0.0;
	double maxLuminance = 0.0;
	double elapsedMs = 0.0;    ///< 由调用方填（本模块只出数，不读时钟）
	std::string file;          ///< 落盘的绝对路径（由调用方填；空 = 没落盘）
};

/** 一对读数的总 E 三通道均值亮度（天空分量 + 命中面分量；只作统计口径，不参与物理定义）。 */
export inline double gtProbeTotalLuminance(const RtGtProbeDirect& p) {
	const double r = static_cast<double>(p.skyR) + p.bounceR;
	const double g = static_cast<double>(p.skyG) + p.bounceG;
	const double b = static_cast<double>(p.skyB) + p.bounceB;
	return (r + g + b) / 3.0;
}

/**
 * 逐对输出的健康读数：非有限 / 负值 / 全零计数与总 E 亮度区间。
 * @param pairs 读回的输出（probeCount×normalCount，(probe, normal) 主序）
 * @return 统计（长度 0 时保持全零 = "没测"，不是"全绿"）
 */
export inline GtProbeStats analyzeGtProbePairs(std::span<const RtGtProbeDirect> pairs) {
	GtProbeStats s;
	if (pairs.empty())
		return s;
	s.pairs = static_cast<uint32_t>(pairs.size());
	double sum = 0.0;
	s.minLuminance = s.maxLuminance = gtProbeTotalLuminance(pairs[0]);
	for (const auto& p : pairs) {
		const float v[6] = {p.skyR, p.skyG, p.skyB, p.bounceR, p.bounceG, p.bounceB};
		bool nonFinite = false;
		bool negative = false;
		bool allZero = true;
		for (const float x : v) {
			nonFinite = nonFinite || !std::isfinite(x);
			negative = negative || x < 0.0f;
			allZero = allZero && x == 0.0f;
		}
		if (nonFinite)
			++s.nonFinite;
		if (negative)
			++s.negative;
		if (allZero)
			++s.zeroPairs;
		const double l = gtProbeTotalLuminance(p);
		sum += l;
		s.minLuminance = std::min(s.minLuminance, l);
		s.maxLuminance = std::max(s.maxLuminance, l);
	}
	s.meanLuminance = sum / static_cast<double>(pairs.size());
	return s;
}

/**
 * 组装 `rt_gt_probe_direct.bin` 的完整字节（头 + payload）。
 * @param pairs 逐对输出（(probe, normal) 主序，长度必须 = probeCount×normalCount）
 * @param probeCount / normalCount 头字段（normalCount 由调用方从共享模块取）
 * @return 完整文件字节；长度不符 → 空表（调用方当失败，不许静默截断）
 */
export inline std::vector<std::byte> encodeGtProbeFile(std::span<const RtGtProbeDirect> pairs,
	uint32_t probeCount, uint32_t normalCount) {
	const uint64_t expected = static_cast<uint64_t>(probeCount) * normalCount;
	if (probeCount == 0u || normalCount == 0u || pairs.size() != expected)
		return {};
	GtProbeFileHeader header{};
	std::memcpy(header.magic, kGtProbeFileMagic.data(), kGtProbeFileMagic.size());
	header.version = kGtProbeFileVersion;
	header.probeCount = probeCount;
	header.normalCount = normalCount;
	header.floatsPerPair = kGtProbeFloatsPerPair;
	header.payloadBytes = static_cast<uint64_t>(pairs.size() * sizeof(RtGtProbeDirect));
	std::vector<std::byte> out(sizeof(GtProbeFileHeader) + header.payloadBytes);
	std::memcpy(out.data(), &header, sizeof(header));
	std::memcpy(out.data() + sizeof(header), pairs.data(), header.payloadBytes);
	return out;
}

}  // namespace Knodax
