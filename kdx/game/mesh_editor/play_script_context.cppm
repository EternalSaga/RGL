module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
/**
 * play_script 的**共享 FFI 上下文分区**（`module play_script:context;`）。
 *
 * 拆的判据 = 文件代码行护栏：`play_script:impl` 在加入 VFX FFI 后超过 500 代码行，
 * 把「脚本侧标量/错误码/宿主上下文 + 共享就位守卫」搬到本分区，供 `:impl`（原 FFI 与
 * State 生命周期）和 `:vfx_ffi`（VFX 7 条 extern）共同 import。主接口不 re-export ⟹
 * 公开面零增长；本分区只住值类型与 helper，不持 State/句柄。
 */
module play_script:context;

import play_script;  // PlayTargets（宿主上下文按值持有）
import kdxstd;
import lua.embed;
import vfx_runtime;  // VfxRuntime（ctx 查找）

namespace Knodax {

/**
 * 脚本侧 Vec3（12B 平凡聚合体，字段 float —— lua_cpp 的硬约束：`Aggregate` 必须放得进
 * `Value` 的 16B payload，三个 double 是 24B 会被 static_assert 挡下）。
 */
struct PlayVec3 {
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
};

/** 脚本侧错误码（`Result` 的 E；失败给 `(nil, code)`）。 */
enum class PlayError : int32_t {
	none = 0,
	notReady = 1,       ///< 宿主上下文没就位（脚本在 load/frame 之外被调用）
	badCell = 2,        ///< 格号越界或图不在
	badEntity = 3,      ///< hero/chest 实体不存在或缺 Transform
	noAnimation = 4,    ///< 实体缺 AnimationState（装配方没挂组件）
	badArg = 5,         ///< 参数不可用（例如非有限数 / 未知 marker 名 / 非法倍速）
	scriptError = 6,    ///< 实体脚本分发失败（脚本运行期错误/未装载）
	badHandle = 7,      ///< VFX 实例句柄不存在或已结束
	vfxUnavailable = 8, ///< registry ctx 没有 VfxRuntime（vfx 门关）
	vfxFailed = 9,      ///< play_vfx 失败（描述符缺失/校验错/粒子池耗尽；日志点名 id 与路径）
};

using VoidResult = lua::ffi::Result<void, PlayError>;
using VecResult = lua::ffi::Result<PlayVec3, PlayError>;
using NumberResult = lua::ffi::Result<double, PlayError>;

/**
 * 脚本 extern 的宿主上下文。lua_cpp 的 `Extern(name, C&, R(*)(C&, A...))` 把它装进闭包的
 * 一个 upvalue，**脚本可见签名里没有它**（契约清单只多一个 `has_context`）。
 *
 * 生命周期：context 必须活过 State（这里是 `PlayScript::Impl` 的成员，同生共死）。
 * `targets` 按值持有一份（含整图的 `shared_ptr`）⟹ 不依赖装配方的 ctx 桶是否搬家。
 * 单线程：与 VM 同规，不做同步。
 */
struct PlayScriptContext {
	entt::registry* rg = nullptr;
	PlayTargets targets;
	uint64_t stepIndex = 0;  ///< 本帧步号（写 AnimationState::startStep 的零点）
};

/** 宿主上下文是否就位（脚本只在本模块的 load/frame 内运行；不在内 = FFI 调用失败）。 */
[[nodiscard]] inline bool ready(const PlayScriptContext& ctx) {
	return ctx.rg != nullptr && ctx.targets.map != nullptr;
}

/** `Result<void,E>` 成功（Lua 侧是 `true`，不是 0 个值）。 */
[[nodiscard]] inline VoidResult voidOk() { return VoidResult::ok(); }

/** `Result<void,E>` 失败（Lua 侧是 `(nil, code)`）。 */
[[nodiscard]] inline VoidResult voidFail(PlayError error) { return VoidResult::fail(error); }

/** 取 registry ctx 里的 VFX 运行时（门关/未挂载 = nullptr；不缓存指针，ctx 桶搬家安全）。 */
[[nodiscard]] inline VfxRuntime* vfxRuntime(const PlayScriptContext& ctx) {
	if (!ready(ctx))
		return nullptr;
	const auto* slot = ctx.rg->ctx().find<std::shared_ptr<VfxRuntime>>();
	return slot != nullptr && *slot != nullptr ? slot->get() : nullptr;
}

/** 把脚本侧句柄（Lua number）转成实例句柄；非正/非整数/超精度范围 = 非法。 */
[[nodiscard]] inline bool handleFromDouble(double value, uint64_t& out) {
	if (!std::isfinite(value) || value < 1.0 || value > 9007199254740992.0
		|| std::floor(value) != value)
		return false;
	out = static_cast<uint64_t>(value);
	return true;
}

}  // namespace Knodax
