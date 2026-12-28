module;
#include <glm/glm.hpp>  // Camera / cameraForward / cameraUp 的返回类型（GMF include，同 camera 消费者惯例）
/**
 * audio_host —— 音频插件的宿主侧生命周期与帧更新引擎（独立支持库，不属于引擎七层）。
 *
 * ## 为什么住这里而不是 kdxbase 或 main:audio
 *
 * 它要做 dlopen/dlsym、持有插件函数表与后端句柄、把 GameEventQueue 映射成播放请求；
 * kdxbase 不能被动态库生命周期污染，而 `main:audio` 是入口模块分区、测试链不到。
 * 本模块只被组合根（`main:audio`）与测试链接，渲染内核 / 游戏层不 import 它。
 *
 * ## 生命周期
 *
 * mount：打开插件 → ABI 握手 → 创建后端 → 加载全部 clip（背景音乐走流式）→ 建事件路由；
 * startMusic：提交循环播放请求；update：设置监听者姿态、取走本帧事件并提交播放；
 * unmount：先 destroy 后端，再 dlclose 插件（顺序反了就是"库已卸、函数表还在用"）。
 * 失败时 mount 清理已建部分并把原因写进 error，调用方保持未挂载状态即可。
 */
export module audio_host;

import kdxstd;
import audio_api;
import audio_config;
import game_events;
import camera;

namespace Knodax {

/** 相机姿态 → 音频契约监听者（绝对层 double 位置 + 收窄后的朝向/上方向）。 */
export AudioListener audioListenerFromCamera(const Camera& camera);

/**
 * 音频宿主：一个已挂载插件的所有状态（不可拷贝；pimpl 隐藏平台动态库细节）。
 *
 * 析构自动调用 unmount；必须保证所有后端调用在析构前结束（帧钩子随 registry 生命周期）。
 */
export class AudioHost {
  public:
	/** 构造一个未挂载的宿主。 */
	AudioHost();
	/** 析构：销毁后端并卸载动态库（幂等）。 */
	~AudioHost();
	/** 禁拷贝：独占插件句柄与后端。 */
	AudioHost(const AudioHost&) = delete;
	/** 禁拷贝赋值。 */
	AudioHost& operator=(const AudioHost&) = delete;

	/**
	 * 加载插件并按其配置创建后端、加载 clips（不启动背景音乐）。
	 * @param config 已解析好的音频配置（enabled 必须为 true）
	 * @param pluginPath 插件动态库路径
	 * @param nullOutput true = 使用 Null 后端（headless）
	 * @param error 失败原因（点名失败阶段与配置项）
	 * @return true = 挂载成功；false = 已完整回滚，宿主保持未挂载
	 */
	[[nodiscard]] bool mount(const AudioConfig& config, std::string_view pluginPath,
		bool nullOutput, std::string& error);

	/**
	 * 启动配置里的循环背景音乐（无 music 时直接成功）。
	 * @param error 失败原因（clip 名 / 后端错误）
	 * @return true = 已提交（或无需提交）；false = 失败
	 */
	[[nodiscard]] bool startMusic(std::string& error);

	/**
	 * 每帧更新：设置监听者姿态，取走并清空事件队列，按配置映射提交播放请求。
	 * 没有映射的事件被忽略（不是错误）；队列在调用后必为空。
	 * @param listener 本帧监听者姿态
	 * @param events 帧内事件队列（调用后清空）
	 * @param error 失败原因（后端播放错误）
	 * @return true = 本帧处理完成；false = 有播放请求失败（仍在队列已清空后返回）
	 */
	[[nodiscard]] bool update(const AudioListener& listener, GameEventQueue& events,
		std::string& error);

	/** 主动卸载（幂等）：先销毁后端、再卸载动态库，并清空配置与路由。 */
	void unmount();

	/** @return 当前是否已挂载 */
	[[nodiscard]] bool mounted() const;

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

}  // namespace Knodax
