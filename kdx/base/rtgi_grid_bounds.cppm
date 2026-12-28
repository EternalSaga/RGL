module;
#include <glm/glm.hpp>
export module rtgi_grid_bounds;

import kdxstd;
import gltf_loader;  // Aabb3（资产 AABB 值与 loader 实算产物）
import scene_config; // SceneEntityDesc / rootTransformOf（与实体注册同一份放置变换）

/**
 * rtgi_grid_bounds —— RTGI 探针网格 AABB 的自动推导（kdxbase，零 VkDevice）。
 *
 * ## 职责与边界
 * 资产 sidecar 只登记资产空间精确 AABB（`asset.aabb`）；场景里实体摆位（position / rotation /
 * scale × asset.unitScale）决定世界空间范围。本模块把「实体列表 + 各资产 AABB」按与场景注册
 * **同一个** `rootTransformOf` 变换到世界空间、求并集；显式 `rtgi.grid.aabb_min/
 * aabb_max` 仍为最高优先级覆盖。引擎与 `imgqa` 共用这一份解析/变换公式，不各自再算一套。
 * 默认不外扩（探针取格单元中心，外扩会把首/末探针推到墙外与地板下方，污染插值）。
 *
 * 依赖方向：gltf_loader（值类型）与 scene_config（实体变换）；不 import GPU/资产 profile，
 * 调用方提供已装载的资产 AABB 快照。可被 tests/ 与 imgqa 复用。
 */

namespace Knodax {

/**
 * 推导网格的默认外扩 padding（米，每侧）：0 = 不把探针推出资产轮廓。
 * 为什么不是旧值 1m：探针按格单元中心放置，外扩后首排探针落在墙外（引天空）与地板下
 * （向上的辐照度近 0、向下看到空腔天空），边界表面三线性插值被坏探针主导。
 */
export inline constexpr double kRtgiGridBoundsPaddingMeters = 0.0;

/** 退化轴（并集厚度为 0，如单平面资产）的保底半厚（米，每侧）：仅保证 AABB 有正体积。 */
export inline constexpr double kRtgiGridDegeneratePaddingMeters = 1.0;

/**
 * 自动推导 AABB 时目标探针间距上限（米，每轴 `extent / (res-1)`）。
 *
 * 为什么需要它：`rtgi.grid.res` 是全局预算，但探针场的有效分辨率由「格点数 / 场景尺度」
 * 决定。固定 16x8x16 落到外景 176x53x186m 上间距变成 11-12m，多数探针落进建筑实体/窄街，
 * 室外 GI 塌成近黑；室内 25x10x28m 上间距约 1.8m，仍会把整层探针放进去吧台/柜体高度，
 * 家具与地毯被黑探针插值成死黑。室内家具尺度约 1m ⟹ 目标格距取 1m；大外景由探针预算
 * 封顶（预算内尽量密）。
 */
export inline constexpr double kRtgiGridTargetSpacingMeters = 1.0;

/**
 * 自动推导网格的探针数预算上限（仅限制自动放大；配置显式写的 res 原样保留）。
 * 16K 探针（R=256 时射线缓冲约 384MB）是自动放大的硬天花板：室内按 1m 间距约 11.6K 探针、
 * 外景放大到预算触顶约 15.4K；超出时等比收紧到预算内，避免大场景把启动烘焙内存撑爆。
 */
export inline constexpr uint32_t kRtgiGridDerivedMaxProbes = 16384u;

/** 每轴格点数上限（与 runtime_config / imgqa 的 res 值域一致）。 */
export inline constexpr uint32_t kRtgiGridMaxResPerAxis = 4096u;

/** 一个模型文件对应的资产 AABB + 单位修正快照（独立于 AssetProfile 生命周期）。 */
export struct RtgiGridAssetBounds {
	std::string file;
	Aabb3 aabb;
	float unitScale = 1.0f;
};

/** 自动推导结果：世界空间 AABB（默认不加 padding；退化轴有保底厚度）+ 参与实体数 + 缺 AABB 的模型文件。 */
export struct RtgiGridBoundsDerivation {
	Aabb3 aabb;
	uint32_t contributingEntities = 0;
	std::vector<std::string> missingFiles;

	/** 至少一个模型实体贡献了 AABB（false = 无贡献，调用方应回落默认盒）。 */
	[[nodiscard]] bool derived() const { return contributingEntities > 0; }
};

/** 将资产空间 AABB 经矩阵变换到世界空间（8 角点 min/max，double 域）。 */
export inline Aabb3 transformAabb(const Aabb3& box, const glm::dmat4& transform) {
	double inf = std::numeric_limits<double>::infinity();
	Aabb3 out{glm::dvec3{inf, inf, inf}, glm::dvec3{-inf, -inf, -inf}};
	for (int i = 0; i < 8; ++i) {
		const glm::dvec3 corner{
			(i & 1) ? box.max.x : box.min.x,
			(i & 2) ? box.max.y : box.min.y,
			(i & 4) ? box.max.z : box.min.z,
		};
		const glm::dvec3 p = glm::dvec3(transform * glm::dvec4(corner, 1.0));
		out.min = glm::min(out.min, p);
		out.max = glm::max(out.max, p);
	}
	return out;
}

/** 按模型文件精确匹配资产 AABB 快照；找不到 = nullptr（调用方记入 missingFiles）。 */
inline const RtgiGridAssetBounds* findRtgiAssetBounds(
	std::span<const RtgiGridAssetBounds> assets, const std::string& file) {
	for (const auto& candidate : assets)
		if (candidate.file == file)
			return &candidate;
	return nullptr;
}

/** 推导并集的外扩与退化轴保底厚度（只改有贡献的 AABB）。 */
inline void finishDerivedAabb(Aabb3& box, double pad) {
	if (pad > 0.0) {
		box.min -= glm::dvec3{pad, pad, pad};
		box.max += glm::dvec3{pad, pad, pad};
	}
	for (int a = 0; a < 3; ++a)
		if (!(box.max[a] > box.min[a])) {
			box.min[a] -= kRtgiGridDegeneratePaddingMeters;
			box.max[a] += kRtgiGridDegeneratePaddingMeters;
		}
}

/**
 * 按场景实体推导 RTGI 网格 AABB（模型实体循环、同文件多实例按各自摆位变换）。
 * 模型实体在资产快照里找不到/无 AABB → 跳过该实体并记入 `missingFiles`（不按模型名猜）。
 * 至少一个模型实体贡献时，`paddingMeters > 0` 才逐轴外扩；随后对任一退化轴（厚度 ≤ 0）
 * 加 `kRtgiGridDegeneratePaddingMeters` 保底厚度（保证 AABB 正体积）。
 * @param entities      场景实体列表（非 model 类型不贡献）
 * @param assets        资产 AABB 快照（按 file 精确匹配）
 * @param paddingMeters 外扩 padding（米，默认 0 = 不外扩）
 * @return 推导结果（derived=false = 无任何贡献）
 */
export inline RtgiGridBoundsDerivation deriveRtgiGridBounds(
	const std::vector<SceneEntityDesc>& entities,
	std::span<const RtgiGridAssetBounds> assets,
	double paddingMeters = kRtgiGridBoundsPaddingMeters) {
	RtgiGridBoundsDerivation out;
	const double pad = std::max(0.0, paddingMeters);
	for (const auto& ent : entities) {
		if (ent.type != "model")
			continue;
		const RtgiGridAssetBounds* asset = findRtgiAssetBounds(assets, ent.file);
		if (asset == nullptr) {
			out.missingFiles.push_back(ent.file);
			continue;
		}
		const Aabb3 world = transformAabb(asset->aabb, rootTransformOf(ent, asset->unitScale));
		if (out.contributingEntities == 0u)
			out.aabb = world;
		else {
			out.aabb.min = glm::min(out.aabb.min, world.min);
			out.aabb.max = glm::max(out.aabb.max, world.max);
		}
		++out.contributingEntities;
	}
	if (out.contributingEntities > 0u)
		finishDerivedAabb(out.aabb, pad);
	return out;
}

/** 某轴按目标格距需要的格点数（至少 baseRes，含两端点；超大跨度先按每轴上界截断）。 */
export inline uint32_t derivedResForAxis(double extent, uint32_t baseRes,
	double targetSpacingMeters) {
	if (!(extent > 0.0))
		return baseRes;
	const double spacing = std::max(targetSpacingMeters, 1e-6);
	const double intervals = std::ceil(extent / spacing);
	const double clamped = std::min(std::max(intervals, 1.0),
		static_cast<double>(kRtgiGridMaxResPerAxis - 1u));
	const uint32_t wanted = static_cast<uint32_t>(clamped) + 1u;
	return std::max(baseRes, wanted);
}

/** 探针数乘积（uint64 防溢出；res 值域 ≤4096，乘积 < 2^36）。 */
inline uint64_t gridResProduct(const std::array<uint32_t, 3>& res) {
	return static_cast<uint64_t>(res[0]) * res[1] * res[2];
}

/**
 * 自动放大的分辨率超出探针预算时等比收紧（baseRes 是地板；配置本身已超预算则不动）。
 * 先乘一个统一缩放因子，再逐格减仍在 baseRes 之上的轴，结果确定且不越过预算。
 */
inline std::array<uint32_t, 3> shrinkDerivedResToBudget(std::array<uint32_t, 3> res,
	const std::array<uint32_t, 3>& baseRes, uint32_t maxProbes) {
	if (maxProbes == 0u || gridResProduct(res) <= maxProbes)
		return res;
	if (gridResProduct(baseRes) >= maxProbes)
		return baseRes;  // 配置本身已超预算 ⟹ 不自动放大，原样保留配置值
	const double ratio = static_cast<double>(maxProbes) / static_cast<double>(gridResProduct(res));
	const double scale = std::pow(ratio, 1.0 / 3.0);
	for (int a = 0; a < 3; ++a) {
		const uint32_t scaled
			= static_cast<uint32_t>(std::floor(static_cast<double>(res[a]) * scale));
		res[a] = std::max(baseRes[a], std::max(2u, scaled));
	}
	while (gridResProduct(res) > maxProbes) {
		int pick = -1;
		for (int a = 0; a < 3; ++a)
			if (res[a] > baseRes[a] && res[a] > 2u && (pick < 0 || res[a] > res[pick]))
				pick = a;
		if (pick < 0)
			break;  // baseRes 乘积 < maxProbes 时不可达；防御性退出
		--res[pick];
	}
	return res;
}

/**
 * 从 AABB 与配置的基础分辨率派生生效分辨率：
 *  - 每轴至少保留 `baseRes`（室内/小场景不变）；
 *  - 轴跨度大到间距超过 `targetSpacingMeters` 时放大该轴；
 *  - 总探针数超过 `maxProbes` 时把放大后的分辨率等比收回预算内（baseRes 本身已超预算时
 *    不削减配置值，配置是用户的显式选择）。
 * @param aabb             生效网格 AABB（派生默认不外扩；显式可带 padding）
 * @param baseRes          配置里的 res（每轴 ≥ 2；派生时作为每轴地板）
 * @param targetSpacingMeters 目标格距上限（米）
 * @param maxProbes        自动放大的探针数预算
 * @return 生效分辨率（每轴格点数，含两端点）
 */
export inline std::array<uint32_t, 3> deriveRtgiGridRes(const Aabb3& aabb,
	const std::array<uint32_t, 3>& baseRes,
	double targetSpacingMeters = kRtgiGridTargetSpacingMeters,
	uint32_t maxProbes = kRtgiGridDerivedMaxProbes) {
	std::array<uint32_t, 3> out = baseRes;
	for (int a = 0; a < 3; ++a)
		out[a] = derivedResForAxis(aabb.max[a] - aabb.min[a], baseRes[a], targetSpacingMeters);
	return shrinkDerivedResToBudget(out, baseRes, maxProbes);
}

/** 生效网格 AABB 的来源（启动日志/工具共用口径）。 */
export enum class RtgiGridBoundsSource : uint8_t {
	Explicit,       ///< runtime.lua 显式给出 aabb_min/aabb_max（原样覆盖）
	Derived,        ///< 由场景模型实体 + sidecar asset.aabb 推导（默认不外扩；退化轴保底）
	RuntimeDefault, ///< 无显式、无可推导实体的 RuntimeConfig 默认盒
};

/** 来源名（日志与工具输出用）。 */
export inline const char* rtgiGridBoundsSourceName(RtgiGridBoundsSource source) {
	switch (source) {
	case RtgiGridBoundsSource::Explicit: return "explicit";
	case RtgiGridBoundsSource::Derived: return "derived";
	case RtgiGridBoundsSource::RuntimeDefault: return "runtime-default";
	}
	return "runtime-default";
}

/** 生效网格解析结果。 */
export struct RtgiGridBoundsResolution {
	Aabb3 aabb;
	std::array<uint32_t, 3> res = {8, 4, 8};  ///< 生效格点数（显式/默认=配置 res；推导=按密度派生）
	RtgiGridBoundsSource source = RtgiGridBoundsSource::RuntimeDefault;
	uint32_t contributingEntities = 0;
	std::vector<std::string> missingFiles;
};

/**
 * 网格 AABB 优先级解析（单一来源规则）：
 *  1. 显式 `aabb_min` + `aabb_max`（必须成对；只写一枚 = 错误，不静默回落）原样使用；
 *  2. 否则按 `deriveRtgiGridBounds` 从场景实体 + 资产 AABB 推导（默认不外扩）；
 *  3. 都没有贡献 → 保持 `RuntimeConfig` 默认盒（`defaultMin/defaultMax`）。
 * @param explicitMin     是否显式写了 aabb_min
 * @param explicitMax     是否显式写了 aabb_max
 * @param defaultMin      显式值或 RuntimeConfig 默认 aabb_min
 * @param defaultMax      显式值或 RuntimeConfig 默认 aabb_max
 * @param entities        场景实体
 * @param assets          资产 AABB 快照
 * @param baseRes         配置里的 rtgi.grid.res（显式/默认原样使用；推导时作为地板）
 * @return 失败 = 只写了一枚 AABB 键；成功 = 解析结果（含生效分辨率）
 */
export inline std::expected<RtgiGridBoundsResolution, std::string> resolveRtgiGridBounds(
	bool explicitMin, bool explicitMax,
	const std::array<double, 3>& defaultMin, const std::array<double, 3>& defaultMax,
	const std::vector<SceneEntityDesc>& entities,
	std::span<const RtgiGridAssetBounds> assets,
	const std::array<uint32_t, 3>& baseRes,
	double paddingMeters = kRtgiGridBoundsPaddingMeters) {
	if (explicitMin != explicitMax)
		return std::unexpected(std::string{
			"rtgi.grid 的 aabb_min/aabb_max 必须成对出现（只写其中一枚 = 配置错误，不静默回落）"});
	RtgiGridBoundsResolution out;
	out.res = baseRes;
	if (explicitMin) {
		out.source = RtgiGridBoundsSource::Explicit;
		out.aabb.min = {defaultMin[0], defaultMin[1], defaultMin[2]};
		out.aabb.max = {defaultMax[0], defaultMax[1], defaultMax[2]};
		return out;
	}
	RtgiGridBoundsDerivation derived = deriveRtgiGridBounds(entities, assets, paddingMeters);
	out.missingFiles = std::move(derived.missingFiles);
	if (derived.derived()) {
		out.source = RtgiGridBoundsSource::Derived;
		out.aabb = derived.aabb;
		out.res = deriveRtgiGridRes(derived.aabb, baseRes);
		out.contributingEntities = derived.contributingEntities;
		return out;
	}
	out.source = RtgiGridBoundsSource::RuntimeDefault;
	out.aabb.min = {defaultMin[0], defaultMin[1], defaultMin[2]};
	out.aabb.max = {defaultMax[0], defaultMax[1], defaultMax[2]};
	return out;
}

}  // namespace Knodax
