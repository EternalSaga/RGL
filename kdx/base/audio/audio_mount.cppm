module;
/**
 * audio_mount —— runtime → audio 子系统的**生命周期输入契约**（kdxbase，纯值、零设备）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 音频子系统（`main:audio`）的装配输入原先由 `main:scene_world` 直接调
 * `wireAudio(registry, configs.audio, runtime.headless)` 传入。阶段 3a 起音频挂载走
 * `SubsystemHooks` 的 FrameBoundary 回调：runtime 不能 import 子系统实现，只能往
 * registry ctx 放一份中性请求值，由 audio 描述符在帧边界读取（order = cellmap 之后、
 * 同帧玩法事件 → 音频语义不变）。
 *
 * 对外面 = `AudioMountRequest`（可选 `AudioConfig` + null 输出开关）；消费方 =
 * `main:scene_world`（装配期写入 ctx）与 `main:audio`（FrameBoundary 回调读取）。
 * 只 import kdxstd / audio_config。
 */
export module audio_mount;
import kdxstd;
import audio_config;

namespace Knodax {

/**
 * 音频子系统的挂载请求（registry ctx；仅在声明 `audio` 且启动配置装载成功/失败后由
 * `wireStartupContexts` 写入——即使 `config` 为空也 emplace，等于「无配置门关」的等价
 * 表示；`main:audio` 的回调找不到它时直接返回给出旧行为相同的门关语义）。
 */
export struct AudioMountRequest {
	std::optional<AudioConfig> config;  ///< audio.lua 解析结果；nullopt = 未声明/无配置（门关）
	bool nullOutput = false;  ///< true = 使用 Null 后端（headless 仍解码/混音/消费事件）
};

}  // namespace Knodax
