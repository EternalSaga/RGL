module;
#include <glm/glm.hpp>  // glm::dvec3 / vec3（探针坐标收窄与累计量的纯算术）
export module rt_gt_sky_math;

/**
 * rt_gt_sky_math —— GT 探针天空项里**不碰设备**的那一段：采样表打包、探针坐标收窄、
 * 读回 cell 的自洽统计。
 *
 * ## 为什么单独一个模块（可测逻辑必须住进库，AGENTS「引擎四库分层」）
 * 它一个 VkDevice 都不需要，但吃的是反射生成物（`rt_gt_sky_types_generated` /
 * `rtgi_probe_grid_types_generated`，两者都住 rlgfx）——所以本模块按归属住 rlgfx，
 * 而函数体全是纯算术，`just test` 直接打（判据 = `tests/test_rt_gt_sky.cppm`）。
 *
 * ## 它守什么（三条都是"错了会静默"的形态）
 * ① **打包**：`SkySample`（glm::vec3×2）→ `RtGtSkySample`（6 个标量）逐字段搬。两个类型
 *    恰好都是 24B，但**不许 memcpy**——那个相等是编译器/glm 口径，不是契约声明；字段式打包
 *    让"哪一侧改字段"变成编译错误而不是布局漂移。
 * ② **探针坐标收窄**：`glm::dvec3` → 3×float 只准在落盘/上传边界做一次（与烘焙的
 *    `narrowPositions` 同规），提前收窄 = 两处精度口径分家。
 * ③ **自洽统计**：GPU 全 miss 通路 vs CPU 同表累加、遮挡后 c0 与无遮挡 c0 的比值。
 *    判据本体住消费端（`RtGtSky::run` 打 WARN），这里只出数——数算错（比如把"同一份数据"
 *    拿去和自己比）会让判据永远绿，故它自己也有合成数据的单测。
 *
 * ## 射程
 * 只吃**已经读回**的 cell 数组与 CPU 参考；不碰 env、不碰配置、不碰 GPU。
 */

import rlstd;
import env_sh;                              // SkySample（采样器的产物形态）
import rt_gt_sky_types_generated;           // RtGtSkySample / RtGtSkyProbe（反射生成布局）
import rtgi_probe_grid_types_generated;     // RtgiProbeGridCell（复用烘焙的 27×float cell）

namespace RGL {

/**
 * 一条 cell 的 27 个 float（**显式字段映射**，不做指针算术）。
 *
 * 下标约定 = `rtgi_probe_grid.slang` 文件头的落盘布局：`3·l + channel`（l = 0..8，
 * channel = 0/1/2）。字段名是生成的契约声明，所以"哪个字段对应哪个下标"写错会表现为
 * 值错位（单测 `test_rt_gt_sky` 用逐字段可区分的合成 cell 钉住）。
 * @param c 一条探针的 cell（27 × float）
 * @return 长度 27 的数组，下标 = 3·l + channel
 */
export inline std::array<float, 27> gtSkyCellFloats(const RtgiProbeGridCell& c) {
	return {c.c0r, c.c0g, c.c0b, c.c1r, c.c1g, c.c1b, c.c2r, c.c2g, c.c2b,
		c.c3r, c.c3g, c.c3b, c.c4r, c.c4g, c.c4b, c.c5r, c.c5g, c.c5b,
		c.c6r, c.c6g, c.c6b, c.c7r, c.c7g, c.c7b, c.c8r, c.c8g, c.c8b};
}

/**
 * 采样表 → GPU 记录（逐字段搬，**不 memcpy**：理由见本模块头注释 ①）。
 * @param in `env_sh::skyStratifiedSamples` 的产物
 * @return 与输入同长、同序的 GPU 记录
 */
export inline std::vector<RtGtSkySample> packGtSkySamples(std::span<const SkySample> in) {
	std::vector<RtGtSkySample> out;
	out.reserve(in.size());
	for (const auto& s : in)
		out.push_back(RtGtSkySample{
			.dirX = s.dir.x, .dirY = s.dir.y, .dirZ = s.dir.z,
			.contribR = s.contrib.x, .contribG = s.contrib.y, .contribB = s.contrib.z});
	return out;
}

/**
 * 探针坐标 → GPU 记录（dvec3 → 3×float，与烘焙 `narrowPositions` 同规：收窄只在边界做一次）。
 * @param in `rtgi_bake::gridProbePositions` 的产物（绝对空间）
 * @return 与输入同长、同序的 GPU 记录
 */
export inline std::vector<RtGtSkyProbe> packGtSkyProbes(std::span<const glm::dvec3> in) {
	std::vector<RtGtSkyProbe> out;
	out.reserve(in.size());
	for (const auto& p : in)
		out.push_back(RtGtSkyProbe{
			.x = static_cast<float>(p.x),
			.y = static_cast<float>(p.y),
			.z = static_cast<float>(p.z)});
	return out;
}

/** 一枚探针天空项的 c0 亮度（三通道均值；只作统计口径，不参与任何判据的物理定义）。 */
export inline double gtSkyC0Luminance(const RtgiProbeGridCell& c) {
	return (static_cast<double>(c.c0r) + static_cast<double>(c.c0g) +
		static_cast<double>(c.c0b)) / 3.0;
}

/**
 * CPU 同表累加 vs 解析积分的**最大相对偏差**（归一化到该通道 c0）。
 *
 * 这是"R 条重要性采样方向在这张 env 上的求积误差"——GT 自己的噪声底读数（§3 L1 的前置：
 * 阈值必须显著高于它）。它**不该**进 WARN 判据：这条数是物理量，随 R 与 env 形态变化；
 * 判据是"同一张表的 GPU 与 CPU 必须一致"（`GtSkyStats::selfCheckMaxRel`）。
 * @param sampled `env_sh::skySamplesToSH9` 的产物（radiance SH9）
 * @param analytic `env_sh::projectRadianceSH9` 的产物（精确等距柱状积分；只用前三分量）
 * @return 九个系数 × 三通道的最大 |差| / max(|解析 c0 同通道|, 1e-9)
 */
export inline double gtSkyQuadratureMaxRel(const std::array<glm::vec3, 9>& sampled,
	const std::array<glm::vec4, 9>& analytic) {
	double norm[3] = {std::abs(static_cast<double>(analytic[0].x)),
		std::abs(static_cast<double>(analytic[0].y)),
		std::abs(static_cast<double>(analytic[0].z))};
	for (double& n : norm)
		n = std::max(n, 1e-9);
	double worst = 0.0;
	for (size_t l = 0; l < 9; ++l)
		for (size_t c = 0; c < 3; ++c) {
			const auto ci = static_cast<glm::length_t>(c);
			const double a = static_cast<double>(analytic[l][ci]);
			const double s = static_cast<double>(sampled[l][ci]);
			worst = std::max(worst, std::abs(s - a) / norm[c]);
		}
	return worst;
}

/**
 * 一次天空项运行的**自洽读数**（只出数；WARN 判据住 `RtGtSky::run` 的汇总处）。
 *
 * 三个口径各自回答一个失效形态：
 *  · `selfCheckMaxRel`：GPU **全 miss** 通路 vs CPU 对**同一张采样表**的累加。
 *    非零只允许来自浮点求和/驱动数学的舍入——它响了 = 上传、索引、SH 基、写格某处接错；
 *  · `ratioMin/Max`：遮挡后 c0 / 无遮挡 c0（逐探针）。物理上必在 [0,1]；**上界 > 1**
 *    是权重或"命中当天空"这类符号错；**全等于 1** 是 TLAS 没接上/射线全被当 miss；
 *  · `zeroCells/badCells`：全零 cell 与 NaN/Inf 分量计数（坏形态扫描，不猜归因）。
 */
export struct GtSkyStats {
	uint32_t probes = 0;            ///< 参与统计的探针数
	double selfCheckMaxRel = 0.0;   ///< 自证最大相对偏差（归一化 = 该通道 c0 的绝对值）
	double unoccC0 = 0.0;           ///< 无遮挡 c0 亮度（各探针应当相同；取第 0 枚）
	double c0Min = 0.0;             ///< 遮挡后 c0 亮度最小值（逐探针）
	double c0Mean = 0.0;            ///< 遮挡后 c0 亮度均值
	double c0Max = 0.0;             ///< 遮挡后 c0 亮度最大值
	double ratioMin = 1.0;          ///< min(遮挡后 c0 / 无遮挡 c0)
	double ratioMax = 1.0;          ///< max(遮挡后 c0 / 无遮挡 c0)
	uint32_t zeroCells = 0;         ///< 27 个分量**逐位**全零的探针数
	uint32_t badCells = 0;          ///< 任一分量 NaN/Inf 的探针数
};

/**
 * 自证臂的最大相对偏差：GPU 全 miss cell vs CPU 对同一张采样表的累加。
 * 归一化基数逐通道取 c0 的绝对值（c0 是九项里唯一恒非负、量级最大的一项；用逐项自身归一化
 * 会让"参考恰好近似零"的高阶项把相对误差放大成噪声——那是度量错，不是数据错）。
 * @param cells 真实遮挡 cell（**不参与**本函数；长度只用于逐探针对齐）
 * @param unocc 全 miss 自证 cell
 * @param cpuRef CPU 同表累加
 * @return 逐探针逐系数逐通道的 max |GPU−CPU| / |CPU c0 同通道|
 */
export inline double gtSkySelfCheckMaxRel(const std::vector<RtgiProbeGridCell>& unocc,
	const std::array<glm::vec3, 9>& cpuRef) {
	double norm[3] = {std::abs(static_cast<double>(cpuRef[0].x)),
		std::abs(static_cast<double>(cpuRef[0].y)), std::abs(static_cast<double>(cpuRef[0].z))};
	for (double& n : norm)
		n = std::max(n, 1e-9);
	double worst = 0.0;
	for (const auto& cell : unocc) {
		const auto u = gtSkyCellFloats(cell);
		for (size_t i = 0; i < u.size(); ++i) {
			const double ref = static_cast<double>(cpuRef[i / 3][static_cast<int>(i % 3)]);
			worst = std::max(worst, std::abs(static_cast<double>(u[i]) - ref) / norm[i % 3]);
		}
	}
	return worst;
}

/**
 * 坏形态计数：27 个分量逐位全零的 cell 数，与含 NaN/Inf 的 cell 数（两者**分开**计数——
 * "全零"可能是合法的全遮挡，"NaN"永远不是合法值）。
 * @param cells 待扫的 cell 数组
 * @param zeroCells 出参：全零 cell 数
 * @param badCells 出参：含非有限分量的 cell 数
 */
export inline void gtSkyCellHealth(const std::vector<RtgiProbeGridCell>& cells,
	uint32_t& zeroCells, uint32_t& badCells) {
	zeroCells = 0;
	badCells = 0;
	for (const auto& cell : cells) {
		const auto v = gtSkyCellFloats(cell);
		bool zero = true;
		bool bad = false;
		for (const float x : v) {
			if (!std::isfinite(x))
				bad = true;
			if (x != 0.0f)
				zero = false;
		}
		zeroCells += zero ? 1u : 0u;
		badCells += bad ? 1u : 0u;
	}
}

/**
 * 由读回的 cell 数组算自洽读数（各口径的物理含义见 `GtSkyStats` 字段注释）。
 * @param cells 真实遮挡通路的 cell（逐探针）
 * @param unocc 全 miss 自证通路的 cell（逐探针，应当彼此相同）
 * @param cpuRef CPU 对同一张采样表的 SH9 累加（`env_sh::skySamplesToSH9` 的产物）
 * @return 读数；长度不匹配（cells/unocc 长度不同）时返回 `probes = 0` 的空读数——调用方
 *         必须把 0 当作"没测"而不是"全绿"（与"纯黑夜景的空表"同一条纪律）
 */
export inline GtSkyStats analyzeGtSkyCells(const std::vector<RtgiProbeGridCell>& cells,
	const std::vector<RtgiProbeGridCell>& unocc, const std::array<glm::vec3, 9>& cpuRef) {
	GtSkyStats s;
	if (cells.empty() || cells.size() != unocc.size())
		return s;
	s.probes = static_cast<uint32_t>(cells.size());
	s.selfCheckMaxRel = gtSkySelfCheckMaxRel(unocc, cpuRef);
	gtSkyCellHealth(cells, s.zeroCells, s.badCells);
	s.unoccC0 = gtSkyC0Luminance(unocc[0]);
	s.c0Min = s.c0Max = gtSkyC0Luminance(cells[0]);
	double sum = 0.0;
	double ratioMin = std::numeric_limits<double>::infinity();
	double ratioMax = -std::numeric_limits<double>::infinity();
	for (size_t p = 0; p < cells.size(); ++p) {
		const double c0 = gtSkyC0Luminance(cells[p]);
		sum += c0;
		s.c0Min = std::min(s.c0Min, c0);
		s.c0Max = std::max(s.c0Max, c0);
		const double denom = gtSkyC0Luminance(unocc[p]);
		if (denom > 0.0) {
			const double ratio = c0 / denom;
			ratioMin = std::min(ratioMin, ratio);
			ratioMax = std::max(ratioMax, ratio);
		}
	}
	if (std::isfinite(ratioMin) && std::isfinite(ratioMax)) {
		s.ratioMin = ratioMin;
		s.ratioMax = ratioMax;
	}
	s.c0Mean = sum / static_cast<double>(cells.size());
	return s;
}

}  // namespace RGL