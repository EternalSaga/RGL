module;
#include <miniaudio.h>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <new>
/**
 * kdx_audio_plugin —— 按需挂载的音频后端插件（C++20 module，独立动态库）。
 *
 * 接口对外只导出宿主按 dlsym 查找的 `extern "C"` 入口 `kdx_audio_plugin_v1`；
 * miniaudio 仅在本模块的编译单元与 miniaudio_impl.cpp 里出现，不进入宿主或引擎库 BMI。
 * 所有跨边界入口 noexcept；后端对象不抛异常、不把 std 容器/字符串交给宿主。
 */
export module kdx_audio_plugin;

import kdxstd;
import audio_api;

using namespace Knodax;

namespace {

constexpr uint32_t kMaxClips = 64;
constexpr uint32_t kMaxVoices = 32;
constexpr std::size_t kMaxPath = 512;
constexpr std::size_t kErrorSize = 256;

struct ClipRecord {
	bool used = false;
	bool stream = false;
	bool hasTemplate = false;
	char path[kMaxPath]{};
	ma_sound templateSound{};
};

struct Voice {
	bool active = false;
	bool looping = false;
	ma_sound sound{};
};

struct Backend {
	ma_engine engine{};
	bool engineInited = false;
	ma_context context{};
	bool contextInited = false;
	ClipRecord clips[kMaxClips]{};
	Voice voices[kMaxVoices]{};
};

void clearError(char* error, uint32_t errorSize) noexcept {
	if (error != nullptr && errorSize > 0)
		error[0] = '\0';
}

void writeError(char* error, uint32_t errorSize, const char* message) noexcept {
	if (error == nullptr || errorSize == 0)
		return;
	if (message == nullptr)
		message = "";
	const std::size_t length = std::strlen(message);
	const std::size_t copyLength = length < errorSize - 1 ? length : errorSize - 1;
	std::memcpy(error, message, copyLength);
	error[copyLength] = '\0';
}

void writeResultError(char* error, uint32_t errorSize, const char* prefix, ma_result result) noexcept {
	char buffer[kErrorSize]{};
	const char* reason = ma_result_description(result);
	std::size_t pos = 0;
	auto append = [&](const char* text) {
		if (text == nullptr)
			return;
		const std::size_t length = std::strlen(text);
		const std::size_t room = sizeof(buffer) - 1 - pos;
		const std::size_t take = length < room ? length : room;
		std::memcpy(buffer + pos, text, take);
		pos += take;
		buffer[pos] = '\0';
	};
	append(prefix);
	append(reason != nullptr ? reason : "miniaudio error");
	writeError(error, errorSize, buffer);
}

void copyPath(const char* source, char* target) noexcept {
	std::size_t i = 0;
	if (source != nullptr) {
		for (; i + 1 < kMaxPath && source[i] != '\0'; ++i)
			target[i] = source[i];
	}
	target[i] = '\0';
}

void reapVoices(Backend& backend) noexcept {
	for (Voice& voice : backend.voices) {
		if (voice.active && !voice.looping && ma_sound_at_end(&voice.sound) == MA_TRUE) {
			ma_sound_uninit(&voice.sound);
			voice = Voice{};
		}
	}
}

uint32_t freeVoiceSlot(Backend& backend) noexcept {
	for (uint32_t i = 0; i < kMaxVoices; ++i)
		if (!backend.voices[i].active)
			return i;
	return kMaxVoices;
}

void* backendCreate(const AudioBackendInit& init, char* error, uint32_t errorSize) noexcept {
	clearError(error, errorSize);
	if (init.sampleRate != 0 && init.sampleRate < 8000) {
		writeError(error, errorSize, "sampleRate must be 0 or >= 8000");
		return nullptr;
	}
	auto* backend = new (std::nothrow) Backend{};
	if (backend == nullptr) {
		writeError(error, errorSize, "out of memory");
		return nullptr;
	}
	if (init.nullOutput) {
		ma_backend backendType = ma_backend_null;
		ma_context_config contextConfig = ma_context_config_init();
		const ma_result result = ma_context_init(&backendType, 1, &contextConfig, &backend->context);
		if (result != MA_SUCCESS) {
			writeResultError(error, errorSize, "null audio context init failed: ", result);
			delete backend;
			return nullptr;
		}
		backend->contextInited = true;
	}
	ma_engine_config engineConfig = ma_engine_config_init();
	engineConfig.channels = 2;
	engineConfig.sampleRate = init.sampleRate != 0 ? init.sampleRate : 48000;
	if (init.nullOutput)
		engineConfig.pContext = &backend->context;
	const ma_result result = ma_engine_init(&engineConfig, &backend->engine);
	if (result != MA_SUCCESS) {
		writeResultError(error, errorSize, "audio engine init failed: ", result);
		if (backend->contextInited)
			ma_context_uninit(&backend->context);
		delete backend;
		return nullptr;
	}
	backend->engineInited = true;
	return backend;
}

void backendDestroy(void* handle) noexcept {
	if (handle == nullptr)
		return;
	auto* backend = static_cast<Backend*>(handle);
	for (Voice& voice : backend->voices) {
		if (voice.active) {
			ma_sound_uninit(&voice.sound);
			voice = Voice{};
		}
	}
	for (ClipRecord& clip : backend->clips) {
		if (clip.used && clip.hasTemplate) {
			ma_sound_uninit(&clip.templateSound);
			clip.hasTemplate = false;
		}
		clip = ClipRecord{};
	}
	if (backend->engineInited) {
		ma_engine_uninit(&backend->engine);
		backend->engineInited = false;
	}
	if (backend->contextInited) {
		ma_context_uninit(&backend->context);
		backend->contextInited = false;
	}
	delete backend;
}

bool backendLoadClip(void* handle, uint32_t clipId, const char* path, bool stream, char* error,
	uint32_t errorSize) noexcept {
	clearError(error, errorSize);
	auto* backend = static_cast<Backend*>(handle);
	if (backend == nullptr || !backend->engineInited) {
		writeError(error, errorSize, "audio backend is not initialized");
		return false;
	}
	if (clipId >= kMaxClips) {
		writeError(error, errorSize, "clip id out of range (max 64 clips)");
		return false;
	}
	if (path == nullptr || path[0] == '\0') {
		writeError(error, errorSize, "clip path is empty");
		return false;
	}
	if (std::strlen(path) >= kMaxPath) {
		writeError(error, errorSize, "clip path too long (max 511 bytes)");
		return false;
	}
	ClipRecord& clip = backend->clips[clipId];
	if (clip.used) {
		writeError(error, errorSize, "clip id already loaded");
		return false;
	}
	if (stream) {
		// 流式 clip（背景音乐）在加载期只验证文件可解码，不把整轨预解码进内存。
		ma_decoder decoder{};
		const ma_result result = ma_decoder_init_file(path, nullptr, &decoder);
		if (result != MA_SUCCESS) {
			writeResultError(error, errorSize, "cannot open/decode stream clip: ", result);
			return false;
		}
		ma_decoder_uninit(&decoder);
	} else {
		// 短音效预解码成内存模板；每次 play 用 ma_sound_init_copy 克隆（共享数据源引用计数）。
		const ma_result result = ma_sound_init_from_file(&backend->engine, path,
			MA_SOUND_FLAG_DECODE, nullptr, nullptr, &clip.templateSound);
		if (result != MA_SUCCESS) {
			writeResultError(error, errorSize, "cannot decode sfx clip: ", result);
			return false;
		}
		clip.hasTemplate = true;
	}
	clip.used = true;
	clip.stream = stream;
	copyPath(path, clip.path);
	return true;
}

bool backendPlay(void* handle, const AudioPlayDesc& desc, char* error, uint32_t errorSize) noexcept {
	clearError(error, errorSize);
	auto* backend = static_cast<Backend*>(handle);
	if (backend == nullptr || !backend->engineInited) {
		writeError(error, errorSize, "audio backend is not initialized");
		return false;
	}
	if (desc.clipId >= kMaxClips || !backend->clips[desc.clipId].used) {
		writeError(error, errorSize, "play references an unknown clip id");
		return false;
	}
	if (!std::isfinite(desc.volume) || desc.volume < 0.0f) {
		writeError(error, errorSize, "play volume must be finite and >= 0");
		return false;
	}
	reapVoices(*backend);
	const uint32_t slot = freeVoiceSlot(*backend);
	if (slot >= kMaxVoices) {
		writeError(error, errorSize, "voice pool exhausted (max 32 simultaneous sounds)");
		return false;
	}
	Voice& voice = backend->voices[slot];
	const ClipRecord& clip = backend->clips[desc.clipId];
	ma_result result = MA_SUCCESS;
	if (clip.stream) {
		ma_uint32 flags = MA_SOUND_FLAG_STREAM;
		if (desc.loop)
			flags |= MA_SOUND_FLAG_LOOPING;
		if (!desc.spatial)
			flags |= MA_SOUND_FLAG_NO_SPATIALIZATION;
		result = ma_sound_init_from_file(&backend->engine, clip.path, flags, nullptr, nullptr,
			&voice.sound);
		if (result == MA_SUCCESS) {
			ma_sound_set_looping(&voice.sound, desc.loop ? MA_TRUE : MA_FALSE);
			ma_sound_set_spatialization_enabled(&voice.sound, desc.spatial ? MA_TRUE : MA_FALSE);
		}
	} else {
		result = ma_sound_init_copy(&backend->engine, &clip.templateSound, 0, nullptr, &voice.sound);
		if (result == MA_SUCCESS) {
			ma_sound_set_looping(&voice.sound, desc.loop ? MA_TRUE : MA_FALSE);
			ma_sound_set_spatialization_enabled(&voice.sound, desc.spatial ? MA_TRUE : MA_FALSE);
		}
	}
	if (result != MA_SUCCESS) {
		writeResultError(error, errorSize, "sound init failed: ", result);
		voice = Voice{};
		return false;
	}
	if (desc.spatial) {
		ma_sound_set_positioning(&voice.sound, ma_positioning_absolute);
		ma_sound_set_position(&voice.sound, static_cast<float>(desc.position.x),
			static_cast<float>(desc.position.y), static_cast<float>(desc.position.z));
		// 近场 8 m 内不衰减（村庄试玩相机到主角约 5–10 m，不能让脚步被距离项吃掉），
		// 8 m 外按 rolloff=0.5 缓慢衰减，50 m 封顶；仍保留左右声像与远距离衰减。
		ma_sound_set_attenuation_model(&voice.sound, ma_attenuation_model_inverse);
		ma_sound_set_rolloff(&voice.sound, 0.5f);
		ma_sound_set_min_distance(&voice.sound, 8.0f);
		ma_sound_set_max_distance(&voice.sound, 50.0f);
	}
	ma_sound_set_volume(&voice.sound, desc.volume);
	result = ma_sound_start(&voice.sound);
	if (result != MA_SUCCESS) {
		writeResultError(error, errorSize, "sound start failed: ", result);
		ma_sound_uninit(&voice.sound);
		voice = Voice{};
		return false;
	}
	voice.active = true;
	voice.looping = desc.loop;
	return true;
}

void backendStopAll(void* handle) noexcept {
	auto* backend = static_cast<Backend*>(handle);
	if (backend == nullptr)
		return;
	for (Voice& voice : backend->voices) {
		if (voice.active) {
			ma_sound_uninit(&voice.sound);
			voice = Voice{};
		}
	}
}

void backendSetListener(void* handle, const AudioListener& listener) noexcept {
	auto* backend = static_cast<Backend*>(handle);
	if (backend == nullptr || !backend->engineInited)
		return;
	reapVoices(*backend);
	ma_engine_listener_set_position(&backend->engine, 0,
		static_cast<float>(listener.position.x), static_cast<float>(listener.position.y),
		static_cast<float>(listener.position.z));
	ma_engine_listener_set_direction(&backend->engine, 0,
		static_cast<float>(listener.forward.x), static_cast<float>(listener.forward.y),
		static_cast<float>(listener.forward.z));
	ma_engine_listener_set_world_up(&backend->engine, 0,
		static_cast<float>(listener.up.x), static_cast<float>(listener.up.y),
		static_cast<float>(listener.up.z));
}

void backendSetMasterVolume(void* handle, float volume) noexcept {
	auto* backend = static_cast<Backend*>(handle);
	if (backend == nullptr || !backend->engineInited || !std::isfinite(volume) || volume < 0.0f)
		return;
	ma_engine_set_volume(&backend->engine, volume);
}

const AudioBackendApi* pluginTable() noexcept {
	static const AudioBackendApi api = [] {
		AudioBackendApi table;
		table.abiVersion = kAudioApiVersion;
		table.structSize = static_cast<uint32_t>(sizeof(AudioBackendApi));
		table.create = &backendCreate;
		table.destroy = &backendDestroy;
		table.loadClip = &backendLoadClip;
		table.play = &backendPlay;
		table.stopAll = &backendStopAll;
		table.setListener = &backendSetListener;
		table.setMasterVolume = &backendSetMasterVolume;
		return table;
	}();
	return &api;
}

}  // namespace

extern "C" {
export const AudioBackendApi* kdx_audio_plugin_v1(uint32_t hostAbiVersion) noexcept {
	if (hostAbiVersion != kAudioApiVersion)
		return nullptr;
	return pluginTable();
}
}
