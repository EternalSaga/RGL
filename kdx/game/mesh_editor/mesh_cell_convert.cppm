module;
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <fmt/format.h>
/**
 * mesh_cell_convert —— 场景实体（装配期已摆好的 model entity）→ CellMap Placement 的纯换算
 * （kdxgame，纯 CPU、零 ECS、零文件 IO）。
 *
 * 痛点：美术已经在 scene profile 里摆好的柜子/房子，应能直接转成可交互/可挂脚本/可配入口
 * portal 的 Placement，不删掉再重新摆放。本模块只做「世界矩阵 + 资产尺寸 → 吸附后的
 * Placement + 偏差预览」，不碰会话/撤销/ECS；撤销由删除这批 placement 回到「该 asset 无
 * placement → apply 恢复装配期原姿」完成（见 mesh_cell_apply 的池停车范围）。
 *
 * 判据 = tests/test_mesh_cell_convert.cppm：
 *  - 世界矩阵分解（平移/绕 Y 最近 90° 朝向/等比 scale）；
 *  - 占格/层/中心按 doc 的 origin/unit/level_height/base_y 反算，snapped 中心与
 *    placementTransform 同一条公式；
 *  - 越界/与已有摆放重叠/新摆放互相重叠 = 明确拒绝（不静默挪走/截断）；
 *  - 偏差超阈值给 warnings + significantSnap（编辑器预览要求确认）。
 */
export module mesh_cell_convert;

import kdxstd;
import mesh_cell_map;
import mesh_cell_apply;

namespace Knodax {

/** 一条场景实体 → Placement 的转换预览（placement.id=0，由调用方/会话分配）。 */
export struct PlacementConversionPreview {
	Placement placement;              ///< 吸附后的摆放（id=0；asset/格/层/朝向/scale 已填）
	glm::dvec3 originalCenter{0.0};   ///< 原场景实体世界中心（Transform 平移列）
	glm::dvec3 snappedCenter{0.0};    ///< 吸附后摆放的世界中心（与 placementTransform 同式）
	double positionDelta = 0.0;       ///< |originalCenter - snappedCenter|（米）
	double originalYawDeg = 0.0;      ///< 原朝向（度，[0,360)）
	double yawDeltaDeg = 0.0;         ///< 朝向吸附偏差（度，[0,180]）
	double exactLevel = 0.0;          ///< 未取整的层号（底面反算）
	bool significantSnap = false;     ///< 偏差超过预览确认阈值（编辑器须提示确认）
	std::vector<std::string> warnings;  ///< 可读偏差说明（空 = 完全贴合网格）
};

namespace {

constexpr double kYawSnapSignificantDeg = 5.0;

/** 朝向归一化到 [0, 360)。 */
double normalizeDeg(double deg) {
	double out = std::fmod(deg, 360.0);
	if (out < 0.0)
		out += 360.0;
	return out;
}

/** 两个朝向角的最小夹角（[0, 180]）。 */
double yawGapDeg(double a, double b) {
	const double d = std::fabs(normalizeDeg(a) - normalizeDeg(b));
	return d > 180.0 ? 360.0 - d : d;
}

/** 四舍五入到最近整数（double 域；负数也按半值向上）。 */
int64_t roundToInt(double value) {
	return static_cast<int64_t>(std::floor(value + 0.5));
}

/** 与 mesh_cell_apply 的 placementTransform 同一式子的世界中心（只算中心，不算矩阵）。 */
glm::dvec3 snappedCenterOf(const CellMap& map, const Placement& p,
	const PlacementAssetInfo& info) {
	const CellRect rect = footprintOf(p);
	const glm::dvec3 visual{info.width * p.scale, info.height * p.scale, info.depth * p.scale};
	return glm::dvec3{
		map.originX + (static_cast<double>(rect.x) + rect.width * 0.5) * map.unitMeters,
		map.baseY + static_cast<double>(p.level) * map.levelHeight + visual.y * 0.5,
		map.originZ + (static_cast<double>(rect.z) + rect.depth * 0.5) * map.unitMeters};
}

/** 两个足迹矩形是否相交。 */
bool rectsOverlap(const CellRect& a, const CellRect& b) {
	return a.x < static_cast<uint64_t>(b.x) + b.width
		&& b.x < static_cast<uint64_t>(a.x) + a.width
		&& a.z < static_cast<uint64_t>(b.z) + b.depth
		&& b.z < static_cast<uint64_t>(a.z) + a.depth;
}

/** 资产尺寸/矩阵有限性与正尺度校验（失败 = 可读原因）。 */
std::optional<std::string> validateConversionInputs(const PlacementAssetInfo& info,
	const glm::dmat4& world) {
	const bool dimsOk = std::isfinite(info.width) && std::isfinite(info.depth)
		&& std::isfinite(info.height) && info.width > 0.0 && info.depth > 0.0
		&& info.height > 0.0 && std::isfinite(info.geomWidth)
		&& std::isfinite(info.geomDepth) && std::isfinite(info.geomHeight)
		&& info.geomWidth > 0.0 && info.geomDepth > 0.0 && info.geomHeight > 0.0;
	if (!dimsOk)
		return std::string{"资产尺寸非法（非正/非有限），不能换算摆放"};
	for (int c = 0; c < 4; ++c)
		for (int r = 0; r < 4; ++r)
			if (!std::isfinite(world[c][r]))
				return std::string{"场景实体世界矩阵含非有限值，不能换算摆放"};
	const double sx = glm::length(glm::dvec3{world[0]});
	const double sy = glm::length(glm::dvec3{world[1]});
	const double sz = glm::length(glm::dvec3{world[2]});
	if (!(sx > 0.0) || !(sy > 0.0) || !(sz > 0.0))
		return std::string{"场景实体尺度为 0，不能换算摆放"};
	return std::nullopt;
}

/** 世界矩阵三列长度反推 placement.scale（视觉/原生 × scale）。 */
double placementScaleOf(const PlacementAssetInfo& info, const glm::dmat4& world) {
	const double sx = glm::length(glm::dvec3{world[0]});
	const double sy = glm::length(glm::dvec3{world[1]});
	const double sz = glm::length(glm::dvec3{world[2]});
	return (sx * info.geomWidth / info.width + sy * info.geomHeight / info.height
		+ sz * info.geomDepth / info.depth) / 3.0;
}

/** 绕 Y 朝向 → 最近 90° 与偏差。 */
void resolveYaw(const glm::dmat4& world, uint16_t& yaw, double& originalYawDeg,
	double& yawDeltaDeg) {
	const glm::dvec3 col0{world[0]};
	originalYawDeg = normalizeDeg(std::atan2(-col0.z, col0.x) * 180.0 / glm::pi<double>());
	const int quarter = static_cast<int>(roundToInt(originalYawDeg / 90.0));
	yaw = static_cast<uint16_t>((quarter % 4 + 4) % 4 * 90);
	yawDeltaDeg = yawGapDeg(originalYawDeg, static_cast<double>(yaw));
}

/** 足迹占格与最近格角（越界/过大 = 可读错误）。 */
std::expected<std::pair<int64_t, int64_t>, std::string> resolveFootprint(
	const CellMap& map, const PlacementAssetInfo& info, double scale, uint16_t yaw,
	const glm::dvec3& center, int64_t& cellX, int64_t& cellZ) {
	const bool rotated = yaw == 90 || yaw == 270;
	const double worldXExtent = (rotated ? info.depth : info.width) * scale;
	const double worldZExtent = (rotated ? info.width : info.depth) * scale;
	const int64_t cellsX = std::max<int64_t>(1,
		static_cast<int64_t>(std::ceil(worldXExtent / map.unitMeters - 1e-9)));
	const int64_t cellsZ = std::max<int64_t>(1,
		static_cast<int64_t>(std::ceil(worldZExtent / map.unitMeters - 1e-9)));
	if (cellsX > 65535 || cellsZ > 65535)
		return std::unexpected(fmt::format("占格过大（{}×{} 格），超过 Placement 上限",
			cellsX, cellsZ));
	if (static_cast<uint64_t>(cellsX) > map.width || static_cast<uint64_t>(cellsZ) > map.height)
		return std::unexpected(fmt::format("占格 {}×{} 超出地图 {}×{}",
			cellsX, cellsZ, map.width, map.height));
	const int64_t maxX = static_cast<int64_t>(map.width) - cellsX;
	const int64_t maxZ = static_cast<int64_t>(map.height) - cellsZ;
	cellX = std::clamp<int64_t>(roundToInt(
		(center.x - map.originX) / map.unitMeters - cellsX * 0.5), 0, maxX);
	cellZ = std::clamp<int64_t>(roundToInt(
		(center.z - map.originZ) / map.unitMeters - cellsZ * 0.5), 0, maxZ);
	return std::pair<int64_t, int64_t>{cellsX, cellsZ};
}

/** 把吸附偏差写进 warnings + significantSnap。 */
void appendSnapWarnings(PlacementConversionPreview& out, const CellMap& map,
	const glm::dvec3& center, double bottomY, uint16_t yaw) {
	const double snapThreshold = map.unitMeters * 0.25;
	if (out.positionDelta > snapThreshold)
		out.warnings.push_back(fmt::format(
			"网格吸附位移 {:.3f} m（原中心 {:.3f},{:.3f},{:.3f} → 吸附后 {:.3f},{:.3f},{:.3f}）",
			out.positionDelta, center.x, center.y, center.z, out.snappedCenter.x,
			out.snappedCenter.y, out.snappedCenter.z));
	if (out.yawDeltaDeg > kYawSnapSignificantDeg)
		out.warnings.push_back(fmt::format(
			"朝向吸附到 {}°（原 {:.1f}°，偏差 {:.1f}°）", yaw, out.originalYawDeg,
			out.yawDeltaDeg));
	if (std::fabs(out.exactLevel - static_cast<double>(out.placement.level)) > 0.05)
		out.warnings.push_back(fmt::format(
			"层吸附到 level={}（反算 {:.2f}，底高 {:.3f} m 不在层高网格上）",
			static_cast<int>(out.placement.level), out.exactLevel, bottomY));
	out.significantSnap = !out.warnings.empty();
}

/** 分解世界矩阵并算出单条 Placement（不校验与 map 的重叠）。 */
std::expected<PlacementConversionPreview, std::string> decompose(
	const CellMap& map, const PlacementAssetInfo& info, const glm::dmat4& world) {
	if (const auto error = validateConversionInputs(info, world))
		return std::unexpected(*error);
	const double scale = placementScaleOf(info, world);
	if (!std::isfinite(scale) || scale <= 0.0)
		return std::unexpected(std::string{"场景实体换算出的 scale 非正或非有限"});
	uint16_t yaw = 0;
	double originalYawDeg = 0.0;
	double yawDeltaDeg = 0.0;
	resolveYaw(world, yaw, originalYawDeg, yawDeltaDeg);
	const glm::dvec3 center{world[3][0], world[3][1], world[3][2]};
	int64_t cellX = 0;
	int64_t cellZ = 0;
	auto cells = resolveFootprint(map, info, scale, yaw, center, cellX, cellZ);
	if (!cells)
		return std::unexpected(std::move(cells).error());
	const bool rotated = yaw == 90 || yaw == 270;
	const double visualHeight = info.height * scale;
	const double bottomY = center.y - visualHeight * 0.5;
	const double exactLevel = (bottomY - map.baseY) / map.levelHeight;
	const int64_t level = std::clamp<int64_t>(roundToInt(exactLevel), 0, 255);

	PlacementConversionPreview out;
	out.placement.id = 0;
	out.placement.asset = info.asset;
	out.placement.cellX = static_cast<uint32_t>(cellX);
	out.placement.cellZ = static_cast<uint32_t>(cellZ);
	out.placement.width = static_cast<uint16_t>(rotated ? cells->second : cells->first);
	out.placement.depth = static_cast<uint16_t>(rotated ? cells->first : cells->second);
	out.placement.level = static_cast<uint8_t>(level);
	out.placement.yaw = yaw;
	out.placement.scale = scale;
	out.originalCenter = center;
	out.snappedCenter = snappedCenterOf(map, out.placement, info);
	out.positionDelta = glm::length(center - out.snappedCenter);
	out.originalYawDeg = originalYawDeg;
	out.yawDeltaDeg = yawDeltaDeg;
	out.exactLevel = exactLevel;
	appendSnapWarnings(out, map, center, bottomY, yaw);
	return out;
}

}  // namespace

/**
 * 一条场景实体世界矩阵 → 转换预览（含与已有摆放的重叠检查；重叠/越界 = 明确拒绝）。
 * 错误串点名原因（不静默挪走或截断）。
 * @param map 当前 doc（查已有摆放重叠）
 * @param info 该 asset 的目录尺寸（asset id 从这里取）
 * @param world 场景实体的装配期世界矩阵（Transform::absolute）
 */
export std::expected<PlacementConversionPreview, std::string> previewPlacementConversion(
	const CellMap& map, const PlacementAssetInfo& info, const glm::dmat4& world) {
	auto preview = decompose(map, info, world);
	if (!preview)
		return std::unexpected(std::move(preview).error());
	const CellRect rect = footprintOf(preview->placement);
	for (const Placement& existing : map.placements) {
		const CellRect other = footprintOf(existing);
		if (rectsOverlap(rect, other))
			return std::unexpected(fmt::format(
				"转换后足迹 ({},{})+{}×{} 与已有摆放 id={} 重叠",
				rect.x, rect.z, rect.width, rect.depth, existing.id));
	}
	return preview;
}

/**
 * 一个 asset 的全部场景实体一起转成 placements（同 asset 必须整组转换，否则未转的同款
 * 实例会被 park 掉）。每条都过越界/重叠（含新摆放互相重叠）检查；任何一条失败 = 整组拒绝。
 * @param map 当前 doc
 * @param info 资产目录条目（asset id + 尺寸）
 * @param worlds 该 asset 全部场景实体的装配期世界矩阵（按槽序）
 * @return 预览表（placement.id 仍为 0，调用方按序分配 id 后一次命令提交）
 */
export std::expected<std::vector<PlacementConversionPreview>, std::string>
planAssetConversion(const CellMap& map, const PlacementAssetInfo& info,
	std::span<const glm::dmat4> worlds) {
	if (worlds.empty())
		return std::unexpected(std::string{"该 asset 没有可转换的场景实体"});
	std::vector<PlacementConversionPreview> out;
	out.reserve(worlds.size());
	for (size_t i = 0; i < worlds.size(); ++i) {
		auto preview = previewPlacementConversion(map, info, worlds[i]);
		if (!preview)
			return std::unexpected(fmt::format("第 {} 个实体（asset={}）转换被拒：{}",
				i, info.asset, preview.error()));
		const CellRect rect = footprintOf(preview->placement);
		for (size_t j = 0; j < out.size(); ++j) {
			if (rectsOverlap(rect, footprintOf(out[j].placement)))
				return std::unexpected(fmt::format(
					"第 {} 个实体与第 {} 个实体转换后足迹重叠（({},{})+{}×{}）",
					i, j, rect.x, rect.z, rect.width, rect.depth));
		}
		out.push_back(std::move(*preview));
	}
	return out;
}

}  // namespace Knodax
