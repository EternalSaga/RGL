/**
 * audio_api —— 音频宿主与动态库插件之间的**窄 ABI 契约**（kdxbase，纯值、零设备）。
 *
 * ## 这条缝的形状
 *
 * 契约模块只含 POD 值类型、版本常量和一张函数指针表；不 include miniaudio，也不含
 * 任何实现体。宿主（main:audio）按给定的 `extern "C"` 符号名 dlopen 插件，拿到函数表后
 * 只通过它和插件交互；插件在编译期 `import audio_api` 得到同一份类型布局（BMI 契约，
 * 沿用 script_spike 已验证的模块 × dlopen 路线）。
 *
 * ## 跨界红线
 *
 * - 只传 POD 与 `const char*`；std::string / std::vector / C++ 异常都不许过界；
 * - 所有函数指针 `noexcept`；插件入口为 `extern "C"`，避免名字修饰差异；
 * - 宿主与插件必须同编译器、同 `-std=c++23`、同模块构建选项（CMake 同一工具链保证）；
 * - `AudioBackendApi::abiVersion` 与 `structSize` 是握手字段，宿主不匹配即拒绝加载。
 */
export module audio_api;

import kdxstd;

namespace Knodax {

/** 契约 ABI 版本：布局或函数表语义变化时递增（宿主与插件都检查）。 */
export inline constexpr uint32_t kAudioApiVersion = 1u;

/** 插件入口符号名（`extern "C" const AudioBackendApi* kdx_audio_plugin_v1(uint32_t)`）。 */
export inline constexpr std::string_view kAudioPluginEntryName = "kdx_audio_plugin_v1";

/** 三维向量（世界米或方向；double 与相机绝对层一致，过界前由插件收窄到 float）。 */
export struct AudioVec3 {
	double x = 0.0;  ///< X 分量
	double y = 0.0;  ///< Y 分量
	double z = 0.0;  ///< Z 分量
};

/** 监听者姿态（第一版 = 相机位置、视线方向、上方向）。 */
export struct AudioListener {
	AudioVec3 position{};                 ///< 世界位置
	AudioVec3 forward{0.0, 0.0, -1.0};    ///< 朝前方向
	AudioVec3 up{0.0, 1.0, 0.0};          ///< 上方向
};

/** 后端创建参数（目前只有输出设备选择与期望采样率）。 */
export struct AudioBackendInit {
	bool nullOutput = false;      ///< true = miniaudio Null 后端（headless 仍解码/混音，不出真声）
	uint32_t sampleRate = 48000;  ///< 期望引擎采样率（0 = 交给设备决定）
};

/** 一次播放请求（2D 背景音乐或一次性音效）。 */
export struct AudioPlayDesc {
	uint32_t clipId = 0;              ///< loadClip 时登记的 clip 编号
	bool spatial = false;             ///< true = 按 position 做距离衰减 + 左右声像
	AudioVec3 position{};             ///< 空间化音效的发射点（spatial=false 时忽略）
	float volume = 1.0f;              ///< 本次播放音量倍率（非负）
	bool loop = false;                ///< true = 循环播放（背景音乐）
};

/**
 * 插件导出的后端函数表（`extern "C"` 入口返回该结构体的非拥有指针）。
 *
 * 指针表由插件静态持有，生命周期至少覆盖到下一个入口调用；宿主只在成功 create 后
 * 使用其余函数，并在 destroy 后不再调用。
 */
export struct AudioBackendApi {
	uint32_t abiVersion = kAudioApiVersion;  ///< 必须等于宿主 kAudioApiVersion
	uint32_t structSize = 0;                 ///< 插件填 sizeof(AudioBackendApi)，宿主做大小握手

	/** 创建后端；失败返回 nullptr 并在 error 缓冲区写可读原因。 */
	void* (*create)(const AudioBackendInit& init, char* error, uint32_t errorSize) noexcept = nullptr;
	/** 销毁后端（清空所有声音与设备）；nullptr 安全。 */
	void (*destroy)(void* backend) noexcept = nullptr;
	/** 登记/预加载一个 clip；stream=true 走流式（背景音乐），false 预解码（音效）。 */
	bool (*loadClip)(void* backend, uint32_t clipId, const char* path, bool stream, char* error,
		uint32_t errorSize) noexcept = nullptr;
	/** 提交一次播放请求；失败返回 false 并写 error（不抛异常）。 */
	bool (*play)(void* backend, const AudioPlayDesc& desc, char* error,
		uint32_t errorSize) noexcept = nullptr;
	/** 停止并清除全部声音（不影响已加载 clip）。 */
	void (*stopAll)(void* backend) noexcept = nullptr;
	/** 每帧更新监听者姿态（相机）。 */
	void (*setListener)(void* backend, const AudioListener& listener) noexcept = nullptr;
	/** 设置总音量倍率（非负；超出范围由插件夹取或忽略）。 */
	void (*setMasterVolume)(void* backend, float volume) noexcept = nullptr;
};

/** 插件入口函数类型（宿主 dlsym 后按此签名调用）。 */
export using AudioPluginEntry = const AudioBackendApi* (*)(uint32_t hostAbiVersion) noexcept;

}  // namespace Knodax
