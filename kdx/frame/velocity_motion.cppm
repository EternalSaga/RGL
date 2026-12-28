module;
#include <glm/glm.hpp>
#include <entt/entt.hpp>
export module velocity_motion;

import kdxstd;
import scene_context;  // Transform / MeshRef（absolute 世界矩阵的真相源）

namespace Knodax {

/**
 * velocity_motion —— 逐帧「哪些非蒙皮刚体搬动过」的判定接缝（kdxframe，零设备）。
 *
 * ## 拆的判据（职责边界，不是文件余量）
 * animationSystem 的职责是「采样 clip → 调色板 → 跨帧换手」；本模块只回答一个不同轴的问题：
 * 「哪些 objectSlot 的 absolute 世界矩阵与上一帧不同」。输入 = registry 的 Transform/MeshRef +
 * 上一帧快照，输出 = moved 位 + 更新后的快照；不认识动画、不写 draw list、不碰 GPU。
 * 与 rigid_motion.cppm 的分工：那边按帧号**改**刚体位姿（激励），这边**读**改后的位姿判 moved
 * （判据）；两者失效形态不同（姿态错 vs 判据错）。触发拆分 = ecs_impl.cppm 加本逻辑后
 * 510/500 代码行贴护栏，按 rigid_motion 先例拆，不压行数。
 *
 * ## 为什么用 absolute 而不是相对矩阵
 * 相机推拉时渲染原点按 6.25 cm 粒度跳，toRelativeModel 减原点 ⟹ 所有静态对象的相对矩阵
 * 也跟着跳，拿它比会把全场误标成 moved（静态对象的速度从全屏 pass 改走 prepass，逐字节不再
 * 不变）。Transform::absolute 是物理/刚体钩子的真相源，不随渲染原点跳。
 *
 * ## 时序（顺序反了恒判 moved=false）
 * physics 钩子在 postCamera 相位（早于 animation）已写好本帧 tf.absolute，而 prevAbsolute
 * 此刻还装着上一帧的值 ⟹ **先比后换**；第一帧没有快照就把全槽 moved 置 0（无历史，写零无意义），
 * 只填快照。
 *
 * @param slotCount 已用对象槽数（NextObjectSlot::next）
 * @param prevAbsolute 跨帧持有的上一帧快照（本函数末尾更新为本帧）
 * @param moved 本帧输出，长度 = slotCount，1 = 这一槽动过
 */
export inline void snapshotMovedObjects(entt::registry& rg, uint32_t slotCount,
	std::vector<glm::dmat4>& prevAbsolute, std::vector<uint8_t>& moved) {
	moved.assign(slotCount, uint8_t{0});
	const bool havePrev = !prevAbsolute.empty();
	if (!havePrev)
		prevAbsolute.assign(slotCount, glm::dmat4{1.0});
	rg.view<const MeshRef, const Transform>().each([&](const MeshRef& ref, const Transform& tf) {
		if (ref.objectSlot >= slotCount)
			return;
		if (havePrev)
			moved[ref.objectSlot] = tf.absolute == prevAbsolute[ref.objectSlot] ? 0u : 1u;
		prevAbsolute[ref.objectSlot] = tf.absolute;
	});
}

}  // namespace Knodax
