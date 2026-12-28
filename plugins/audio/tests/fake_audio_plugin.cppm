module;
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
/**
 * kdx_audio_fake_plugin —— 测试用的假音频插件（只被 kdx_tests / kdxaudiohost 测试加载）。
 *
 * 它实现与真插件相同的 audio_api 契约，但不碰声卡：每个调用往 `KDX_AUDIO_FAKE_LOG`
 * 指向的文件追加一行文本，`KDX_AUDIO_FAKE_MODE` 控制失败形态（见 modeIs 分支）。
 * 这样宿主测试能断言「clip 编号 / 事件到 clip 的映射 / 坐标 / 音量 / 监听者 / 清理顺序」。
 */
export module kdx_audio_fake_plugin;

import kdxstd;
import audio_api;

using namespace Knodax;

namespace {

const char* fakeMode() {
	const char* mode = std::getenv("KDX_AUDIO_FAKE_MODE");
	return mode != nullptr ? mode : "";
}

bool modeIs(const char* wanted) {
	return std::strcmp(fakeMode(), wanted) == 0;
}

void logLine(const char* text) {
	const char* path = std::getenv("KDX_AUDIO_FAKE_LOG");
	if (path == nullptr || path[0] == '\0')
		return;
	std::FILE* file = std::fopen(path, "a");
	if (file == nullptr)
		return;
	std::fputs(text, file);
	std::fputc('\n', file);
	std::fclose(file);
}

void writeFakeError(char* error, uint32_t errorSize, const char* text) {
	if (error == nullptr || errorSize == 0)
		return;
	const std::size_t n = std::strlen(text);
	const std::size_t copyN = n < errorSize - 1 ? n : errorSize - 1;
	std::memcpy(error, text, copyN);
	error[copyN] = '\0';
}

struct FakeBackend {
	uint32_t marker = 0xFA4E0001u;
};

void* fakeCreate(const AudioBackendInit& init, char* error, uint32_t errorSize) noexcept {
	char line[160]{};
	std::snprintf(line, sizeof line, "create null=%u rate=%u", init.nullOutput ? 1u : 0u,
		init.sampleRate);
	logLine(line);
	if (modeIs("create_fail")) {
		writeFakeError(error, errorSize, "fake device failed");
		return nullptr;
	}
	return new FakeBackend{};
}

void fakeDestroy(void* handle) noexcept {
	logLine("destroy");
	delete static_cast<FakeBackend*>(handle);
}

bool fakeLoadClip(void* handle, uint32_t clipId, const char* path, bool stream, char* error,
	uint32_t errorSize) noexcept {
	(void)handle;
	char line[640]{};
	std::snprintf(line, sizeof line, "load clip=%u stream=%u path=%s", clipId, stream ? 1u : 0u,
		path != nullptr ? path : "(null)");
	logLine(line);
	if (modeIs("load_fail")) {
		writeFakeError(error, errorSize, "fake clip load failed");
		return false;
	}
	return true;
}

bool fakePlay(void* handle, const AudioPlayDesc& desc, char* error, uint32_t errorSize) noexcept {
	(void)handle;
	char line[512]{};
	std::snprintf(line, sizeof line,
		"play clip=%u spatial=%u x=%.6f y=%.6f z=%.6f volume=%.3f loop=%u", desc.clipId,
		desc.spatial ? 1u : 0u, desc.position.x, desc.position.y, desc.position.z,
		static_cast<double>(desc.volume), desc.loop ? 1u : 0u);
	logLine(line);
	if (modeIs("play_fail")) {
		writeFakeError(error, errorSize, "fake play failed");
		return false;
	}
	return true;
}

void fakeStopAll(void* handle) noexcept {
	(void)handle;
	logLine("stop_all");
}

void fakeSetListener(void* handle, const AudioListener& listener) noexcept {
	(void)handle;
	char line[512]{};
	std::snprintf(line, sizeof line,
		"listener px=%.6f py=%.6f pz=%.6f fx=%.6f fy=%.6f fz=%.6f ux=%.6f uy=%.6f uz=%.6f",
		listener.position.x, listener.position.y, listener.position.z, listener.forward.x,
		listener.forward.y, listener.forward.z, listener.up.x, listener.up.y, listener.up.z);
	logLine(line);
}

void fakeSetMasterVolume(void* handle, float volume) noexcept {
	(void)handle;
	char line[128]{};
	std::snprintf(line, sizeof line, "master volume=%.3f", static_cast<double>(volume));
	logLine(line);
}

const AudioBackendApi* fakeTableForMode() {
	static AudioBackendApi table{};
	table.abiVersion = modeIs("reject_version") ? 999u : kAudioApiVersion;
	table.structSize = modeIs("bad_size") ? 1u : static_cast<uint32_t>(sizeof(AudioBackendApi));
	table.create = modeIs("null_fn") ? nullptr : &fakeCreate;
	table.destroy = &fakeDestroy;
	table.loadClip = &fakeLoadClip;
	table.play = &fakePlay;
	table.stopAll = &fakeStopAll;
	table.setListener = &fakeSetListener;
	table.setMasterVolume = &fakeSetMasterVolume;
	return &table;
}

}  // namespace

extern "C" {
export const AudioBackendApi* kdx_audio_plugin_v1(uint32_t hostAbiVersion) noexcept {
	if (modeIs("entry_null"))
		return nullptr;
	if (hostAbiVersion != kAudioApiVersion)
		return nullptr;
	return fakeTableForMode();
}
}
