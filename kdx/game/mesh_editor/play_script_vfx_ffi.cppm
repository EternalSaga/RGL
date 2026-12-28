module;
#include <glm/glm.hpp>
/**
 * play_script 的 **VFX FFI 分区**（`module play_script:vfx_ffi;`）。
 *
 * 7 条 `play_vfx` / `vfx_*` extern 的实现：把脚本的坐标/句柄转发给 registry ctx 的
 * `VfxRuntime`（P3-b）。拆出的判据 = 文件代码行护栏（:impl 加入本批后超 500 代码行），
 * 共享类型/守卫住 `:context`，注册表仍在 `:impl` 的 `registerFfi`（单一真相源）。
 */
module play_script:vfx_ffi;

import play_script;  // 分区 impl unit 显式 import 主接口
import :context;     // PlayScriptContext / PlayError / ready / vfxRuntime / handleFromDouble
import kdxstd;
import lua.embed;
import vfx_runtime;    // VfxRuntime / VfxAnchors
import vfx_descriptor; // VfxDescriptor（vfx_duration/vfx_marker）
import kdxlogger;

namespace Knodax {

/**
 * FFI：`play_vfx(id, caster_x, caster_y, caster_z, caster_yaw,
 *                target_x, target_y, target_z, target_yaw) -> handle | nil, Err`。
 * 锚点坐标/yaw 由脚本从现有查询（`hero_position` / `cell_center`）给出，宿主只转成
 * `VfxAnchors` 调 `VfxRuntime::play`。失败日志点名 id 与描述符路径。
 */
NumberResult ffiPlayVfx(PlayScriptContext& ctx, std::string_view id, double casterX,
	double casterY, double casterZ, double casterYaw, double targetX, double targetY,
	double targetZ, double targetYaw) {
	if (!ready(ctx))
		return NumberResult::fail(PlayError::notReady);
	VfxRuntime* runtime = vfxRuntime(ctx);
	if (runtime == nullptr)
		return NumberResult::fail(PlayError::vfxUnavailable);
	if (id.empty() || !std::isfinite(casterX) || !std::isfinite(casterY)
		|| !std::isfinite(casterZ) || !std::isfinite(casterYaw)
		|| !std::isfinite(targetX) || !std::isfinite(targetY)
		|| !std::isfinite(targetZ) || !std::isfinite(targetYaw))
		return NumberResult::fail(PlayError::badArg);
	VfxAnchors anchors;
	anchors.caster = VfxAnchor{.position = {casterX, casterY, casterZ}, .yawDeg = casterYaw};
	anchors.target = VfxAnchor{.position = {targetX, targetY, targetZ}, .yawDeg = targetYaw};
	auto played = runtime->play(id, anchors);
	if (!played) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("play script: play_vfx('{}') 失败: {}", id, played.error());
		return NumberResult::fail(PlayError::vfxFailed);
	}
	return NumberResult::ok(static_cast<double>(*played));
}

/** FFI：`vfx_duration(handle) -> number | nil, Err`（实例描述符的 effect duration 秒）。 */
NumberResult ffiVfxDuration(PlayScriptContext& ctx, double handle) {
	if (!ready(ctx))
		return NumberResult::fail(PlayError::notReady);
	VfxRuntime* runtime = vfxRuntime(ctx);
	if (runtime == nullptr)
		return NumberResult::fail(PlayError::vfxUnavailable);
	uint64_t id = 0;
	if (!handleFromDouble(handle, id))
		return NumberResult::fail(PlayError::badArg);
	const VfxDescriptor* descriptor = runtime->instanceDescriptor(id);
	if (descriptor == nullptr)
		return NumberResult::fail(PlayError::badHandle);
	return NumberResult::ok(descriptor->duration);
}

/** FFI：`vfx_marker(handle, name) -> number | nil, Err`（name ∈ release/hit/end）。 */
NumberResult ffiVfxMarker(PlayScriptContext& ctx, double handle, std::string_view name) {
	if (!ready(ctx))
		return NumberResult::fail(PlayError::notReady);
	VfxRuntime* runtime = vfxRuntime(ctx);
	if (runtime == nullptr)
		return NumberResult::fail(PlayError::vfxUnavailable);
	uint64_t id = 0;
	if (!handleFromDouble(handle, id))
		return NumberResult::fail(PlayError::badArg);
	const VfxDescriptor* descriptor = runtime->instanceDescriptor(id);
	if (descriptor == nullptr)
		return NumberResult::fail(PlayError::badHandle);
	if (name == "release")
		return NumberResult::ok(descriptor->markers.release);
	if (name == "hit")
		return NumberResult::ok(descriptor->markers.hit);
	if (name == "end")
		return NumberResult::ok(descriptor->markers.end);
	return NumberResult::fail(PlayError::badArg);
}

/** FFI：`vfx_cancel(handle) -> true | nil, Err`（立即回收，不发事件）。 */
VoidResult ffiVfxCancel(PlayScriptContext& ctx, double handle) {
	if (!ready(ctx))
		return voidFail(PlayError::notReady);
	VfxRuntime* runtime = vfxRuntime(ctx);
	if (runtime == nullptr)
		return voidFail(PlayError::vfxUnavailable);
	uint64_t id = 0;
	if (!handleFromDouble(handle, id) || !runtime->stop(id))
		return voidFail(PlayError::badHandle);
	return voidOk();
}

/** FFI：`vfx_skip(handle) -> true | nil, Err`（oneshot 补发事件后回收；loop 直接停）。 */
VoidResult ffiVfxSkip(PlayScriptContext& ctx, double handle) {
	if (!ready(ctx))
		return voidFail(PlayError::notReady);
	VfxRuntime* runtime = vfxRuntime(ctx);
	if (runtime == nullptr)
		return voidFail(PlayError::vfxUnavailable);
	uint64_t id = 0;
	if (!handleFromDouble(handle, id) || !runtime->skip(id))
		return voidFail(PlayError::badHandle);
	return voidOk();
}

/** FFI：`vfx_set_paused(paused) -> true | nil, Err`（runtime 级展示时钟暂停）。 */
VoidResult ffiVfxSetPaused(PlayScriptContext& ctx, bool paused) {
	if (!ready(ctx))
		return voidFail(PlayError::notReady);
	VfxRuntime* runtime = vfxRuntime(ctx);
	if (runtime == nullptr)
		return voidFail(PlayError::vfxUnavailable);
	runtime->setPaused(paused);
	return voidOk();
}

/** FFI：`vfx_set_time_scale(scale) -> true | nil, Err`（runtime 级倍速；非有限或 <0 拒绝）。 */
VoidResult ffiVfxSetTimeScale(PlayScriptContext& ctx, double scale) {
	if (!ready(ctx))
		return voidFail(PlayError::notReady);
	VfxRuntime* runtime = vfxRuntime(ctx);
	if (runtime == nullptr)
		return voidFail(PlayError::vfxUnavailable);
	if (!std::isfinite(scale) || scale < 0.0)
		return voidFail(PlayError::badArg);
	auto applied = runtime->setTimeScale(scale);
	if (!applied) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("play script: vfx_set_time_scale 失败: {}", applied.error());
		return voidFail(PlayError::badArg);
	}
	return voidOk();
}

}  // namespace Knodax
