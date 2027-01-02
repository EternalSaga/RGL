module;
#include <doctest/doctest.h>
#include <cstring>     // std::memcmp（机位等价 = Camera 全字段逐位相同，float == 不够）
/**
 * 场景档（configs/scenes/<name>.lua）的解析 / 合并 / 机位等价判据（docs/场景档_plan.md §3.7）。
 *
 * 被测 = kdx/base/config/scene_config_profile.cppm（+ camera_config 的 applyCameraPose / applyCameraAim）。
 * 临时目录里建 scene.lua + scenes/<name>.lua，不依赖仓库 CWD（tests 不继承 build/kdx/ 约束），
 * 每个用例用唯一 tag 防互相踩踏。先写阳性能过的用例，再逐条反向断言消息里的关键键名/路径。
 */
export module test_scene_profile;
import kdxglm;

import kdxstd;
import file_io;
import scene_config;
import scene_config_profile;
import scene_context;   // Light（手工构造 SceneProfile 用）
import camera_config;   // applyCameraPose / loadCameraConfig
import camera;          // Camera（逐位比较）
import vkerror;         // ErrorCode

namespace Knodax {
namespace {

/** 一份临时配置目录：scene.lua 在根，场景档在 scenes/ 子目录（与引擎路径解析同形）。 */
class TempProfileRoot {
  public:
	explicit TempProfileRoot(std::string_view tag)
	: root_(std::filesystem::temp_directory_path() /
		("kdx_profile_" + std::string(tag))) {
		std::error_code ec;
		std::filesystem::remove_all(root_, ec);
		std::filesystem::create_directories(root_ / "scenes", ec);
	}
	TempProfileRoot(const TempProfileRoot&) = delete;
	TempProfileRoot& operator=(const TempProfileRoot&) = delete;
	~TempProfileRoot() {
		std::error_code ec;
		std::filesystem::remove_all(root_, ec);
	}
	const std::filesystem::path& rootPath() const { return root_; }
	std::string scenePath() const { return (root_ / "scene.lua").string(); }
	std::string profilePath(std::string_view name) const {
		return (root_ / "scenes" / (std::string(name) + ".lua")).string();
	}
	void writeScene(std::string_view body) const {
		(void)Knodax::file_io::writeText(scenePath(),
			std::string("--!role config engine\n") + std::string(body));
	}
	void writeProfile(std::string_view name, std::string_view body) const {
		(void)Knodax::file_io::writeText(profilePath(name),
			std::string("--!role config scene\n") + std::string(body));
	}

  private:
	std::filesystem::path root_;
};

/** 默认太阳在 index 0 的画像（loadSceneConfig 缺 lights 段的回落）。 */
void expectSunAtZero(const SceneConfig& cfg) {
	REQUIRE(cfg.lights.size() >= 1);
	CHECK(cfg.lights[0].type == 0u);
	CHECK(cfg.lights[0].intensity == doctest::Approx(3.0f));
}

void expectVec3(const glm::dvec3& got, const glm::vec3& want) {
	for (int k = 0; k < 3; ++k)
		CHECK(got[k] == doctest::Approx(static_cast<double>(want[k])));
}

void expectFloatBits(float a, float b) { CHECK(std::memcmp(&a, &b, sizeof(float)) == 0); }
void expectDoubleBits(double a, double b) { CHECK(std::memcmp(&a, &b, sizeof(double)) == 0); }

/** 机位等价 = Camera 全字段逐位相同（尤其 yaw/pitch/up：只赋值 position/target 会露馅）。 */
void expectCameraBitwise(const Camera& got, const Camera& want) {
	for (int k = 0; k < 3; ++k) {
		expectDoubleBits(got.position[k], want.position[k]);
		expectDoubleBits(got.target[k], want.target[k]);
		expectFloatBits(got.up[k], want.up[k]);
	}
	expectFloatBits(got.yaw, want.yaw);
	expectFloatBits(got.pitch, want.pitch);
	expectFloatBits(got.fov, want.fov);
	expectFloatBits(got.nearPlane, want.nearPlane);
	expectFloatBits(got.farPlane, want.farPlane);
	CHECK(got.mode == want.mode);
	expectFloatBits(got.fpsSpeed, want.fpsSpeed);
	expectFloatBits(got.fpsSensitivity, want.fpsSensitivity);
	expectFloatBits(got.trackballSensitivity, want.trackballSensitivity);
	expectFloatBits(got.zoomSpeed, want.zoomSpeed);
	// 键位已迁出 Camera（configs/input.lua），因此不参与机位等价对账。
	expectFloatBits(got.frameYaw, want.frameYaw);
	expectFloatBits(got.yawBase, want.yawBase);
	CHECK(got.yawFrameIndex == want.yawFrameIndex);
	expectDoubleBits(got.frameDolly, want.frameDolly);
	expectDoubleBits(got.dollyApplied, want.dollyApplied);
}

/** 场景档相机三枚 optional → applyCameraPose 的三枚形参（main_startup 的同款转发）。 */
void applyPoseFromProfile(Camera& camera, const std::optional<CameraPoseOverride>& pose) {
	REQUIRE(pose.has_value());
	std::optional<std::string_view> mode;
	if (pose->mode.has_value())
		mode = std::string_view(*pose->mode);
	auto r = applyCameraPose(camera, mode, pose->position, pose->target);
	REQUIRE(r.has_value());
}

}  // namespace

// ── ① 合法场景档：entities / 两点光 / spin / camera 解析与合并都对 ──────────────────
TEST_CASE("scene_profile：合法档经 loadSceneConfig 合并（entities/太阳+2点光/spin/modelPath/camera）") {
	TempProfileRoot t("valid_load");
	t.writeScene("return { scene_profile = \"p\" }\n");
	t.writeProfile("p", R"lua(
return {
  entities = { { type = "model", file = "models/m.glb" } },
  lights = {
    { type = 1, position = { 13.18, 4.6, 3.24 }, color = { 1.0, 0.82, 0.6 }, intensity = 120, range = 18, radius = 0.5 },
    { type = 1, position = { 5.84, 4.2, -1.42 }, intensity = 60, range = 9 },
  },
  spin = false,
  camera = { mode = "fps", position = { 18, 3, -2 }, target = { 0, 2, -12 } },
}
)lua");
	auto cfg = loadSceneConfig(t.scenePath());
	REQUIRE(cfg.has_value());
	CHECK(cfg->sceneProfileName == "p");
	// entities（档非空 = 权威；全局没写 entities，不冲突）
	REQUIRE(cfg->entities.size() == 1);
	CHECK(cfg->entities[0].type == "model");
	CHECK(cfg->entities[0].file == "models/m.glb");
	CHECK_FALSE(cfg->entitiesOverridden);  // model 合成/场景档都不置这枚
	// 太阳（index 0，来自默认 light）+ 两盏点光（index 1/2，来自档）
	REQUIRE(cfg->lights.size() == 3);
	expectSunAtZero(*cfg);
	CHECK(cfg->lights[1].type == 1u);
	expectVec3(cfg->lights[1].position, glm::vec3{13.18f, 4.6f, 3.24f});
	CHECK(cfg->lights[1].color == glm::vec3(1.0f, 0.82f, 0.6f));
	CHECK(cfg->lights[1].intensity == doctest::Approx(120.0f));
	CHECK(cfg->lights[1].range == doctest::Approx(18.0f));
	// 发光体半径（P2-H1 软点光阴影的输入）：写了就原值、没写 = 0 = 理想点光。
	CHECK(cfg->lights[1].radius == doctest::Approx(0.5f));
	CHECK(cfg->lights[2].type == 1u);
	expectVec3(cfg->lights[2].position, glm::vec3{5.84f, 4.2f, -1.42f});
	CHECK(cfg->lights[2].intensity == doctest::Approx(60.0f));
	CHECK(cfg->lights[2].range == doctest::Approx(9.0f));
	CHECK(cfg->lights[2].radius == 0.0f);
	CHECK(cfg->lights[2].color == glm::vec3(1.0f, 0.98f, 0.95f));  // 缺省保留 Light 默认
	CHECK_FALSE(cfg->lightsOverridden);  // 🔴 场景档绝不置这枚（sidecar 太阳合并的前提）
	// spin / modelPath 镜像 / camera
	CHECK(cfg->spin == false);
	CHECK_FALSE(cfg->spinOverridden);
	CHECK(cfg->modelPath == "models/m.glb");
	REQUIRE(cfg->sceneCamera.has_value());
	REQUIRE(cfg->sceneCamera->mode.has_value());
	CHECK(*cfg->sceneCamera->mode == "fps");
	REQUIRE(cfg->sceneCamera->position.has_value());
	REQUIRE(cfg->sceneCamera->target.has_value());
	expectVec3(*cfg->sceneCamera->position, glm::vec3{18.0f, 3.0f, -2.0f});
	expectVec3(*cfg->sceneCamera->target, glm::vec3{0.0f, 2.0f, -12.0f});
}

TEST_CASE("scene_profile：entities[].visibility_group 解析、缺省为空、非法值拒绝") {
	TempProfileRoot t("visibility_group");
	t.writeScene("return { scene_profile = \"p\" }\n");
	t.writeProfile("p", R"lua(
return {
  entities = {
    { type = "model", file = "models/a.glb" },
    { type = "model", file = "models/b.glb", visibility_group = "layer_upper" },
  },
}
)lua");
	auto cfg = loadSceneConfig(t.scenePath());
	REQUIRE(cfg.has_value());
	REQUIRE(cfg->entities.size() == 2);
	CHECK(cfg->entities[0].visibilityGroup.empty());
	CHECK(cfg->entities[1].visibilityGroup == "layer_upper");

	for (const auto& [tag, body, needle] : {
		std::tuple{"vg_empty", R"lua(return { entities = { { type = "model", file = "m.glb", visibility_group = "" } } })lua", "non-empty"},
		std::tuple{"vg_num", R"lua(return { entities = { { type = "model", file = "m.glb", visibility_group = 5 } } })lua", "non-empty"},
	}) {
		INFO("tag=" << tag);
		TempProfileRoot bad{std::string(tag)};
		bad.writeScene("return { scene_profile = \"p\" }\n");
		bad.writeProfile("p", std::string(body) + "\n");
		auto r = loadSceneConfig(bad.scenePath());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(r.error().message.find("visibility_group") != std::string::npos);
		CHECK(r.error().message.find(needle) != std::string::npos);
	}
}

TEST_CASE("scene_profile：applySceneProfile 直接调用（跳过后不泄漏 profile 的 moved-from 状态）") {
	SceneProfile profile;
	profile.entities.push_back(SceneEntityDesc{.type = "model", .file = "models/d.glb"});
	Light point;
	point.type = 1;
	point.position = glm::dvec3{1.0, 2.0, 3.0};
	point.intensity = 7.0f;
	point.range = 12.0f;
	profile.pointLights.push_back(point);
	profile.spin = false;
	CameraPoseOverride pose;
	pose.mode = std::string("trackball");
	pose.position = glm::dvec3{4.0, 5.0, 6.0};
	pose.target = glm::dvec3{0.0, 1.0, 0.0};
	profile.camera = std::move(pose);
	SceneConfig cfg = defaultSceneConfig();
	// defaultSceneConfig() 不预置 lights（由 loadSceneConfig 的 parseLights 回落合成），
	// 直接调 applySceneProfile 时自己补上太阳，才能验「太阳 + 点光」的 append 语义。
	cfg.lights.push_back(cfg.light);
	auto r = applySceneProfile(cfg, std::move(profile), "d.lua", "scene.lua");
	REQUIRE(r.has_value());
	REQUIRE(cfg.entities.size() == 1);
	CHECK(cfg.entities[0].file == "models/d.glb");
	REQUIRE(cfg.lights.size() == 2);
	CHECK(cfg.lights[1].type == 1u);
	CHECK(cfg.modelPath == "models/d.glb");
	CHECK(cfg.spin == false);
	REQUIRE(cfg.sceneCamera.has_value());
	REQUIRE(cfg.sceneCamera->mode.has_value());
	CHECK(*cfg.sceneCamera->mode == "trackball");
	// applySceneProfile 是纯合并：没有 sceneProfileName 也不该凭空造一个
	CHECK(cfg.sceneProfileName.empty());
	// 键表 = 十个顶层键（与解析白名单同源；含 emissive_fixture_lights / emissive_fixture_range / rtgi_emissive_scale）
	CHECK(sceneProfileKnownKeys().size() == 10);
}

TEST_CASE("scene_profile：cell_map 路径键（缺省 data/cell_map.lua；合法相对路径覆盖；危险路径拒绝）") {
	TempProfileRoot absent("cellmap_absent");
	absent.writeScene("return { scene_profile = \"p\" }\n");
	absent.writeProfile("p", R"lua(return { entities = { { type = "model", file = "models/m.glb" } } })lua");
	auto plain = loadSceneConfig(absent.scenePath());
	REQUIRE(plain.has_value());
	CHECK(plain->cellMapPath == "data/cell_map.lua");  // 旧场景逐位不变

	TempProfileRoot set("cellmap_set");
	set.writeScene("return { scene_profile = \"p\" }\n");
	set.writeProfile("p", R"lua(return {
  entities = { { type = "model", file = "models/m.glb" } },
  cell_map = "data/cell_map_interior_ground.lua",
})lua");
	auto cfg = loadSceneConfig(set.scenePath());
	REQUIRE(cfg.has_value());
	CHECK(cfg->cellMapPath == "data/cell_map_interior_ground.lua");

	for (const auto& [tag, value] : {
		std::tuple{"cm_abs", "\"/data/cell_map.lua\""},
		std::tuple{"cm_dotdot", "\"data/../cell_map.lua\""},
		std::tuple{"cm_backslash", "\"data\\\\cell_map.lua\""},
		std::tuple{"cm_empty", "\"\""},
		std::tuple{"cm_type", "42"},
	}) {
		INFO("tag=" << tag);
		TempProfileRoot bad{std::string(tag)};
		bad.writeScene("return { scene_profile = \"p\" }\n");
		bad.writeProfile("p", "return { entities = { { type = \"model\", file = \"models/m.glb\" } }, cell_map = "
			+ std::string(value) + " }\n");
		auto r = loadSceneConfig(bad.scenePath());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("cell_map") != std::string::npos);
	}
}

TEST_CASE("scene_profile：camera.follow 基线解析（缺省不启用；合法值；非法值点名拒绝）") {
	TempProfileRoot ok("cam_follow_ok");
	ok.writeScene("return { scene_profile = \"p\" }\n");
	ok.writeProfile("p", R"lua(return {
  entities = { { type = "model", file = "models/m.glb" } },
  camera = { mode = "fps", position = { 0, 2, 4 }, target = { 0, 1, 0 },
             follow = { enabled = true, height = 2.5, distance = 5.0, yaw = 0.5, pitch = -0.2, rotate = true } },
})lua");
	auto cfg = loadSceneConfig(ok.scenePath());
	REQUIRE(cfg.has_value());
	REQUIRE(cfg->sceneCamera.has_value());
	REQUIRE(cfg->sceneCamera->follow.has_value());
	CHECK(cfg->sceneCamera->follow->enabled == true);
	CHECK(cfg->sceneCamera->follow->height == doctest::Approx(2.5));
	CHECK(cfg->sceneCamera->follow->distance == doctest::Approx(5.0));
	CHECK(cfg->sceneCamera->follow->yaw == doctest::Approx(0.5));
	CHECK(cfg->sceneCamera->follow->pitch == doctest::Approx(-0.2));
	CHECK(cfg->sceneCamera->follow->rotate == true);

	// 缺 follow 段 = nullopt（旧场景不启用跟随）
	TempProfileRoot absent("cam_follow_absent");
	absent.writeScene("return { scene_profile = \"p\" }\n");
	absent.writeProfile("p", R"lua(return {
  entities = { { type = "model", file = "models/m.glb" } },
  camera = { mode = "fps", position = { 0, 2, 4 }, target = { 0, 1, 0 } },
})lua");
	auto plain = loadSceneConfig(absent.scenePath());
	REQUIRE(plain.has_value());
	REQUIRE(plain->sceneCamera.has_value());
	CHECK_FALSE(plain->sceneCamera->follow.has_value());

	for (const auto& [tag, body, needle] : {
		std::tuple{"cf_not_table", R"lua(return { entities = { { type = "model", file = "m.glb" } }, camera = { follow = 5 } })lua", "必须是表"},
		std::tuple{"cf_bad_key", R"lua(return { entities = { { type = "model", file = "m.glb" } }, camera = { follow = { bogus = 1 } } })lua", "未知键"},
		std::tuple{"cf_neg_dist", R"lua(return { entities = { { type = "model", file = "m.glb" } }, camera = { follow = { distance = -1 } } })lua", "distance"},
		std::tuple{"cf_nan", R"lua(return { entities = { { type = "model", file = "m.glb" } }, camera = { follow = { height = 0/0 } } })lua", "有限数"},
		std::tuple{"cf_bad_bool", R"lua(return { entities = { { type = "model", file = "m.glb" } }, camera = { follow = { rotate = 1 } } })lua", "bool"},
	}) {
		INFO("tag=" << tag);
		TempProfileRoot bad{std::string(tag)};
		bad.writeScene("return { scene_profile = \"p\" }\n");
		bad.writeProfile("p", std::string(body) + "\n");
		auto r = loadSceneConfig(bad.scenePath());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find(needle) != std::string::npos);
	}
}

TEST_CASE("scene_profile：play 块（每场景控制器/资产 id）解析与全局 play 冲突点名") {
	TempProfileRoot ok("profile_play");
	ok.writeScene("return { scene_profile = \"p\" }\n");
	ok.writeProfile("p", R"lua(return {
  entities = { { type = "model", file = "models/m.glb" } },
  play = { script = "data/scripts/play_interior_ground.lua", hero_asset = 8 },
})lua");
	auto cfg = loadSceneConfig(ok.scenePath());
	REQUIRE(cfg.has_value());
	CHECK(cfg->playScript == "data/scripts/play_interior_ground.lua");
	CHECK(cfg->playHeroAsset == 8u);
	CHECK(cfg->playChestAsset == 0u);

	// 全局 scene.lua 与场景档同时写 play = 冲突（点名两份来源）。
	TempProfileRoot conflict("profile_play_conflict");
	conflict.writeScene("return { scene_profile = \"p\", play = { script = \"data/scripts/a.lua\", hero_asset = 1 } }\n");
	conflict.writeProfile("p", R"lua(return {
  entities = { { type = "model", file = "models/m.glb" } },
  play = { script = "data/scripts/b.lua", hero_asset = 2 },
})lua");
	auto bad = loadSceneConfig(conflict.scenePath());
	REQUIRE_FALSE(bad.has_value());
	CHECK(bad.error().message.find("play") != std::string::npos);

	for (const auto& [tag, body, needle] : {
		std::tuple{"play_empty", R"lua(return { entities = { { type = "model", file = "m.glb" } }, play = {} })lua", "空表"},
		std::tuple{"play_bad_key", R"lua(return { entities = { { type = "model", file = "m.glb" } }, play = { bogus = 1 } })lua", "未知键"},
		std::tuple{"play_bad_hero", R"lua(return { entities = { { type = "model", file = "m.glb" } }, play = { hero_asset = -1 } })lua", "hero_asset"},
		std::tuple{"play_bad_script", R"lua(return { entities = { { type = "model", file = "m.glb" } }, play = { script = "" } })lua", "script"},
	}) {
		INFO("tag=" << tag);
		TempProfileRoot badRoot{std::string(tag)};
		badRoot.writeScene("return { scene_profile = \"p\" }\n");
		badRoot.writeProfile("p", std::string(body) + "\n");
		auto r = loadSceneConfig(badRoot.scenePath());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find(needle) != std::string::npos);
	}
}

TEST_CASE("scene_profile：cutaway 块解析（enabled/auto/hidden_groups 规范化）、缺省关闭与非法值拒绝") {
	TempProfileRoot t("cutaway");
	t.writeScene("return { scene_profile = \"p\" }\n");
	t.writeProfile("p", R"lua(
return {
  entities = { { type = "model", file = "models/m.glb" } },
  cutaway = { enabled = true, auto = false, hidden_groups = { "wall_n", "layer_upper", "ceiling" } },
}
)lua");
	auto cfg = loadSceneConfig(t.scenePath());
	REQUIRE(cfg.has_value());
	CHECK(cfg->cutaway.enabled == true);
	CHECK(cfg->cutaway.autoRule == false);
	REQUIRE(cfg->cutaway.hiddenGroups.has_value());
	CHECK((*cfg->cutaway.hiddenGroups == std::vector<std::string>{"ceiling", "layer_upper", "wall_n"}));

	// 缺段 = 不启用（旧场景行为不变）
	TempProfileRoot absent("cutaway_absent");
	absent.writeScene("return { scene_profile = \"p\" }\n");
	absent.writeProfile("p", R"lua(return { entities = { { type = "model", file = "models/m.glb" } } })lua");
	auto plain = loadSceneConfig(absent.scenePath());
	REQUIRE(plain.has_value());
	CHECK_FALSE(plain->cutaway.hasAny());
	CHECK_FALSE(plain->cutaway.enabled.has_value());

	for (const auto& [tag, body, needle] : {
		std::tuple{"cut_empty", R"lua(return { entities = { { type = "model", file = "m.glb" } }, cutaway = {} })lua", "空表"},
		std::tuple{"cut_bad_bool", R"lua(return { entities = { { type = "model", file = "m.glb" } }, cutaway = { enabled = "yes" } })lua", "bool"},
		std::tuple{"cut_bad_groups", R"lua(return { entities = { { type = "model", file = "m.glb" } }, cutaway = { hidden_groups = "layer_upper" } })lua", "字符串数组"},
		std::tuple{"cut_empty_group", R"lua(return { entities = { { type = "model", file = "m.glb" } }, cutaway = { hidden_groups = { "" } } })lua", "非空字符串"},
		std::tuple{"cut_dup", R"lua(return { entities = { { type = "model", file = "m.glb" } }, cutaway = { hidden_groups = { "a", "a" } } })lua", "重复"},
	}) {
		INFO("tag=" << tag);
		TempProfileRoot bad{std::string(tag)};
		bad.writeScene("return { scene_profile = \"p\" }\n");
		bad.writeProfile("p", std::string(body) + "\n");
		auto r = loadSceneConfig(bad.scenePath());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(r.error().message.find(needle) != std::string::npos);
	}
}

// ── ② 没有 scene_profile：逐位等于今天 ───────────────────────────────────────────
TEST_CASE("scene_profile：没有 scene_profile 键（不加载档、不改任何字段）") {
	TempProfileRoot t("absent");
	t.writeScene(R"lua(return { model = "models/old.glb", spin = false })lua");
	// 即使目录里有一份同名档，也没有选择键去指向它：必须是门关
	t.writeProfile("legacy", "return { entities = { { type = \"proc_box\" } } }\n");
	auto cfg = loadSceneConfig(t.scenePath());
	REQUIRE(cfg.has_value());
	CHECK(cfg->sceneProfileName.empty());
	CHECK_FALSE(cfg->sceneCamera.has_value());
	CHECK_FALSE(cfg->entitiesOverridden);  // model 回落合成不算
	CHECK(cfg->spinOverridden);            // 全局 spin 在场，这枚照旧置位
	CHECK(cfg->spin == false);
	CHECK(cfg->modelPath == "models/old.glb");
	REQUIRE(cfg->entities.size() == 1);    // 旧字段合成只剩 [model]（cube 已删）
	CHECK(cfg->entities[0].type == "model");
	REQUIRE(cfg->lights.size() == 1);      // 回落 [light]
	expectSunAtZero(*cfg);
}

// ── ③ 反向用例：未知键 / 灯约束 / 机位约束 / 数量上限 ────────────────────────────
TEST_CASE("scene_profile：反向用例逐条点名关键键（未知键/类型/数量/机位）") {
	struct BadCase {
		const char* tag;
		const char* body;
		const char* needle;
	};
	const BadCase bad[] = {
		{"bad_top", R"lua(return { entities = { { type = "proc_box" } }, bogus = 1 })lua", "bogus"},
		{"bad_entry", R"lua(return { entities = { { type = "proc_box", bogus = 1 } } })lua", "bogus"},
		{"bad_dir", R"lua(return { entities = { { type = "proc_box" } }, lights = { { type = 1, direction = { 0, -1, 0 } } } })lua", "direction"},
		{"bad_light_key", R"lua(return { entities = { { type = "proc_box" } }, lights = { { type = 1, oops = 1 } } })lua", "oops"},
		{"bad_light_scalar", R"lua(return { entities = { { type = "proc_box" } }, lights = { 5 } })lua", "应为 table"},
		{"bad_cam_key", R"lua(return { entities = { { type = "proc_box" } }, camera = { mode = "fps", oops = 1 } })lua", "oops"},
		{"bad_empty_entities", "return { entities = {} }", "entities"},
		{"bad_cam_half", R"lua(return { entities = { { type = "proc_box" } }, camera = { position = { 1, 2, 3 } } })lua", "position 与 target"},
		{"bad_cam_mode", R"lua(return { entities = { { type = "proc_box" } }, camera = { mode = "orbit" } })lua", "want fps|trackball"},
	};
	for (const auto& b : bad) {
		INFO("tag=" << b.tag);
		TempProfileRoot t(b.tag);
		t.writeScene("return { scene_profile = \"p\" }\n");
		t.writeProfile("p", std::string(b.body) + "\n");
		auto r = loadSceneConfig(t.scenePath());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(r.error().message.find(b.needle) != std::string::npos);
	}

	// lights 缺 type / type=0 / type=2：都点名「太阳是单数」那条裁决
	for (const char* body : {
		R"lua(return { entities = { { type = "proc_box" } }, lights = { { position = { 1, 2, 3 } } } })lua",
		R"lua(return { entities = { { type = "proc_box" } }, lights = { { type = 0, position = { 1, 2, 3 } } } })lua",
		R"lua(return { entities = { { type = "proc_box" } }, lights = { { type = 2, position = { 1, 2, 3 } } } })lua"}) {
		TempProfileRoot t("light_type");
		t.writeScene("return { scene_profile = \"p\" }\n");
		t.writeProfile("p", std::string(body) + "\n");
		auto r = loadSceneConfig(t.scenePath());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("太阳是单数") != std::string::npos);
		CHECK(r.error().message.find("type=1") != std::string::npos);
	}

	// P2-I I1：灯数不再有 8/16 编译期上限——8 / 32 盏点光均应解析成功（太阳 + 点光）。
	for (const int pointCount : {8, 32}) {
		TempProfileRoot t("many_lights");
		t.writeScene("return { scene_profile = \"p\" }\n");
		std::string body = "return { entities = { { type = \"proc_box\" } }, lights = {\n";
		for (int i = 0; i < pointCount; ++i)
			body += "  { type = 1, position = { 0, 0, 0 } },\n";
		body += "} }\n";
		t.writeProfile("p", body);
		auto r = loadSceneConfig(t.scenePath());
		REQUIRE(r.has_value());
		CHECK(r->lights.size() == static_cast<size_t>(pointCount + 1));
		for (int i = 1; i <= pointCount; ++i)
			CHECK(r->lights[static_cast<size_t>(i)].type == 1u);
	}
}

// ── ④ 冲突：全局 scene.lua 与场景档同时写同一键 → 点名两个来源 ──────────────────
TEST_CASE("scene_profile：全局与场景档同键冲突（entities/spin/lights 各点名两个文件）") {
	struct ConflictCase {
		const char* tag;
		const char* sceneBody;
		const char* profileBody;
		const char* key;
	};
	const ConflictCase cases[] = {
		{"cf_ent",
			R"lua(return { scene_profile = "p", entities = { { type = "proc_box" } } })lua",
			R"lua(return { entities = { { type = "model", file = "m.glb" } } })lua",
			"entities"},
		{"cf_spin",
			R"lua(return { scene_profile = "p", spin = true })lua",
			R"lua(return { entities = { { type = "proc_box" } }, spin = false })lua",
			"spin"},
		{"cf_lights",
			R"lua(return { scene_profile = "p", lights = { { type = 1, position = { 0, 0, 0 } } } })lua",
			R"lua(return { entities = { { type = "proc_box" } }, lights = { { type = 1, position = { 1, 2, 3 } } } })lua",
			"lights"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempProfileRoot t(c.tag);
		t.writeScene(c.sceneBody);
		t.writeProfile("p", c.profileBody);
		auto r = loadSceneConfig(t.scenePath());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(r.error().message.find(c.key) != std::string::npos);
		// 两个来源都要出现：scene.lua 的完整路径 + 场景档的完整路径
		CHECK(r.error().message.find(t.scenePath()) != std::string::npos);
		CHECK(r.error().message.find(t.profilePath("p")) != std::string::npos);
	}
}

// ── ⑤ 场景档文件不存在：错误点名完整路径（不静默跑默认场景）────────────────────
TEST_CASE("scene_profile：场景档不存在 → 错误点名完整路径") {
	TempProfileRoot t("missing_file");
	t.writeScene("return { scene_profile = \"nope\" }\n");
	auto r = loadSceneConfig(t.scenePath());
	REQUIRE_FALSE(r.has_value());
	CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(r.error().message.find("文件不存在") != std::string::npos);
	CHECK(r.error().message.find(t.profilePath("nope")) != std::string::npos);

	// 直接调 loadSceneProfile 同样点名路径
	auto direct = loadSceneProfile(t.profilePath("nope"));
	REQUIRE_FALSE(direct.has_value());
	CHECK(direct.error().message.find(t.profilePath("nope")) != std::string::npos);
}

// ── ⑥b 出厂两份场景档：解析干净 + 关键事实（防配置档漂了没人红）────────────────
TEST_CASE("scene_profile：出厂 configs/scenes/*.lua 解析干净且事实对得上") {
	// CWD = 仓库根（同 test_asset_profile 的「出厂草稿」用例，`just test` 的既有约定）。
	const auto ext = loadSceneProfile("configs/scenes/bistro_exterior.lua");
	REQUIRE(ext.has_value());
	REQUIRE(ext->entities.size() == 1);
	CHECK(ext->entities[0].type == "model");
	CHECK(ext->entities[0].file == "models/bistro_exterior.glb");
	CHECK(ext->pointLights.empty());
	REQUIRE(ext->spin.has_value());
	CHECK(*ext->spin == false);
	REQUIRE(ext->camera.has_value());
	REQUIRE(ext->camera->position.has_value());
	REQUIRE(ext->camera->target.has_value());

	// 画面基线一：外景近景机位（imgqa kBistroCams::wetground），与出厂档同实体、只换机位。
	const auto wt = loadSceneProfile("configs/scenes/bistro_exterior_wetground.lua");
	REQUIRE(wt.has_value());
	REQUIRE(wt->entities.size() == 1);
	CHECK(wt->entities[0].file == "models/bistro_exterior.glb");
	CHECK(wt->pointLights.empty());
	REQUIRE(wt->spin.has_value());
	CHECK(*wt->spin == false);
	REQUIRE(wt->camera.has_value());
	REQUIRE(wt->camera->position.has_value());
	REQUIRE(wt->camera->target.has_value());
	CHECK(wt->camera->position->x == -15.7946);
	CHECK(wt->camera->position->y == 5.4863);
	CHECK(wt->camera->position->z == 1.4969);
	CHECK(wt->camera->target->x == -3.0544);
	CHECK(wt->camera->target->y == -11.7198);
	CHECK(wt->camera->target->z == -20.2296);

	const auto in = loadSceneProfile("configs/scenes/bistro_interior.lua");
	REQUIRE(in.has_value());
	REQUIRE(in->entities.size() == 1);
	CHECK(in->entities[0].file == "models/bistro_interior_wine.glb");
	// 2026-12-27：合成点光全部移除——室内走场景真实自发光灯具（emissive 烘焙）+
	// 窗外天光；场景档不得再声明点光（`lights` 段缺省 = 不覆盖 sidecar 主光）。
	CHECK(in->pointLights.empty());
	// 2026-12-28：glb 逐材质标定 emissive_strength 后，本场景统一倍率 600→800 重标定
	// （global runtime 1500 不变，exterior 锚不受影响）。
	REQUIRE(in->emissiveFixtureLights.has_value());
	CHECK(*in->emissiveFixtureLights == true);
	REQUIRE(in->emissiveFixtureRange.has_value());
	CHECK(*in->emissiveFixtureRange == doctest::Approx(9.0f));
	REQUIRE(in->rtgiEmissiveScale.has_value());
	CHECK(*in->rtgiEmissiveScale == doctest::Approx(800.0f));
	REQUIRE(in->spin.has_value());
	CHECK(*in->spin == false);
	REQUIRE(in->camera.has_value());
	CHECK(in->camera->mode == std::optional<std::string>{"fps"});
}

TEST_CASE("scene_profile：emissive_fixture_lights / emissive_fixture_range / rtgi_emissive_scale 解析、合并与拒绝") {
	// 无默认魔数：未声明 emissive_fixture_range 时保持 nullopt。
	CHECK_FALSE(defaultSceneConfig().emissiveFixtureRange.has_value());
	TempProfileRoot t("emissive_profile");
	t.writeScene("return { scene_profile = \"p\" }\n");
	t.writeProfile("p", R"lua(return {
  entities = { { type = "model", file = "models/m.glb" } },
  emissive_fixture_lights = true,
  emissive_fixture_range = 24.5,
  rtgi_emissive_scale = 600.0,
})lua");
	auto cfg = loadSceneConfig(t.scenePath());
	REQUIRE(cfg.has_value());
	CHECK(cfg->emissiveFixtureLights == true);
	REQUIRE(cfg->emissiveFixtureRange.has_value());
	CHECK(*cfg->emissiveFixtureRange == doctest::Approx(24.5f));
	REQUIRE(cfg->rtgiEmissiveScale.has_value());
	CHECK(*cfg->rtgiEmissiveScale == doctest::Approx(600.0f));
	// 反向用例：emissive_fixture_lights = true 但漏写 emissive_fixture_range → 拒启动。
	{
		TempProfileRoot missing("emissive_missing_range");
		missing.writeScene("return { scene_profile = \"p\" }\n");
		missing.writeProfile("p", R"lua(return {
  entities = { { type = "model", file = "models/m.glb" } },
  emissive_fixture_lights = true,
})lua");
		const auto rejected = loadSceneConfig(missing.scenePath());
		REQUIRE_FALSE(rejected.has_value());
		CHECK(rejected.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(rejected.error().message.find("emissive_fixture_lights = true") != std::string::npos);
		CHECK(rejected.error().message.find("emissive_fixture_range") != std::string::npos);
		CHECK(rejected.error().message.find(missing.profilePath("p")) != std::string::npos);
	}
	// emissive_fixture_lights = false（或缺省）且未写 emissive_fixture_range → 允许，保持 nullopt。
	{
		TempProfileRoot off("emissive_off_no_range");
		off.writeScene("return { scene_profile = \"p\" }\n");
		off.writeProfile("p", R"lua(return {
  entities = { { type = "model", file = "models/m.glb" } },
  emissive_fixture_lights = false,
})lua");
		const auto allowed = loadSceneConfig(off.scenePath());
		REQUIRE(allowed.has_value());
		CHECK(allowed->emissiveFixtureLights == false);
		CHECK_FALSE(allowed->emissiveFixtureRange.has_value());
	}
	// 只写 emissive_fixture_range（灯关）也生效。
	{
		TempProfileRoot rt("emissive_range_only");
		rt.writeScene("return { scene_profile = \"p\" }\n");
		rt.writeProfile("p", R"lua(return {
  entities = { { type = "model", file = "models/m.glb" } },
  emissive_fixture_range = 32.0,
})lua");
		auto withRange = loadSceneConfig(rt.scenePath());
		REQUIRE(withRange.has_value());
		CHECK(withRange->emissiveFixtureLights == false);
		REQUIRE(withRange->emissiveFixtureRange.has_value());
		CHECK(*withRange->emissiveFixtureRange == doctest::Approx(32.0f));
	}
	for (const char* bad : {
		"return { entities = { { type = \"model\", file = \"models/m.glb\" } }, emissive_fixture_lights = 1 }",
		"return { entities = { { type = \"model\", file = \"models/m.glb\" } }, emissive_fixture_range = 0 }",
		"return { entities = { { type = \"model\", file = \"models/m.glb\" } }, emissive_fixture_range = -2 }",
		"return { entities = { { type = \"model\", file = \"models/m.glb\" } }, emissive_fixture_range = 0/0 }",
		"return { entities = { { type = \"model\", file = \"models/m.glb\" } }, emissive_fixture_range = 1.0/0.0 }",
		"return { entities = { { type = \"model\", file = \"models/m.glb\" } }, emissive_fixture_range = \"24\" }",
		"return { entities = { { type = \"model\", file = \"models/m.glb\" } }, rtgi_emissive_scale = -1 }",
		"return { entities = { { type = \"model\", file = \"models/m.glb\" } }, rtgi_emissive_scale = \"600\" }",
	}) {
		TempProfileRoot bt("emissive_bad");
		bt.writeScene("return { scene_profile = \"p\" }\n");
		bt.writeProfile("p", bad);
		CHECK_FALSE(loadSceneConfig(bt.scenePath()).has_value());
	}
}

// ── ⑥ 机位等价：写进 camera.lua 与写进场景档 → Camera 全字段逐位相同 ────────────
TEST_CASE("scene_profile：机位等价（camera.lua 与场景档同机位 → Camera 全字段逐位相同）") {
	TempProfileRoot t("pose_equiv");
	const std::string cameraWithPose =
		"return { mode = \"fps\", position = { 110, 75, 105 }, target = { 14, 12, 2 },\n"
		"         fovDegrees = 45 }\n";
	const std::string cameraNoPose = "return { fovDegrees = 45 }\n";
	const std::string poseProfile = R"lua(
return {
  entities = { { type = "proc_box" } },
  camera = { mode = "fps", position = { 110, 75, 105 }, target = { 14, 12, 2 } },
}
)lua";

	// A：机位写进 camera.lua（走原有的 readCameraPlacement）
	{
		(void)Knodax::file_io::writeText(t.rootPath() / "camera_with_pose.lua",
			std::string("--!role config engine\n") + cameraWithPose);
	}
	{
		(void)Knodax::file_io::writeText(t.rootPath() / "camera_no_pose.lua",
			std::string("--!role config engine\n") + cameraNoPose);
	}
	t.writeProfile("pose", poseProfile);

	const std::string pathA = (t.rootPath() / "camera_with_pose.lua").string();
	const std::string pathB = (t.rootPath() / "camera_no_pose.lua").string();
	const auto a = loadCameraConfig(pathA);
	const auto b = loadCameraConfig(pathB);
	const auto profile = loadSceneProfile(t.profilePath("pose"));
	REQUIRE(a.has_value());
	REQUIRE(b.has_value());
	REQUIRE(profile.has_value());
	CHECK(a->poseOverridden);       // 阳性对照：camera.lua 确实有机位
	CHECK_FALSE(b->poseOverridden); // 反向对照：这份没有

	Camera fromProfile = b->camera;
	applyPoseFromProfile(fromProfile, profile->camera);
	// 🔴 yaw/pitch/up 是 position→target 反推出来的；只赋值 position/target 会让这几枚
	// 停在 camera.lua 的旧机位。逐位比较把它们全部钉住。
	expectCameraBitwise(fromProfile, a->camera);

	// 正向锚点：yaw/pitch 必须与「看向 target」的闭式一致（防止两条路径一起算错还逐位相同）
	const bool hasDerivedAim = a->camera.yaw != 0.0f || a->camera.pitch != 0.0f;
	CHECK(hasDerivedAim);
	CHECK(a->camera.up != glm::vec3(0.0f, 1.0f, 0.0f));
}

TEST_CASE("scene_profile：loadSceneConfigProfile 按名字覆盖 scene.lua 的选择键（空串 = 原语义）") {
	TempProfileRoot t("explicit_profile");
	t.writeScene("return { scene_profile = \"p\" }\n");
	t.writeProfile("p", R"lua(
return { entities = { { type = "proc_box" } } }
)lua");
	t.writeProfile("q", R"lua(
return { entities = { { type = "proc_sphere" }, { type = "proc_box" } } }
)lua");
	// 空串 = 与 loadSceneConfig 逐位同语义（走 scene.lua 的 p）。
	const auto viaFile = loadSceneConfigProfile(t.scenePath(), "");
	REQUIRE(viaFile.has_value());
	CHECK(viaFile->sceneProfileName == "p");
	REQUIRE(viaFile->entities.size() == 1);
	CHECK(viaFile->entities[0].type == "proc_box");
	// 显式 q：覆盖文件里的 p，entities 来自 q。
	const auto viaOverride = loadSceneConfigProfile(t.scenePath(), "q");
	REQUIRE(viaOverride.has_value());
	CHECK(viaOverride->sceneProfileName == "q");
	REQUIRE(viaOverride->entities.size() == 2);
	CHECK(viaOverride->entities[0].type == "proc_sphere");
	// 既有入口一字不动：仍读 p。
	const auto viaLegacy = loadSceneConfig(t.scenePath());
	REQUIRE(viaLegacy.has_value());
	CHECK(viaLegacy->sceneProfileName == "p");
	// 目标档不存在 = 响亮失败并点名完整路径（不静默回落默认场景）。
	const auto missing = loadSceneConfigProfile(t.scenePath(), "nope");
	REQUIRE_FALSE(missing.has_value());
	CHECK(missing.error().message.find("nope.lua") != std::string::npos);
	// scene.lua 没有选择键时，显式请求也能装档。
	t.writeScene("return {}\n");
	const auto noKey = loadSceneConfigProfile(t.scenePath(), "q");
	REQUIRE(noKey.has_value());
	CHECK(noKey->sceneProfileName == "q");
	CHECK(noKey->entities.size() == 2);
}

}  // namespace Knodax
