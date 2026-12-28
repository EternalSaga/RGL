module;
#include <glm/glm.hpp>             // dvec3 / mat3_cast
#include <glm/gtc/quaternion.hpp>  // yawQuat 的 dquat 配置

/**
 * vfx_runtime 的**事件发射分区**（`module vfx_runtime:events;`）。
 *
 * 拆的判据 = 职责边界与失效形态：本分区只回答「给定描述符/锚点/时间窗口，哪些 marker 与
 * light_flash 被跨越、世界位置在哪」，不持实例/槽位/表、不碰 GPU 契约；槽位与每帧推进仍在
 * :impl。事件跨越口径 = :timeline 的 `countBurstCrossings`（与 burst 同一条）。
 */

module vfx_runtime:events;

import vfx_runtime;  // 分区 impl unit 显式 import 主接口（clang 不给隐式 import）
import :timeline;    // countBurstCrossings / yawQuat / kPi
import kdxstd;
import vfx_descriptor;

namespace Knodax {
namespace vfxEvents {

/**
 * `light_flash` 事件的世界坐标（绝对层）。
 * caster/target：锚点位置 + 锚点 yaw 旋转后的 offset；between：沿 caster→target 按
 * `u = clamp(at/duration)` 取点，offset 在前向水平 yaw 帧里叠加。
 */
glm::dvec3 flashPosition(const VfxEvent& event, const VfxAnchors& anchors, double duration) {
	if (event.space == VfxSpace::Between) {
		const double u = duration > 0.0
			? std::clamp(event.at / duration, 0.0, 1.0) : 0.0;
		const glm::dvec3 delta = anchors.target.position - anchors.caster.position;
		glm::dvec3 forward{delta.x, 0.0, delta.z};
		if (glm::length(forward) < 1e-9)
			forward = glm::mat3_cast(vfxTimeline::yawQuat(anchors.caster.yawDeg))
				* glm::dvec3{0.0, 0.0, 1.0};
		forward = glm::normalize(forward);
		const double baseYaw = std::atan2(forward.x, forward.z) * 180.0
			/ vfxTimeline::kPi;
		const glm::dmat3 basis = glm::mat3_cast(vfxTimeline::yawQuat(baseYaw));
		return anchors.caster.position + delta * u + basis * event.offset;
	}
	const VfxAnchor& anchor = event.space == VfxSpace::Caster
		? anchors.caster : anchors.target;
	const glm::dmat3 basis = glm::mat3_cast(vfxTimeline::yawQuat(anchor.yawDeg));
	return anchor.position + basis * event.offset;
}

/**
 * 在窗口 `(prev,cur]` 内发射 marker 跨越与 light_flash 事件（口径 = burst 跨越）。
 * @param descriptor 效果描述
 * @param handle     实例句柄（写进事件）
 * @param anchors    本帧锚点
 * @param prev       窗口起点（未回卷展示时间）
 * @param cur        窗口终点
 * @param out        追加写事件批量
 */
void emitCrossings(const VfxDescriptor& descriptor, uint64_t handle, const VfxAnchors& anchors,
	double prev, double cur, VfxEvents& out) {
	const bool loop = descriptor.mode == VfxMode::Loop;
	const double end = loop ? cur : std::min(cur, descriptor.duration);
	if (!(end > prev))
		return;
	struct MarkerSlot {
		const char* name;
		double at;
	};
	const MarkerSlot slots[] = {
		{.name = "release", .at = descriptor.markers.release},
		{.name = "hit", .at = descriptor.markers.hit},
		{.name = "end", .at = descriptor.markers.end},
	};
	for (const MarkerSlot& slot : slots) {
		const uint64_t crossed = vfxTimeline::countBurstCrossings(slot.at, prev, end,
			descriptor.duration, loop);
		const glm::dvec3 markerPosition = std::string_view{slot.name} == "release"
			? anchors.caster.position : anchors.target.position;
		for (uint64_t i = 0; i < crossed; ++i)
			out.markers.push_back(VfxMarkerEvent{
				.handle = handle,
				.id = descriptor.id,
				.marker = slot.name,
				.atSeconds = slot.at,
				.position = markerPosition,
			});
	}
	for (const auto& [name, event] : descriptor.events) {
		const uint64_t crossed = vfxTimeline::countBurstCrossings(event.at, prev, end,
			descriptor.duration, loop);
		for (uint64_t i = 0; i < crossed; ++i)
			out.lightFlashes.push_back(VfxLightFlashEvent{
				.handle = handle,
				.id = descriptor.id,
				.marker = name,
				.position = flashPosition(event, anchors, descriptor.duration),
				.color = event.color,
				.intensity = event.intensity,
				.range = event.range,
				.duration = event.duration,
			});
	}
}

}  // namespace vfxEvents
}  // namespace Knodax
