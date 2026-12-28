module;
#include <doctest/doctest.h>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
/**
 * test_audio_host —— 音频宿主（audio_host，不属于引擎七层）与假插件的纯逻辑判据。
 *
 * 用真 `AudioHost` + 真 `dlopen` 加载测试假插件（kdx_audio_fake_plugin，不碰声卡），
 * 断言宿主把配置与中性事件翻成正确的插件调用：clip 编号/流式标志、事件→clip 映射、
 * 坐标/音量/空间化/循环、监听者姿态（相机）、master volume，以及失败回滚/销毁顺序。
 *
 * ## 变异红线
 *
 * H1 删掉 ABI 版本/结构大小/空函数表检查 →「握手失败拒绝」三条红；
 * H2 把事件映射改成按事件名找 clip 或漏掉 spatial/volume →「事件播放请求逐字段」红；
 * H3 事件队列不 drain →「update 后队列为空」红；
 * H4 unmount 不先 destroy 再 dlclose / 不清理已建后端 →「失败回滚日志含 destroy」/「unmount 后 destroy」红；
 * H5 监听者位置/朝向取错（例如把 position 当 forward）→「监听者来自相机」红；
 * H6 startMusic 把 loop 设为 false 或对 music 用事件空间化 →「背景音乐请求」红；
 * H7 未映射事件也发 play →「未映射事件忽略」红（日志 play 行数不符）。
 */
export module test_audio_host;

import kdxstd;
import audio_host;
import audio_api;
import audio_config;
import game_events;
import camera;

namespace Knodax {
namespace {

std::string tempPath(const char* name) {
	return (std::filesystem::temp_directory_path() / name).string();
}

/** 设置环境变量（测试进程单线程；析构时清空假插件日志开关）。 */
void setEnv(const char* name, const char* value) {
#if defined(_WIN32)
	_putenv_s(name, value != nullptr ? value : "");
#else
	if (value != nullptr)
		setenv(name, value, 1);
	else
		unsetenv(name);
#endif
}

/** 读假插件写出的整份日志（文件不存在 = 空串）。 */
std::string readLog(const std::string& path) {
	std::ifstream in{path};
	if (!in.is_open())
		return {};
	std::ostringstream stream;
	stream << in.rdbuf();
	return stream.str();
}

/** 统计日志里某个子串出现的次数（用于「每条事件一次」「未映射不出现」）。 */
size_t countOccurrences(const std::string& text, std::string_view needle) {
	size_t count = 0;
	size_t pos = 0;
	while ((pos = text.find(needle, pos)) != std::string::npos) {
		++count;
		pos += needle.size();
	}
	return count;
}

/** 一份稳定排序的测试配置：clips 的 map 序 = bgm(0), chest_ding(1), footstep(2)。 */
AudioConfig makeConfig() {
	AudioConfig config;
	config.enabled = true;
	config.masterVolume = 0.8;
	config.clips.emplace("footstep", AudioClipConfig{.file = "audio/footstep.wav", .spatial = true,
		.volume = 0.65});
	config.clips.emplace("bgm", AudioClipConfig{.file = "audio/voyage.mp3", .spatial = false,
		.volume = 0.35});
	config.clips.emplace("chest_ding", AudioClipConfig{.file = "audio/chest.wav", .spatial = true,
		.volume = 0.9});
	config.events.emplace("play.footstep", "footstep");
	config.events.emplace("play.chest_opened", "chest_ding");
	config.music = "bgm";
	return config;
}

struct LogEnv {
	std::string path = tempPath("kdx_audio_fake_host.log");
	LogEnv() {
		std::filesystem::remove(path);
		setEnv("KDX_AUDIO_FAKE_LOG", path.c_str());
		setEnv("KDX_AUDIO_FAKE_MODE", "");
	}
	~LogEnv() {
		setEnv("KDX_AUDIO_FAKE_LOG", nullptr);
		setEnv("KDX_AUDIO_FAKE_MODE", nullptr);
		std::filesystem::remove(path);
	}
};

}  // namespace

TEST_CASE("audio_host：相机姿态 → 监听者（位置 double + 朝向/上方向闭式）") {
	Camera camera;
	camera.position = {1.5, -2.0, 3.25};
	camera.yaw = 0.0f;
	camera.pitch = 0.0f;
	AudioListener listener = audioListenerFromCamera(camera);
	CHECK(listener.position.x == 1.5);
	CHECK(listener.position.y == -2.0);
	CHECK(listener.position.z == 3.25);
	CHECK(listener.forward.x == doctest::Approx(0.0).epsilon(1e-6));
	CHECK(listener.forward.y == doctest::Approx(0.0).epsilon(1e-6));
	CHECK(listener.forward.z == doctest::Approx(-1.0));
	CHECK(listener.up.x == doctest::Approx(0.0).epsilon(1e-6));
	CHECK(listener.up.y == doctest::Approx(1.0));
	CHECK(listener.up.z == doctest::Approx(0.0).epsilon(1e-6));

	// 抬头 90°：forward=(0,1,0)，up=(0,0,1)（与 cameraForward/cameraUp 闭式一致）
	camera.yaw = 0.0f;
	camera.pitch = 1.5707963f;
	listener = audioListenerFromCamera(camera);
	CHECK(listener.forward.x == doctest::Approx(0.0).epsilon(1e-5));
	CHECK(listener.forward.y == doctest::Approx(1.0).epsilon(1e-5));
	CHECK(listener.forward.z == doctest::Approx(0.0).epsilon(1e-5));
	CHECK(listener.up.z == doctest::Approx(1.0).epsilon(1e-5));
}

TEST_CASE("audio_host：mount 按序加载 clips、背景音乐流式、音效预解码") {
	LogEnv env;
	AudioHost host;
	CHECK_FALSE(host.mounted());
	std::string error;
	REQUIRE(host.mount(makeConfig(), KDX_FAKE_AUDIO_PLUGIN_PATH, true, error));
	CHECK(host.mounted());
	CHECK(error.empty());

	const std::string log = readLog(env.path);
	CHECK(log.find("create null=1 rate=48000\n") != std::string::npos);
	CHECK(log.find("master volume=0.800\n") != std::string::npos);
	// clips 按 map 名序编号：bgm=0, chest_ding=1, footstep=2；只有 music 走流式。
	const size_t bgmPos = log.find("load clip=0 stream=1 path=audio/voyage.mp3\n");
	const size_t chestPos = log.find("load clip=1 stream=0 path=audio/chest.wav\n");
	const size_t footPos = log.find("load clip=2 stream=0 path=audio/footstep.wav\n");
	REQUIRE(bgmPos != std::string::npos);
	REQUIRE(chestPos != std::string::npos);
	REQUIRE(footPos != std::string::npos);
	CHECK(bgmPos < chestPos);
	CHECK(chestPos < footPos);
	CHECK(log.find("play ") == std::string::npos);  // mount 不自动播音乐

	host.unmount();
	CHECK_FALSE(host.mounted());
	CHECK(readLog(env.path).find("destroy\n") != std::string::npos);
	host.unmount();  // 幂等：不再多一次 destroy
	const std::string after = readLog(env.path);
	CHECK(countOccurrences(after, "destroy\n") == 1u);
}

TEST_CASE("audio_host：startMusic 提交循环 2D 请求；update 映射事件并传监听者") {
	LogEnv env;
	AudioHost host;
	std::string error;
	REQUIRE(host.mount(makeConfig(), KDX_FAKE_AUDIO_PLUGIN_PATH, true, error));
	REQUIRE(host.startMusic(error));

	Camera camera;
	camera.position = {10.0, 20.0, 30.0};
	camera.yaw = 0.0f;
	camera.pitch = 0.0f;
	const AudioListener listener = audioListenerFromCamera(camera);

	GameEventQueue queue;
	queue.pushAt("play.footstep", 1.5, 2.5, 3.5);
	queue.push("play.unmapped");
	queue.pushAt("play.chest_opened", 4.0, 5.0, 6.0);
	queue.push("play.footstep");  // 无位置：spatial 降级成 2D
	REQUIRE(host.update(listener, queue, error));
	CHECK(error.empty());
	CHECK(queue.empty());  // H3：update 后队列必为空

	const std::string log = readLog(env.path);
	// H6：音乐 clip=0（bgm）2D、循环、音量 0.35。
	CHECK(log.find("play clip=0 spatial=0 x=0.000000 y=0.000000 z=0.000000 volume=0.350 loop=1\n")
		!= std::string::npos);
	// H5：监听者 = 相机位置/朝向/上方向。
	// yaw=0 的 forward.x = -sin(0) = -0.0（打印成 -0.000000），其余与闭式一致。
	CHECK(log.find("listener px=10.000000 py=20.000000 pz=30.000000 "
		"fx=-0.000000 fy=0.000000 fz=-1.000000 ux=0.000000 uy=1.000000 uz=0.000000\n")
		!= std::string::npos);
	// H2/H7：两条带位置事件 + 一条无位置 footstep；play.unmapped 不出现。
	CHECK(log.find("play clip=2 spatial=1 x=1.500000 y=2.500000 z=3.500000 volume=0.650 loop=0\n")
		!= std::string::npos);
	CHECK(log.find("play clip=1 spatial=1 x=4.000000 y=5.000000 z=6.000000 volume=0.900 loop=0\n")
		!= std::string::npos);
	CHECK(log.find("play clip=2 spatial=0 x=0.000000 y=0.000000 z=0.000000 volume=0.650 loop=0\n")
		!= std::string::npos);
	CHECK(countOccurrences(log, "play clip=") == 4u);  // 1 音乐 + 3 映射事件
	CHECK(log.find("play.unmapped") == std::string::npos);
	// 事件保持发出顺序（先 footstep 后 chest）。
	CHECK(log.find("play clip=2 spatial=1")
		< log.find("play clip=1 spatial=1"));
	// listener 在事件播放之前调用（每帧先传监听者再消费事件）。
	CHECK(log.find("listener px=") < log.find("play clip=2 spatial=1"));
	host.unmount();
}

TEST_CASE("audio_host：缺少音乐配置时 startMusic 是成功 no-op") {
	LogEnv env;
	AudioConfig config = makeConfig();
	config.music.reset();
	config.events.clear();
	AudioHost host;
	std::string error;
	REQUIRE(host.mount(config, KDX_FAKE_AUDIO_PLUGIN_PATH, true, error));
	REQUIRE(host.startMusic(error));
	CHECK(readLog(env.path).find("play clip=") == std::string::npos);
}

TEST_CASE("audio_host：缺失插件 / 入口缺失 / ABI 版本 / 大小 / 空函数表全部明确拒绝并卸载") {
	LogEnv env;
	std::string error;
	{
		AudioHost host;
		CHECK_FALSE(host.mount(makeConfig(), "/no/such/audio_plugin.so", true, error));
		CHECK_FALSE(host.mounted());
		CHECK(error.find("/no/such/audio_plugin.so") != std::string::npos);
	}
	{
		setEnv("KDX_AUDIO_FAKE_MODE", "entry_null");
		AudioHost host;
		CHECK_FALSE(host.mount(makeConfig(), KDX_FAKE_AUDIO_PLUGIN_PATH, true, error));
		CHECK_FALSE(host.mounted());
		CHECK(error.find("rejected ABI version") != std::string::npos);
	}
	{
		setEnv("KDX_AUDIO_FAKE_MODE", "reject_version");
		AudioHost host;
		CHECK_FALSE(host.mount(makeConfig(), KDX_FAKE_AUDIO_PLUGIN_PATH, true, error));
		CHECK_FALSE(host.mounted());
		CHECK(error.find("ABI version 999") != std::string::npos);
	}
	{
		setEnv("KDX_AUDIO_FAKE_MODE", "bad_size");
		AudioHost host;
		CHECK_FALSE(host.mount(makeConfig(), KDX_FAKE_AUDIO_PLUGIN_PATH, true, error));
		CHECK_FALSE(host.mounted());
		CHECK(error.find("backend table size") != std::string::npos);
	}
	{
		setEnv("KDX_AUDIO_FAKE_MODE", "null_fn");
		AudioHost host;
		CHECK_FALSE(host.mount(makeConfig(), KDX_FAKE_AUDIO_PLUGIN_PATH, true, error));
		CHECK_FALSE(host.mounted());
		CHECK(error.find("null function pointers") != std::string::npos);
	}
}

TEST_CASE("audio_host：create 失败 / loadClip 失败回滚（已建后端 destroy，不残留挂载）") {
	LogEnv env;
	std::string error;
	{
		setEnv("KDX_AUDIO_FAKE_MODE", "create_fail");
		AudioHost host;
		CHECK_FALSE(host.mount(makeConfig(), KDX_FAKE_AUDIO_PLUGIN_PATH, true, error));
		CHECK_FALSE(host.mounted());
		CHECK(error.find("fake device failed") != std::string::npos);
	}
	{
		std::filesystem::remove(env.path);
		setEnv("KDX_AUDIO_FAKE_MODE", "load_fail");
		AudioHost host;
		CHECK_FALSE(host.mount(makeConfig(), KDX_FAKE_AUDIO_PLUGIN_PATH, true, error));
		CHECK_FALSE(host.mounted());
		CHECK(error.find("clip 'bgm'") != std::string::npos);
		CHECK(error.find("audio/voyage.mp3") != std::string::npos);
		CHECK(error.find("fake clip load failed") != std::string::npos);
		const std::string log = readLog(env.path);
		CHECK(log.find("create null=1") != std::string::npos);
		CHECK(log.find("destroy\n") != std::string::npos);  // H4：回滚销毁后端再卸载库
	}
}

TEST_CASE("audio_host：play 失败返回错误但队列已清空（不重复消费）") {
	LogEnv env;
	setEnv("KDX_AUDIO_FAKE_MODE", "play_fail");
	AudioHost host;
	std::string error;
	REQUIRE(host.mount(makeConfig(), KDX_FAKE_AUDIO_PLUGIN_PATH, true, error));
	GameEventQueue queue;
	queue.pushAt("play.footstep", 1.0, 2.0, 3.0);
	AudioListener listener;
	CHECK_FALSE(host.update(listener, queue, error));
	CHECK(error.find("event 'play.footstep'") != std::string::npos);
	CHECK(error.find("fake play failed") != std::string::npos);
	CHECK(queue.empty());
}

TEST_CASE("audio_host：真 miniaudio 插件（Null 后端）加载 WAV+MP3 并播放事件") {
	setEnv("KDX_AUDIO_FAKE_MODE", nullptr);
	const std::string dir{KDX_AUDIO_ASSET_DIR};
	AudioConfig config;
	config.enabled = true;
	config.masterVolume = 0.8;
	config.clips.emplace("bgm", AudioClipConfig{.file = dir + "/voyage.mp3", .spatial = false,
		.volume = 0.35});
	config.clips.emplace("footstep", AudioClipConfig{.file = dir + "/footstep.wav",
		.spatial = true, .volume = 0.65});
	config.clips.emplace("chest_ding", AudioClipConfig{.file = dir + "/chest_ding.wav",
		.spatial = true, .volume = 0.9});
	config.events.emplace("play.footstep", "footstep");
	config.events.emplace("play.chest_opened", "chest_ding");
	config.music = "bgm";

	AudioHost host;
	std::string error;
	REQUIRE_MESSAGE(host.mount(config, KDX_REAL_AUDIO_PLUGIN_PATH, true, error), error);
	CHECK(host.mounted());
	REQUIRE_MESSAGE(host.startMusic(error), error);

	GameEventQueue queue;
	queue.pushAt("play.footstep", 1.5, 2.5, 3.5);
	queue.pushAt("play.chest_opened", 4.0, 5.0, 6.0);
	AudioListener listener;
	listener.position = {0.0, 1.0, 5.0};
	REQUIRE_MESSAGE(host.update(listener, queue, error), error);
	CHECK(queue.empty());
	listener.position = {0.0, 1.0, 4.0};
	REQUIRE_MESSAGE(host.update(listener, queue, error), error);
	host.unmount();
	CHECK_FALSE(host.mounted());
}

TEST_CASE("audio_host：真插件遇到不存在的音频文件在 mount 期明确失败并回滚") {
	setEnv("KDX_AUDIO_FAKE_MODE", nullptr);
	AudioConfig config;
	config.enabled = true;
	config.clips.emplace("missing", AudioClipConfig{.file = KDX_AUDIO_ASSET_DIR "/no_such.wav",
		.spatial = false, .volume = 1.0});
	AudioHost host;
	std::string error;
	CHECK_FALSE(host.mount(config, KDX_REAL_AUDIO_PLUGIN_PATH, true, error));
	CHECK_FALSE(host.mounted());
	CHECK(error.find("clip 'missing'") != std::string::npos);
	CHECK(error.find("no_such.wav") != std::string::npos);
}

}  // namespace Knodax
