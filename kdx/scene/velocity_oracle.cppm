module;
#include <glm/glm.hpp>
export module velocity_oracle;

import kdxstd;
import kdxlogger;
import scene_forward_types_generated;  // ObjectSkin（按 jointCount 找蒙皮槽）

namespace Knodax {

/**
 * velocity_oracle —— D 批（债-35 ②）**诊断用**闭式读数采集（kdxscene，零设备）。
 *
 * 拆的判据 = 职责边界：renderListSystem 的职责是「把实体状态镜进 FrameDrawList」；本模块只回答
 * 「给定两帧调色板/对象矩阵/VP/内容位移，前四根关节各自的屏幕位移是多少并打一行日志」——
 * 输入全是值/span，不读 registry、不写 draw list、不碰 GPU。失效形态不同轴：那边错了是
 * draw list 错，这里错了是阳性锚的闭式参照错（判据本身有独立单测在 velocity_field.cppm）。
 *
 * 口径与 velocity_field::objectPointVelocityPx **逐式一致**：局部点取关节调色板的平移列
 * （= 该关节局部原点的蒙皮后位置），用各帧 model 矩阵搬进各帧渲染空间，再各投各的 VP，
 * 速度 = (uvPrev − uvCur) + (cCur − cPrev)（uv 已含 y 翻转；日志只给 uv 差，乘 extent 由读表人做）。
 */
export struct VelocityOracleReading {
	uint32_t joint = 0;
	glm::vec2 dUv{0.0f};       ///< uvPrev − uvCur（y 向下，未乘 extent）
	glm::vec2 cCur{0.0f};      ///< 本帧内容位移
	glm::vec2 cPrev{0.0f};     ///< 上一帧内容位移
	bool valid = false;        ///< 两帧 clip.w > 0
};

/** 采集前最多四根关节的闭式读数；任何 span 越界输入直接跳过该关节，不抛（诊断层不拦帧）。 */
export inline std::vector<VelocityOracleReading> collectVelocityOracle(
	uint32_t jointCount,
	const glm::mat4* prevPalettes, uint32_t prevOffset,
	const glm::mat4* curPalettes, uint32_t curOffset,
	const glm::mat4& prevModel, const glm::mat4& curModel,
	const glm::mat4& prevViewProj, const glm::mat4& curViewProj,
	glm::vec2 cCur, glm::vec2 cPrev,
	uint32_t prevPaletteSize, uint32_t curPaletteSize) {
	std::vector<VelocityOracleReading> out;
	out.reserve(4u);
	const uint32_t joints = glm::min(jointCount, 4u);
	const auto uvOf = [](const glm::vec4& c) {
		return glm::vec2(c.x / c.w * 0.5f + 0.5f, (1.0f - c.y / c.w) * 0.5f);
	};
	for (uint32_t j = 0u; j < joints; ++j) {
		if (prevOffset + j >= prevPaletteSize || curOffset + j >= curPaletteSize)
			continue;
		const glm::vec3 localPrev = glm::vec3(prevPalettes[prevOffset + j][3u]);
		const glm::vec3 localCur = glm::vec3(curPalettes[curOffset + j][3u]);
		const glm::vec4 worldPrev = prevModel * glm::vec4(localPrev, 1.0f);
		const glm::vec4 worldCur = curModel * glm::vec4(localCur, 1.0f);
		const glm::vec4 prevClip = prevViewProj * worldPrev;
		const glm::vec4 curClip = curViewProj * worldCur;
		if (prevClip.w <= 0.0f || curClip.w <= 0.0f)
			continue;
		out.push_back(VelocityOracleReading{
			.joint = j, .dUv = uvOf(prevClip) - uvOf(curClip),
			.cCur = cCur, .cPrev = cPrev, .valid = true});
	}
	return out;
}

/**
 * 门开时找第一个有蒙皮数据的槽、采集并打 `VELOCITY_ORACLE` 日志（一行/关节，前四根）。
 * 把「门 + 槽搜索 + 日志」整块收在本模块，调用方只留一句调用——这是把 renderListSystem
 * 的函数体/认知复杂度压回护栏内的职责拆分，不是压行数：本函数自己只做这一件事。
 * @param enabled 调用方算好的复合门（SceneAnimation::enabled && velocityObjectMotion）
 */
export inline void logVelocityOracleIfEnabled(bool enabled, uint64_t stepIndex,
	std::span<const ObjectSkin> skins,
	const std::vector<glm::mat4>& prevPalettes, const std::vector<uint32_t>& prevOffsets,
	const std::vector<glm::mat4>& curPalettes,
	const std::vector<glm::mat4>& prevMatrices, const std::vector<glm::mat4>& curMatrices,
	const glm::mat4& prevViewProj, const glm::mat4& curViewProj,
	glm::vec2 cCur, glm::vec2 cPrev) {
	if (!enabled || KDXLogger::getInstance() == nullptr)
		return;
	for (uint32_t slot = 0u; slot < skins.size(); ++slot) {
		if (skins[slot].jointCount == 0u || slot >= prevOffsets.size())
			continue;
		const uint32_t pOff = prevOffsets[slot];
		const uint32_t cOff = skins[slot].paletteOffset;
		if (pOff == ~uint32_t{0} || pOff >= prevPalettes.size() || cOff >= curPalettes.size()
			|| slot >= prevMatrices.size() || slot >= curMatrices.size())
			continue;
		const auto readings = collectVelocityOracle(skins[slot].jointCount,
			prevPalettes.data(), pOff, curPalettes.data(), cOff,
			prevMatrices[slot], curMatrices[slot], prevViewProj, curViewProj,
			cCur, cPrev,
			static_cast<uint32_t>(prevPalettes.size()),
			static_cast<uint32_t>(curPalettes.size()));
		auto* logger = KDXLogger::getInstance();
		for (const auto& r : readings)
			logger->info("VELOCITY_ORACLE step={} slot={} joint={} "
				"dUv=({:.7f},{:.7f}) cCur=({:.5f},{:.5f}) cPrev=({:.5f},{:.5f}) valid={}",
				stepIndex, slot, r.joint, r.dUv.x, r.dUv.y,
				r.cCur.x, r.cCur.y, r.cPrev.x, r.cPrev.y, r.valid);
		break;
	}
}

/**
 * 债-212：非蒙皮刚体（物理球 / 脚本搬动的箱子）的闭式 oracle。
 * 与 `collectVelocityOracle` 逐式一致，只是局部点固定取对象原点（identity 调色板的平移列），
 * 且槽由 `movedSlots` 指定而不是按 jointCount 搜。输出 dUv（uvPrev − uvCur）与内容位移；
 * 乘 extent 得像素速度，与 `objectPointVelocityPx` 同口径（容差推导见 docs/在飞帧_plan.md）。
 */
export inline void logMovedObjectVelocityOracle(bool enabled, uint64_t stepIndex,
	std::span<const uint8_t> movedSlots,
	const std::vector<glm::mat4>& prevMatrices, const std::vector<glm::mat4>& curMatrices,
	const glm::mat4& prevViewProj, const glm::mat4& curViewProj,
	glm::vec2 cCur, glm::vec2 cPrev) {
	if (!enabled || KDXLogger::getInstance() == nullptr)
		return;
	const glm::mat4 identity{1.0f};
	for (uint32_t slot = 0u; slot < movedSlots.size(); ++slot) {
		if (movedSlots[slot] == 0u || slot >= prevMatrices.size() || slot >= curMatrices.size())
			continue;
		const auto readings = collectVelocityOracle(1u, &identity, 0u, &identity, 0u,
			prevMatrices[slot], curMatrices[slot], prevViewProj, curViewProj,
			cCur, cPrev, 1u, 1u);
		if (readings.empty())
			continue;
		const auto& r = readings[0];
		KDXLogger::getInstance()->info("MOVED_ORACLE step={} slot={} dUv=({:.9f},{:.9f}) "
			"cCur=({:.5f},{:.5f}) cPrev=({:.5f},{:.5f}) valid={}",
			stepIndex, slot, r.dUv.x, r.dUv.y, r.cCur.x, r.cCur.y,
			r.cPrev.x, r.cPrev.y, r.valid);
	}
}

}  // namespace Knodax
