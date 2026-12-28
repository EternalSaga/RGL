module;
#include <doctest/doctest.h>
/**
 * test_audio_config —— 独立可选配置文件 audio.lua 的严格解析判据（kdxbase，零设备、毫秒级）。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 合法基线是手写的 Lua 文本，期望值逐字段写在用例里（0.8 / 0.65 / 0.35 等），不读任何
 * 配置文件、不抄解析器默认值；未知键/坏值用例都建立在同一份合法基线只改一处之上，
 * 失败时可归因到那一个变更。
 *
 * ## 变异红线（改哪一行 → 哪条用例红）
 *
 * M1 删掉未知键 lint（根键或 clip 键）→「未知键拒绝」红；
 * M2 删掉 events / music 引用存在性检查 →「引用不存在 clip」红；
 * M3 删掉音量非负/有限检查 →「负音量/NaN 拒绝」红；
 * M4 把 `enabled` 缺省改成 false →「省略 enabled 视为 true」红；
 * M5 把 `listener` 校验删掉（接受未知值）→「listener 只认 camera」红；
 * M6 把 clips/events 解析改成静默忽略非表 →「类型错逐项拒绝」红；
 * M7 把可选 clip 字段默认 spatial=true / volume=0 →「缺省值」红。
 */
export module test_audio_config;

import kdxstd;
import lua_config;
import audio_config;
import vkerror;

namespace Knodax {
namespace {

/** 执行一段 Lua 文本 → 解析 AudioConfig（语法错也折叠成 ConfigLoadFailed）。 */
std::expected<AudioConfig, Error> parseSource(std::string_view source) {
	auto loaded = parseLuaConfig(source, "test_audio_config");
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed, loaded.error()});
	return parseAudioConfig(*loaded);
}

/** 以「合法基线」子串替换构造变体，保证每个反向用例只改一处。 */
std::string variant(std::string_view from, std::string_view to) {
	constexpr std::string_view kValid = R"(
return {
    enabled = true,
    listener = "camera",
    master_volume = 0.8,
    clips = {
        footstep = { file = "audio/footstep.wav", spatial = true, volume = 0.65 },
        bgm = { file = "audio/voyage.mp3", volume = 0.35 },
    },
    events = {
        ["play.footstep"] = "footstep",
    },
    music = "bgm",
}
)";
	std::string out{kValid};
	const size_t pos = out.find(from);
	REQUIRE_MESSAGE(pos != std::string::npos, "基线里找不到要替换的片段");
	out.replace(pos, from.size(), to);
	return out;
}

}  // namespace

TEST_CASE("audio_config：合法档逐字段解析（阳性锚点）") {
	auto result = parseSource(R"(
return {
    enabled = true,
    listener = "camera",
    master_volume = 0.8,
    clips = {
        footstep = { file = "audio/footstep.wav", spatial = true, volume = 0.65 },
        bgm = { file = "audio/voyage.mp3", volume = 0.35 },
    },
    events = {
        ["play.footstep"] = "footstep",
        ["play.chest_opened"] = "footstep",
    },
    music = "bgm",
}
)");
	REQUIRE(result.has_value());
	CHECK(result->enabled == true);
	CHECK(result->listener == "camera");
	CHECK(result->masterVolume == doctest::Approx(0.8));
	REQUIRE(result->clips.size() == 2u);
	// map 有序：bgm 在 footstep 前（属性名排序稳定是宿主 clip id 分配的前提）
	CHECK(result->clips.begin()->first == "bgm");
	CHECK(result->clips.at("bgm").file == "audio/voyage.mp3");
	CHECK(result->clips.at("bgm").spatial == false);
	CHECK(result->clips.at("bgm").volume == doctest::Approx(0.35));
	CHECK(result->clips.at("footstep").file == "audio/footstep.wav");
	CHECK(result->clips.at("footstep").spatial == true);
	CHECK(result->clips.at("footstep").volume == doctest::Approx(0.65));
	REQUIRE(result->events.size() == 2u);
	CHECK(result->events.at("play.footstep") == "footstep");
	CHECK(result->events.at("play.chest_opened") == "footstep");
	REQUIRE(result->music.has_value());
	CHECK(*result->music == "bgm");
}

TEST_CASE("audio_config：缺省值（省略 enabled 视为 true；clip 可选字段回落）") {
	auto result = parseSource(R"(
return {
    clips = {
        plain = { file = "audio/plain.wav" },
    },
}
)");
	REQUIRE(result.has_value());
	CHECK(result->enabled == true);  // M4：缺省必须是 true
	CHECK(result->listener == "camera");
	CHECK(result->masterVolume == doctest::Approx(1.0));
	REQUIRE(result->clips.contains("plain"));
	const auto& clip = result->clips.at("plain");
	CHECK(clip.file == "audio/plain.wav");
	CHECK(clip.spatial == false);   // M7：缺省不是空间化
	CHECK(clip.volume == doctest::Approx(1.0));
	CHECK(result->events.empty());
	CHECK_FALSE(result->music.has_value());
}

TEST_CASE("audio_config：enabled=false 合法（无 clips 也允许），但仍校验已写字段") {
	auto disabled = parseSource("return { enabled = false }");
	REQUIRE(disabled.has_value());
	CHECK(disabled->enabled == false);
	CHECK(disabled->clips.empty());
	CHECK_FALSE(disabled->music.has_value());

	auto badRef = parseSource(R"(
return { enabled = false, events = { ["x"] = "missing" } }
)");
	REQUIRE_FALSE(badRef.has_value());
	CHECK(badRef.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(badRef.error().message.find("missing") != std::string::npos);
}

TEST_CASE("audio_config：未知键拒绝（根表与 clip 表；M1 红点）") {
	auto rootUnknown = parseSource("return { enabled = true, bogus = 1 }");
	REQUIRE_FALSE(rootUnknown.has_value());
	CHECK(rootUnknown.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(rootUnknown.error().message.find("bogus") != std::string::npos);
	CHECK(rootUnknown.error().message.find("unknown key") != std::string::npos);

	auto clipUnknown = parseSource(R"(
return { clips = { a = { file = "a.wav", spatiall = true } } }
)");
	REQUIRE_FALSE(clipUnknown.has_value());
	CHECK(clipUnknown.error().message.find("spatiall") != std::string::npos);
	CHECK(clipUnknown.error().message.find("unknown key") != std::string::npos);
}

TEST_CASE("audio_config：listener 只认 camera（未知值/类型错拒绝；M5 红点）") {
	auto unknown = parseSource(R"(
return { listener = "hero", clips = { a = { file = "a.wav" } } }
)");
	REQUIRE_FALSE(unknown.has_value());
	CHECK(unknown.error().message.find("hero") != std::string::npos);
	CHECK(unknown.error().message.find("camera") != std::string::npos);

	auto wrongType = parseSource("return { listener = 3 }");
	REQUIRE_FALSE(wrongType.has_value());
	CHECK(wrongType.error().message.find("listener") != std::string::npos);
}

TEST_CASE("audio_config：音量非负有限校验（负值 / NaN / 非数字；M3 红点）") {
	const char* sources[] = {
		"return { master_volume = -0.1 }",
		"return { master_volume = 0 / 0 }",
		"return { clips = { a = { file = \"a.wav\", volume = -1 } } }",
		"return { clips = { a = { file = \"a.wav\", volume = 0 / 0 } } }",
	};
	const char* keys[] = {"master_volume", "master_volume", "volume", "volume"};
	for (size_t i = 0; i < 4u; ++i) {
		auto result = parseSource(sources[i]);
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(result.error().message.find(keys[i]) != std::string::npos);
	}
	auto stringVol = parseSource("return { master_volume = \"0.5\" }");
	REQUIRE_FALSE(stringVol.has_value());
	CHECK(stringVol.error().message.find("master_volume") != std::string::npos);
}

TEST_CASE("audio_config：events / music 引用不存在的 clip 拒绝（M2 红点）") {
	auto badEvent = parseSource(R"(
return {
    clips = { a = { file = "a.wav" } },
    events = { ["play.footstep"] = "missing" },
}
)");
	REQUIRE_FALSE(badEvent.has_value());
	CHECK(badEvent.error().message.find("play.footstep") != std::string::npos);
	CHECK(badEvent.error().message.find("missing") != std::string::npos);
	CHECK(badEvent.error().message.find("unknown clip") != std::string::npos);

	auto badMusic = parseSource(R"(
return {
    clips = { a = { file = "a.wav" } },
    music = "missing",
}
)");
	REQUIRE_FALSE(badMusic.has_value());
	CHECK(badMusic.error().message.find("music") != std::string::npos);
	CHECK(badMusic.error().message.find("missing") != std::string::npos);
	CHECK(badMusic.error().message.find("unknown clip") != std::string::npos);
}

TEST_CASE("audio_config：类型错逐项拒绝（段非表 / clip 非表 / 空名字 / 空路径 / 非串值；M6 红点）") {
	const char* sources[] = {
		"return { clips = \"nope\" }",
		"return { clips = { a = 1 } }",
		"return { clips = { [\"\"] = { file = \"a.wav\" } } }",
		"return { clips = { [1] = { file = \"a.wav\" } } }",
		"return { clips = { a = {} } }",
		"return { clips = { a = { file = \"\" } } }",
		"return { clips = { a = { file = 7 } } }",
		"return { clips = { a = { file = \"a.wav\", spatial = 1 } } }",
		"return { events = \"nope\" }",
		"return { events = { [\"\"] = \"a\" } }",
		"return { events = { [1] = \"a\" } }",
		"return { events = { [\"e\"] = 3 } }",
		"return { events = { [\"e\"] = \"\" } }",
		"return { music = 2 }",
		"return { music = \"\" }",
	};
	const char* hints[] = {
		"clips", "clips.a", "clip names", "clip names", "file", "file", "file",
		"spatial", "events", "event names", "event names", "events['e']", "events['e']",
		"music", "music",
	};
	for (size_t i = 0; i < 15u; ++i) {
		INFO("case " << i << " source = " << sources[i]);
		auto result = parseSource(sources[i]);
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(result.error().message.find(hints[i]) != std::string::npos);
	}
}

TEST_CASE("audio_config：enabled 类型错拒绝；根表 invalid 拒绝") {
	auto badEnabled = parseSource("return { enabled = \"yes\" }");
	REQUIRE_FALSE(badEnabled.has_value());
	CHECK(badEnabled.error().message.find("enabled") != std::string::npos);

	LuaTable empty;
	auto invalidRoot = parseAudioConfig(empty);
	REQUIRE_FALSE(invalidRoot.has_value());
	CHECK(invalidRoot.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(invalidRoot.error().message.find("root") != std::string::npos);
}

TEST_CASE("audio_config：基线只改一处仍合法（fixture 自证）") {
	auto ok = parseSource(variant("master_volume = 0.8", "master_volume = 0.7"));
	REQUIRE(ok.has_value());
	CHECK(ok->masterVolume == doctest::Approx(0.7));
}

}  // namespace Knodax
