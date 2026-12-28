module;
// GMF 只放第三方头（STL 走 import kdxstd，Vulkan 类型一个都不出现在本接口里——先例 rtgi_probe）。
#include <glm/glm.hpp>   // glm::dvec3 / glm::vec3（AABB 与射线的纯类型算术，非 Vulkan）
export module rtgi_surface_probe;

import kdxstd;
import vk_device;
import vk_resources;
import vkerror;
import rtgi_bake;      // RtgiInstanceGeometry（逐实例几何访问表**复用刀 5 M1 那一份**，不另造）
// 播种射线元素契约**复用刀 4 那一份**（RtgiProbeRay）；命中记录是本 pass 私有新契约。
// export import 同 rtgi_probe：消费者不必单独 import 生成物模块。
export import rtgi_probe_types_generated;
export import rtgi_surface_probe_types_generated;  // RtgiSurfaceProbeHit（布局两侧同源）

/**
 * rtgi_surface_probe —— RTGI **表面探针**的启动期一次性播种 pass（阶段 1，kdxgfx）。
 *
 * ## 它交付什么、不交付什么
 *
 * 交付：一组**确定性**的表面探针 `{位置(3f), 几何法向(3f), 实例下标(u32)}`，落盘
 * `rtgi_surface_probes.bin`（32B 头 + count×32B 记录，位置 = **绝对空间**，与
 * `rt_gt_sky_probes.bin` 同一契约）。链路 = 网格 AABB 内密格点（固定种子 LCG 亚格抖动）各发
 * 一条 LCG 均匀球面射线 → ray query 追 TLAS → 命中处从**顶点**解几何法向（实例 → 对象槽 →
 * 顶点池 BDA → primitiveIndex×3 → 三顶点叉积 → 实例矩阵线性部分 → 翻向射线来向）→ CPU 哈希格
 * 去重 → 落盘。
 *
 * 🔴 **阶段 1 不做**：半球烘焙、消费端（`rtgi.slang` 消费路径一字不动）、交付图改动。病根是
 * 均匀体探针的**采样位置**（格点→表面位置项 15–37%，加密 8 倍无效），本 pass 只把"贴表面的
 * 种子"做成可验收的产物，判据（覆盖度）在工具侧读落盘文件算。
 *
 * ## 为什么是消费者新模块，而不是往 rtgi_probe / rtgi_bake 里加
 *
 * 与 `rtgi_probe` 同一条缝：本模块**消费** TLAS（读它的设备地址、追它），不是装配的一部分；
 * 而它的输出契约（贴表面的探针集）与刀 4 探针（逐像素命中事实）、刀 5 烘焙（格点 SH9 cell）
 * 都不同——判据不同（前者判命中/闭式、后者判收敛/单调性，本模块判**覆盖度**），失效形态不同，
 * 塞进任何一家都是给别人的判据面掺水。先例 = 每个图外 compute 消费者各一个模块。
 *
 * ## 🔴 射线与 TLAS 同在 **RT 原点空间**（债-164，同 rtgi_probe）
 *
 * AABB 由装配层经 `coordinate_rebase::toRelative(·, rtOrigin)` 减好原点再传入（与
 * `gridParamsFrom` 同一条路），本模块自己不做任何原点加法/减法。落盘边界把位置**加回绝对空间**
 * （`RtgiSurfaceProbeInput::rtOrigin` 的唯一用途；法向是方向量，平移不变，不加）。
 *
 * ## 确定性 = 判据的前提（不是风格）
 *
 * ① 种子射线 = 固定种子 LCG（无墙钟/地址输入），逐位可复现；② GPU 一线程一记录、无原子无
 * 跨线程依赖；③ CPU 去重按**种子下标序**先到先得 + 输出按**格键 + 种子下标**排序 ⟹ 同一输入
 * 逐位同文件（验收 = 重跑一次 `sha256sum` 相同；`writeIfChanged` 的"内容没变不重写"才成立）。
 *
 * ## 门关态零对象零 Vulkan 调用（红线）
 *
 * 门 = `rtgi.surface_probes`（默认 false；要求 RT 设备能力，硬前置）。门关 = 装配层**连本类都
 * 不构造**（`std::optional` + 判门在 `runRtgiSurfaceProbe` 内，`runRtGt` 先例）——零分配零
 * shader object 零 dispatch，出厂锚 `224096bd…` 逐位不变由这条构造性保证，判据 = 门关冒烟日志
 * 里没有 `rtgi: surface probe` 行 + 该文件不生成。
 *
 * ## 生命周期红线（AGENTS §生命周期红线）
 *
 * 本类持有 4 块 VmaBuffer + 4 枚描述符堆槽 + 1 枚 shader object（raii）。装配层必须把它声明在
 * `DeviceContext` / `Resources` **之后**、与 `rtAssembly` 同作用域（描述符引用 TLAS 设备地址 ⟹
 * 逆序析构才是"先毁本类、再毁它追的那枚 TLAS"）。析构次序由实现分区 `Impl` 成员声明顺序承载。
 */

namespace Knodax {

/**
 * 播种网格的**固定常数**（阶段 1 写死并说明；动它们不动任何出厂锚——本 pass 门关态零命令）。
 *
 *  · `kSurfaceProbeGridRes = 128`：每轴格点数 ⟹ 128³ = 2097152 条射线（bistro 广场 AABB ≈ 2.3³，
 *    格 ≈ 0.018m，与去重间距 0.010 同量级——射线密度决定"表面被采到的最小间距"，加密到格 ≪
 *    间距只是多付 miss 的钱：实测 88% 的播种射线不碰几何）。
 *    🔴 **2026-11-03 由 64/0.025 提到 128/0.010**：实测端到端（bistro 5 个街面机位 vs 逐像素 GT）
 *    探针 4827 枚（2.5cm）→ 16.5% relRMS / corr 0.42，35902 枚（1.0cm）→ **14.6% / 0.58**；
 *    代价 = 播种 2.1M 射线 + 烘焙 36.8M 射线，启动 2s → 10s（离线预烘焙 bin 是后续选项）。
 *  · `kSurfaceProbeSeed`：LCG 固定种子（写死 = 跨运行逐位可复现的**前提**，取时间/地址 = 判据
 *    "重跑 sha256 相同"当场失效）。
 *  · `kSurfaceProbeJitter = 0.9`：亚格抖动幅度（× 格宽，居中）。0.9 < 1 ⟹ 抖动后仍在格胞内
 *    （分层性质不破）；留 0.1 的边距 ⟹ 种子不会两两重合到同一位置。
 *  · `kSurfaceProbeMinSpacing = 0.010f`：CPU 去重的最小间距（米）。按场景尺度过：bistro 世界
 *    半径 1.16。间距 = 探针间插值尺度的下界——实测把它从 0.025 压到 0.010 让端到端误差从
 *    16.5% 降到 14.6%、空间相关从 0.42 升到 0.58（读数与代价见上面 GridRes 那条）；换大场景
 *    必须按场景尺度重标（否则探针数随体积爆炸）。
 */
export inline constexpr uint32_t kSurfaceProbeGridRes = 128u;
export inline constexpr uint32_t kSurfaceProbeSeed = 0x5EED1234u;
export inline constexpr double kSurfaceProbeJitter = 0.9;
export inline constexpr float kSurfaceProbeMinSpacing = 0.010f;

/**
 * 播种 LCG 推一步（Numerical Recipes 参数 a=1664525 / c=1013904223 / m=2³²）。
 * 🔴 与 `tests/test_support.cppm` 的 `Lcg` **同参数同式**——那份住 tests/ 不可被引擎 import，
 * 这是引擎侧唯一一份；两处参数漂了单测立刻红（test_rtgi_surface_probe 钉首步输出闭式值）。
 * @param state 当前状态
 * @return 下一步状态（32 位环绕是设计的一部分）
 */
export inline uint32_t surfaceProbeLcgNext(uint32_t state) {
	return state * 1664525u + 1013904223u;
}

/**
 * LCG → [0,1) 均匀分布（32 位精度；状态按引用推进）。
 * @param[in,out] state LCG 状态
 * @return [0,1)
 */
export inline double surfaceProbeLcg01(uint32_t& state) {
	state = surfaceProbeLcgNext(state);
	return static_cast<double>(state) / 4294967296.0;
}

/**
 * LCG 均匀球面方向（y-up 极轴，与 `gridGoldenRay` 同一世界系约定；状态推进两次）。
 *
 * z = 1 − 2u₁ ∈ (−1,1]、φ = 2π·u₂、r = √(1−z²)：面积测度的精确反 CDF（不是"归一化高斯"的
 * 近似），期望值出处 = 球面均匀分布的闭式，不抄任何引擎输出。
 * @param[in,out] state LCG 状态
 * @return 单位方向（float3 收窄是 buffer 布局必需）
 */
export inline glm::vec3 surfaceProbeUniformDir(uint32_t& state) {
	const double z = 1.0 - 2.0 * surfaceProbeLcg01(state);
	const double phi = 6.283185307179586476925286766559 * surfaceProbeLcg01(state);
	const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
	return glm::vec3{static_cast<float>(r * std::cos(phi)), static_cast<float>(z),
		static_cast<float>(r * std::sin(phi))};
}

/**
 * 生成全部播种射线（**RT 原点空间**；落盘顺序 = z 最慢、y 中间、x 最快的行主序，去重的
 * "先到先得"与输出排序都以此为种子下标序——序本身就是契约的一部分）。
 *
 * 格 = 把 AABB 每轴均分 res 份（**不含**两端点，与刀 5 的含端点格点阵刻意不同：播种要的是
 * 铺满体积的样本点，不是插值节点）；种子 = 格心 + 每轴 (u−0.5)·0.9·格宽 抖动（分层性质：
 * 每格恰一个种子，抖动幅度 < 1 格 ⟹ 严格落在自己格内）；方向 = LCG 均匀球面。
 * LCG 消耗次序 = 每种子 5 次（抖动 x/y/z 各 1 + 方向 2），跨种子连续——次序写死 ⟹ 可复现。
 * @param aabbMin/aabbMax 播种盒（**RT 原点空间**；逐分量 max > min 由调用方保证）
 * @param res 每轴格数（≥ 1）
 * @param seed LCG 初值
 * @return res³ 条射线（origin 已收窄 float——buffer 布局必需；dir 单位长）
 */
export inline std::vector<RtgiProbeRay> surfaceProbeSeedRays(const glm::dvec3& aabbMin,
	const glm::dvec3& aabbMax, uint32_t res, uint32_t seed) {
	std::vector<RtgiProbeRay> rays(static_cast<size_t>(res) * res * res);
	if (res == 0u)
		return rays;
	const glm::dvec3 cell = (aabbMax - aabbMin) / static_cast<double>(res);
	uint32_t state = seed;
	size_t i = 0;
	for (uint32_t iz = 0; iz < res; ++iz)
		for (uint32_t iy = 0; iy < res; ++iy)
			for (uint32_t ix = 0; ix < res; ++ix, ++i) {
				const glm::dvec3 jitter{
					(surfaceProbeLcg01(state) - 0.5) * kSurfaceProbeJitter,
					(surfaceProbeLcg01(state) - 0.5) * kSurfaceProbeJitter,
					(surfaceProbeLcg01(state) - 0.5) * kSurfaceProbeJitter};
				const glm::dvec3 p = aabbMin + (glm::dvec3{static_cast<double>(ix),
					static_cast<double>(iy), static_cast<double>(iz)} + 0.5 + jitter) * cell;
				const glm::vec3 d = surfaceProbeUniformDir(state);
				rays[i] = RtgiProbeRay{
					.originX = static_cast<float>(p.x), .originY = static_cast<float>(p.y),
					.originZ = static_cast<float>(p.z),
					.dirX = d.x, .dirY = d.y, .dirZ = d.z};
			}
	return rays;
}

/** 一枚去重后的表面探针（落盘记录的 CPU 形态；pos 仍是 **RT 原点空间**，边界加回绝对）。 */
export struct SurfaceProbe {
	glm::vec3 pos{0.0f, 0.0f, 0.0f};     ///< 命中点
	glm::vec3 normal{0.0f, 0.0f, 0.0f};  ///< 几何法向（单位长、翻向射线来向）
	uint32_t instance = 0xFFFFFFFFu;     ///< TLAS 实例数组下标（= objectSlot）
};

/** 一次播种读回的坏形态计数（汇总行与 WARN 的输入；场景无关的坏形态才进这里）。 */
export struct SurfaceSeedStats {
	uint32_t total = 0;        ///< 射线数
	uint32_t hits = 0;         ///< hitKind == 1 的射线数（全 0 = 一条不中，WARN）
	uint32_t outOfRange = 0;   ///< 命中但 instance ≥ instanceCount（排布坏了，WARN，不进探针）
	uint32_t badNormal = 0;    ///< 命中且合法实例但法向非有限/零长（退化三角形，不进探针）
	uint32_t kept = 0;         ///< 去重后留下的探针数（0 = 表面一个没采到，WARN）
};

/**
 * 表面探针去重的内部件（格键 / 分类 / 近邻查询 / 排序）——🔴 **不导出**：`buildSurfaceProbes`
 * 是唯一公开入口，这些是它的分解件（认知复杂度红线拆的刀口，判据打的是整体行为）。
 * 模块链接 ⟹ 同模块的 :impl 与单测经主接口调用点间接覆盖，不占公开面。
 */
namespace detail {

/** 去重格键（边长 = minSpacing 的整数格；相等判据 = 三分量全等）。 */
struct SurfaceCellKey {
	int32_t x, y, z;
	/** 三分量逐位相等（defaulted）。 */
	bool operator==(const SurfaceCellKey&) const = default;
};

/** 格键哈希（三个大素数混合；碰撞只多查不多漏——桶里逐点比距离，不比格键）。 */
struct SurfaceCellHash {
	/** 混合三分量（uint32 位型 × 素数后异或折叠）。 */
	size_t operator()(const SurfaceCellKey& k) const {
		const uint64_t a = static_cast<uint64_t>(static_cast<uint32_t>(k.x)) * 73856093ull;
		const uint64_t b = static_cast<uint64_t>(static_cast<uint32_t>(k.y)) * 19349663ull;
		const uint64_t c = static_cast<uint64_t>(static_cast<uint32_t>(k.z)) * 83492791ull;
		return static_cast<size_t>(a ^ b ^ c);
	}
};

/** 位置 → 格键（floor 除，负坐标正确）。 */
inline SurfaceCellKey surfaceCellOf(const glm::vec3& p, float spacing) {
	return SurfaceCellKey{static_cast<int32_t>(std::floor(p.x / spacing)),
		static_cast<int32_t>(std::floor(p.y / spacing)),
		static_cast<int32_t>(std::floor(p.z / spacing))};
}

/** 一条命中的坏形态分类（越界 / 位置非有限 / 法向非有限或零长——glm::length2 住 gtx 不引，dot 手算）。 */
enum class SurfaceHitIssue : uint8_t { None, OutOfRange, BadPosition, BadNormal };
/**
 * 命中记录 → 坏形态分类（去重前的过滤判据；None = 可进探针集）。
 * @param h 一条 GPU 命中记录
 * @param instanceCount TLAS 实例数（越界判据上界）
 */
inline SurfaceHitIssue classifySurfaceHit(const RtgiSurfaceProbeHit& h, uint32_t instanceCount) {
	if (h.instance >= instanceCount)
		return SurfaceHitIssue::OutOfRange;
	const glm::vec3 p{h.posX, h.posY, h.posZ};
	if (!(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)))
		return SurfaceHitIssue::BadPosition;
	const glm::vec3 n{h.normalX, h.normalY, h.normalZ};
	if (!(std::isfinite(n.x) && std::isfinite(n.y) && std::isfinite(n.z))
		|| glm::dot(n, n) < 0.25f)  // 单位法向的宽余量：抓退化三角形的 NaN 与零向量
		return SurfaceHitIssue::BadNormal;
	return SurfaceHitIssue::None;
}

/** 单桶内是否有点与 p 距离 < √spacingSq（欧氏距离，不是同格判据——格只是加速结构）。 */
inline bool surfaceBucketHasCloseProbe(const std::vector<uint32_t>& bucket,
	const std::vector<SurfaceProbe>& kept, const glm::vec3& p, float spacingSq) {
	for (const uint32_t k : bucket) {
		const glm::vec3 d = kept[k].pos - p;
		if (glm::dot(d, d) < spacingSq)
			return true;
	}
	return false;
}

/** 27 邻格查询：格边 = minSpacing ⟹ 距离 < 间距的一对必落在 27 邻格内（每轴至多差 1 格）。 */
inline bool surfaceProbeTooClose(
	const std::unordered_map<SurfaceCellKey, std::vector<uint32_t>, SurfaceCellHash>& grid,
	const std::vector<SurfaceProbe>& kept, const SurfaceCellKey& cell, const glm::vec3& p,
	float spacingSq) {
	for (int32_t dz = -1; dz <= 1; ++dz)
		for (int32_t dy = -1; dy <= 1; ++dy)
			for (int32_t dx = -1; dx <= 1; ++dx)
				if (const auto it = grid.find(SurfaceCellKey{cell.x + dx, cell.y + dy, cell.z + dz});
					it != grid.end()
					&& surfaceBucketHasCloseProbe(it->second, kept, p, spacingSq))
					return true;
	return false;
}

/** 确定性输出序：格键升序、同格按当前下标（= 种子序的稳定性；std::sort 不稳定 ⟹ 显式带下标）。 */
inline void sortSurfaceProbesByCell(std::vector<SurfaceProbe>& kept, float minSpacing) {
	std::vector<size_t> order(kept.size());
	for (size_t i = 0; i < order.size(); ++i)
		order[i] = i;
	std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
		const SurfaceCellKey ca = surfaceCellOf(kept[a].pos, minSpacing);
		const SurfaceCellKey cb = surfaceCellOf(kept[b].pos, minSpacing);
		// 字典序逐分量（std::tie 不在 kdxstd 导出面，不为它动全仓 GMF）。
		if (ca.x != cb.x)
			return ca.x < cb.x;
		if (ca.y != cb.y)
			return ca.y < cb.y;
		if (ca.z != cb.z)
			return ca.z < cb.z;
		return a < b;
	});
	std::vector<SurfaceProbe> sorted;
	sorted.reserve(kept.size());
	for (const size_t i : order)
		sorted.push_back(kept[i]);
	kept = std::move(sorted);
}

}  // namespace detail

/**
 * 读回命中 → 过滤 + 哈希格去重 + 确定性排序（**纯函数**，判据在 tests/test_rtgi_surface_probe.cppm）。
 *
 * 过滤（坏形态一律**不进**探针集，计数进 stats 让汇总行出声）：hitKind ≠ 1 / instance 越界 /
 * pos 或 normal 非有限 / |normal| < 0.5（单位法向的宽余量，抓退化三角形的 NaN 与零向量）。
 * 去重：按**种子下标序**遍历（先到先得），保留集住哈希格（格边 = minSpacing，查 27 邻格内
 * 已留探针的**欧氏距离** < minSpacing ⟹ 丢弃）。格边取 minSpacing 保证"距离 < 间距的一对必在
 * 27 邻格内"（每轴至多差 1 格）——判据是距离不是同格，格只是加速结构。
 * 输出序：按格键 (⌊x/s⌋, ⌊y/s⌋, ⌊z/s⌋) 升序、同格按种子下标——确定性（跨运行逐位同）。
 * @param hits GPU 读回的命中数组（种子下标序）
 * @param instanceCount TLAS 实例数（越界判据上界）
 * @param minSpacing 最小间距（米）；**≤ 0 = 不去重**（全留，输出退化为种子序——消融档，配置层
 *   到不了这里，常量住接口）
 */
export inline std::pair<std::vector<SurfaceProbe>, SurfaceSeedStats> buildSurfaceProbes(
	std::span<const RtgiSurfaceProbeHit> hits, uint32_t instanceCount, float minSpacing) {
	std::vector<SurfaceProbe> kept;
	SurfaceSeedStats s;
	s.total = static_cast<uint32_t>(hits.size());
	kept.reserve(hits.size() / 4u + 8u);
	std::unordered_map<detail::SurfaceCellKey, std::vector<uint32_t>, detail::SurfaceCellHash> grid;
	const float spacingSq = minSpacing * minSpacing;
	for (const auto& h : hits) {
		if (h.hitKind != 1u)
			continue;
		++s.hits;
		const auto issue = detail::classifySurfaceHit(h, instanceCount);
		if (issue == detail::SurfaceHitIssue::OutOfRange) {
			++s.outOfRange;
			continue;
		}
		if (issue != detail::SurfaceHitIssue::None) {
			++s.badNormal;
			continue;
		}
		const glm::vec3 p{h.posX, h.posY, h.posZ};
		if (minSpacing > 0.0f) {
			const detail::SurfaceCellKey cell = detail::surfaceCellOf(p, minSpacing);
			if (detail::surfaceProbeTooClose(grid, kept, cell, p, spacingSq))
				continue;
			grid[cell].push_back(static_cast<uint32_t>(kept.size()));
		}
		kept.push_back(SurfaceProbe{.pos = p, .normal = glm::vec3{h.normalX, h.normalY, h.normalZ},
			.instance = h.instance});
	}
	s.kept = static_cast<uint32_t>(kept.size());
	if (minSpacing > 0.0f)
		detail::sortSurfaceProbesByCell(kept, minSpacing);
	return {std::move(kept), s};
}

/**
 * 探针集的**绝对空间** AABB（汇总行读数；空集 = nullopt = "没测"而不是"全零"）。
 * @param probes 去重后的探针（RT 原点空间）
 * @param rtOrigin RT 原点（加回绝对层——落盘契约的空间，判据读的就是这份）
 */
export inline std::optional<std::pair<glm::dvec3, glm::dvec3>> surfaceProbeAabb(
	std::span<const SurfaceProbe> probes, const glm::dvec3& rtOrigin) {
	if (probes.empty())
		return std::nullopt;
	glm::dvec3 lo{std::numeric_limits<double>::max(), std::numeric_limits<double>::max(),
		std::numeric_limits<double>::max()};
	glm::dvec3 hi = -lo;
	for (const auto& p : probes) {
		const glm::dvec3 a{static_cast<double>(p.pos.x) + rtOrigin.x,
			static_cast<double>(p.pos.y) + rtOrigin.y, static_cast<double>(p.pos.z) + rtOrigin.z};
		lo = glm::min(lo, a);
		hi = glm::max(hi, a);
	}
	return std::pair<glm::dvec3, glm::dvec3>{lo, hi};
}

/**
 * 法向分布分档（汇总行读数）：按 |n.y| 落 [0,⅓) / [⅓,⅔) / [⅔,1] 三档计数（墙面 / 斜面 / 地面主导）。
 * 非有限分量**不进任何档**（buildSurfaceProbes 已过滤，这里是第二道守卫——计数对不上总数
 * 本身就是"过滤与分档两处判据漂了"的指纹）。
 * @return {低档, 中档, 高档}
 */
export inline std::array<uint32_t, 3> surfaceProbeNormalBuckets(
	std::span<const SurfaceProbe> probes) {
	std::array<uint32_t, 3> b{0, 0, 0};
	for (const auto& p : probes) {
		const double ay = std::abs(static_cast<double>(p.normal.y));
		if (!std::isfinite(ay))
			continue;
		++b[ay < 1.0 / 3.0 ? 0u : (ay < 2.0 / 3.0 ? 1u : 2u)];
	}
	return b;
}

// ── 落盘契约（`rtgi_surface_probes.bin`；工具侧按同一布局各自实现，互不 import）──────────
//
// 头 32B + payload = count × 32B 记录。**小端、宿主 ABI**（与仓里全部 .bin 产物同一条口径）。
// 记录 = pos(3f) + normal(3f) + instance(u32) + pad(u32 恒 0)：pad 显式写 0——未初始化字节
// 进 dump = 判据读数的噪声底不可复现（先例 RtgiProbeGridColor::pad）。
// 位置 = **绝对空间**（GPU 吃 RT 原点空间，落盘边界加回，见 surfaceProbeAbsoluteRecords）。

/** 落盘 magic（8 字节，含末尾 NUL；消费方按前 7 字符 "KDXSPV1" 比较）。 */
export inline constexpr std::array<char, 8> kSurfaceProbeFileMagic{
	'K', 'D', 'X', 'S', 'P', 'V', '1', '\0'};

/** 落盘格式版本（改字段/语义时 +1，消费方按它决定怎么读）。 */
export inline constexpr uint32_t kSurfaceProbeFileVersion = 1u;

/** 每探针字节数（= sizeof(SurfaceProbeRecord)，编解码两侧对账用）。 */
export inline constexpr uint32_t kSurfaceProbeRecordBytes = 32u;

/**
 * `rtgi_surface_probes.bin` 的头（32B，小端、宿主 ABI）。
 *
 * ```
 *  0  char[8]  magic        = "KDXSPV1\0"
 *  8  u32      version      = 1
 * 12  u32      count        探针数
 * 16  u32      recordBytes  = 32（自描述：消费方可交叉校验自己的读法）
 * 20  u32[3]   reserved     恒 0
 * 32  payload：count × SurfaceProbeRecord（格键序，见 buildSurfaceProbes）
 * ```
 */
export struct SurfaceProbeFileHeader {
	char magic[8];         ///< kSurfaceProbeFileMagic
	uint32_t version;      ///< kSurfaceProbeFileVersion
	uint32_t count;        ///< 探针数
	uint32_t recordBytes;  ///< kSurfaceProbeRecordBytes
	uint32_t reserved[3];  ///< 恒 0
};
static_assert(sizeof(SurfaceProbeFileHeader) == 32,
	"rtgi_surface_probes.bin 的头必须恰好 32 字节（工具侧按它读）");

/** 一条落盘记录（32B；字段偏移由显式 static_assert 钉住——期望值 = 声明序手算，不抄生成物）。 */
export struct SurfaceProbeRecord {
	float posX, posY, posZ;        ///< @0/4/8 命中点（**绝对空间**）
	float normalX, normalY, normalZ;  ///< @12/16/20 几何法向（单位长）
	uint32_t instance;             ///< @24 TLAS 实例数组下标（= objectSlot）
	uint32_t pad;                  ///< @28 恒 0
};
static_assert(sizeof(SurfaceProbeRecord) == 32, "记录必须恰好 32B（头声明的 recordBytes）");
static_assert(offsetof(SurfaceProbeRecord, normalX) == 12, "normal 必须紧跟 pos（@12）");
static_assert(offsetof(SurfaceProbeRecord, instance) == 24, "instance 必须 @24");
static_assert(offsetof(SurfaceProbeRecord, pad) == 28, "pad 必须 @28 且恒 0");

/**
 * 去重探针 → 落盘记录（**落盘边界加回绝对空间**：pos + rtOrigin，double 域相加后收窄——与
 * `dumpProbeOutputs`/`rt_gt_sky` 同一契约；法向是方向量，平移不变，**不加**）。
 * @param probes RT 原点空间探针（buildSurfaceProbes 的输出序）
 * @param rtOrigin RT 原点（= `RtAssembly::rtOrigin()`）
 */
export inline std::vector<SurfaceProbeRecord> surfaceProbeAbsoluteRecords(
	std::span<const SurfaceProbe> probes, const glm::dvec3& rtOrigin) {
	std::vector<SurfaceProbeRecord> out(probes.size());
	for (size_t i = 0; i < probes.size(); ++i) {
		const SurfaceProbe& p = probes[i];
		out[i] = SurfaceProbeRecord{
			.posX = static_cast<float>(static_cast<double>(p.pos.x) + rtOrigin.x),
			.posY = static_cast<float>(static_cast<double>(p.pos.y) + rtOrigin.y),
			.posZ = static_cast<float>(static_cast<double>(p.pos.z) + rtOrigin.z),
			.normalX = p.normal.x, .normalY = p.normal.y, .normalZ = p.normal.z,
			.instance = p.instance, .pad = 0u};
	}
	return out;
}

/**
 * 组装 `rtgi_surface_probes.bin` 的完整字节（头 + payload）。
 * @param records 落盘记录（surfaceProbeAbsoluteRecords 的产物）
 * @return 文件字节（count = records.size()；空表 = 只有 32B 头——"跑过但一个表面没采到"是
 *         **可观测的事实**，不是"没跑"，两者在文件上必须可区分，WARN 由调用方出声）
 */
export inline std::vector<std::byte> encodeSurfaceProbeFile(
	std::span<const SurfaceProbeRecord> records) {
	SurfaceProbeFileHeader header{};
	std::memcpy(header.magic, kSurfaceProbeFileMagic.data(), kSurfaceProbeFileMagic.size());
	header.version = kSurfaceProbeFileVersion;
	header.count = static_cast<uint32_t>(records.size());
	header.recordBytes = kSurfaceProbeRecordBytes;
	// header.reserved 已由上面的 `SurfaceProbeFileHeader header{}` 值初始化归零（数组不可赋值）。
	std::vector<std::byte> out(sizeof(header) + records.size() * sizeof(SurfaceProbeRecord));
	std::memcpy(out.data(), &header, sizeof(header));
	if (!records.empty())
		std::memcpy(out.data() + sizeof(header), records.data(),
			records.size() * sizeof(SurfaceProbeRecord));
	return out;
}

/**
 * 解析 `rtgi_surface_probes.bin`（**读入守卫**：磁盘内容不可信，逐字段校验，任一不符 = nullopt，
 * 调用方当"文件坏了/不是这一版"处理，不许静默读到错位字节）。单测拿它做 encode 的往返对账。
 * 校验：长度 ≥ 32；magic；version；recordBytes == 32；count·32 == 文件长 − 32；reserved 全 0。
 */
export inline std::optional<std::vector<SurfaceProbeRecord>> decodeSurfaceProbeFile(
	std::span<const std::byte> bytes) {
	if (bytes.size() < sizeof(SurfaceProbeFileHeader))
		return std::nullopt;
	SurfaceProbeFileHeader header{};
	std::memcpy(&header, bytes.data(), sizeof(header));
	if (std::memcmp(header.magic, kSurfaceProbeFileMagic.data(), 8) != 0
		|| header.version != kSurfaceProbeFileVersion
		|| header.recordBytes != kSurfaceProbeRecordBytes
		|| (header.reserved[0] | header.reserved[1] | header.reserved[2]) != 0u)
		return std::nullopt;
	const size_t payload = bytes.size() - sizeof(SurfaceProbeFileHeader);
	if (payload % kSurfaceProbeRecordBytes != 0u
		|| payload / kSurfaceProbeRecordBytes != header.count)
		return std::nullopt;
	std::vector<SurfaceProbeRecord> records(header.count);
	if (header.count > 0u)
		std::memcpy(records.data(), bytes.data() + sizeof(header), payload);
	return records;
}

/**
 * 一次播种运行的全部输入（全纯类型，零 Vulkan 句柄——接口 unit 因此不 import kdxvk）。
 * 形态逐字照 `RtgiProbeInput`（TLAS 只给地址 + 背身字节）。
 */
export struct RtgiSurfaceProbeInput {
	/** TLAS 设备地址（= `RtAssembly::tlasDeviceAddress()`；0 = 未建，`run` 直接拒）。 */
	uint64_t tlasAddress = 0;
	/** TLAS 背身字节（= `RtAssembly::tlasSize()`，AS 描述符 `pAddressRange.size`）。 */
	uint64_t tlasSize = 0;
	/** TLAS 实例数（= `RtAssembly::tlasWorldMatrices().size()`；越界判据上界）。 */
	uint32_t instanceCount = 0;
	/** 播种盒（**RT 原点空间**，装配层 toRelative 减好原点；逐分量 max > min）。 */
	glm::dvec3 aabbMin{0.0, 0.0, 0.0};
	glm::dvec3 aabbMax{0.0, 0.0, 0.0};
	/** 射线远界（= `Camera::farPlane`，米；与刀 4 探针同源）。 */
	float tMax = 0.0f;
	/**
	 * **RT 原点**（= `RtAssembly::rtOrigin()`）。🔴 只喂**落盘边界**（加回绝对空间），
	 * 不进射线/几何路径——减第二次 = 探针与几何差一个平移，而覆盖度读数照样"看着像对的"
	 * （`RtgiProbeInput::rtOrigin` 同一条红线）。
	 */
	glm::dvec3 rtOrigin{0.0, 0.0, 0.0};
	/**
	 * 逐实例几何访问表（命中处解法向的唯一来源；长度必须 = instanceCount）。
	 * 装配层从 `view<MeshRef, Transform>` → `AssetTable` 取（`collectRtgiInstanceGeometries`，
	 * 与烘焙 M1 **同一份**——地址口径 `vertexBuffer + vertexOffset` 的教训在那边）。
	 */
	std::vector<RtgiInstanceGeometry> instanceGeometries;
};

/**
 * 启动期一次性表面探针播种。门关 = 装配层根本不构造（`std::optional` 恒空，`runRtGt` 先例）。
 *
 * 用法（装配层）：门开、`buildTlas` 之后，构造本类（只存引用）→ `run(input)`（自带一次
 * submit + waitIdle + 去重 + 落盘 + 汇总行）。析构只做销毁。
 */
export class RtgiSurfaceProbe {
  public:
	/**
	 * 只存引用与门位，**不碰设备**（门关态零 Vulkan 调用的落点）。
	 * @param device 设备层（raii device、图形队列与命令池经它取；门位 `rtgiEnabled()`）
	 * @param resources 资源层（VMA 分配器 + descriptor heap + compute 访问日志经它取）
	 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_probe.cppm::RtgiProbe` 的构造刻意平行（同一条
	 * 装配缝：表面探针只换输出契约，不换 plumbing）。
	 */
	RtgiSurfaceProbe(Knodax::DeviceContext& device, Knodax::Resources& resources);
	/** 销毁 buffer / shader object（描述符槽随 Resources 生命周期，本类不归还）。
	 * @parallel_group rtgi_surface_mirror —— 与 `RtgiProbe` 的析构刻意平行。 */
	~RtgiSurfaceProbe();

	/** 禁拷贝：持有独占 GPU buffer 与 raii shader object。
	 * @parallel_group rtgi_surface_mirror —— 与 `RtgiProbe` 的禁拷贝声明刻意平行。 */
	RtgiSurfaceProbe(const RtgiSurfaceProbe&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtgiSurfaceProbe& operator=(const RtgiSurfaceProbe&) = delete;

	/**
	 * 跑一次播种：CPU 生成种子射线 → 上传 → dispatch 追 TLAS → 读回 → 过滤/去重 → 落盘 →
	 * 汇总行。门开且 TLAS 已建才有意义（`tlasAddress == 0` 直接拒）。
	 * @param input TLAS + 播种盒 + 实例几何表（见 `RtgiSurfaceProbeInput`）
	 * @return 成功 = 已落盘并打完汇总；Error = 门关 / 输入非法 / 分配或提交失败
	 */
	[[nodiscard]] std::expected<void, Error> run(const RtgiSurfaceProbeInput& input);

	/**
	 * 上一次 `run` 去重后的探针数（判据/诊断读；未跑 = 0）。
	 * @return 探针数
	 */
	[[nodiscard]] uint32_t probeCount() const;

	/**
	 * 上一次 `run` 去重后的**内存探针表**（阶段 2 烘焙的唯一输入——🔴 不许从
	 * `rtgi_surface_probes.bin` 读回：文件是判据载体，内存表才是真相源，读回 = 给同一个
	 * 事实开第二条访问路径，AGENTS 哲学第 1 条）。
	 * @return 探针数组（**RT 原点空间**，格键序；未跑 = 空）。span 不拥有元素，
	 *   本对象析构后失效（装配层保证两者同作用域且本对象后析构）
	 */
	[[nodiscard]] std::span<const SurfaceProbe> probes() const;

  private:
	/** 全部成员（buffer、槽号、shader object、统计）住实现分区（接口 unit 不含 Vulkan 类型）。 */
	struct Impl;
	/** 实现分区容器（不完整类型 + 出线构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

}  // namespace Knodax
