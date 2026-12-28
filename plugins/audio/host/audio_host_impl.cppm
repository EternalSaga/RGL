module;
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include <cstring>
#include <fmt/format.h>
#include <glm/glm.hpp>
#include <map>
#include <string>
#include <string_view>
#include <utility>
/**
 * audio_host 的实现分区（module audio_host:impl;）：平台动态库薄封装（Linux/macOS dlopen，
 * Windows LoadLibrary）、ABI 握手、clip 编号/事件路由与后端调用。
 */
module audio_host:impl;

import audio_host;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import audio_api;
import audio_config;
import game_events;
import camera;

namespace Knodax {
namespace {

using PluginCreateFn = AudioPluginEntry;

/** 把 dlsym 的 void* 安全落到函数指针（避免对象/函数指针强转告警）。 */
template <typename Fn>
[[nodiscard]] Fn symbolAs(void* symbol) {
	static_assert(sizeof(Fn) == sizeof(symbol));
	Fn fn = nullptr;
	std::memcpy(&fn, &symbol, sizeof(fn));
	return fn;
}

/** 把后端错误缓冲区变成可读字符串（空 = 未提供原因）。 */
[[nodiscard]] std::string backendError(const char* buffer) {
	return buffer != nullptr && buffer[0] != '\0' ? std::string{buffer} : std::string{"(no backend error)"};
}

/** 检查插件函数表字段齐不齐；缺任一函数指针即拒（否则运行期空调用）。 */
[[nodiscard]] bool validApiTable(const AudioBackendApi& api) {
	return api.create != nullptr && api.destroy != nullptr && api.loadClip != nullptr
		&& api.play != nullptr && api.stopAll != nullptr && api.setListener != nullptr
		&& api.setMasterVolume != nullptr;
}

}  // namespace

struct AudioHost::Impl {
	/** 动态库薄封装（不引 Boost.DLL；Linux/macOS dlopen，Windows LoadLibrary）。 */
	struct LibraryHandle {
#if defined(_WIN32)
		HMODULE handle = nullptr;

		[[nodiscard]] bool open(std::string_view path, std::string& error) {
			handle = ::LoadLibraryA(std::string{path}.c_str());
			if (handle == nullptr) {
				error = fmt::format("LoadLibrary failed (error {})", ::GetLastError());
				return false;
			}
			return true;
		}

		[[nodiscard]] void* symbol(const char* name, std::string& error) const {
			const FARPROC found = ::GetProcAddress(handle, name);
			if (found == nullptr) {
				error = fmt::format("GetProcAddress failed (error {})", ::GetLastError());
				return nullptr;
			}
			void* out = nullptr;
			static_assert(sizeof(out) == sizeof(found));
			std::memcpy(&out, &found, sizeof(out));
			return out;
		}

		void close() {
			if (handle != nullptr) {
				::FreeLibrary(handle);
				handle = nullptr;
			}
		}
#else
		void* handle = nullptr;

		[[nodiscard]] bool open(std::string_view path, std::string& error) {
			handle = ::dlopen(std::string{path}.c_str(), RTLD_NOW | RTLD_LOCAL);
			if (handle == nullptr) {
				const char* why = ::dlerror();
				error = why != nullptr ? why : "dlopen failed";
				return false;
			}
			return true;
		}

		[[nodiscard]] void* symbol(const char* name, std::string& error) const {
			::dlerror();
			void* found = ::dlsym(handle, name);
			if (found == nullptr) {
				const char* why = ::dlerror();
				error = why != nullptr ? why : "dlsym failed";
			}
			return found;
		}

		void close() {
			if (handle != nullptr) {
				::dlclose(handle);
				handle = nullptr;
			}
		}
#endif
	};

	/** 事件名 → 预解析好的播放目标（避免每帧查两次 map / 拷贝字符串）。 */
	struct EventRoute {
		uint32_t clipId = 0;
		bool spatial = false;
		double volume = 1.0;
	};

	AudioConfig config;
	LibraryHandle library;
	const AudioBackendApi* api = nullptr;
	void* backend = nullptr;
	std::map<std::string, uint32_t> clipIds;
	std::map<std::string, EventRoute> routes;
	std::optional<uint32_t> musicClipId;

	/** 只清理后端与动态库（不碰配置/路由，便于 mount 失败时复用）。 */
	void releaseRuntime() {
		if (backend != nullptr && api != nullptr && api->destroy != nullptr)
			api->destroy(backend);
		backend = nullptr;
		api = nullptr;
		library.close();
	}

	/** 把配置里的全部 clips 交给插件加载；used for mount 的回滚路径。 */
	[[nodiscard]] bool loadAllClips(std::string& error);
};

bool AudioHost::Impl::loadAllClips(std::string& error) {
	clipIds.clear();
	routes.clear();
	musicClipId.reset();
	char errBuf[256]{};
	uint32_t nextId = 0;
	for (const auto& [name, clip] : config.clips) {
		const bool stream = config.music.has_value() && *config.music == name;
		errBuf[0] = '\0';
		if (!api->loadClip(backend, nextId, clip.file.c_str(), stream, errBuf, sizeof errBuf)) {
			error = fmt::format("clip '{}' file '{}' load failed: {}", name, clip.file,
				backendError(errBuf));
			return false;
		}
		clipIds.emplace(name, nextId);
		++nextId;
	}
	for (const auto& [event, clipName] : config.events) {
		const auto clipIt = config.clips.find(clipName);
		const auto idIt = clipIds.find(clipName);
		if (clipIt == config.clips.end() || idIt == clipIds.end()) {
			error = fmt::format("event '{}' references unknown clip '{}'", event, clipName);
			return false;
		}
		routes.emplace(event, EventRoute{.clipId = idIt->second,
			.spatial = clipIt->second.spatial, .volume = clipIt->second.volume});
	}
	if (config.music) {
		const auto it = clipIds.find(*config.music);
		if (it == clipIds.end()) {
			error = fmt::format("music references unknown clip '{}'", *config.music);
			return false;
		}
		musicClipId = it->second;
	}
	return true;
}

AudioHost::AudioHost() : impl(std::make_unique<Impl>()) {}

AudioHost::~AudioHost() { unmount(); }

bool AudioHost::mount(const AudioConfig& config, std::string_view pluginPath, bool nullOutput,
	std::string& error) {
	if (!impl)
		return false;
	if (impl->backend != nullptr || impl->api != nullptr) {
		error = "audio host already mounted";
		return false;
	}
	if (!config.enabled) {
		error = "audio config is disabled";
		return false;
	}
	if (!impl->library.open(pluginPath, error)) {
		error = fmt::format("cannot open audio plugin '{}': {}", pluginPath, error);
		return false;
	}
	void* entrySymbol = impl->library.symbol(std::string{kAudioPluginEntryName}.c_str(), error);
	if (entrySymbol == nullptr) {
		error = fmt::format("audio plugin '{}' missing entry '{}': {}", pluginPath,
			kAudioPluginEntryName, error);
		impl->library.close();
		return false;
	}
	const PluginCreateFn entry = symbolAs<PluginCreateFn>(entrySymbol);
	const AudioBackendApi* api = entry(kAudioApiVersion);
	if (api == nullptr) {
		error = fmt::format("audio plugin '{}' rejected ABI version {}", pluginPath,
			kAudioApiVersion);
		impl->library.close();
		return false;
	}
	if (api->abiVersion != kAudioApiVersion) {
		error = fmt::format("audio plugin '{}' ABI version {} != host {}", pluginPath,
			api->abiVersion, kAudioApiVersion);
		impl->library.close();
		return false;
	}
	if (api->structSize != sizeof(AudioBackendApi)) {
		error = fmt::format("audio plugin '{}' backend table size {} != host {}", pluginPath,
			api->structSize, sizeof(AudioBackendApi));
		impl->library.close();
		return false;
	}
	if (!validApiTable(*api)) {
		error = fmt::format("audio plugin '{}' has null function pointers", pluginPath);
		impl->library.close();
		return false;
	}
	impl->api = api;
	char errBuf[256]{};
	const AudioBackendInit init{.nullOutput = nullOutput, .sampleRate = 48000};
	impl->backend = api->create(init, errBuf, sizeof errBuf);
	if (impl->backend == nullptr) {
		error = fmt::format("audio backend create failed (plugin '{}'): {}", pluginPath,
			backendError(errBuf));
		impl->releaseRuntime();
		return false;
	}
	impl->config = config;
	api->setMasterVolume(impl->backend, static_cast<float>(config.masterVolume));
	if (!impl->loadAllClips(error)) {
		impl->releaseRuntime();
		return false;
	}
	return true;
}

bool AudioHost::startMusic(std::string& error) {
	if (!impl || impl->backend == nullptr || impl->api == nullptr) {
		error = "audio host is not mounted";
		return false;
	}
	if (!impl->config.music || !impl->musicClipId) {
		return true;
	}
	const auto clipIt = impl->config.clips.find(*impl->config.music);
	if (clipIt == impl->config.clips.end()) {
		error = fmt::format("music clip '{}' disappeared", *impl->config.music);
		return false;
	}
	const AudioPlayDesc desc{.clipId = *impl->musicClipId, .spatial = false,
		.position = AudioVec3{}, .volume = static_cast<float>(clipIt->second.volume), .loop = true};
	char errBuf[256]{};
	if (!impl->api->play(impl->backend, desc, errBuf, sizeof errBuf)) {
		error = fmt::format("music clip '{}' play failed: {}", *impl->config.music,
			backendError(errBuf));
		return false;
	}
	return true;
}

bool AudioHost::update(const AudioListener& listener, GameEventQueue& events, std::string& error) {
	if (!impl || impl->backend == nullptr || impl->api == nullptr) {
		error = "audio host is not mounted";
		return false;
	}
	impl->api->setListener(impl->backend, listener);
	const std::vector<GameEvent> batch = events.drain();
	bool ok = true;
	for (const GameEvent& event : batch) {
		const auto routeIt = impl->routes.find(event.name);
		if (routeIt == impl->routes.end())
			continue;  // 未映射事件是正常的：游戏逻辑不知道音频，映射表决定有没有声音
		const Impl::EventRoute& route = routeIt->second;
		const AudioPlayDesc desc{.clipId = route.clipId,
			.spatial = route.spatial && event.hasPosition,
			.position = AudioVec3{event.x, event.y, event.z},
			.volume = static_cast<float>(route.volume), .loop = false};
		char errBuf[256]{};
		if (!impl->api->play(impl->backend, desc, errBuf, sizeof errBuf)) {
			error = fmt::format("event '{}' play failed: {}", event.name, backendError(errBuf));
			ok = false;
		}
	}
	return ok;
}

void AudioHost::unmount() {
	if (!impl)
		return;
	impl->releaseRuntime();
	impl->config = AudioConfig{};
	impl->clipIds.clear();
	impl->routes.clear();
	impl->musicClipId.reset();
}

bool AudioHost::mounted() const {
	return impl && impl->backend != nullptr && impl->api != nullptr;
}

AudioListener audioListenerFromCamera(const Camera& camera) {
	return AudioListener{
		.position = AudioVec3{camera.position.x, camera.position.y, camera.position.z},
		.forward = [&] {
			const glm::vec3 forward = cameraForward(camera);
			return AudioVec3{forward.x, forward.y, forward.z};
		}(),
		.up = [&] {
			const glm::vec3 up = cameraUp(camera);
			return AudioVec3{up.x, up.y, up.z};
		}(),
	};
}

}  // namespace Knodax
