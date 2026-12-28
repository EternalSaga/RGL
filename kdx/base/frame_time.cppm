module;

export module frame_time;

import kdxstd;  // uint32_t / std::clamp 的唯一出口（GMF 不引 STL 头，纪律见 checks）

/**
 * frame_time —— 渲染帧时间的**单一入口**（确定性议题二 T0，T1a 把限幅值改成数据参数，
 * T1b-1 增步号三字段；设计见 docs/确定性_讨论稿.md §2 T0 / T1 参数面 / T1b）
 *
 * ## 为什么纯函数住 kdxbase
 *
 * 本模块不认识 SDL / Vulkan / entt：墙钟由帧循环在最外层采样一次，以 float 毫秒传入，
 * 这里只做「间隔 → 限幅 dt」「帧号 → 下一帧号」两件纯计算。零设备、零第三方头
 * ⟹ `just test` 能用闭式输入直接断言（tests/test_frame_time.cppm），不需要起程序、
 * 不需要设备。把采样留在 `ecs_impl` 也正是 T0 的边界：唯一允许读墙钟的业务点是帧循环，
 * 其它 system 只拿到本模块产出的不可变 `FrameTime`。
 *
 * ## 为什么保持 float
 *
 * 算式逐字搬自 `ecs_impl.cppm` 原来的帧循环（`(now - prev) / 1000.0f` 后 clamp 到
 * `[0, maxDeltaSeconds]`），全程 float 域、运算顺序不变。换成 double 中间量会改变末位，
 * 也就改变了 `dtSeconds` 的数值序列 —— 本刀要求同配置下画面与读数逐位不变。
 *
 * ## frameId 的语义
 *
 * `frameId` 从 0 起、每渲染帧 +1，与 `/shot` / `/readback` 的**绝对帧锚**同义：
 * `/shot start_frame=N` 的产物 `manifest.frame == N` 读的就是这枚计数。
 *
 * ## 步号三字段（T1b-1）
 *
 * `stepIndex` = 本帧**执行完之后**的已步数（1 步/帧时首帧 = 1，对齐今天灯/动画先自增
 * 后用），是动画 / 灯轨 / `motion=` 刚体激励的唯一自变量；`stepsThisFrame` 交给物理
 * 执行固定步；`droppedThisFrame` 是本帧丢掉的整步（只进日志，T1b-2 再进时间线）。
 * 三枚都由帧循环用 `advanceSim` 填进同一个不可变 `FrameTime`，其它 system 只读。
 */

namespace Knodax {

/** 本帧唯一的时间输入：system 只拿到它的 const 引用，拿不到墙钟。 */
export struct FrameTime {
	uint32_t frameId = 0;         // 当前渲染帧，0 起
	float dtSeconds = 0.0f;       // 墙钟间隔，已限幅（deterministic 档改为固定步长）
	uint64_t stepIndex = 0;       // 本帧执行完后的已步数（1 步/帧首帧 = 1）
	uint32_t stepsThisFrame = 0;  // 本帧交给物理的固定步数
	uint32_t droppedThisFrame = 0;// 本帧丢掉的整步（realtime 超追步上限才非 0）
};

/**
 * 推进器状态：由帧循环持有，模块本身不采样、不 I/O。
 *
 * `maxDeltaSeconds` 无初始化器（T1a）：唯一来源 = sim.lua 的
 * `frame_delta_clamp_seconds`，由 `renderSystem` 在构造后从 `SimTuning` 填入。
 * 留 C++ 默认值会让「配置没读到」静默跑成 0.1，正是本刀要消掉的双真相源。
 */
export struct FrameClock {
	float prevTicksMs = 0.0f;
	uint32_t nextFrameId = 0;
	float maxDeltaSeconds;  ///< 帧间 dt 上限（秒；组合根填，不在此处兜底）
};

/**
 * 推进一帧：先按 float 域算限幅 dt，再发帧号，最后推进内部状态。
 * @param clock      帧循环持有的推进器（唯一写者）
 * @param nowTicksMs 本帧墙钟采样（SDL_GetTicks 转 float，调用点负责）
 */
export FrameTime advanceFrame(FrameClock& clock, float nowTicksMs) {
	const float dt = std::clamp((nowTicksMs - clock.prevTicksMs) / 1000.0f,
		0.0f, clock.maxDeltaSeconds);
	clock.prevTicksMs = nowTicksMs;
	FrameTime ft{clock.nextFrameId, dt};
	clock.nextFrameId += 1;
	return ft;
}

}  // namespace Knodax
