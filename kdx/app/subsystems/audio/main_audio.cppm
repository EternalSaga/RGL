module;
/**
 * main:audio —— 音频系统的**唯一生命周期挂载点**（Runtime Host / 组合根分区）。
 *
 * ## 职责
 *
 * ① 从 registry ctx 的 `AudioMountRequest`（runtime 在 `wireStartupContexts` 写入）取可选
 *    配置；没有配置或 `enabled = false` 第一行就返回（零 dlopen、零线程、零帧钩子、
 *    零事件队列，旧场景/旧截图逐位不变）；
 * ② 经 audio_host 打开动态库插件、做 ABI 握手、建后端、加载 clips、启动循环 BGM；
 * ③ 把 `GameEventQueue` 与 `AudioHost` 放进 registry ctx，并把每帧更新**追加**到
 *    postCamera 帧槽（必须在 wireHotReload → wirePlay 之后调用，保证同帧「玩法发事件 →
 *    音频消费」；已有槽则串接不覆盖，profiler zone 标签沿用原标签）；
 * ④ 每帧从 Camera ctx 取姿态转监听者，drain 中性事件并映射到 clip 播放；
 * ⑤ 失败（插件缺失/ABI 不符/设备或文件错误）= 明确 error 日志 + 完整回滚、不挂载；
 *    游戏与渲染继续跑——音频是可选表现子系统，不阻断无头/无声卡环境。
 *
 * ## 边界
 *
 * 本分区属于 main（kdx/app）；渲染内核、kdxgame、kdxscene、kdxframe 不 import 任何音频模块，
 * 游戏逻辑只经 `game_events` 发中性事件；miniaudio 只在 plugins/audio 的独立动态库里。
 */
export module main:audio;
import kdxentt;
import kdxfmt;

import kdxstd;
import audio_api;
import audio_config;
import audio_host;
import audio_mount;   // AudioMountRequest（runtime → audio 的生命周期输入契约）
import game_events;
import camera;
import frame_hooks;
import frame_time;
import subsystem_hooks;  // SubsystemHooks（本子系统静态描述符）
import kdxlogger;

namespace Knodax {
namespace {

/**
 * 默认音频插件路径（CWD = build/kdx 下的 `plugins/<name>`）；`KDX_AUDIO_PLUGIN_PATH` 可覆盖。
 * @return 插件动态库相对/绝对路径
 */
[[nodiscard]] std::string defaultAudioPluginPath() {
	if (const char* overridePath = std::getenv("KDX_AUDIO_PLUGIN_PATH");
		overridePath != nullptr && overridePath[0] != '\0')
		return std::string{overridePath};
#if defined(_WIN32)
	return "plugins/kdxaudio.dll";
#elif defined(__APPLE__)
	return "plugins/libkdxaudio.dylib";
#else
	return "plugins/libkdxaudio.so";
#endif
}

/**
 * 统一前缀的音频错误日志（失败可归因且不阻断游戏/渲染）。
 * @param message 错误消息
 */
void warnAudio(std::string_view message) {
	if (auto* logger = KDXLogger::getInstance())
		logger->error("audio: {}", message);
}

/** 每帧音频更新（postCamera 钩子体）：先传监听者，再消费并清空本帧事件队列。 */
void runAudioFrame(entt::registry& rg) {
	auto* hostSlot = rg.ctx().find<std::shared_ptr<AudioHost>>();
	if (hostSlot == nullptr || *hostSlot == nullptr)
		return;
	auto* queue = rg.ctx().find<GameEventQueue>();
	if (queue == nullptr)
		return;
	const Camera* camera = rg.ctx().find<Camera>();
	const AudioListener listener = camera != nullptr ? audioListenerFromCamera(*camera)
		: AudioListener{};
	std::string error;
	if (!(*hostSlot)->update(listener, *queue, error))
		warnAudio(error);
}

/**
 * 把音频钩子追加到 postCamera 尾部（不覆盖既有物理/玩法钩子）。
 * 槽已有占用时沿用原 name（profiler zone 口径不换），只在闭包里追加一次 runAudioFrame。
 */
void registerAudioHook(entt::registry& rg) {
	auto& hooks = ensureFrameHooks(rg);
	if (!hooks.postCamera) {
		hooks.postCamera = PostCameraHook{.name = "audio",
			.fn = [](entt::registry& rg2, const FrameTime&) { runAudioFrame(rg2); }};
		return;
	}
	const std::string_view previousName = hooks.postCamera->name;
	auto previous = std::move(hooks.postCamera->fn);
	hooks.postCamera = PostCameraHook{.name = previousName,
		.fn = [previous = std::move(previous)](entt::registry& rg2, const FrameTime& ft) {
			previous(rg2, ft);
			runAudioFrame(rg2);
		}};
}

}  // namespace

/**
 * 装配音频（由 audio 子系统的 FrameBoundary 回调调用，排在 cellmap 的帧边界挂点之后）。
 * @param registry 场景 registry（成功时写 GameEventQueue / shared_ptr<AudioHost> ctx 与帧槽）
 * @param config 可选 audio.lua 解析结果（nullopt / enabled=false = 零操作）
 * @param nullOutput true = 使用 Null 后端（headless 仍解码/混音/消费事件）
 */
export void wireAudio(entt::registry& registry, const std::optional<AudioConfig>& config,
	bool nullOutput) {
	if (!config || !config->enabled)
		return;  // 门关：一行都不做（零 dlopen / 零线程 / 零帧钩子 / 零事件队列）
	const std::string pluginPath = defaultAudioPluginPath();
	auto host = std::make_shared<AudioHost>();
	std::string error;
	if (!host->mount(*config, pluginPath, nullOutput, error)) {
		warnAudio(fmt::format("插件挂载失败（不启用音频，游戏与渲染继续）：{}", error));
		return;
	}
	if (!host->startMusic(error)) {
		warnAudio(fmt::format("背景音乐启动失败（不启用音频）：{}", error));
		host->unmount();
		return;
	}
	registry.ctx().insert_or_assign<GameEventQueue>(GameEventQueue{});
	registry.ctx().insert_or_assign<std::shared_ptr<AudioHost>>(std::move(host));
	registerAudioHook(registry);
	if (auto* logger = KDXLogger::getInstance()) {
		logger->info("audio: 已挂载 plugin='{}'，clips={}，events={}，music={}，null_output={}",
			pluginPath, config->clips.size(), config->events.size(),
			config->music.value_or("<none>"), nullOutput ? "true" : "false");
	}
}

namespace {

/**
 * FrameBoundary 回调：从 registry ctx 读 runtime 写入的 AudioMountRequest 并调 wireAudio。
 * 找不到请求 ctx = 未声明 audio（等价旧「无配置门关」）⟹ 一行都不做。
 */
void audioFrameBoundaryHook(entt::registry& registry) {
	const auto* request = registry.ctx().find<AudioMountRequest>();
	if (request == nullptr)
		return;
	wireAudio(registry, request->config, request->nullOutput);
}

}  // namespace

/**
 * audio 子系统的静态生命周期描述符（id = manifest 的 "audio"）。
 * 挂载时机 = FrameBoundary 表中排在 cellmap 之后（同帧玩法事件 → 音频消费语义不变）。
 * @return 描述符（frameBoundary 一个相位，其余 nullptr）
 */
export SubsystemHooks audioSubsystemHooks() {
	return SubsystemHooks{
		.id = "audio",
		.frameBoundary = &audioFrameBoundaryHook,
	};
}

}  // namespace Knodax
