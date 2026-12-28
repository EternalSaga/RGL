/**
 * audio_config —— 独立可选配置文件 `audio.lua` 的**纯值类型与严格解析器**（kdxbase，零设备）。
 *
 * ## 输入 / 输出
 *
 * 输入 = `loadLuaConfigFile` / `parseLuaConfig` 已执行好的根表；输出 = AudioConfig。
 * 本模块不读文件、不碰声卡、不识别 miniaudio；文件存在性与装载时机归 main:startup。
 *
 * ## 校验口径（严格拒绝，不静默回落）
 *
 * - 未知顶层/clip 键、类型错、空字符串、音量非有限或负数、事件/音乐引用不存在的 clip
 *   一律 `ErrorCode::ConfigLoadFailed` 并点名键；
 * - 文件不存在 = 由调用方决定不挂载（本模块只解析表）；
 * - 省略 `enabled` 视为 true；`enabled = false` 时仍校验已写出的字段；
 * - `listener` 第一版只认 `"camera"`；
 * - clips / events 用有序 map 保存（属性名排序稳定，clip 编号由宿主按序分配）。
 */
export module audio_config;

import kdxstd;
import vkerror;
import lua_config;

namespace Knodax {

/** 一个音频 clip 的声明（`audio.lua` 的 `clips.<name>`）。 */
export struct AudioClipConfig {
	std::string file;            ///< 音频文件路径（CWD 相对，非空）
	bool spatial = false;        ///< true = 空间化音效（距离衰减 + 左右声像）
	double volume = 1.0;         ///< clip 音量倍率（有限且非负）
};

/** `audio.lua` 的解析产物（全部字段来自配置，无隐藏默认回落）。 */
export struct AudioConfig {
	bool enabled = true;                          ///< false = 不挂载音频
	std::string listener = "camera";              ///< 监听者来源（第一版只认 "camera"）
	double masterVolume = 1.0;                    ///< 总音量倍率（有限且非负）
	std::map<std::string, AudioClipConfig> clips; ///< clip 名 → 配置（按名字有序）
	std::map<std::string, std::string> events;    ///< 语义事件名 → clip 名
	std::optional<std::string> music;             ///< 循环 BGM 的 clip 名（可选）
};

/**
 * 解析 audio.lua 根表（语义见文件头）。
 * @param root 已执行好的 Lua 根表
 * @return AudioConfig；失败 = ConfigLoadFailed，message 点名键/值/原因
 */
export [[nodiscard]] std::expected<AudioConfig, Error> parseAudioConfig(const LuaTable& root);

}  // namespace Knodax
