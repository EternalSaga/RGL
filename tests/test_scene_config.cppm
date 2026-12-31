module;
#include <doctest/doctest.h>
#include <algorithm>   // std::ranges::count（回显全量条目计数；先例 test_evssm_math.cppm）
#include <cstring>     // std::memcmp（sh_band_gain 的逐位判据：float 的 == 会把 ±0 读成相等）
#include <iterator>    // std::istreambuf_iterator（LogTailer 读日志增量；modules 下不靠传递 include——kdx-test-discipline §modules 环境坑同款）

// 五份配置 loader 的解析契约（批 12.1 · B1；批 N6a 加 shadow_config）——被测对象 =
// scene_config / camera_config / runtime_config / diagnostics / shadow_config
// （kdxcore/kdxbase 成员，Lua 沙箱 + 缺省回落）。
//
// ## 判据来源纪律
//
// 每条"回落/夹取"断言都先读了实现单元源码再写（scene_config_impl /
// camera_config_impl / runtime_config_impl / diagnostics_impl），与直觉不符处在
// 注释里显式标"**实际行为**"。反向用例（合法输入必须解析出非默认值）与正向回落
// 成对出现——否则"loader 什么都不解析"也能全绿。
//
// ## 临时文件策略
//
// loader 只吃文件路径（dofile），测试用 temp_directory_path 落最小 lua、RAII 删除。
// 不依赖 CWD（kdx 主程序要求 CWD=build/kdx/，测试不继承该约束）。
export module test_scene_config;
import kdxglm;

import kdxstd;
import file_io;
import test_support;
import scene_config;
import camera_config;
import camera;  // 本文件直接调 cameraForward/cameraView（camera_config 是 import 非 export import）
import runtime_config;
import scene_context;  // 骨骼动画 B1b：SceneAnimation 默认值（门默认关）
import diagnostics;
import shadow_config;
import vkerror;
import kdxlogger;  // LogTailer 逼出 logger 构造（warn 阳性锚点的观测通道，见类注释）
import procedural_preset_data;  // procPresets()（白名单拼写绊线的另一侧：刀 4b-0 起权威拼写在**数据档**，见那条用例）
import physics_types;           // entities[].physics 的枚举值（PhysicsMotion / PhysicsShapeKind）
import gltf_material;           // P2b：isTransparentMaterial（透明段判据本体）
import render_mode;             // RenderMode（数值渲染模式通道）

namespace Knodax {
namespace {

using testing::expectNear;

/** 临时 lua 配置（构造写盘、析构删除）。tag 全局唯一 = 文件名互不踩踏。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_cfg_" + std::string(tag) + ".lua")) {
		std::string text{body};
		if (!text.starts_with("--!"))
			text = "--!role config engine\n" + text;
		(void)Knodax::file_io::writeText(path_, text);
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	/** 传给 loader 的路径字符串（生命周期随本对象）。 */
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** 断言 vec3 三分量近似（配置解析常用）。 */
void expectVec(const glm::vec3& got, const glm::vec3& want, double absTol = 1e-5) {
	for (int k = 0; k < 3; ++k)
		expectNear(got[k], want[k], 0.0, absTol);
}

/**
 * dvec3 侧重载 = **绝对层**字段（Camera::position/target、SceneEntityDesc::position、
 * Light::position）的断言入口。没有它，dvec3 实参会经 glm 的隐式转换收窄成 vec3 再比，
 * 「读侧偷偷先落了一次 float」这类缺陷就落在容差里看不见了。
 */
void expectVec(const glm::dvec3& got, const glm::vec3& want, double absTol = 1e-5) {
	for (int k = 0; k < 3; ++k)
		expectNear(got[k], want[k], 0.0, absTol);
}

/**
 * 日志增量锚点（债-11 阳性锚点的观测通道）：KDXLogger 是进程单例劫持不了
 *（tests/test_mdi_shadow_emit 同结论），但它的 file sink **逐条 flush**
 *（flush_on(warn)）且路径 = configs/log_level.json 的 log_file——本文件的 loader
 * 未知键 lint 早已依赖「CWD = 仓库根能读到 configs/log_level.json」这一事实
 *（`just test` 保证；diagnostics 侧既有用例同款），这里只是把同一事实用到**读**上。
 * 构造时先逼出 logger 构造（含 file sink 的 truncate，**必须早于记大小**），
 * delta() = 自构造起新增的日志文本。
 * ⚠ 读不到日志文件 = REQUIRE 响亮失败，不静默空增量（空增量会被正向断言读成红、
 *   却被「不该喊」的负向断言读成绿——所以锚点自身不许假绿）。
 */
class LogTailer {
  public:
	LogTailer() {
		KDXLogger::getInstance();  // 逼出构造（含 truncate），顺序必须早于 file_size
		std::error_code ec;
		offset_ = std::filesystem::file_size(path(), ec);
		if (ec)
			offset_ = 0;  // 文件不存在 = 从头读（下一条 REQUIRE 会点名"为什么没有"）
	}
	LogTailer(const LogTailer&) = delete;
	LogTailer& operator=(const LogTailer&) = delete;
	/** 自构造以来新增的日志文本。 */
	std::string delta() const {
		auto dataOpt = Knodax::file_io::readText(path());
		REQUIRE(dataOpt.has_value());
		const std::string& data = *dataOpt;  // 读不到 = 判据不存在，FAIL 不 SKIP
		if (data.size() < offset_)
			return {};  // 文件被再次截断（进程内二次构造 logger）——按空增量处理，正向断言会红
		return data.substr(static_cast<size_t>(offset_));
	}

  private:
	/** log_file 路径（configs/log_level.json 的字符串扫描，stdlib-only；键缺失 = 响亮红）。 */
	static const std::filesystem::path& path() {
		static const std::filesystem::path cached = [] {
			auto textOpt = Knodax::file_io::readText("configs/log_level.json");
			REQUIRE(textOpt.has_value());
			const std::string& text = *textOpt;  // 与 loader lint 同一条 CWD 依赖
			const auto keyPos = text.find("\"log_file\"");
			REQUIRE(keyPos != std::string::npos);
			const auto open = text.find('"', keyPos + 10);
			REQUIRE(open != std::string::npos);
			const auto close = text.find('"', open + 1);
			REQUIRE(close != std::string::npos);
			return std::filesystem::path(text.substr(open + 1, close - open - 1));
		}();
		return cached;
	}

	std::uint64_t offset_ = 0;
};

/** 断言 delta 里出现「<前缀>: 未知键 '<key>'」warn 行（与三份 loader 的文案逐字同拼写）。 */
bool hasUnknownKeyWarn(const std::string& delta, std::string_view prefix, std::string_view key) {
	return delta.find(std::string(prefix) + ": 未知键 '" + std::string(key) + "'") != std::string::npos;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// scene_config
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("scene_config：缺文件回落默认（warn 不报错）——默认 = 3 管线 + 空 deferred 风格表 + 1 透明风格 + **空 pattern 表** + 空 entities") {
	// 缺文件路径：temp 目录下不存在的名
	std::string missing = (std::filesystem::temp_directory_path() / "kdx_cfg_no_such_scene.lua").string();
	auto r = loadSceneConfig(missing);
	REQUIRE(r.has_value());
	// 默认画像（defaultSceneConfig，scene_config_impl.cppm）。内建 cube 规格随 cube 子系统删除，
	// 现为 deferred_geometry（一份覆盖所有类别）+ 两条透明规格 = 3 条。
	// **实际行为**：缺文件路径**不经 parseEntities**，entities 保持**空**——
	// 与"存在但空的 lua"不同（下一条），这个不对称是既有语义，钉住防"顺手统一"。
	CHECK(r->pipelines.size() == 3);
	// 渲染模式只走数值 RenderMode：material_styles 名称 pattern 兜底已删除。
	CHECK(r->deferredModeMap.empty());
	// 透明族刀 C：veg/lamp 并入 base（运行时 class），只剩 UnlitEmissive 一格。
	CHECK(r->transparentModeMap.size() == 1);
	CHECK(r->transparentModeMap.at(RenderMode::UnlitEmissive) == "transparent_unlit");
	// material_styles 已不在键表（旧配置写了只会触发未知键 warn，不参与渲染）。
	const auto keys = sceneConfigKnownKeys();
	CHECK(std::ranges::none_of(keys, [](const std::string& k) {
		return k.rfind("material_styles", 0) == 0;
	}));
	CHECK(r->entities.empty());
	CHECK(r->spin == true);
	CHECK(r->modelPath.empty());
	expectNear(r->exposure, 1.0, 0.0, 1e-6);
	expectNear(r->aoStrength, 0.0, 0.0, 1e-6);
	CHECK(r->environment.enabled == false);
}

TEST_CASE("scene_config：空表 return {} → 各字段 = 默认值，entities 空、lights 回落 [light]") {
	TempLua f("sc_empty", "return {}\n");
	auto r = loadSceneConfig(f.pathStr());
	REQUIRE(r.has_value());
	// 顶层标量回落
	CHECK(r->spin == true);
	expectNear(r->exposure, 1.0, 0.0, 1e-6);
	expectNear(r->aoStrength, 0.0, 0.0, 1e-6);
	// 管线/两族风格表 = 默认集（parsePipelines / parseStyleMap 缺段不覆盖）
	CHECK(r->pipelines.size() == 3);
	CHECK(r->deferredModeMap.empty());  // 刀 B：deferred 无默认模式维度
	CHECK(r->transparentModeMap.at(RenderMode::UnlitEmissive) == "transparent_unlit");
	// 内建 cube 删除后，缺省合成源只剩旧 model 字段；空表 = entities 空（缺文件那条同形态）。
	CHECK(r->entities.empty());
	// **实际行为**（parseLights 回落，:208-210）：lights 缺段/空段 → 合成 [light]
	REQUIRE(r->lights.size() == 1);
	expectVec(r->lights[0].direction, r->light.direction);
	expectNear(r->lights[0].intensity, 3.0, 0.0, 1e-6);
}

TEST_CASE("scene_config：显式 exposure = 2.5 被解析（回落断言的正向对照，批 12.3d · B1）") {
	// 实文（scene_config_impl.cppm:336）：readFloat(root, "exposure", cfg.exposure)——
	// Phase 8 收尾的 tonemap 曝光，可选字段，1.0 = 直通。前面两条只钉过"缺省回落 1.0"
	// （:92/:104），本条钉"显式值真的被写进来"：解析 key 名若漂移，cfg.exposure 保持
	// 默认 1.0，本断言红（变异红线：key "exposure" 改成别的 → 红）。
	TempLua f("sc_exposure", "return { exposure = 2.5 }\n");
	auto r = loadSceneConfig(f.pathStr());
	REQUIRE(r.has_value());
	expectNear(r->exposure, 2.5, 0.0, 1e-6);  // 2.5 float 精确可表示，只给绝对阈
	// 阳性对照的反方向：exposure 命中后 loader 并未提前返回——同表其它字段仍走各自契约
	// （缺段的回落合成照常：aoStrength 默认 0、spin 默认 true、entities 为空）。
	expectNear(r->aoStrength, 0.0, 0.0, 1e-6);
	CHECK(r->spin == true);
	CHECK(r->entities.empty());
}

TEST_CASE("scene_config：taa 段解析（批 12.6；缺段回落调参默认 + 显式键逐项命中）") {
	// 缺段 = 全默认（调参画像）。批 14.6：`enabled` 已删（抗锯齿选路搬进 runtime.lua 的
	// `aa` 三态键，见本文件 runtime_config 段）——本用例从此只管**调参**。
	// 变异红线：taaFeedback 默认被翻成 0.12 → 首条断言红；默认值 = 交付画像的一部分，
	// 漂移不会被任何判据抓到（判据都在显式写键的 profile 上跑），只有这条覆盖「不写键」。
	{
		TempLua f("sc_taa_absent", "return {}\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->taaFeedback, 0.01, 0.0, 1e-6);  // 本帧权重（≈100 帧等效累积窗）
		expectNear(r->taaJitterScale, 1.0, 0.0, 1e-6);
		CHECK(r->taaMotionCompensation == true);
		// 批 13.1f：base_space 默认**开**（游动 0.643 → 0.060px 实测后拍板）。变异红线：
		// 默认被翻成 false → 本条红。
		CHECK(r->taaBaseSpace == true);
	}
	// 显式命中（snake_case 键名 = 契约）。变异红线：任一 key 打错（如 jitterScale）→
	// 对应字段保持默认 → 本条红——与上面 exposure 正向对照同一手法。
	// ⚠ base_space 这里**显式写 false**：默认是 true，只写「显式 true 命中」测不出
	//   「键名拼错时静默回落默认」——键名打错与不写键在只测 true 的写法下**不可区分**。
	{
		TempLua f("sc_taa_on",
			"return { taa = { feedback = 0.3, jitter_scale = 0.5, "
			"motion_compensation = false, base_space = false } }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->taaFeedback, 0.3, 1e-4, 0.0);
		expectNear(r->taaJitterScale, 0.5, 0.0, 1e-6);
		CHECK(r->taaMotionCompensation == false);
		CHECK(r->taaBaseSpace == false);  // 与默认相反方向的命中（见上）
	}
	// 反方向命中：默认 true 时「显式 true」是恒真的，所以这条的价值不在断言本身，而在
	// 它与上一条**合起来**把 {默认, 显式真, 显式假} 三个取值钉死——任一处写反必有一条红。
	{
		TempLua f("sc_taa_bs_on", "return { taa = { base_space = true } }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->taaBaseSpace == true);
	}
}

TEST_CASE("scene_config：帧驱动 spin 键（spin_frame_angle / spin_axis；默认 = 门关 = 逐位今天）") {
	// 默认画像（门关）：spin_frame_angle = 0 且 spin_axis = (0.5,1,0) = SceneSpin.axis 现值。
	// 变异红线：默认被翻成非 0 → 本条红（默认漂移 = 门默认开 = 基线不再是基线——
	// 与 taaBaseSpace 的「不写键」覆盖逻辑同族，只有这条断言覆盖缺省路径）。
	{
		TempLua f("sc_spinframe_absent", "return {}\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->spinFrameAngle, 0.0, 0.0, 1e-9);
		expectVec(r->spinAxis, glm::vec3(0.5f, 1.0f, 0.0f));
	}
	// 显式命中（snake_case 键名 = 契约；轴写 up = imgqa temporal-motion 的激励形态，
	// 与默认 (0.5,1,0) 方向相反 ⟹ 键名打错与不写键**可区分**，同 base_space 的手法）。
	// 变异红线：readFloat/readVec3 任一键名打错 → 字段保持默认 → 本条红。
	{
		TempLua f("sc_spinframe_on",
			"return { spin_frame_angle = 0.00349066, spin_axis = { 0, 1, 0 } }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->spinFrameAngle, 0.00349066, 1e-6, 0.0);
		expectVec(r->spinAxis, glm::vec3(0.0f, 1.0f, 0.0f));
	}
}

TEST_CASE("scene_config：taa.reprojection / taa.diag_reject（默认 = 逐位今天；显式命中）") {
	// 默认画像：reprojection = true（消融门默认不生效）、diag_reject = false（诊断门默认关）。
	// 变异红线：默认被翻 ⟹ 本条红（门默认开 = 基线不再是基线 = 交付图被诊断码污染）。
	{
		TempLua f("sc_taa_repro_absent", "return {}\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->taaReprojection == true);
		CHECK(r->taaDiagReject == false);
	}
	// 显式命中（snake_case 键名 = 契约；两键都写**非默认方向** ⟹ 键名打错与不写键可区分）。
	// 变异红线：readBool 任一键名打错 → 字段保持默认 → 本条红。
	{
		TempLua f("sc_taa_repro_on",
			"return { taa = { reprojection = false, diag_reject = true } }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->taaReprojection == false);
		CHECK(r->taaDiagReject == true);
	}
	// 反向（显式写默认值也必须命中 true/false 本身，不是「缺省回落」蒙对）
	{
		TempLua f("sc_taa_repro_off",
			"return { taa = { reprojection = true, diag_reject = false } }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->taaReprojection == true);
		CHECK(r->taaDiagReject == false);
	}
}

TEST_CASE("scene_config：taa.clip_mode / taa.clip_soft（批 13.11 消融门；默认 = 逐位今天）") {
	// 默认画像：clip_mode = 0（现行硬裁剪 = 交付行为）、clip_soft = 1.0（λ 只在 mode=4 被读，
	// 默认值本身不参与像素）。变异红线：默认被翻成非 0 ⟹ 本条红 = 门默认开 = 基线不再是基线。
	{
		TempLua f("sc_taa_clip_absent", "return {}\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->taaClipMode == 0.0f);
		expectNear(r->taaClipSoft, 1.0f, 0.0, 1e-6);
	}
	// 显式命中（两键都写**非默认方向** ⟹ 键名打错与不写键可区分）。
	// 变异红线：readFloat 的键名打错（clip_mode ↔ clip_soft 打串是本仓加相邻键时的真实风险）
	// ⟹ 字段保持默认 ⟹ 本条红。
	{
		TempLua f("sc_taa_clip_on", "return { taa = { clip_mode = 4, clip_soft = 0.1 } }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->taaClipMode == 4.0f);
		expectNear(r->taaClipSoft, 0.1f, 1e-6, 0.0f);
	}
	// **两键互不越界**（反向用例的正题）：只写一个键，另一个必须**纹丝不动**停在默认。
	// 变异红线：把第二行 readFloat 的目标字段写成第一个（cfg.taaClipMode）→ 只写 clip_soft
	// 那条会把它灌进 clip_mode → 本条红。
	{
		TempLua f("sc_taa_clip_only_mode", "return { taa = { clip_mode = 2 } }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->taaClipMode == 2.0f);
		expectNear(r->taaClipSoft, 1.0f, 0.0, 1e-6);
	}
	{
		TempLua f("sc_taa_clip_only_soft", "return { taa = { clip_soft = 0.25 } }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->taaClipMode == 0.0f);
		expectNear(r->taaClipSoft, 0.25f, 1e-6, 0.0f);
	}
}

TEST_CASE("camera_config：frame_yaw 帧驱动 yaw 门（默认 0 = 门关；显式命中且不碰初始朝向反推）") {
	// 默认 = 0（门关 = 逐位今天）。变异红线：默认被翻成非 0 = 门默认开 = 交付相机自己转。
	{
		TempLua f("cc_frameyaw_absent", "return {}\n");
		auto r = loadCameraConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->camera.frameYaw, 0.0, 0.0, 1e-9);
	}
	// 显式命中 + **不干扰** position/target 反推（frame_yaw 只填自己的字段；yaw 仍由机位
	// 反推，门推进发生在 cameraSystem，不在 loader）。反向对照：yaw 若被 frame_yaw 覆写，
	// 本条的 yaw 断言红。
	{
		TempLua f("cc_frameyaw_on",
			"return { mode = \"fps\", position = { 0, 0, 5 }, target = { 0, 0, 0 }, "
			"frame_yaw = 0.00349066 }\n");
		auto r = loadCameraConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->camera.frameYaw, 0.00349066, 1e-6, 0.0);
		// fps + position/target 反推：看向 −z ⟹ yaw = atan2(0, 5) = 0、pitch = 0
		expectNear(r->camera.yaw, 0.0, 1e-6, 0.0);
		expectNear(r->camera.pitch, 0.0, 1e-6, 0.0);
	}
}

TEST_CASE("camera_config：frame_dolly 帧驱动推拉门（默认 0 = 门关；显式命中且不碰初始朝向反推）") {
	// 默认 = 0（门关 = 交付截图逐位不变）。变异红线：默认被翻成非 0 = 门默认开 = 交付相机自己
	// 往前走；`frame_dolly` 从 kCameraKeys 或 trace.read 任一侧删掉 → 债-11 覆盖率护栏红。
	{
		TempLua f("cc_framedolly_absent", "return {}\n");
		auto r = loadCameraConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->camera.frameDolly, 0.0, 0.0, 1e-9);
	}
	// 显式命中 + **不干扰** position/target 反推（推拉门只填自己的字段：朝向仍由机位反推，
	// 门推进发生在 cameraSystem，不在 loader）。反向对照：yaw/pitch 若被 frame_dolly 覆写，
	// 本条的 yaw 断言红。
	{
		TempLua f("cc_framedolly_on",
			"return { mode = \"fps\", position = { 0, 0, 5 }, target = { 0, 0, 0 }, "
			"frame_dolly = 0.002 }\n");
		auto r = loadCameraConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->camera.frameDolly, 0.002, 1e-6, 0.0);  // 容差 = float32 档位（asFloat 收窄）
		expectNear(r->camera.frameYaw, 0.0, 0.0, 1e-9);  // 两枚门互相独立（开一枚不带动另一枚）
		// fps + position/target 反推：看向 −z ⟹ yaw = atan2(0, 5) = 0、pitch = 0
		expectNear(r->camera.yaw, 0.0, 1e-6, 0.0);
		expectNear(r->camera.pitch, 0.0, 1e-6, 0.0);
	}
	// 负值合法（沿视线拉远），且**与 frame_yaw 同时给**也各自落到自己的字段。
	{
		TempLua f("cc_framedolly_neg_both",
			"return { frame_yaw = 0.00349066, frame_dolly = -0.002 }\n");
		auto r = loadCameraConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->camera.frameDolly, -0.002, 1e-6, 0.0);  // 同上：float32 档位的容差
		expectNear(r->camera.frameYaw, 0.00349066, 1e-6, 0.0);
	}
	// 往返推拉门（frame_dolly_amplitude + frame_dolly_period）：缺省 0 = 关；显式读取；
	// 互斥/周期非法 = ConfigLoadFailed（不静默回落）。
	{
		TempLua f("cc_dollyosc_absent", "return {}\n");
		auto r = loadCameraConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->camera.frameDollyAmplitude, 0.0, 0.0, 1e-9);
		expectNear(r->camera.frameDollyPeriod, 0.0, 0.0, 1e-9);
	}
	{
		TempLua f("cc_dollyosc_on",
			"return { mode = \"fps\", position = { 0, 0, 5 }, target = { 0, 0, 0 }, "
			"frame_dolly_amplitude = 0.35, frame_dolly_period = 16 }\n");
		auto r = loadCameraConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->camera.frameDollyAmplitude, 0.35, 1e-6, 0.0);
		expectNear(r->camera.frameDollyPeriod, 16.0, 0.0, 0.0);
	}
	{
		TempLua f("cc_dollyosc_conflict",
			"return { frame_dolly = 0.01, frame_dolly_amplitude = 0.35, "
			"frame_dolly_period = 16 }\n");
		CHECK(!loadCameraConfig(f.pathStr()).has_value());
		TempLua g("cc_dollyosc_badperiod",
			"return { frame_dolly_amplitude = 0.35, frame_dolly_period = 1 }\n");
		CHECK(!loadCameraConfig(g.pathStr()).has_value());
	}
}

TEST_CASE("scene_config：entities 列表解析（type/file/position/rotation/scale，rotation 度原样透传）") {
	TempLua f("sc_entities", R"lua(
return {
  entities = {
    { type = "proc_box" },
    { type = "model", file = "x.glb", position = { 1, 2, 3 },
      rotation = { 10, 20, 30 }, scale = 2, visibility_group = "layer_upper" },
  },
}
)lua");
	auto r = loadSceneConfig(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->entities.size() == 2);
	// proc_box 是内存合成路径：不带 file 不得报错（parseEntityItem 只对 type=="model" 查 file）
	CHECK(r->entities[0].type == "proc_box");
	CHECK(r->entities[0].file.empty());
	expectNear(r->entities[0].scale, 1.0, 0.0, 0.0);  // scale 缺省 = 1
	CHECK(r->entities[1].type == "model");
	CHECK(r->entities[1].file == "x.glb");
	expectVec(r->entities[1].position, glm::vec3{1.0f, 2.0f, 3.0f});
	// **rotation 是度**：loader 契约 = 原样透传（不转弧度）。若哪天 loader 里"顺手"
	// 转了弧度，这里 10 vs 0.1745 立刻红。应用序 X→Y→Z 的组装在 main_scene.cppm:265-267
	// （非 kdxcore，装配层职责），loader 层可测的就是"度不被动"。
	expectNear(r->entities[1].rotation.x, 10.0, 0.0, 1e-5);
	expectNear(r->entities[1].rotation.y, 20.0, 0.0, 1e-5);
	expectNear(r->entities[1].rotation.z, 30.0, 0.0, 1e-5);
	expectNear(r->entities[1].scale, 2.0, 0.0, 1e-6);
	CHECK(r->entities[0].visibilityGroup.empty());
	CHECK(r->entities[1].visibilityGroup == "layer_upper");
	// 反向锚点：entities 在场时**权威**——缺段合成不得凭旧 model 字段追加实体
	CHECK(r->entities.size() == 2);
}

TEST_CASE("scene_config：entities 错误路径三连（未知 type 报错 / model 缺 file 报错 / scale≤0 报错）") {
	// 实际行为（读 parseEntityItem 源码，scene_config_impl.cppm:96-116）：
	// **未知 type = 报错退出**（不是回落默认）；model 缺 file = 报错；scale≤0 = 报错。
	{
		TempLua f("sc_badtype", R"lua(return { entities = { { type = "sphere" } } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		INFO(r.error().describe());
		CHECK(r.error().message.find("unknown type") != std::string::npos);
	}
	{
		TempLua f("sc_nofile", R"lua(return { entities = { { type = "model" } } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("missing 'file'") != std::string::npos);
	}
	{
		TempLua f("sc_scales0", R"lua(return { entities = { { type = "proc_box", scale = 0 } } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("scale") != std::string::npos);
	}
	// 反向对照：type 缺省按 "model" 处理（SceneEntityDesc.type 默认值）→ 无 file 报错
	{
		TempLua f("sc_notype", R"lua(return { entities = { { position = { 0, 0, 0 } } } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("missing 'file'") != std::string::npos);
	}
	// 阳性对照：同样三条改成合法值即通过（错误分支不是恒真分支）
	TempLua ok("sc_err_ok", R"lua(return { entities = { { type = "proc_box" } } })lua");
	CHECK(loadSceneConfig(ok.pathStr()).has_value());
}

TEST_CASE("scene_config：entities[].physics 解析（默认值 / static / 显式形状 + 严格错误七连）") {
	TempLua ok("sc_physics_ok", R"lua(
return { entities = {
  { type = "proc_ground", position = { 0, -12, 0 }, scale = 24, physics = { motion = "static" } },
  { type = "proc_box", position = { 0, 0.5, 0 }, scale = 1.0,
    physics = { mass = 2.5, friction = 0.8, restitution = 0.1 } },
  { type = "proc_sphere", physics = { shape = "sphere", radius = 0.75 } },
} }
)lua");
	auto r = loadSceneConfig(ok.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->entities.size() == 3);
	// 地面：static + auto 形状（shape 不填 = 按 proc_ground 预设推断）
	REQUIRE(r->entities[0].physics.has_value());
	CHECK(r->entities[0].physics->motion == PhysicsMotion::staticBody);
	CHECK_FALSE(r->entities[0].physics->shape.has_value());
	expectNear(r->entities[0].physics->mass, 1.0, 0.0, 1e-6);
	// 盒：dynamic + auto；三个数值字段原样透传
	REQUIRE(r->entities[1].physics.has_value());
	CHECK(r->entities[1].physics->motion == PhysicsMotion::dynamicBody);
	CHECK_FALSE(r->entities[1].physics->shape.has_value());
	expectNear(r->entities[1].physics->mass, 2.5, 0.0, 1e-6);
	expectNear(r->entities[1].physics->friction, 0.8, 0.0, 1e-6);
	expectNear(r->entities[1].physics->restitution, 0.1, 0.0, 1e-6);
	// 显式球：shape 有值 + radius 原样透传
	REQUIRE(r->entities[2].physics.has_value());
	REQUIRE(r->entities[2].physics->shape.has_value());
	CHECK(*r->entities[2].physics->shape == PhysicsShapeKind::sphere);
	expectNear(r->entities[2].physics->radius, 0.75, 0.0, 1e-6);

	// 反向：没有 physics 段 = nullopt（旧配置逐位不变的门）
	TempLua legacy("sc_physics_none", R"lua(return { entities = { { type = "proc_box" } } })lua");
	auto legacyResult = loadSceneConfig(legacy.pathStr());
	REQUIRE(legacyResult.has_value());
	REQUIRE(legacyResult->entities.size() == 1);
	CHECK_FALSE(legacyResult->entities[0].physics.has_value());

	// 七条错误路径：每条的 needle 都点名**具体子键**（归因成本 = 配置作者看一行日志）
	struct BadCase {
		const char* tag;
		const char* body;
		const char* needle;
	};
	const BadCase bad[] = {
		{"sc_ph_motion", R"lua(return { entities = { { type = "proc_box", physics = { motion = "floating" } } } })lua", "physics.motion"},
		{"sc_ph_shape", R"lua(return { entities = { { type = "proc_box", physics = { shape = "capsule" } } } })lua", "physics.shape"},
		{"sc_ph_auto_model", R"lua(return { entities = { { type = "model", file = "x.glb", physics = {} } } })lua", "must be box|sphere"},
		{"sc_ph_both", R"lua(return { entities = { { type = "proc_box", physics = { half_extents = {0.5,0.5,0.5}, radius = 0.5 } } } })lua", "both half_extents and radius"},
		{"sc_ph_mass", R"lua(return { entities = { { type = "proc_box", physics = { mass = 0 } } } })lua", "physics.mass"},
		{"sc_ph_half", R"lua(return { entities = { { type = "proc_box", physics = { half_extents = {0.5,0,0.5} } } } })lua", "half_extents"},
		{"sc_ph_key", R"lua(return { entities = { { type = "proc_box", physics = { halfExtent = 0.5 } } } })lua", "unknown key"},
	};
	for (const auto& b : bad) {
		INFO(b.tag);
		TempLua f(b.tag, b.body);
		auto badResult = loadSceneConfig(f.pathStr());
		REQUIRE_FALSE(badResult.has_value());
		CHECK(badResult.error().message.find(b.needle) != std::string::npos);
	}
}

TEST_CASE("scene_config：physics.script 解析（顶层脚本路径 / 缺省空）") {
	TempLua f("sc_physics_script", R"lua(
return { physics = { script = "data/scripts/physics_demo.lua" } }
)lua");
	auto r = loadSceneConfig(f.pathStr());
	REQUIRE(r.has_value());
	CHECK(r->physicsScript == "data/scripts/physics_demo.lua");

	// 反向：没有 physics 段 = 空路径（不跑脚本；旧场景逐位不变）
	TempLua none("sc_physics_script_none", "return {}\n");
	auto n = loadSceneConfig(none.pathStr());
	REQUIRE(n.has_value());
	CHECK(n->physicsScript.empty());
}

TEST_CASE("scene_config：play 块解析（脚本路径 + 两枚资产身份；块不在 = 试玩层不接）") {
	// 正例照 qa/configs/village_play/scene.lua 的真实写法（那份配置是本用例的对照物）。
	TempLua f("sc_play_block", R"lua(
return { play = { script = "data/scripts/play_demo.lua", hero_asset = 10, chest_asset = 11 } }
)lua");
	auto r = loadSceneConfig(f.pathStr());
	REQUIRE(r.has_value());
	CHECK(r->playScript == "data/scripts/play_demo.lua");
	CHECK(r->playHeroAsset == 10u);
	CHECK(r->playChestAsset == 11u);

	// 门关半边：没有 play 块 ⟹ 三字段保持默认（playScript 空 = main:play 一行都不接，
	// qa/configs/village 与 mesh_cell 那四枚旧锚逐字节不变的构造前提就是这个默认）。
	TempLua none("sc_play_block_none", "return {}\n");
	auto n = loadSceneConfig(none.pathStr());
	REQUIRE(n.has_value());
	CHECK(n->playScript.empty());
	CHECK(n->playHeroAsset == 0u);
	CHECK(n->playChestAsset == 0u);

	// 只给 script 不给 asset = asset 保持默认 0（**不**报错：0 是"未指定"，
	// 认不出池由装配期"池里没有 asset 0 的可摆放条目"点名，不在解析器里重复一遍规则）。
	TempLua only("sc_play_script_only", R"lua(
return { play = { script = "data/x.lua" } }
)lua");
	auto o = loadSceneConfig(only.pathStr());
	REQUIRE(o.has_value());
	CHECK(o->playScript == "data/x.lua");
	CHECK(o->playHeroAsset == 0u);

	// 未知子键的实测口径 = **warn + 忽略**（不是整次拒）。两处规则不同，别混：
	//   · 顶层/点分名未知键 → `lintUnknownSceneKeys` 只 warn（既有全局口径，play 不单独破例）；
	//   · `entities[i].physics` 内未知键 → `parsePhysicsEntity` 硬拒（拼错会静默换形状，量级不同）。
	// 本用例因此钉的是"多写的键不改变已读字段、也不炸启动"，并让 `play.speed` 这条 warn
	// 留在测试输出里可核（它同时是"速度不在配置里、只在 play_demo.lua"的负向提示）。
	TempLua badKey("sc_play_unknown_key", R"lua(
return { play = { script = "data/x.lua", speed = 2.0 } }
)lua");
	auto bad = loadSceneConfig(badKey.pathStr());
	REQUIRE(bad.has_value());
	CHECK(bad->playScript == "data/x.lua");   // 已知键照样读到，没被未知键带崩

	// 反向：hero_asset 写成浮点/负数 = asUint32 拒脏值。这里的处置与 readUint 的注释一致：
	// no-op 回落默认（不是整次拒），因为写错 asset id 会在装配期被"池认不出"点名。
	TempLua dirty("sc_play_dirty_asset", R"lua(
return { play = { script = "data/x.lua", hero_asset = -3 } }
)lua");
	auto d = loadSceneConfig(dirty.pathStr());
	REQUIRE(d.has_value());
	CHECK(d->playHeroAsset == 0u);
}

TEST_CASE("scene_config：entities 白名单 ⊥ 预设清单（proc_* 的拼写绊线，RTGI 批 2 / 刀 4b-0 改数据驱动）") {
	// 🔴 **绊线**（写法先例 = `tests/test_aa_target.cppm` 的杆表绊线）：type 白名单本体在
	// `scene_config_entity.cppm::kEntityTypes`（字面量），而 proc_* 各型的**权威拼写**住在
	// **数据档** `kdx/data/presets/procedural_presets.lua`（刀 4b-0 起从 C++ 常量搬进档，装载 =
	// `procedural_preset_data`）。两处各写一份是有意的
	// （配置模块不该为了一个字符串去 import 资产模块，那会把 gltf_loader 拖进解析器的编译前置），
	// 于是"改一处没改另一处"必须有人红。它的失效形态本来完全静默：scene.lua 里写了 proc_box、
	// 解析器不认、报 unknown type 拒启动——运气好还能归因，运气不好是被读成"预设没实现"。
	// 🔴 刀 4b-0 把这条改成**遍历加载表**：期望值取**实际加载进来的 type**（不是 C++ 常量、
	// 也不是手抄字符串）⟹ 数据档新增一枚 proc_* 而白名单忘了登记，这里**自动**红，
	// 不再依赖"人记得给第五枚加一条断言"（原形态的缺口就写在旧注释那句"这四条要跟着加"里）。
	// 内置档寻址：测试 CWD 不是 build/kdx/，必须先把源树绝对路径送进装载器
	//（幂等；每个用到内置档的用例第一行都要调，否则单跑本用例会报"数据档打不开"）。
#ifdef KDX_PROCEDURAL_PRESET_DATA
	setProceduralPresetDataPathForTest(KDX_PROCEDURAL_PRESET_DATA);
#else
	FAIL("KDX_PROCEDURAL_PRESET_DATA 编译期宏没传（应由 tests/CMakeLists.txt 指向源树 kdx/data/）");
#endif
	const auto& presets = procPresets().presets;
	REQUIRE(presets.size() >= 4u);  // 前提守卫：对空表的循环恒真 = 假绿
	std::string allTypes = "return { entities = { ";
	for (size_t i = 0; i < presets.size(); ++i) {
		if (i != 0u)
			allTypes += ", ";
		// 墙那枚带 rotation（下面要钉"墙靠 rotation 变正交"，且它是表里第一枚 role = wall）
		allTypes += "{ type = \"" + presets[i].type + "\"";
		if (presets[i].role == "wall")
			allTypes += ", rotation = { 0, 90, 0 }";
		allTypes += " }";
	}
	allTypes += " } }";
	TempLua f("sc_proc_types", allTypes);
	auto r = loadSceneConfig(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->entities.size() == presets.size());
	for (size_t i = 0; i < presets.size(); ++i) {
		INFO("下标 " << i);
		CHECK(r->entities[i].type == presets[i].type);
	}
	// 合成类型**不要求** file（parseEntityItem 只对 type == "model" 查 file）——内存合成模型没有路径
	for (const auto& ent : r->entities)
		CHECK(ent.file.empty());
	// transform 三类通用（"拉平的地面"就靠 scale，均匀；见 SceneEntityDesc 的注释）
	expectNear(r->entities[0].scale, 1.0, 0.0, 0.0);
	// 🔴 墙**靠 rotation 变正交**（两面墙只差一个绕 Y 的 90°），而 `scale` 是单个 float（均匀）
	// ⟹ 墙的薄板形状住在预设的三个半轴里，配置侧唯一能做的就是把板转到另一个轴。这条钉住
	// rotation 真的读到了 float 契约里（读不到 = 两面墙重叠成一面，而画面"看着也像有墙"）。
	const auto wall = std::ranges::find(r->entities, std::string{"proc_wall"}, &SceneEntityDesc::type);
	REQUIRE(wall != r->entities.end());
	expectNear(wall->rotation[1], 90.0, 0.0, 0.0);
	expectNear(wall->rotation[0], 0.0, 0.0, 0.0);
	expectNear(wall->rotation[2], 0.0, 0.0, 0.0);

	// 反向半边：白名单**仍然**拒绝不在表里的拼写（否则上面那几条只是"解析器什么都收"）
	{
		TempLua bad("sc_proc_bad", R"lua(return { entities = { { type = "proc_boxx" } } })lua");
		auto e = loadSceneConfig(bad.pathStr());
		REQUIRE_FALSE(e.has_value());
		CHECK(e.error().message.find("unknown type") != std::string::npos);
		// 错误消息里的 want 名单 = `fmt::join(kEntityTypes)`（判据与消息**同源**，不再是手抄的
		// "(want ...)"）⟹ 新类型必须出现在消息里，否则拒启动时人看不到自己
		// 其实写对了拼写。这条同时是"手抄名单"回潮的绊线。
		for (const auto& p : presets) {
			INFO("want 名单缺 " << p.type);
			CHECK(e.error().message.find(p.type) != std::string::npos);
		}
	}
	// 反向半边 ②：**每一枚**预设都有"拼错就被拒"的用例（旧形态是手写四串错拼，新增预设会漏；
	// 这里按加载表逐枚生成"少一笔"与"多一笔"两种错拼 ⟹ 覆盖自动跟着数据档走）。
	for (const auto& p : presets) {
		const std::string shorter = p.type.substr(0, p.type.size() - 1);
		const std::string longer = p.type + "x";
		const std::string upper = [src = p.type] {
			std::string s{src};
			for (char& ch : s)
				ch = (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - 'a' + 'A') : ch;
			return s;
		}();
		for (const std::string& wrong : {shorter, longer, upper}) {
			INFO("错拼 " << wrong << "（源自 " << p.type << "）");
			const std::string src = "return { entities = { { type = \"" + wrong + "\" } } }";
			TempLua bad("sc_proc_wrong_" + wrong, src);
			auto e = loadSceneConfig(bad.pathStr());
			REQUIRE_FALSE(e.has_value());
			CHECK(e.error().message.find("unknown type") != std::string::npos);
		}
	}
}

TEST_CASE("scene_config：entities 缺段的旧字段合成（model= → [model]；无旧字段 = 空）") {
	{  // 旧 model 字段（无 entities 段）→ 合成 [model]；cube 字段已随子系统删除
		TempLua f("sc_compat1", R"lua(return { model = "old.glb" })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		REQUIRE(r->entities.size() == 1);
		CHECK(r->entities[0].type == "model");
		CHECK(r->entities[0].file == "old.glb");
	}
	{  // **实际行为**：entities = {} 显式空表 + 无 model → 真空场景
		TempLua f("sc_compat3", R"lua(return { entities = {} })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->entities.empty());
	}
}

TEST_CASE("scene_config：type=\"cube\" 被显式拒绝（反向用例：消息点名 proc_* 替代路径）") {
	TempLua f("sc_cube_removed", R"lua(return { entities = { { type = "cube" } } })lua");
	auto r = loadSceneConfig(f.pathStr());
	REQUIRE_FALSE(r.has_value());
	CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
	// 判据 = 错误文本点名三条程序化预设——不能只报 unknown type，否则配置作者不知道改去哪。
	CHECK(r.error().message.find("内建 cube 已删除") != std::string::npos);
	CHECK(r.error().message.find("proc_ground / proc_box / proc_sphere") != std::string::npos);
	MESSAGE("【读数】type=\"cube\" 加载失败原文: " << r.error().message);
}

TEST_CASE("scene_config：proc_box / proc_ground 仍可在场景档里解析（阳性锚：删的是 cube 不是程序化路径）") {
	TempLua f("sc_proc_anchor", R"lua(
return { entities = {
  { type = "proc_ground", position = { 0, -1, 0 }, scale = 20 },
  { type = "proc_box", position = { 0, 0.5, 0 }, scale = 1 },
} }
)lua");
	auto r = loadSceneConfig(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->entities.size() == 2);
	CHECK(r->entities[0].type == "proc_ground");
	CHECK(r->entities[1].type == "proc_box");
	// 合成模型无 file；_transform 按档逐字段读入（注册路径由 main:assets / main:scene 的同源去重键接手）
	for (const auto& ent : r->entities)
		CHECK(ent.file.empty());
	expectVec(r->entities[0].position, glm::vec3{0.0f, -1.0f, 0.0f});
	expectNear(r->entities[0].scale, 20.0, 0.0, 1e-6);
	expectVec(r->entities[1].position, glm::vec3{0.0f, 0.5f, 0.0f});
	expectNear(r->entities[1].scale, 1.0, 0.0, 0.0);
}

TEST_CASE("scene_config：lights 段（空段/缺段回落 [light]；两段并存时 lights[0].ambient 取 light 段）") {
	{  // lights = {} 空数组 → 与缺段同：回落合成 [light]（parseLights:190-210）
		TempLua f("sc_lights_empty", R"lua(return { lights = {} })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		REQUIRE(r->lights.size() == 1);
		expectVec(r->lights[0].direction, glm::vec3{0.35f, -1.0f, 0.25f});
	}
	{  // light 段字段 → cfg.light，且被 lights 回落合成继承
		TempLua f("sc_light1",
			R"lua(return { light = { direction = { 0, -1, 0 }, color = { 1, 0.5, 0.25 }, intensity = 7 } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectVec(r->light.direction, glm::vec3{0.0f, -1.0f, 0.0f});
		expectVec(r->light.color, glm::vec3{1.0f, 0.5f, 0.25f});
		expectNear(r->light.intensity, 7.0, 0.0, 1e-6);
		REQUIRE(r->lights.size() == 1);
		expectVec(r->lights[0].direction, glm::vec3{0.0f, -1.0f, 0.0f});
		expectNear(r->lights[0].intensity, 7.0, 0.0, 1e-6);
	}
	{  // lights 段生效：2 灯（定向 + 点光）；**实际行为**：lights[0].ambient 被改写为
	   // light 段 ambient（场景共享项唯一可配源），lights[1].ambient 保持组件默认
	   // （per-light ambient 不解析——契约原文见 parseLights 函数头）。
		TempLua f("sc_lights2", R"lua(
return {
  light = { ambient = { 0.5, 0.5, 0.5 } },
  lights = {
    { direction = { 0, -1, 0 }, intensity = 2 },
    { position = { 1, 2, 3 }, intensity = 5, range = 8, type = 1 },
  },
}
)lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		REQUIRE(r->lights.size() == 2);
		expectNear(r->lights[0].intensity, 2.0, 0.0, 1e-6);
		expectVec(r->lights[0].ambient, glm::vec3{0.5f, 0.5f, 0.5f});  // light 段覆盖
		expectVec(r->lights[1].ambient, glm::vec3{0.03f, 0.03f, 0.035f});  // 组件默认
		CHECK(r->lights[1].type == 1u);
		expectVec(r->lights[1].position, glm::vec3{1.0f, 2.0f, 3.0f});
		expectNear(r->lights[1].range, 8.0, 0.0, 1e-6);
	}
}

TEST_CASE("scene_config：environment 段（缺段不启用；faces 层序；hdr_size 非 2 的幂报错）") {
	{  // 缺段 = 不启用（enabled=false，dir 空）
		TempLua f("sc_env_none", "return {}\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->environment.enabled == false);
		CHECK(r->environment.dir.empty());
		expectNear(r->environment.hdrSize, 2048.0, 0.0, 0.0);  // 默认面边长（uint32 精确）
	}
	{  // **实际行为**：environment 段存在即 enabled=true（无显式 enabled 字段）
		TempLua f("sc_env_on", R"lua(
return { environment = { dir = "sky", faces = { "px", "nx", "py", "ny", "pz", "nz" },
  intensity = 0.5, hdr_size = 1024 } }
)lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->environment.enabled == true);
		CHECK(r->environment.dir == "sky");
		// faces 按 Vulkan 层序 0-5（+X,−X,+Y,−Y,+Z,−Z）逐位透传
		CHECK(r->environment.faces[0] == "px");
		CHECK(r->environment.faces[5] == "nz");
		expectNear(r->environment.intensity, 0.5, 0.0, 1e-6);
		// 原 skybox 布尔（背景天穹开关，forward draw 侧 knob）已随刀②.2 删除——键表里
		// 也没有它了，配置里再写它会被未知键 warn（键表对账 = 本文件「键覆盖」那组用例）。
		CHECK(r->environment.hdrSize == 1024u);
	}
	{  // hdr_size 非 2 的幂 = 报错（parseEnvironment:252-254）
		TempLua f("sc_env_pow2", R"lua(return { environment = { hdr_size = 100 } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("2") != std::string::npos);  // "须为 2 的幂"
	}
}

TEST_CASE("scene_config：environment.sh_band_gain（债-175 量具；缺键 = 恒等 {1,1,1}，逐位判据）") {
	// 🔴 逐位而不是 Approx：这一档的契约是「出厂画面一个 bit 都不动」，而解析链上有
	// Lua double → float 的收窄（1.0 → 1.0f 无损，但"无损"就是要被钉的那个事实）。
	auto exact = [](float v, float want) {
		return std::memcmp(&v, &want, sizeof(float)) == 0;
	};
	{  // 缺键（含整个 environment 段在场）= 回落 ShBandGain 的成员初值
		TempLua f("sc_band_none", R"lua(return { environment = { dir = "sky" } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(exact(r->environment.shBandGain.l0, 1.0f));
		CHECK(exact(r->environment.shBandGain.l1, 1.0f));
		CHECK(exact(r->environment.shBandGain.l2, 1.0f));
		CHECK(r->environment.shBandGain.isIdentity());
	}
	{  // 显式三枚：逐分量命中，且**不串位**（x→l0 / y→l1 / z→l2）
		TempLua f("sc_band_on",
			R"lua(return { environment = { sh_band_gain = { 2.0, 4.0, 8.0 } } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(exact(r->environment.shBandGain.l0, 2.0f));
		CHECK(exact(r->environment.shBandGain.l1, 4.0f));
		CHECK(exact(r->environment.shBandGain.l2, 8.0f));
		CHECK_FALSE(r->environment.shBandGain.isIdentity());
	}
	{  // 反向半边①：分量不齐（只写两枚）= 整枚回落，**不许**读两枚留一枚旧值
		TempLua f("sc_band_short",
			R"lua(return { environment = { sh_band_gain = { 2.0, 4.0 } } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->environment.shBandGain.isIdentity());
	}
	{  // 反向半边②：键名拼错 ⟹ 不改值（真出声由未知键 lint 负责，见本文件「嵌套键拼错」那组）
		TempLua f("sc_band_typo",
			R"lua(return { environment = { sh_band_gains = { 2.0, 2.0, 2.0 } } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->environment.shBandGain.isIdentity());
	}
	{  // 🔴 顺序红线：解析点必须在 hdr_size 那个早退 return **之前**（写在它后面就静默不解析，
	   // 而 hdr_size 缺席是出厂配置之外的常见形态 —— 这条用例就是那个形态的守门人）
		TempLua f("sc_band_order",
			R"lua(return { environment = { sh_band_gain = { 1.0, 3.0, 1.0 } } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(exact(r->environment.shBandGain.l1, 3.0f));
	}
}

// ── 🔴 六枚**显式覆盖标志**（sidecar 合并优先级的唯一判据面）──────────────────────
// 出厂 configs/scene.lua 的 environment / light / exposure / ao.strength 已搬进资产 sidecar
// （docs/场景配置下沉_plan.md），"谁赢"由这几枚 bool 决定，而 bool 的置位判据在**这里**：
// 实际出现了字段才算写了；空块与"只有诊断旋钮的块"都不算（否则出厂 sidecar 的天空被整块抑制）。
// environment 占**两枚**（B 方案，2026-11-21 用户拍板）：来源 = hdr/hdr_size/dir/faces，
// 强度 = intensity。混在一枚里的形态实测咬人：量具的 env-off 臂只写 intensity=0，那会连来源
// 一起压掉 ⟹ 出厂 rtgi 下拒启动（读数 → plan §7 第 6 条的历史段）。
//
// **变异红线**（改坏被测码必须让本用例红）：
//  A 置位判据退回"表在场即覆盖"（`cfg.environmentOverridden = envTable.valid()`）
//    → 「只有 sh_band_gain」那条红（这就是出厂形态，最贵的一种误判）；
//  B 来源判据里漏掉某一枚字段（例如只认 hdr/dir）→ 「只有 faces」「只有 hdr_size」两条红；
//  B2 把 intensity 塞回来源判据（= 拆之前的形态）→ 「只有 intensity」那条的
//    `CHECK_FALSE(environmentOverridden)` 红（消费侧的孪生红 = test_scene_sidecar_defaults 格②）；
//  B3 强度判据写成恒真/恒假 → 「只有 intensity」的正/反向半边红；
//  C light 侧同样退回表在场判据 → 「light = {} 空块」红；
//  D ao 侧漏掉 strength 判据（`ao` 表在场即算）→ 「ao = {}」红；反向（永远 false）
//    → 「ao.strength = 0.5」红；
//  E exposure 判据写成恒真 → 「没写 exposure」红（sidecar 将永远压不进来）；
//  F lights 侧表在场不算 → 「lights = {} 空数组也算显式」红。
// 消费侧（标志怎么用、覆盖单元级合并、lights[0] 同步）不在本文件判，见
// tests/test_scene_sidecar_defaults.cppm —— 两侧合起来才是整条链。

TEST_CASE("scene_config：environmentOverridden 分得清「没有块 / 只有 sh_band_gain / 有来源字段」") {
	{  // ① 没有 environment 块
		TempLua f("ov_env_none", "return { spin = false }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->environmentOverridden);
		CHECK_FALSE(r->environment.enabled);
	}
	{  // ② 只有 sh_band_gain（**出厂 configs/scene.lua 就是这个形态**）：不算覆盖、也不开环境
		TempLua f("ov_env_band", "return { environment = { sh_band_gain = { 1.0, 2.0, 1.0 } } }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->environmentOverridden);   // 变异红线 A
		CHECK_FALSE(r->environment.enabled);     // 坑①：没有可加载的天空
		CHECK(r->environment.shBandGain.l1 == doctest::Approx(2.0f));  // 但旋钮照读
	}
	{  // ③ 空块：既不算覆盖也不开环境（与②同义，钉的是"表在场"这条路）
		TempLua f("ov_env_empty", "return { environment = {} }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->environmentOverridden);
		CHECK_FALSE(r->environment.enabled);
	}
	// ④ 来源侧每枚字段**各**算一次覆盖（漏认任一枚 = 变异红线 B）；intensity 单列一枚单元。
	struct { const char* tag; const char* body; bool src; bool inten; } fields[] = {
		{"ov_hdr", "return { environment = { hdr = \"env/a.hdr\" } }", true, false},
		{"ov_dir", "return { environment = { dir = \"skybox/a\" } }", true, false},
		{"ov_faces", "return { environment = { faces = { \"a\",\"b\",\"c\",\"d\",\"e\",\"f\" } } }", true, false},
		{"ov_size", "return { environment = { hdr_size = 512 } }", true, false},
		// 🔴 只有 intensity：来源**没被**写（B 方案的关键置位；退回旧判据 = 变异红线 B2）
		{"ov_int", "return { environment = { intensity = 0.5 } }", false, true},
		// 两块都写 = 两枚标志都为真
		{"ov_both", "return { environment = { hdr = \"env/a.hdr\", intensity = 0.5 } }", true, true},
	};
	for (const auto& c : fields) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, std::string(c.body) + "\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->environmentOverridden == c.src);
		CHECK(r->environmentIntensityOverridden == c.inten);  // 变异红线 B3
	}
	// ⑤ enabled 的派生只看来源：只有 intensity 在场 → 强度标志为真，但仍**不许**开环境
	TempLua fi("ov_env_intonly", "return { environment = { intensity = 0.5 } }\n");
	auto ri = loadSceneConfig(fi.pathStr());
	REQUIRE(ri.has_value());
	CHECK_FALSE(ri->environmentOverridden);
	CHECK(ri->environmentIntensityOverridden);
	CHECK_FALSE(ri->environment.enabled);  // 坑①：强度不打开环境（合并后也一样，见消费侧）
	// 只给 dir / 只给 faces 都能开环境（三条件各钉一条正向）
	TempLua fd("ov_env_dir", "return { environment = { dir = \"skybox/a\" } }\n");
	auto rd = loadSceneConfig(fd.pathStr());
	REQUIRE(rd.has_value());
	CHECK(rd->environment.enabled);
	TempLua ff("ov_env_faces", "return { environment = { faces = { \"a\",\"b\",\"c\",\"d\",\"e\",\"f\" } } }\n");
	auto rf = loadSceneConfig(ff.pathStr());
	REQUIRE(rf.has_value());
	CHECK(rf->environment.enabled);
}

TEST_CASE("scene_config：lightOverridden / lightsOverridden / exposureOverridden / aoStrengthOverridden 置位") {
	{  // 全默认：六枚都是 false（sidecar 才压得进来）
		TempLua f("ov_none", "return { model = \"models/x.glb\" }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->environmentOverridden);
		CHECK_FALSE(r->environmentIntensityOverridden);
		CHECK_FALSE(r->lightOverridden);
		CHECK_FALSE(r->lightsOverridden);
		CHECK_FALSE(r->exposureOverridden);
		CHECK_FALSE(r->aoStrengthOverridden);
	}
	{  // light = {} 空块不算覆盖（变异红线 C）；任一枚字段在场就算
		TempLua e("ov_light_empty", "return { light = {} }\n");
		auto re = loadSceneConfig(e.pathStr());
		REQUIRE(re.has_value());
		CHECK_FALSE(re->lightOverridden);
		for (const char* body : { "return { light = { direction = { 0, -1, 0 } } }",
			                          "return { light = { color = { 1, 1, 1 } } }",
			                          "return { light = { intensity = 9 } }",
			                          "return { light = { ambient = { 0, 0, 0 } } }" }) {
			TempLua f2("ov_light_field", std::string(body) + "\n");
			auto r2 = loadSceneConfig(f2.pathStr());
			REQUIRE(r2.has_value());
			INFO("body=" << body);
			CHECK(r2->lightOverridden);
		}
	}
	{  // lights 数组段：**表在场即算**（数组没有"空字段"这层判据）——含空数组
		TempLua f("ov_lights_empty", "return { lights = {} }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->lightsOverridden);      // 变异红线 F
		CHECK_FALSE(r->lightOverridden);  // 与 light 段各自独立
	}
	{  // exposure：键在场才算（写了 1.0 与没写 1.0 **必须**可区分——sidecar 出厂值就是 1.0）
		TempLua f("ov_exp", "return { exposure = 1.0 }\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->exposureOverridden);   // 变异红线 E
		TempLua g("ov_exp_none", "return { ao = { strength = 0.5 } }\n");
		auto rg = loadSceneConfig(g.pathStr());
		REQUIRE(rg.has_value());
		CHECK_FALSE(rg->exposureOverridden);
	}
	{  // ao.strength：块在场**且** strength 在场才算（变异红线 D 的两半）
		TempLua e("ov_ao_empty", "return { ao = {} }\n");
		auto re = loadSceneConfig(e.pathStr());
		REQUIRE(re.has_value());
		CHECK_FALSE(re->aoStrengthOverridden);
		TempLua t("ov_ao_typo", "return { ao = { strengthX = 0.5 } }\n");
		auto rt = loadSceneConfig(t.pathStr());
		REQUIRE(rt.has_value());
		CHECK_FALSE(rt->aoStrengthOverridden);  // 拼错的键不算写了
		CHECK(rt->aoStrength == doctest::Approx(0.0f));
		TempLua ok("ov_ao_on", "return { ao = { strength = 0.5 } }\n");
		auto r = loadSceneConfig(ok.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aoStrengthOverridden);
		CHECK(r->aoStrength == doctest::Approx(0.5f));
	}
}

// ── resolvePipelineSpecName：数值 RenderMode → 规格名（透明混合管线刀1 的 blend 护栏）─────────────
// 判据本体 = scene_config_impl.cppm::resolvePipelineSpecName（两步：族判据 → 按数值 RenderMode 查表）。
// 🔴 本用例守的是那条**顺序护栏**：blend 图元永不查 deferredModeMap，因此永不拿到
// 写 5-MRT 的 deferred_geometry* 规格——透明 pass 只挂一张色附件，那种条目画进那张 pass
// 是"编译得过、VVL 才炸"的形态（论证 → git:docs/透明混合管线_plan.md §1-3）。
//
// **变异红线**（改坏被测码必须让本用例红，答不出 = 摆设）：
//  A 族判据恒走 deferred → 「blend 拿透明族」三条 + 「缺格回落 transparent」一条红；
//  B 回落值写死 deferred 本体 → 「缺格回落」一条红；
//  C 族判据反向（`!alphaModeBlend`）→ 反向用例（blend=false 必须留在 deferred 族）红；
//  D 模式查表改回字符串/材质名匹配 → 同一数值模式在不同名字下不再一致 + 源树护栏红。
TEST_CASE("resolvePipelineSpecName：blend 决定族、数值 RenderMode 决定族内哪一支；blend 永不拿 G-buffer 规格") {
	SceneConfig d = defaultSceneConfig();
	d.deferredModeMap = {{RenderMode::UnlitEmissive, "deferred_geometry_unlit"},
		{RenderMode::Vegetation, "deferred_geometry_vegetation"},
		{RenderMode::Light, "deferred_geometry_light"}};
	d.transparentModeMap = {{RenderMode::UnlitEmissive, "transparent_unlit"},
		{RenderMode::Vegetation, "transparent_vegetation"},
		{RenderMode::Light, "transparent_light"}};
	// ① blend=false：族内按数值模式选支；未登记模式回落 deferred_geometry。
	CHECK(resolvePipelineSpecName(d, RenderMode::UnlitEmissive, false) == "deferred_geometry_unlit");
	CHECK(resolvePipelineSpecName(d, RenderMode::Vegetation, false) == "deferred_geometry_vegetation");
	CHECK(resolvePipelineSpecName(d, RenderMode::Light, false) == "deferred_geometry_light");
	CHECK(resolvePipelineSpecName(d, RenderMode::OpaquePbr, false) == "deferred_geometry");
	// ② blend=true：同一数值模式整族换掉（族内语义保住）
	CHECK(resolvePipelineSpecName(d, RenderMode::UnlitEmissive, true) == "transparent_unlit");
	CHECK(resolvePipelineSpecName(d, RenderMode::Vegetation, true) == "transparent_vegetation");
	CHECK(resolvePipelineSpecName(d, RenderMode::Light, true) == "transparent_light");
	CHECK(resolvePipelineSpecName(d, RenderMode::OpaquePbr, true) == "transparent");
	// ③ 护栏穷尽形式：任意 RenderMode 在 blend=true 下都不返回 deferred 规格（非空）
	for (const RenderMode m : kRenderModes) {
		const std::string spec = resolvePipelineSpecName(d, m, true);
		CHECK(spec.find("deferred") == std::string::npos);  // blend 永不进 G-buffer 族
		CHECK_FALSE(spec.empty());
	}
	// ④ 缺格回落（变异 B 的靶）：透明族清空 ⟹ 回落透明本体，不是 deferred 本体。
	SceneConfig emptyMap = d;
	emptyMap.transparentModeMap.clear();
	CHECK(resolvePipelineSpecName(emptyMap, RenderMode::Vegetation, true) == "transparent");
	CHECK(resolvePipelineSpecName(d, RenderMode::OpaquePbr, false) == "deferred_geometry");
	// ⑤ 两族独立：只覆盖透明族 ⟹ deferred 族一格不动
	SceneConfig one = d;
	one.transparentModeMap[RenderMode::Vegetation] = "my_blend_veg";
	CHECK(resolvePipelineSpecName(one, RenderMode::Vegetation, true) == "my_blend_veg");
	CHECK(resolvePipelineSpecName(one, RenderMode::Vegetation, false) == "deferred_geometry_vegetation");
}

TEST_CASE("resolvePipelineSpecName：查表只看数值 RenderMode；名称/sidecar 风格标签不影响结果") {
	// 同一数值模式在不同「名字」情境下结果恒同——函数签名本身已不接收名字/风格字符串，
	// 这里是行为级确认 + 出厂默认表（deferred 空 / transparent 仅 unlit_emissive 一格）。
	SceneConfig d = defaultSceneConfig();
	d.deferredModeMap = {{RenderMode::Vegetation, "deferred_geometry_vegetation"},
		{RenderMode::Light, "deferred_geometry_light"}};
	d.transparentModeMap = {{RenderMode::UnlitEmissive, "transparent_unlit"},
		{RenderMode::Light, "transparent_light"}};
	CHECK(resolvePipelineSpecName(d, RenderMode::Vegetation, false) == "deferred_geometry_vegetation");
	CHECK(resolvePipelineSpecName(d, RenderMode::Light, false) == "deferred_geometry_light");
	CHECK(resolvePipelineSpecName(d, RenderMode::UnlitEmissive, false) == "deferred_geometry");
	CHECK(resolvePipelineSpecName(d, RenderMode::UnlitEmissive, true) == "transparent_unlit");
	CHECK(resolvePipelineSpecName(d, RenderMode::Vegetation, true) == "transparent");
	// 出厂态：deferred 表空 ⟹ 任何模式都落 deferred_geometry；透明仅 unlit 命中。
	const SceneConfig factory = defaultSceneConfig();
	CHECK(resolvePipelineSpecName(factory, RenderMode::OpaquePbr, false) == "deferred_geometry");
	CHECK(resolvePipelineSpecName(factory, RenderMode::Light, false) == "deferred_geometry");
	CHECK(resolvePipelineSpecName(factory, RenderMode::UnlitEmissive, true) == "transparent_unlit");
	CHECK(resolvePipelineSpecName(factory, RenderMode::OpaquePbr, true) == "transparent");
}

// ── P2b：transmission 与 BLEND 同属透明段族 ──────────────────────────────────────────────
// 判据本体 = gltf_material::isTransparentMaterial + resolvePipelineSpecName 的族判据。
// **变异红线**：M 只认 BLEND / N 只认 transmission / O 族判据不吃 transmission /
// P 边界写成 >=0（零 transmission 也算透明）→ 对应断言红。
TEST_CASE("isTransparentMaterial / resolvePipelineSpecName：transmission 与 BLEND 同族，永不拿 deferred 规格") {
	CHECK(isTransparentMaterial(true, 0.0f));
	CHECK(isTransparentMaterial(true, 1.0f));
	CHECK(isTransparentMaterial(false, 0.3f));
	CHECK(isTransparentMaterial(false, 1.0f));
	CHECK_FALSE(isTransparentMaterial(false, 0.0f));

	SceneConfig d = defaultSceneConfig();
	// OPAQUE + transmission 也必须拿透明族规格（缺格回落 transparent）。
	CHECK(resolvePipelineSpecName(d, RenderMode::OpaquePbr, false, true) == "transparent");
	CHECK(resolvePipelineSpecName(d, RenderMode::UnlitEmissive, false, true) == "transparent_unlit");
	// 数值模式仍决定族内哪一支：透明表命中就用它；同一模式在 deferred 表也有值时
	// transmission 图元**不许**查 deferred 表。
	d.transparentModeMap[RenderMode::TransmissivePbr] = "transparent_glass";
	d.deferredModeMap[RenderMode::TransmissivePbr] = "deferred_geometry_glass";
	CHECK(resolvePipelineSpecName(d, RenderMode::TransmissivePbr, false, true) == "transparent_glass");
	// 反向用例：没有 transmission 时同一数值模式照旧落 deferred 族。
	CHECK(resolvePipelineSpecName(d, RenderMode::TransmissivePbr, false, false)
		== "deferred_geometry_glass");
	// BLEND + transmission 同时成立也是透明族（判据是或，不是异或）。
	CHECK(resolvePipelineSpecName(d, RenderMode::OpaquePbr, true, true) == "transparent");
}

TEST_CASE("material_styles 旧键：装载只 warn 未知键，不产生任何渲染路由（pattern 兜底已删）") {
	LogTailer log;
	TempLua f("sc_material_styles_deprecated",
		"return { material_styles = { { pattern = \"Emissive\", style = \"light\" } } }\n");
	auto r = loadSceneConfig(f.pathStr());
	REQUIRE(r.has_value());
	// 未知键 lint 点名 material_styles（顶层键）
	CHECK(log.delta().find("未知键 'material_styles'") != std::string::npos);
	// 任何模式下结果与出厂默认一致：名字/旧 pattern 不改变渲染路由
	CHECK(resolvePipelineSpecName(*r, RenderMode::Light, false) == "deferred_geometry");
	CHECK(resolvePipelineSpecName(*r, RenderMode::OpaquePbr, true) == "transparent");
}

TEST_CASE("scene_config：transparent_styles 与 deferred_styles 各自覆盖默认（共用 parseStyleMap）") {
	// 共用解析函数（parseStyleMap）的阳性锚点：只写 transparent_styles 时，deferred_styles
	// 保持默认集（若两表误共用一个 clear/into，这里必红）。
	TempLua f("sc_tstyles", R"lua(return { transparent_styles = { opaque_pbr = "mine_blend" } })lua");
	auto r = loadSceneConfig(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->transparentModeMap.size() == 1);  // 覆盖而非追加
	CHECK(r->transparentModeMap.at(RenderMode::OpaquePbr) == "mine_blend");
	CHECK(r->deferredModeMap.empty());  // 刀 B：另一族没被牵连
	CHECK(resolvePipelineSpecName(*r, RenderMode::OpaquePbr, true) == "mine_blend");
}

TEST_CASE("scene_config：pipelines/deferred_styles 非空覆盖默认；pipeline 缺 name 报错；语法错误报错") {
	{
		// 原 styles 表（风格→forward 规格）已随刀②.2 删除，本用例的 map 段半边换喂
		// deferred_styles——两段的「非空 = 覆盖而非追加」语义同源（parseStyleMap 先 clear）。
		TempLua f("sc_pipe",
			R"lua(return { pipelines = { { name = "mine", mesh = "m.spv", frag = "f.spv" } },
  deferred_styles = { opaque_pbr = "mine" } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE(r.has_value());
		REQUIRE(r->pipelines.size() == 1);  // 覆盖而非追加
		CHECK(r->pipelines[0].name == "mine");
		CHECK(r->pipelines[0].meshSpv == "m.spv");
		CHECK(r->pipelines[0].fragSpv == "f.spv");
		REQUIRE(r->deferredModeMap.size() == 1);  // 覆盖而非追加（map 段半边）
		CHECK(r->deferredModeMap.at(RenderMode::OpaquePbr) == "mine");
	}
	{
		TempLua f("sc_pipe_noname", R"lua(return { pipelines = { { mesh = "m.spv" } } })lua");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("name") != std::string::npos);
	}
	{  // Lua 语法错误 → do_file 失败 → ConfigLoadFailed（不是崩、不是回落）
		TempLua f("sc_syntax", "return {{{\n");
		auto r = loadSceneConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// camera_config
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("camera_config：空表回落默认相机（fov=45°弧度、trackball；键位不在这里）") {
	TempLua f("cc_empty", "return {}\n");
	auto r = loadCameraConfig(f.pathStr());
	REQUIRE(r.has_value());
	const Camera& c = r->camera;
	CHECK(c.mode == CameraMode::Trackball);
	expectVec(c.position, glm::vec3{0.0f, 0.0f, 3.0f});
	expectVec(c.target, glm::vec3{0.0f, 0.0f, 0.0f});
	// fov 内部恒为弧度：默认 45°（camera.cppm:49），loader 只在 fovDegrees 字段做度→弧度
	expectNear(c.fov, 45.0 * 3.14159265358979323846e0 / 180.0, 1e-6, 1e-6);
	expectNear(c.nearPlane, 0.1, 1e-5, 1e-6);
	expectNear(c.farPlane, 10.0, 1e-5, 1e-6);
	// 键位绑定已迁到 configs/input.lua（input_map）；Camera 上不再有 keys 字段。
}

TEST_CASE("camera_config：fovDegrees 是度（60°→1.0472 rad）；near/far/模式/两模式参数逐字段生效") {
	TempLua f("cc_scalars", R"lua(
return { mode = "fps", fovDegrees = 60, near = 0.05, far = 250,
  trackball = { sensitivity = 0.01, zoom = 0.07 },
  fps = { speed = 9.5, sensitivity = 0.0021 } }
)lua");
	auto r = loadCameraConfig(f.pathStr());
	REQUIRE(r.has_value());
	const Camera& c = r->camera;
	CHECK(c.mode == CameraMode::Fps);
	// 度→弧度：60° = 1.0471976；若 loader 被改成"直接当弧度"，fov 会是 60，红
	expectNear(c.fov, 60.0 * 3.14159265358979323846e0 / 180.0, 1e-6, 1e-6);
	expectNear(c.nearPlane, 0.05, 1e-5, 1e-6);
	expectNear(c.farPlane, 250.0, 1e-5, 1e-6);
	expectNear(c.trackballSensitivity, 0.01, 1e-5, 1e-6);
	expectNear(c.zoomSpeed, 0.07, 1e-5, 1e-6);
	expectNear(c.fpsSpeed, 9.5, 1e-5, 1e-6);
	expectNear(c.fpsSensitivity, 0.0021, 1e-5, 1e-6);
}

TEST_CASE("camera_config：position/target 反推朝向——forward ≈ normalize(target−position)（与 cameraAimAt 同约定）") {
	// readCameraPlacement（camera_config_impl.cppm:117-142）与 cameraAimAt 是**同一
	// 反推约定**（文件头注释自述）。本组把该约定钉成可执行断言：加载后的相机经
	// cameraForward / cameraView 读回，必须真的看向 target；且携带 up 与 forward
	// 正交（world-up 对齐、无 roll）。
	TempLua f("cc_place", "return { position = { 0, 5, 5 }, target = { 0, 0, 0 }, mode = \"trackball\" }\n");
	auto r = loadCameraConfig(f.pathStr());
	REQUIRE(r.has_value());
	const Camera& c = r->camera;
	const glm::vec3 want = glm::normalize(glm::vec3{0.0f, -5.0f, -5.0f});
	for (int k = 0; k < 3; ++k)
		expectNear(cameraForward(c)[k], want[k], 1e-5, 1e-5);
	// pitch = asin(want.y) = −45°；yaw = atan2(−0, 0.7071) = 0
	expectNear(c.pitch, -45.0 * 3.14159265358979323846e0 / 180.0, 1e-5, 1e-5);
	expectNear(c.yaw, 0.0, 0.0, 1e-6);
	// up 正交（world-up 对齐）
	expectNear(glm::dot(cameraForward(c), c.up), 0.0, 0.0, 1e-5);
	// 终局判据：cameraView 把 target 投到视轴（0,0,−dist）
	const glm::vec4 q = cameraView(c, glm::dvec3{0.0}) * glm::vec4(c.target, 1.0f);
	expectNear(q.x, 0.0, 0.0, 1e-3);
	expectNear(q.y, 0.0, 0.0, 1e-3);
	expectNear(q.z, -glm::length(c.target - c.position), 1e-4, 1e-3);
	// 反向对照：只有 position 没有 target 时回落默认 target(0,0,0)——仍看向原点
	TempLua g("cc_place2", "return { position = { 2, 2, 2 } }\n");
	auto r2 = loadCameraConfig(g.pathStr());
	REQUIRE(r2.has_value());
	// camera.position 是绝对层 dvec3；`glm::vec3(...)` 是**显式**收窄回 float32，
	// 保持与改前**逐位相同**的期望值（少一次收窄会悄悄改变本用例的容差基准，债-147）。
	const glm::vec3 want2 = glm::vec3(glm::normalize(-r2->camera.position));
	for (int k = 0; k < 3; ++k)
		expectNear(cameraForward(r2->camera)[k], want2[k], 1e-5, 1e-5);
}

TEST_CASE("camera_config：keys 段已迁出（camera.lua 写 keys = 未知键 warn，不再解析键位）") {
	// 变异红线：camera_config_impl 再把 keys 段当已知键（或恢复键位解析）→ 这里红。
	LogTailer log;
	TempLua f("cc_keys_moved", R"lua(return { fovDegrees = 50, keys = { forward = "W" } })lua");
	auto r = loadCameraConfig(f.pathStr());
	REQUIRE(r.has_value());
	CHECK(hasUnknownKeyWarn(log.delta(), "camera", "keys"));
	// 同文件的合法字段照常生效（防"直接返回默认/整体失败"的假绿）
	expectNear(r->camera.fov, 50.0 * 3.14159265358979323846e0 / 180.0, 1e-6, 1e-6);
}

TEST_CASE("camera_config：mode 非法串报错；未知顶层键忽略不崩；缺文件回落默认") {
	{
		TempLua f("cc_mode", R"lua(return { mode = "drunk" })lua");
		auto r = loadCameraConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("unknown mode") != std::string::npos);
	}
	{  // 未知**顶层**键：loader 只按已知键取值，多余键无害（不崩、不报错），
	   // 同文件的已知键照常解析（阳性对照防"直接返回默认"的假绿）
		TempLua f("cc_bogus", "return { bogus = 42, also_bad = { 1, 2 }, fovDegrees = 30 }\n");
		auto r = loadCameraConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->camera.fov, 30.0 * 3.14159265358979323846e0 / 180.0, 1e-6, 1e-6);
	}
	{
		std::string missing = (std::filesystem::temp_directory_path() / "kdx_cfg_no_such_cam.lua").string();
		auto r = loadCameraConfig(missing);
		REQUIRE(r.has_value());  // 缺文件 = 默认 + warn（不报错）
		expectNear(r->camera.fov, 45.0 * 3.14159265358979323846e0 / 180.0, 1e-6, 1e-6);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// runtime_config
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("runtime_config：空表全默认（交互窗 800×600、presentMode=immediate、uiFontSize=18）") {
	TempLua f("rt_empty", "return {}\n");
	auto r = loadRuntimeConfig(f.pathStr());
	REQUIRE(r.has_value());
	CHECK(r->headless == false);
	CHECK(r->headlessWidth == 1280u);
	CHECK(r->headlessHeight == 720u);
	CHECK(r->winWidth == 800u);
	CHECK(r->winHeight == 600u);
	CHECK(r->showAfter == -1);
	CHECK(r->presentMode == PresentModePref::immediate);
	expectNear(r->uiFontSize, 18.0, 0.0, 0.0);
	// 缺文件同样回落（不报错）
	std::string missing = (std::filesystem::temp_directory_path() / "kdx_cfg_no_such_rt.lua").string();
	CHECK(loadRuntimeConfig(missing).has_value());
}

TEST_CASE("runtime_config：全字段解析（size 表 / show_after / fifo / ui_font_size 非正回落）") {
	{
		TempLua f("rt_full", R"lua(
return { headless = true, headless_size = { 1920, 1080 }, win_size = { 640, 480 },
  show_after = 120, present_mode = "fifo",
  ui_font = "MiSans", ui_font_size = 22 }
)lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->headless == true);
		CHECK(r->headlessWidth == 1920u);
		CHECK(r->headlessHeight == 1080u);
		CHECK(r->winWidth == 640u);
		CHECK(r->winHeight == 480u);
		CHECK(r->showAfter == 120);
		CHECK(r->presentMode == PresentModePref::fifo);
		CHECK(r->uiFont == "MiSans");
		expectNear(r->uiFontSize, 22.0, 0.0, 0.0);
	}
	{  // **实际行为**（readUiFont）：ui_font_size ≤ 0 = 笔误，回落 18（不 fail-fast）
		TempLua f("rt_fontneg", "return { ui_font_size = -3 }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		expectNear(r->uiFontSize, 18.0, 0.0, 0.0);
	}
	{  // present_mode 未知值 = fail-fast（配置笔误不静默回落，实现注释原文同级对待）
		TempLua f("rt_pm_bad", R"lua(return { present_mode = "triple_buffer" })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("present_mode") != std::string::npos);
	}
}

TEST_CASE("runtime_config：aa 三态（批 14.6；缺键 = off、三值命中、未知值 fail-fast）") {
	// 出厂画像：aa = off 且两个谓词都关。变异红线：默认被翻成 taa → 本条红（默认漂移 =
	// 出厂就开一条时域滤波，而所有红线基线都是在 off 上拍的，没有任何判据会因此变红）。
	{
		TempLua f("rt_aa_default", "return { rtgi = { denoise_shape = false } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aa == AaMode::off);
		CHECK(r->aaWantsTaa() == false);
		CHECK(r->aaWantsFsr() == false);
		CHECK(r->velocityField == false);  // 关态绝不凭空冒出 velocity pass
	}
	// 三值逐个命中。变异红线：off/taa 分支写反（taa 落进 off 支）→ 对应 CHECK 红；
	// 谓词与枚举比错成员（aaWantsFsr 比成 AaMode::taa）→ 同一条里的两个 CHECK 互相矛盾 ⟹ 红。
	{
		TempLua f("rt_aa_off", R"lua(return { aa = "off" })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aa == AaMode::off);
		CHECK(r->aaWantsTaa() == false);
		CHECK(r->aaWantsFsr() == false);
	}
	{  // taa 态单独：只推导 TAA，**不**碰 velocity（denoise_shape 关时）
		TempLua f("rt_aa_taa", R"lua(return { aa = "taa", rtgi = { denoise_shape = false } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aa == AaMode::taa);
		CHECK(r->aaWantsTaa() == true);
		CHECK(r->aaWantsFsr() == false);
		CHECK(r->velocityField == false);
	}
	// fsr 态**隐含**打开速度场（FSR 的 motionVectors 输入就是那张图）。
	// 变异红线：删掉 applyAaKey 里 `cfg.velocityField = true` 这一行 → 本条红，而失效形态是
	// 「FSR 静默退化成双线性放大」（vendor 拿不到速度场就每帧 reset），判据不会替引擎喊。
	{
		TempLua f("rt_aa_fsr", R"lua(return { aa = "fsr" })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aa == AaMode::fsr);
		CHECK(r->aaWantsFsr() == true);
		CHECK(r->aaWantsTaa() == false);
		CHECK(r->velocityField == true);  // 隐含打开
	}
	// 旧键压不过派生（债-129 S2.5-C 撤并后仍成立的半边）：`velocity_field = false` 已无人读，
	// aa = fsr 的派生照常为 true。变异红线：解析器重新 readBoolKey("velocity_field") → 本条
	// 不红（两态同真）——真正钉「键已死」的是下面反向用例，本条钉的是「旧键写法不炸也不改判」。
	{
		TempLua f("rt_aa_fsr_vel_off", R"lua(return { aa = "fsr", velocity_field = false })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->velocityField == true);
	}
	// 反向（债-129 S2.5-C 撤并判据本体）：旧「非 FSR 消费者」来路已死——velocity_field = true
	// × aa = off 不再打开速度场（键不被解析器读，lintUnknownRuntimeKeys warn 点名）。旧形态
	// 「velocity_field=true × aa=off = 每帧白付全屏 pass + RT」被**结构性**消灭。
	// 变异红线：解析器重新读该键 → 本条红（velocityField 被置 true）。
	{
		TempLua f("rt_aa_off_vel_on", R"lua(return { aa = "off", velocity_field = true, rtgi = { denoise_shape = false } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aaWantsFsr() == false);
		CHECK(r->velocityField == false);  // 键已撤并 = 纯派生件，手写 true 不算来源
	}
	// 第四刀：去噪尾是速度场的**第二条来源**（`rtgi.denoise_shape` ⇒ 真 MV）。
	// 变异红线：把 derive 退回 applyAaKey 内一行（只认 aa=fsr）→ 下面两条 denoise 用例红，
	// 失效形态 = 去噪 temporal 的 motion 静默全 0（静态机位读数全绿、运动机位拖影）。
	{
		TempLua f("rt_denoise_off_vel", R"lua(return { aa = "off",
			rtgi = { realtime = true, restir = true, denoise_shape = true } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aaWantsFsr() == false);
		CHECK(r->rtgiDenoiseShape == true);
		CHECK(r->velocityField == true);  // 不经过 FSR 的第二来源
	}
	// aa=taa 同样打开：velocity 与 taa 第一次可以同时在图里（装饰次序判据仍拒绝
	// "velocity 落在 taa 之后"，那条防御性覆盖从此变成可达判据）。
	{
		TempLua f("rt_denoise_taa_vel", R"lua(return { aa = "taa",
			rtgi = { realtime = true, restir = true, denoise_shape = true } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aaWantsTaa() == true);
		CHECK(r->velocityField == true);
	}
	// 反向：denoise_shape = false 时 rtgi 的其余门**不得**顺手打开速度场（否则默认档每帧白付
	// 一条全屏 pass + RT）。变异红线：derive 写成恒 true（不看 denoise_shape）→ 本条红。
	{
		TempLua f("rt_denoise_off_novel", R"lua(return { aa = "off",
			rtgi = { realtime = true, restir = true, denoise_shape = false } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->velocityField == false);
	}
	{  // 未知值 = fail-fast（present_mode 同纪律：静默回落 = 你以为开着抗锯齿在量图）
		TempLua f("rt_aa_bad", R"lua(return { aa = "msaa" })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("aa") != std::string::npos);
	}
}

TEST_CASE("runtime_config：velocity.object_motion 未配置 = 由 aa 蕴含（D 批收尾；显式值赢）") {
	// 变异红线：① 把 deriveVelocityObjectMotion 删掉/写成恒 false → 第 2、5 条红（fsr 门不开 =
	// 用户开 fsr 仍拖影）；② 把「显式配置赢」删掉（无条件用 aaWantsFsr()）→ 第 4 条红（A/B 臂
	// 再也关不掉，成本对照失效）；③ 把蕴含来源写成 velocityField（含 denoise_shape）→ 第 6 条红
	// （aa=off + denoise_shape 时误开 384 KiB buffer，出厂锚与成本账全错）。
	{  // 出厂画像：缺键 + aa=off ⟹ 门关，零分配零命令（锚 35a0a30d2c01cddd 的结构性前提）
		TempLua f("rt_om_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aaWantsFsr() == false);
		CHECK(r->velocityObjectMotion == false);
	}
	{  // 阳性锚：aa=fsr 且未配置 ⟹ 蕴含门开（写 nil 与整块缺键同义）
		TempLua f("rt_om_fsr", R"lua(return { aa = "fsr", velocity = { object_motion = nil } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->aaWantsFsr() == true);
		CHECK(r->velocityObjectMotion == true);
	}
	{  // 反向：aa=taa 不蕴含（taa 不吃 motion vectors）
		TempLua f("rt_om_taa", R"lua(return { aa = "taa" })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->velocityObjectMotion == false);
	}
	{  // 显式 false 压过 fsr 蕴含：A/B 臂必须能在 fsr 下关掉对照
		TempLua f("rt_om_fsr_off", R"lua(return { aa = "fsr",
			velocity = { object_motion = false } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->velocityObjectMotion == false);
	}
	{  // 显式 true 压过 off 蕴含：老 A/B 臂（aa=off + 手动开）写法仍然有效
		TempLua f("rt_om_off_on", R"lua(return { aa = "off",
			velocity = { object_motion = true } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->velocityObjectMotion == true);
	}
	{  // 蕴含来源只能是 aaWantsFsr()，不是 velocityField：denoise_shape 不得顺带开物体速度
		TempLua f("rt_om_denoise", R"lua(return { aa = "off",
			rtgi = { realtime = true, restir = true, denoise_shape = true } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->velocityField == true);
		CHECK(r->velocityObjectMotion == false);
	}
	{  // 类型不匹配 = 未显式配置（同 readBoolKey 既有边界），落回 aa 蕴含，不静默关
		TempLua f("rt_om_bad_type", R"lua(return { aa = "fsr",
			velocity = { object_motion = "false" } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->velocityObjectMotion == true);
	}
}

TEST_CASE("runtime_config：rtgi 沸腾过滤两枚键已删除——写进 lua 也读不出，只剩未知键 lint 出声") {
	// 2026-11-13 删掉沸腾过滤（参考实现特有的 firefly 抑制，公开论文没有；判决 = scope cut，
	// 规格 §9 第 30 行）⟹ `RuntimeConfig` 不再有 `rtgiBoilingFilter` /
	// `rtgiBoilingFilterStrength` 两枚成员，`readRtgiBlock` 也不再读那两个键。
	//
	// 本用例钉的是**删除落到解析面**这件事，形状沿用本文件既有的"反向用例 + 阳性锚点"：
	//  ① 键表（`runtimeConfigKnownKeys()`，门 lint 与覆盖率断言的真相源）里没有那两个键名；
	//  ② 把它们写进 lua **不报错、也不产生任何效果**（`restir_history` 仍是默认 8 ⟹ 那两个键
	//     没有悄悄接回某个字段）；
	//  ③ `trace.read`（解析器实际问过的键）里没有它们，而 `trace.present`（文件里出现的键）
	//     里**有**——这正是未知键 lint 的输入，于是
	//  ④ 启动日志里逐条点名"未知键 'rtgi.boiling_filter'"。
	// ③④ 一起才有判别力：只钉 ① 的话，"键没有登记但也没人拦"这种半吊子状态照样绿。
	//
	// 变异红线：
	//  ① 有人把两个键加回键表 → 断言 ① 红（`runtimeConfigKnownKeys` 命中）。
	//  ② 有人把 `readBoolKey(rtgi, "boiling_filter", …)` 抄回解析器 → 卷宗里那句
	//     `trace.read` 命中（③ 红），而 **如果连成员一起接回来**，① 也会红（新键必须登记）。
	//  ③ 未知键 lint 被摘掉（collectPresentKeys / lintUnknownRuntimeKeys 不跑）→ ④ 红。
	const auto known = runtimeConfigKnownKeys();
	CHECK(std::ranges::find(known, "rtgi.boiling_filter") == known.end());
	CHECK(std::ranges::find(known, "rtgi.boiling_filter_strength") == known.end());
	// 阳性锚点：键表本身非空且仍含相邻的两个 restir 键（"表读空了"不许让上面两条恒真）。
	CHECK(std::ranges::find(known, "rtgi.restir_history") != known.end());
	CHECK(std::ranges::find(known, "rtgi.restir_spatial_radius") != known.end());

	LogTailer log;
	TempLua f("rt_boil_gone",
		R"lua(return { rtgi = { boiling_filter = false, boiling_filter_strength = 0.75 } })lua");
	RuntimeKeyTrace trace;
	auto r = loadRuntimeConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());   // 不 fail-fast：它就是两个没人读的键
	// ② 没有字段可读 ⟹ 钉"别的字段没被这两个键带偏"（默认值仍是 8，见上面那条默认档用例）。
	CHECK(r->rtgiRestirHistory == 8u);
	// ③ 解析器**没有问**这两个键（问过就会进 read），但文件里确实有（进 present）。
	CHECK(std::ranges::find(trace.read, "rtgi.boiling_filter") == trace.read.end());
	CHECK(std::ranges::find(trace.read, "rtgi.boiling_filter_strength") == trace.read.end());
	CHECK(std::ranges::find(trace.present, "rtgi.boiling_filter") != trace.present.end());
	CHECK(std::ranges::find(trace.present, "rtgi.boiling_filter_strength")
		!= trace.present.end());
	// ④ 未知键 lint 逐条点名（这是配置侧**唯一**的出声形态：删掉的键不会静默生效）。
	const std::string delta = log.delta();
	CHECK(hasUnknownKeyWarn(delta, "runtime", "rtgi.boiling_filter"));
	CHECK(hasUnknownKeyWarn(delta, "runtime", "rtgi.boiling_filter_strength"));
}

TEST_CASE("runtime_config：旧 nrd 键 → 显式迁移提示（映射表 + 日志点名新名，不静默别名）") {
	// 2026-12-09 纯改名：`rtgi.nrd_shape` / `rtgi.nrd_split_tail` → `rtgi.denoise_*`。
	// 裁决 = 硬改名 + 一次性明确提示（不做静默别名）：
	//  ① 迁移表把两个旧键映射到新键，新键与任意未知键不在表里（否则新键会被当旧键报）；
	//  ② 旧键写进 lua 不生效（字段仍是默认值）；
	//  ③ 启动日志点名「旧键已改名为新键」而不是泛泛的「未知键…拼错？」。
	CHECK(renamedRuntimeKey("rtgi.nrd_shape") == std::optional<std::string_view>{"rtgi.denoise_shape"});
	CHECK(renamedRuntimeKey("rtgi.nrd_split_tail")
		== std::optional<std::string_view>{"rtgi.denoise_split_tail"});
	CHECK_FALSE(renamedRuntimeKey("rtgi.denoise_shape").has_value());
	CHECK_FALSE(renamedRuntimeKey("rtgi.denoise_split_tail").has_value());
	CHECK_FALSE(renamedRuntimeKey("rtgi.typo").has_value());

	LogTailer log;
	TempLua f("rt_nrd_renamed",
		R"lua(return { rtgi = { nrd_shape = true, nrd_split_tail = true } })lua");
	RuntimeKeyTrace trace;
	auto r = loadRuntimeConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	const RuntimeConfig base{};
	CHECK(r->rtgiDenoiseShape == base.rtgiDenoiseShape);
	CHECK(r->rtgiDenoiseSplitTail == base.rtgiDenoiseSplitTail);
	CHECK(std::ranges::find(trace.present, "rtgi.nrd_shape") != trace.present.end());
	const std::string delta = log.delta();
	CHECK(delta.find("'rtgi.nrd_shape' 已改名为 'rtgi.denoise_shape'") != std::string::npos);
	CHECK(delta.find("'rtgi.nrd_split_tail' 已改名为 'rtgi.denoise_split_tail'") != std::string::npos);
}

TEST_CASE("runtime_config：rtgi.restir / sky_nee / history_fix 三键已删除——写进 lua 也读不出，只剩未知键 lint 出声") {
	// 2026-12-08 动态 RTGI 完全由 ReSTIR 承担、legacy 生产段退役 ⟹ `RuntimeConfig` 不再有
	// `rtgiRestir` / `rtgiSkyNee` / `rtgiHistoryFix` 三枚成员，`readRtgiBlock` 也不再读那三个键。
	// 判据形态逐字沿用上面沸腾过滤那条（键表 + 解析不生效 + trace.read/present + 未知键点名）。
	const auto known = runtimeConfigKnownKeys();
	for (const char* key : {"rtgi.restir", "rtgi.sky_nee", "rtgi.history_fix"})
		CHECK(std::ranges::find(known, key) == known.end());
	// 阳性锚点：键表本身非空且仍含同一块里的 restir_spatial 键（"表读空了"不许让上面三条恒真）。
	CHECK(std::ranges::find(known, "rtgi.restir_spatial") != known.end());

	LogTailer log;
	TempLua f("rt_rtgi_retired_keys",
		R"lua(return { rtgi = { restir = true, sky_nee = true, history_fix = false } })lua");
	RuntimeKeyTrace trace;
	auto r = loadRuntimeConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());   // 不 fail-fast：它们就是三个没人读的键
	// 别的字段没被这三个键带偏（空配置基线）。
	const RuntimeConfig base{};
	CHECK(r->rtgiRealtime == base.rtgiRealtime);
	CHECK(r->rtgiDenoiseShape == base.rtgiDenoiseShape);
	CHECK(r->rtgiDenoiseSplitTail == base.rtgiDenoiseSplitTail);
	// 解析器**没有问**这三个键（问过就会进 read），但文件里确实有（进 present）。
	for (const char* key : {"rtgi.restir", "rtgi.sky_nee", "rtgi.history_fix"}) {
		CHECK(std::ranges::find(trace.read, key) == trace.read.end());
		CHECK(std::ranges::find(trace.present, key) != trace.present.end());
	}
	// 未知键 lint 逐条点名（删掉的键不会静默生效）。
	const std::string delta = log.delta();
	for (const char* key : {"rtgi.restir", "rtgi.sky_nee", "rtgi.history_fix"})
		CHECK(hasUnknownKeyWarn(delta, "runtime", key));
}

TEST_CASE("runtime_config：spatial 邻居图案两枚键（默认 2/32 = 规格 §5.2 的默认档；显式覆盖读得出；无扁平键双读）") {
	// 被测 = readRtgiBlock 的 `rtgi["restir_spatial_samples"].asUint32()` +
	// `readFloatKey(rtgi, "restir_spatial_radius")`。形态先例逐字 = 上面 `restir_history` 那条
	//（缺块/缺键 = 保持成员默认，🔴 **不** fail-fast —— 本块的 restir_* 全是这个边界）。
	// 默认值出处 = 规格 §5.2 的 spatial 组
	//（`neighborCount = 2`、`neighborRadius = 32.0f`），**不是**本仓定的数。
	// 变异红线声明：
	//   ① 成员默认翻成 8 / 1（旧的固定 3×3 档）→ 「成员初始化」与「缺块回落」两条红
	//     （出厂 restir 关，所以这**不**动四枚逐位锚；红的是"标准默认档被换掉了"）。
	//   ② 解析器漏读键 / 键名打错 → 两条"显式覆盖"红。🔴 探针值刻意取**与默认不同**的那一侧
	//     （默认 2 就探 5、默认 32 就探 1.5），否则"键被忽略"与"键被读到"给出同一个数 = 假绿。
	//   ③ 加了扁平键双读兼容（顶层 restir_spatial_samples）→ 「顶层写什么都不发生」那条红。
	//   ④ radius 被误读成整数（`asUint32`）→ 1.5 那档读不出来 = 保默认 32 ⟹ ② 的红。
	//   ⑤ 合法域挪进配置层（在这里加校验）→ 本用例**不**判（判点在唯一消费点，见
	//     `test_restir_gi.cppm` 的合法域那条）；这里额外钉一条"越界值照样解析成功"，
	//     因为配置层一旦开始拦，RPC/直调那条路就没人管了（假防线）。
	{  // 成员初始化默认路径（不看 lua 文件）
		CHECK(RuntimeConfig{}.rtgiRestirSpatialSamples == 2u);
		CHECK(RuntimeConfig{}.rtgiRestirSpatialRadius == 32.0f);
	}
	{  // 缺块 = 出厂默认（两枚都是规格 §5.2 的默认档）
		TempLua f("rt_spatial_pat_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiRestirSpatialSamples == 2u);
		CHECK(r->rtgiRestirSpatialRadius == 32.0f);
	}
	{  // 块内键名命中：显式覆盖（探针值与默认不同）
		TempLua f("rt_spatial_pat_override",
			R"lua(return { rtgi = { restir_spatial_samples = 5, restir_spatial_radius = 1.5 } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiRestirSpatialSamples == 5u);
		CHECK(r->rtgiRestirSpatialRadius == 1.5f);   // 🔴 小数读得出来 ⟹ 不是被当整数截断
	}
	{  // 8 / 1 这一档**解析层照收**（配置层不拦，判点在构造期）。
	  // 🔴 但它**不是**旧的 3×3 档：归一化表乘 1 会把全部偏移截成 (0,0)，退化到"邻居=本像素"。
	  // 本用例只判"两枚键读得出来、不被拒"，**不**判它复现旧图案（那件事由
	  // `test_restir_gi.cppm` 的"半径 1 全退化"那条钉，理由写在那儿）。
		TempLua f("rt_spatial_pat_legacy", R"lua(return { rtgi = { restir_spatial = true, restir_spatial_samples = 8, restir_spatial_radius = 1 } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiRestirSpatial == true);
		CHECK(r->rtgiRestirSpatialSamples == 8u);
		CHECK(r->rtgiRestirSpatialRadius == 1.0f);
	}
	{  // 两枚键互不越界（反向半边）：只写一枚，另一枚必须**纹丝不动**停在默认
		TempLua f("rt_spatial_pat_half", R"lua(return { rtgi = { restir_spatial_samples = 3 } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiRestirSpatialSamples == 3u);
		CHECK(r->rtgiRestirSpatialRadius == 32.0f);
	}
	{  // **没有**扁平键的兼容双读（两个真相源 = 本项目反复登记的反模式）
		TempLua f("rt_spatial_pat_flat", R"lua(return { restir_spatial_samples = 5 })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiRestirSpatialSamples == 2u);
	}
	{  // 类型不对 = 保持默认、不报错（与 asUint32/readFloatKey 的边界逐字相同）
		TempLua f("rt_spatial_pat_badtype", R"lua(return { rtgi = { restir_spatial_samples = "two", restir_spatial_radius = "big" } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiRestirSpatialSamples == 2u);
		CHECK(r->rtgiRestirSpatialRadius == 32.0f);
	}
	{  // 🔴 越界值**照样解析成功**（配置层不拦 = 刻意的，判点在唯一消费点 RtgiRestirSpatial）
		// 这条钉的是"配置层没有偷偷长出一道校验"。真拦了会怎样：RPC / 直调绕过配置层，
		// 于是"配置层拦过"变成假防线，而合法域真正的权威判点反而没人认（两处可以各自判得不一样）。
		TempLua f("rt_spatial_pat_oob",
			R"lua(return { rtgi = { restir_spatial_samples = 0, restir_spatial_radius = -1 } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());   // 解析不拒
		CHECK(r->rtgiRestirSpatialSamples == 0u);   // 原样带出，由构造期拒启动并点名
		CHECK(r->rtgiRestirSpatialRadius == -1.0f);
	}
}

TEST_CASE("runtime_config：rtgi.denoise 十二枚（默认 = 搬走之前 shader 里的常数 + P3 两枚出厂 0 + "
	"P4a 两枚结构键 + P4b 一枚火点档 + P4c 一枚热载远处平台 + P4d 一枚热载衰减终点；"
	"类型错/越界/NaN 逐条点名拒）") {
	// 被测 = `runtime_config_failfast.cppm::readRtgiDenoiseBlock`。它与本文件上面那组 rtgi 调参
	// 用例（`restir_spatial_*` / `restir_history`）的**边界刻意相反**：那边钉"越界照样解析成功、
	// 由唯一消费点拒"，这边钉"越界必须解析失败并点名"。两条决定为什么不矛盾 →
	// `RtgiDenoiseTuning` 声明处那条 🔴（一句话：那几枚的构造期本来还要按值做资源决定，本块
	// 四枚的全部消费者就是 push 填值处 ⟹ 解析期就是唯一那一层）。
	// 变异红线（逐条都是"改了谁会响"）：
	//   ① 成员默认被改（任何一枚）→ 「成员初始化」「缺块回落」「出厂 lua == 成员默认」三条红
	//   ② 解析器漏读某枚键，或键名↔字段接错 → 「逐枚命中」红（探针值**逐枚不同**，
	//      并且都取与默认不同的一侧，否则"键被忽略"与"键被读到"给同一个数 = 假绿）
	//   ③ 值域判据被删或被改成夹取 → 五条"必须拒"的用例红
	//   ④ 交叉判据（fast ≤ slow）删掉 → 「交叉越界」那条红
	//   ⑤ 出厂 lua 少写一行，或写了个与成员默认不同的值 → 「出厂 == 默认」那条红
	//      （🔴 这条是本刀唯一的"两份真相"钉子：四枚**必须**写在出厂配置里，否则
	//        `tools/smoke.py --set` 的"键命中恰好 1 次"护栏直接 FAIL = 覆写不了 = 扫不了档）
	//   ⑥ 加了扁平键双读（顶层 slow_history）→ 「扁平键不算」那条红
	//   ⑦ 键名只登记一处（`kRuntimeKeys`）：本用例**不抄一份键名清单**，"在场"判据的键名
	//      是从 `runtimeConfigKnownKeys()` 里按前缀筛出来的（筛出的**条数** = 7 也是判据；
	//      P3 起两枚 `confidence_extra*` 也在同一张表里，少登记一行当场红）。
	//      解析器 ↔ 键表的双向对账由既有的「债-11 runtime 覆盖率护栏」做（点分名走精确成员，
	//      子表在射程内），本用例不重造那条。
	{  // 成员初始化默认路径（不看任何 lua 文件）= 搬进配置之前 shader 里那四个数
		const RuntimeConfig def{};
		CHECK(def.rtgiDenoise.slowHistory == 12.0f);
		CHECK(def.rtgiDenoise.fastHistory == 6.0f);
		CHECK(def.rtgiDenoise.clipGamma == 2.0f);
		CHECK(def.rtgiDenoise.sigmaLuma == 1.0f);
		// P1.5 第五枚：**出厂默认 1.0 = 恒等**（语义 → `RtgiDenoiseTuning::hitdistMeterScale`）。
		// 2026-11-17 世界单位归一到米（`docs/world_units_plan.md`）之后 s 的定义「引擎单位/真实米」
		// 自己就是 1 ⟹ 标准档逐字回来。**旧默认 0.01 是"1 单位 ≈ 100 m"那把微缩尺的抵消项，
		// 尺子换了就必须撤**——留着 = 抵消叠两次、分母小 100 倍（比压扁更糟）。
		// ⚠ 本枚仍**不属于**"默认值 == 搬走前的 shader 常数"那一族（那四枚是）：它的默认值就是
		// 标准档恒等值，判点另在 op26 的 s=1 那批期望值 + 下面那条「出厂 lua == 空配置」。
		CHECK(def.rtgiDenoise.hitdistMeterScale == 1.0f);
		// 🔴 P3（2026-11-18）第六、七枚：**两枚出厂默认都必须是 0.0**，且这里要**显式钉住**。
		// 为什么 0 这一档必须有用例（它和"键没读"给出同一个数）：0 = 慢历史帽子逐位等于
		// `slow_history` ⟹ 门关 / 出厂 / 外部三档的逐位锚与"置信度整条没接"的画面**完全相同**。
		// 所以读取通路**不能**由这两枚证（下面用非 0 探针值证），本条只证"出厂态 = 帽子不加"。
		CHECK(def.rtgiDenoise.confidenceExtra == 0.0f);
		// 🔴 P4c 第八枚的出厂默认必须是 **0.0**，理由与上面两枚同一条（0 = 远处不做空间滤波
		//   ⟹ 出厂画面与"这枚键整条没接"给出**同一个数**）：所以读取通路不能由它证（下面用非 0
		//   探针证），本条只证"出厂态 = 远处不滤"，而 p4c 的逐位锚（出厂 `d540764a…` 与 P4b 的
		//   F1 档）全部落在这个数上。
		// 🔴 P4d 第九枚的出厂默认必须是 **30.0**（= P4c 写死在 shader 里的那个端点）。
		// 为什么这枚与上面那三枚"默认 = 出厂不生效"的 0 不同：端点没有"关掉"的取值（> 12 才合法，
		//   而地板高度为 0 时端点根本没人看）⟹ 它的默认值语义 = "与 P4c 逐字同式"，是**交付锚**
		//   （p4c 的 A25 归档、出厂截图锚 d540764a… 都吃它）。默认漂一个数 = 远处权重整体变 =
		//   三枚逐位锚当场红，但这条 CHECK 让它在**没有 GPU 的毫秒级**就红，且点名是哪个字段。
	}
	{  // 缺块 / 缺 rtgi 整块 = 成员默认（门关档的三枚逐位锚吃的就是这四个数）
		TempLua f("rt_denoise_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDenoise.slowHistory == 12.0f);
		CHECK(r->rtgiDenoise.fastHistory == 6.0f);
		CHECK(r->rtgiDenoise.clipGamma == 2.0f);
		CHECK(r->rtgiDenoise.sigmaLuma == 1.0f);
		CHECK(r->rtgiDenoise.hitdistMeterScale == 1.0f);  // 归一到米后 = 恒等（旧 0.01 已作废）
		CHECK(r->rtgiDenoise.confidenceExtra == 0.0f);
	}
	{  // 只有块、块里空 = 同样全默认（"写了 denoise = {}"不该把任何一枚变成 0）
		TempLua f("rt_denoise_emptyblock", "return { rtgi = { denoise = {} } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDenoise.slowHistory == 12.0f);
		CHECK(r->rtgiDenoise.sigmaLuma == 1.0f);
		CHECK(r->rtgiDenoise.hitdistMeterScale == 1.0f);    // 空块也不许把它变成 0（0 = 整屏判成命中无穷远）
		// 这两枚**恰好相反**：空块必须让它们保持 0（写成非 0 = 出厂就多拖影，而分通道档之外没人读）
		CHECK(r->rtgiDenoise.confidenceExtra == 0.0f);
	}
	{  // 逐枚命中（各枚值**互不相同**且都与默认不同 ⟹ 键名↔字段的接错当场红）
		TempLua f("rt_denoise_hit",
			"return { rtgi = { denoise = { slow_history = 20, fast_history = 3, "
			"clip_gamma = 1.5, sigma_luma = 0.5, hitdist_meter_scale = 0.25, "
			"confidence_extra = 0.75, "
			"} } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDenoise.slowHistory == 20.0f);
		CHECK(r->rtgiDenoise.fastHistory == 3.0f);
		CHECK(r->rtgiDenoise.clipGamma == 1.5f);     // 🔴 小数读得出来 ⟹ 没被当整数截断
		CHECK(r->rtgiDenoise.sigmaLuma == 0.5f);
		CHECK(r->rtgiDenoise.hitdistMeterScale == 0.25f);   // 与默认 1.0 不同 ⟹ 接错字段当场红
		// 🔴 这两枚的探针值**互不相同**且都 ≠ 默认 0.0：两枚的键名只差后缀 `_spec`，
		//   接错（`_spec` 读到非 spec 字段）在本用例就红，而现场是"diffuse 的帽子按 spec 的键加"
		//   ——两路同一个 alpha 却各自不同的帽子，正是 §15.4 那条要避的形态。
		CHECK(r->rtgiDenoise.confidenceExtra == 0.75f);
		// P4c 第八枚的探针值 = 0.4（与上面七枚的探针都不同、也与默认 0 不同 ⟹ 接到别的字段
		// 当场红）。它同时是"这枚键真的走 readStrictDoubleKey"的证据：在值域 [0,1] 之内、又是小数。
		// P4d 第九枚的探针值 = **55.5**：与其余八枚的探针都不同、也与自己的默认 30 不同
		//   后缀、又都住在同一个块里，是本块最容易接错的一对。55.5 同时是"合法域 > 12 且
		//   不封顶"的证据：它既 > 12（该收）也 > 30（出厂档之上照样收，钳制会把这一档记成 30）。
	}
	{  // 合法边界**不误拒**：帽子 = 1（快历史退化成本帧透传 = 消融档）、快 == 慢
		TempLua f("rt_denoise_edges",
			"return { rtgi = { denoise = { slow_history = 1, fast_history = 1 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDenoise.slowHistory == 1.0f);
		CHECK(r->rtgiDenoise.fastHistory == 1.0f);
		TempLua g("rt_denoise_equal",
			"return { rtgi = { denoise = { slow_history = 4, fast_history = 4 } } }\n");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->rtgiDenoise.fastHistory == 4.0f);
	}
	{  // 🔴 **出厂 lua 写出的四枚 == C++ 成员默认**（用户 2026-11-17 补的硬约束）
	  // 为什么必然有两份：`--set` 走 `patch_lua`，判据是"键命中恰好 1 次"，键不在场就覆写不了
	  // ⟹ 四枚**必须**写进出厂配置才扫得动档。一写出来就是两份数，所以必须钉相等。
	  // 判据形态：不抄字面量——"出厂文件解析出来的"与"空配置解析出来的（= 成员默认）"逐字段比；
	  // 反向半边（"四行都真的在场"）由下面的 present 计数钉住，否则两条相等是**空对空**的假绿。
	  // CWD 依赖与本文件 LogTailer 同一条既有事实（`just test` 在仓库根跑，能读到 configs/）。
		auto textOpt = Knodax::file_io::readText("configs/runtime.lua");
		REQUIRE_MESSAGE(textOpt.has_value(), "读不到 configs/runtime.lua（CWD 不是仓库根？）");
		const std::string& text = *textOpt;
		TempLua shipped("rt_denoise_shipped", text);   // 换到临时路径 = 走同一条 loader
		auto a = loadRuntimeConfig(shipped.pathStr());
		REQUIRE(a.has_value());
		TempLua b("rt_denoise_blank", "return {}\n");
		auto blank = loadRuntimeConfig(b.pathStr());
		REQUIRE(blank.has_value());
		CHECK(a->rtgiDenoise.slowHistory == blank->rtgiDenoise.slowHistory);
		CHECK(a->rtgiDenoise.fastHistory == blank->rtgiDenoise.fastHistory);
		CHECK(a->rtgiDenoise.clipGamma == blank->rtgiDenoise.clipGamma);
		CHECK(a->rtgiDenoise.sigmaLuma == blank->rtgiDenoise.sigmaLuma);
		CHECK(a->rtgiDenoise.hitdistMeterScale == blank->rtgiDenoise.hitdistMeterScale);
		CHECK(a->rtgiDenoise.confidenceExtra == blank->rtgiDenoise.confidenceExtra);
		// P4a 的两枚是 `RuntimeConfig` 上的结构键（不在 `rtgiDenoise` 那个热载块里），
		// 但同住 `rtgi.denoise` 这个 Lua 块 ⟹ 出厂 lua 与成员默认同样必须相等。
		// 键名从**键表**筛（本用例不另抄一份名单）；筛出的条数 = 4 就是"四枚都登记了"的判据。
		const auto known = runtimeConfigKnownKeys();
		std::vector<std::string> children;
		for (const auto& k : known)
			if (k.rfind("rtgi.denoise.", 0) == 0)
				children.push_back(k.substr(std::string_view{"rtgi.denoise."}.size()));
		// 🔴 这条**条数**判据同时是"用户要求不再加旋钮"的机器守卫：本块每多一枚键都要在这里
			// 明写一次并说明它是什么（P4b 的火点**阈值/窗口**就没进来 —— 它们住 shader）。
		// 🔴 这条**条数**判据同时是"用户要求不加旋钮"的机器守卫：本块每多一枚键都得在这里明写
		//   它是什么。债-204 之后只剩六枚可热载数（spec / 湿面滤波那三枚连同 `wet_far_*` 已删）。
		CHECK_MESSAGE(children.size() == 6u,
			"已知键表里 `rtgi.denoise.` 前缀的子键有 " << children.size() << " 条（须 6 = "
			"原五枚 + confidence_extra = 热载六枚；债-204 摘掉 spec 链与湿面滤波三枚键）");
		for (const auto& child : children) {
			// 只认**非注释行**行首的 `child =`：本仓注释里满是键名与**旧值**，
			// 数注释行会把"那行被注释掉了"读成"键在场"（`luaValue` 的同一条教训）。
			// 逐行扫描自己写（不引 <sstream>）：本文件的 GMF 里没有它，而为一条测试判据
			// 加 STL 头 = 往 AGENTS 那条"缺名去补 kdxstd"的纪律里插例外。
			bool present = false;
			for (size_t at = 0; at < text.size() && !present;) {
				size_t eol = text.find('\n', at);
				if (eol == std::string::npos)
					eol = text.size();
				const std::string_view line = std::string_view{text}.substr(at, eol - at);
				at = eol + 1;
				const size_t b2 = line.find_first_not_of(" \t");
				if (b2 == std::string_view::npos || line.compare(b2, 2, "--") == 0)
					continue;
				if (line.compare(b2, child.size(), child) != 0)
					continue;
				size_t c = b2 + child.size();
				while (c < line.size() && (line[c] == ' ' || line[c] == '\t'))
					++c;
				present = c < line.size() && line[c] == '=';
			}
			CHECK_MESSAGE(present, "configs/runtime.lua 的 rtgi.denoise 里没有 `" << child
				<< "` 这一行（缺行 = 键表登记了但出厂不写 ⟹ `--set` 覆写不了它，"
				          "而上面那四条相等是空对空）");
		}
	}
	{  // 越界：帽子 < 1（含 0 与负值）→ 拒，并点名键
		TempLua f("rt_denoise_slow0", "return { rtgi = { denoise = { slow_history = 0 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("rtgi.denoise.slow_history") != std::string::npos);
		TempLua g("rt_denoise_fastneg", "return { rtgi = { denoise = { fast_history = -3 } } }\n");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE_FALSE(r2.has_value());
		CHECK(r2.error().message.find("rtgi.denoise.fast_history") != std::string::npos);
	}
	{  // 越界：γ / K = 0 或负（这两枚的 0 是"让那条判据整条消失"，不是消融档）→ 拒
		TempLua f("rt_denoise_gamma0", "return { rtgi = { denoise = { clip_gamma = 0 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("rtgi.denoise.clip_gamma") != std::string::npos);
		TempLua g("rt_denoise_kneg", "return { rtgi = { denoise = { sigma_luma = -0.5 } } }\n");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE_FALSE(r2.has_value());
		CHECK(r2.error().message.find("rtgi.denoise.sigma_luma") != std::string::npos);
		// P1.5 第五枚：0 与负**都**拒。这不是凑数的两条——f 里 3·s 塌成 0 之后，`abs(viewZ)`
		// 那一项在近处也接近 0 ⟹ 分母被 `max(f, 1e-6)` 兜住 ⟹ 整屏判成"命中无穷远"，与"忘了接
		// 米刻度"在画面上长得一样（负数还会先过一遍 max 才落到同一个 1e-6）。后果读数见 op26 ⑩(h)。
		TempLua m0("rt_denoise_meter0", "return { rtgi = { denoise = { hitdist_meter_scale = 0 } } }\n");
		auto r3 = loadRuntimeConfig(m0.pathStr());
		REQUIRE_FALSE(r3.has_value());
		CHECK(r3.error().message.find("rtgi.denoise.hitdist_meter_scale") != std::string::npos);
		TempLua m1("rt_denoise_meterneg",
			"return { rtgi = { denoise = { hitdist_meter_scale = -0.01 } } }\n");
		auto r4 = loadRuntimeConfig(m1.pathStr());
		REQUIRE_FALSE(r4.has_value());
		CHECK(r4.error().message.find("rtgi.denoise.hitdist_meter_scale") != std::string::npos);
		// 🔴 合法档**必须读一个与默认不同的数**才算证明"读得进"。
		//    2026-11-17 世界归一到米（docs/world_units_plan.md）之后**默认就是 1.0**，原来这条
		//    写 1.0 已退化成**恒真**（写与不写都读出 1.0 ⟹ 键名接错、字段漏赋值都测不出来）
		//    ⟹ 读取通路改由 0.25 那档证（与默认 1.0、被拒的 0 与 −0.01 全都不同）。
		TempLua m2b("rt_denoise_meterread",
			"return { rtgi = { denoise = { hitdist_meter_scale = 0.25 } } }\n");
		auto r5b = loadRuntimeConfig(m2b.pathStr());
		REQUIRE(r5b.has_value());
		CHECK(r5b->rtgiDenoise.hitdistMeterScale == 0.25f);
		// 1.0 = 恒等档（= 现在的默认）：只钉"解析器不拒它"，**不**当读取通路的证据。
		TempLua m2c("rt_denoise_meterident",
			"return { rtgi = { denoise = { hitdist_meter_scale = 1.0 } } }\n");
		auto r5c = loadRuntimeConfig(m2c.pathStr());
		REQUIRE(r5c.has_value());
		CHECK(r5c->rtgiDenoise.hitdistMeterScale == 1.0f);
	}
	{  // 🔴 P3 两枚的值域：**0 合法**（出厂态 = 帽子不加），**负值拒**。
	  // 为什么负值必须拒而不是夹到 0：负的 extra 会把帽子压到 `slow_history` **以下** ——
	  // 那既不是"更快遗忘"的干净档（`1/n` 的 n 会被一个与历史无关的数截断，稳态帧数随 conf
	  // 漂），又与快历史帽子（`fast_history`，不吃 conf）解耦失效：`slowCap < fastLen` 时
	  // 慢历史反而比它的裁剪界更短，双速那条"界必须不短于被约束者"的前提没了。
	  // ⚠ 合法档这里**只能**读非 0 的值（0 与"没读"同数 ⟹ 恒真，上面 hitdist 那条注释讲的
	  //   正是这个坑），负值/NaN 各点名一次。
		TempLua a0("rt_denoise_extra0", "return { rtgi = { denoise = { confidence_extra = 0 } } }\n");
		auto r0 = loadRuntimeConfig(a0.pathStr());
		REQUIRE_MESSAGE(r0.has_value(), "extra = 0 被拒 = 出厂那一档本身就解析不过");
		CHECK(r0->rtgiDenoise.confidenceExtra == 0.0f);
		TempLua a2("rt_denoise_extraneg",
			"return { rtgi = { denoise = { confidence_extra = -0.5 } } }\n");
		auto r2 = loadRuntimeConfig(a2.pathStr());
		REQUIRE_FALSE(r2.has_value());
		CHECK(r2.error().message.find("rtgi.denoise.confidence_extra") != std::string::npos);
		TempLua a4("rt_denoise_extranan",
			"return { rtgi = { denoise = { confidence_extra = 0/0 } } }\n");
		auto r4 = loadRuntimeConfig(a4.pathStr());
		REQUIRE_FALSE(r4.has_value());
		CHECK(r4.error().message.find("rtgi.denoise.confidence_extra") != std::string::npos);
		
	}


	{  // NaN / inf → 拒（这两路都是"一路进 push 污染整张历史"，比笔误更坏）
		TempLua f("rt_denoise_nan", "return { rtgi = { denoise = { slow_history = 0/0 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("rtgi.denoise.slow_history") != std::string::npos);
		TempLua g("rt_denoise_inf", "return { rtgi = { denoise = { clip_gamma = 1e400 } } }\n");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE_FALSE(r2.has_value());
		CHECK(r2.error().message.find("rtgi.denoise.clip_gamma") != std::string::npos);
		// double 有限但**收窄成 float 会 inf**的那一档：判点必须在解析期（shader 侧没第二次机会）
		TempLua h("rt_denoise_floatinf", "return { rtgi = { denoise = { sigma_luma = 1e39 } } }\n");
		auto r3 = loadRuntimeConfig(h.pathStr());
		REQUIRE_FALSE(r3.has_value());
		CHECK(r3.error().message.find("rtgi.denoise.sigma_luma") != std::string::npos);
	}


	{  // 交叉判据：快历史帽子 > 慢历史 → 拒，且消息**同时点名两枚**（只写一枚会让人去改错的那一枚）
		TempLua f("rt_denoise_cross",
			"return { rtgi = { denoise = { fast_history = 30 } } }\n");  // 慢侧走成员默认 12
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("fast_history") != std::string::npos);
		CHECK(r.error().message.find("slow_history") != std::string::npos);
	}
	{  // 类型错 = 启动失败点名键（🔴 与 `readFloatKey` 那条"静默当键缺失"的宽容边界**相反**）
	  // 实测过的失效形态：`asDouble()` 在值是字符串时给 nullopt，与"键不存在"不可分 ⟹
	  // `slow_history = "12"` 会跑在默认档上而 errors=0 —— 扫参表里那一档**根本没跑**。
		TempLua f("rt_denoise_badtype",
			"return { rtgi = { denoise = { slow_history = \"12\" } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("rtgi.denoise.slow_history") != std::string::npos);
		CHECK(r.error().message.find("number") != std::string::npos);
	}
	{  // 反向半边（常炸的 fail-fast = 被静音的 fail-fast）：合法文件不误拒 + 块外其余键照旧生效
		TempLua f("rt_denoise_okmixed",
			"return { headless = true, rtgi = { denoise_shape = true, denoise = { slow_history = 8 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->headless == true);
		CHECK(r->rtgiDenoiseShape == true);
		CHECK(r->rtgiDenoise.slowHistory == 8.0f);
		CHECK(r->rtgiDenoise.fastHistory == 6.0f);   // 没写的那枚原样停在默认
	}
	{  // **没有**扁平键的兼容双读（两个真相源 = 本仓反复登记的反模式）
		TempLua f("rt_denoise_flat", "return { slow_history = 4 }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDenoise.slowHistory == 12.0f);
	}
	{  // 块内拼错的键**真的打出 warn**（下钻两层在此生效；`rtgi.denoise` 是键表声明过前缀的块）
		LogTailer log;
		TempLua f("rt_denoise_typo",
			"return { rtgi = { denoise = { slow_histry = 4, slow_history = 9 } } }\n");
		RuntimeKeyTrace trace;
		auto r = loadRuntimeConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		const std::string delta = log.delta();
		CHECK(hasUnknownKeyWarn(delta, "runtime", "rtgi.denoise.slow_histry"));
		CHECK(r->rtgiDenoise.slowHistory == 9.0f);   // 拼错的那条不生效，正确那条生效
		// 反向：正确键不被喊（带闭引号精确匹配，不被 slow_histry 那行的前缀命中）
		CHECK(delta.find("未知键 'rtgi.denoise.slow_history'") == std::string::npos);
	}
}

TEST_CASE("runtime_config：fsr 嵌套块（缺块 = true/true 设计点；显式命中；无扁平键双读）") {
	// 缺块默认 = true/true = FSR 设计点。变异红线：默认翻成 false/false → 本条红（出厂态
	// 静默从「vendor 累积历史 + 抖动」换成「纯空间放大」= 换了一档，而配置里一个字都没改）。
	{
		TempLua f("rt_fsr_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->fsrTemporal == true);
		CHECK(r->fsrJitter == true);
	}
	{  // 块内键名命中（temporal / jitter）。变异红线：键名打错 → 回落默认 → 本条红。
		TempLua f("rt_fsr_off", R"lua(return { fsr = { temporal = false, jitter = false } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->fsrTemporal == false);
		CHECK(r->fsrJitter == false);
	}
	{  // 只写一枚 = 另一枚保持默认（块内逐键可选，不是整块覆盖）
		TempLua f("rt_fsr_half", R"lua(return { fsr = { temporal = false } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->fsrTemporal == false);
		CHECK(r->fsrJitter == true);
	}
	{  // **没有**扁平键的兼容双读（两个真相源 = 本项目反复登记的反模式）：顶层写
	  // fsr_temporal 必须**什么都不发生**，否则旧键与新块并存 = 静默用哪个说不清。
		TempLua f("rt_fsr_flat", R"lua(return { fsr_temporal = false, fsr_jitter = false })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->fsrTemporal == true);
		CHECK(r->fsrJitter == true);
	}
}

TEST_CASE("runtime_config：fsr.tunables 表五枚运行期旋钮（阶段 5）——缺表=vendor 基线、逐字段命中、严格 fail-fast") {
	// 被测 = runtime_config_failfast.cppm::readFsrTuningBlock（+ 既有 readFsrBlock 的同块共存）。
	// 形态（用户 2026-12-31 裁决）= 可选嵌套表 `fsr.tunables = { ... }`，不再接受平铺旧键
	// `fsr.velocity_factor` 等（双真相源）。表结构可直接序列化/反序列化（训练输出 dump 的
	// `return { ... }`）；字段名 snake_case ↔ `/state`/C++ camelCase 映射不变。
	// 变异红线：
	//   ① 任一成员默认改数 → 「成员初始化」「缺表/空表回落」红；
	//   ② 解析器漏读某枚 / 键名接错 → 「逐枚命中」（五枚探针值互不相同且与默认不同）红；
	//   ③ 去掉 unknown/bad-type/非表/NaN/inf/float 溢出/越域/平铺旧键任一条 → 对应 fail-fast 用例红；
	//   ④ 键表漏登记 → 债-11 runtime 覆盖率护栏红（本用例也钉 known 含表名 + 五枚子键）。
	const RuntimeConfig def{};
	const FsrTuning base = def.fsrTuning;
	CHECK(base.sharpness == 0.2f);
	CHECK(base.velocityFactor == 1.0f);
	CHECK(base.reactivenessScale == 1.0f);
	CHECK(base.shadingChangeScale == 1.0f);
	CHECK(base.accumulationAddedPerFrame == 1.0f / 3.0f);
	CHECK(base.minDisocclusionAccumulation == -1.0f / 3.0f);
	{
		const auto known = runtimeConfigKnownKeys();
		for (const char* k : {"fsr.tunables", "fsr.tunables.sharpness",
				"fsr.tunables.velocity_factor",
				"fsr.tunables.reactiveness_scale", "fsr.tunables.shading_change_scale",
				"fsr.tunables.accumulation_added_per_frame",
				"fsr.tunables.min_disocclusion_accumulation"})
			CHECK(std::ranges::find(known, k) != known.end());
		// 反向：平铺旧键不许留在键表里（否则未知键 lint 会静默放行）
		for (const char* k : {"fsr.velocity_factor", "fsr.reactiveness_scale",
				"fsr.shading_change_scale", "fsr.accumulation_added_per_frame",
				"fsr.min_disocclusion_accumulation"})
			CHECK(std::ranges::find(known, k) == known.end());
	}
	{  // 缺块 / 空块 / 缺 tunables 表 / 空 tunables 表 = 全默认（含 temporal/jitter 的 true/true 设计点不被带偏）
		TempLua f("rt_fsr_tun_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->fsrTuning.sharpness == base.sharpness);
		CHECK(r->fsrTuning.velocityFactor == base.velocityFactor);
		CHECK(r->fsrTuning.reactivenessScale == base.reactivenessScale);
		CHECK(r->fsrTuning.shadingChangeScale == base.shadingChangeScale);
		CHECK(r->fsrTuning.accumulationAddedPerFrame == base.accumulationAddedPerFrame);
		CHECK(r->fsrTuning.minDisocclusionAccumulation == base.minDisocclusionAccumulation);
		CHECK(r->fsrTemporal == true);
		CHECK(r->fsrJitter == true);
		for (const char* src : {"return { fsr = {} }\n",
				"return { fsr = { temporal = true, jitter = true } }\n",
				"return { fsr = { tunables = {} } }\n",
				"return { fsr = { tunables = { velocity_factor = nil } } }\n"}) {
			TempLua g("rt_fsr_tun_empty", src);
			auto r2 = loadRuntimeConfig(g.pathStr());
			REQUIRE(r2.has_value());
			CHECK(r2->fsrTuning.sharpness == base.sharpness);
			CHECK(r2->fsrTuning.velocityFactor == base.velocityFactor);
			CHECK(r2->fsrTuning.reactivenessScale == base.reactivenessScale);
			CHECK(r2->fsrTuning.shadingChangeScale == base.shadingChangeScale);
			CHECK(r2->fsrTuning.accumulationAddedPerFrame == base.accumulationAddedPerFrame);
			CHECK(r2->fsrTuning.minDisocclusionAccumulation == base.minDisocclusionAccumulation);
			CHECK(r2->fsrTemporal == true);
			CHECK(r2->fsrJitter == true);
		}
	}
	{  // 五枚逐字段命中（探针值互不相同且都与默认不同）+ 与同块 temporal/jitter 共存
		TempLua f("rt_fsr_tun_hit", R"lua(return { fsr = {
			temporal = false, jitter = false,
			tunables = {
				sharpness = 0.4, velocity_factor = 0.25, reactiveness_scale = 2.0,
				shading_change_scale = 3.0, accumulation_added_per_frame = 0.5,
				min_disocclusion_accumulation = -0.75,
			} } })lua");
		RuntimeKeyTrace trace;
		auto r = loadRuntimeConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(r->fsrTuning.sharpness == 0.4f);
		CHECK(r->fsrTuning.velocityFactor == 0.25f);
		CHECK(r->fsrTuning.reactivenessScale == 2.0f);
		CHECK(r->fsrTuning.shadingChangeScale == 3.0f);
		CHECK(r->fsrTuning.accumulationAddedPerFrame == 0.5f);
		CHECK(r->fsrTuning.minDisocclusionAccumulation == -0.75f);
		CHECK(r->fsrTemporal == false);
		CHECK(r->fsrJitter == false);
		// 键轨迹/未知键 lint 走嵌套表结构：present 采集会下钻到 fsr.tunables 子键
		CHECK(std::ranges::find(trace.present, "fsr.tunables") != trace.present.end());
		CHECK(std::ranges::find(trace.present, "fsr.tunables.velocity_factor")
			!= trace.present.end());
		CHECK(std::ranges::find(trace.present, "fsr.velocity_factor")
			== trace.present.end());
	}
	{  // 只写一枚 = 其余保持默认（表内逐字段可选，不是整表覆盖）
		TempLua f("rt_fsr_tun_half",
			"return { fsr = { tunables = { velocity_factor = 0.5 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->fsrTuning.velocityFactor == 0.5f);
		CHECK(r->fsrTuning.sharpness == base.sharpness);
		CHECK(r->fsrTuning.reactivenessScale == base.reactivenessScale);
		CHECK(r->fsrTuning.shadingChangeScale == base.shadingChangeScale);
		CHECK(r->fsrTuning.accumulationAddedPerFrame == base.accumulationAddedPerFrame);
		CHECK(r->fsrTuning.minDisocclusionAccumulation == base.minDisocclusionAccumulation);
	}
	{  // 合法边界（消融档）不误拒：0 / 1 / -1 都是合法档
		TempLua f("rt_fsr_tun_edges", R"lua(return { fsr = { tunables = {
			velocity_factor = 0, reactiveness_scale = 0, shading_change_scale = 0,
			accumulation_added_per_frame = 1, min_disocclusion_accumulation = -1 } } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->fsrTuning.velocityFactor == 0.0f);
		CHECK(r->fsrTuning.reactivenessScale == 0.0f);
		CHECK(r->fsrTuning.shadingChangeScale == 0.0f);
		CHECK(r->fsrTuning.accumulationAddedPerFrame == 1.0f);
		CHECK(r->fsrTuning.minDisocclusionAccumulation == -1.0f);
		TempLua g("rt_fsr_tun_upper",
			"return { fsr = { tunables = { velocity_factor = 1, min_disocclusion_accumulation = 1 } } }\n");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->fsrTuning.velocityFactor == 1.0f);
		CHECK(r2->fsrTuning.minDisocclusionAccumulation == 1.0f);
	}
	{  // 表内未知字段 = 启动 fail-fast 点名（不是静默忽略）
		TempLua f("rt_fsr_tun_unknown",
			"return { fsr = { tunables = { velocity_factro = 0.5 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("fsr.tunables.velocity_factro") != std::string::npos);
		CHECK(r.error().message.find("not a known key") != std::string::npos);
	}
	{  // 平铺旧键 = 拒绝（避免双真相源）：点名 fsr.<旧键> 并指出搬到 tunables 表
		for (const char* flat : {"velocity_factor", "reactiveness_scale",
				"shading_change_scale", "accumulation_added_per_frame",
				"min_disocclusion_accumulation"}) {
			const std::string src = std::string{"return { fsr = { "} + flat + " = 0.5 } }\n";
			TempLua f("rt_fsr_tun_flat", src);
			RuntimeKeyTrace trace;
			auto r = loadRuntimeConfig(f.pathStr(), &trace);
			REQUIRE_FALSE(r.has_value());
			CHECK(r.error().message.find(std::string{"fsr."} + flat) != std::string::npos);
			CHECK(r.error().message.find("fsr.tunables") != std::string::npos);
			// lint 采集侧也认它在 fsr 块里出现（未知键 warn / fail-fast 两侧都不放行）
			CHECK(std::ranges::find(trace.present, std::string{"fsr."} + flat)
				!= trace.present.end());
		}
	}
	{  // 坏类型 / 非表 / 非有限 / 越域 → 启动 fail-fast 并点名 fsr.tunables.<key>
		TempLua a("rt_fsr_tun_badtype",
			"return { fsr = { tunables = { velocity_factor = \"0.5\" } } }\n");
		auto ra = loadRuntimeConfig(a.pathStr());
		REQUIRE_FALSE(ra.has_value());
		CHECK(ra.error().message.find("fsr.tunables.velocity_factor") != std::string::npos);
		CHECK(ra.error().message.find("number") != std::string::npos);
		TempLua b("rt_fsr_tun_nontable", "return { fsr = 3 }\n");
		auto rb = loadRuntimeConfig(b.pathStr());
		REQUIRE_FALSE(rb.has_value());
		CHECK(rb.error().message.find("fsr must be a table") != std::string::npos);
		TempLua b2("rt_fsr_tun_tunablesnontable", "return { fsr = { tunables = 3 } }\n");
		auto rb2 = loadRuntimeConfig(b2.pathStr());
		REQUIRE_FALSE(rb2.has_value());
		CHECK(rb2.error().message.find("fsr.tunables must be a table") != std::string::npos);
		TempLua c("rt_fsr_tun_nan",
			"return { fsr = { tunables = { min_disocclusion_accumulation = 0/0 } } }\n");
		auto rc = loadRuntimeConfig(c.pathStr());
		REQUIRE_FALSE(rc.has_value());
		CHECK(rc.error().message.find("fsr.tunables.min_disocclusion_accumulation") != std::string::npos);
		TempLua d("rt_fsr_tun_inf",
			"return { fsr = { tunables = { reactiveness_scale = 1e400 } } }\n");
		auto rd = loadRuntimeConfig(d.pathStr());
		REQUIRE_FALSE(rd.has_value());
		CHECK(rd.error().message.find("fsr.tunables.reactiveness_scale") != std::string::npos);
		TempLua e("rt_fsr_tun_floatinf",
			"return { fsr = { tunables = { shading_change_scale = 1e39 } } }\n");
		auto re = loadRuntimeConfig(e.pathStr());
		REQUIRE_FALSE(re.has_value());
		CHECK(re.error().message.find("fsr.tunables.shading_change_scale") != std::string::npos);
		TempLua g("rt_fsr_tun_range",
			"return { fsr = { tunables = { velocity_factor = 1.5 } } }\n");
		auto rg = loadRuntimeConfig(g.pathStr());
		REQUIRE_FALSE(rg.has_value());
		CHECK(rg.error().message.find("fsr.tunables.velocity_factor") != std::string::npos);
		TempLua h("rt_fsr_tun_range2",
			"return { fsr = { tunables = { min_disocclusion_accumulation = -1.5, "
			"accumulation_added_per_frame = -0.1, reactiveness_scale = -2 } } }\n");
		auto rh = loadRuntimeConfig(h.pathStr());
		REQUIRE_FALSE(rh.has_value());
		CHECK(rh.error().message.find("fsr.tunables.") != std::string::npos);
	}
}

TEST_CASE("runtime_config：ssr 块（批 15.1 参数面）——缺块回落出厂系数、逐键命中、消融档不钳制") {
	// 判据来源 = 实读 runtime_config_impl::readSsrBlock / readFloatKey（缺键 = 不写目标字段）。
	// 本用例是 SSR 参数链的**上游一半**；下游一半（tuning → scene data 字节）= test_ssr_params。
	// 两半合起来才是「lua 文本 → 字节」整链——分开测是因为中间隔着 registry。
	//
	// 变异红线声明：
	//   ① readSsrBlock 漏读某枚键 → 该键的"显式命中"红（默认值 ≠ 本用例写的探针值）。
	//   ② 键名打错（lua 侧或 C++ 侧）→ 同上红（回落默认，探针值读不到）。
	//   ③ 配置层加了 clamp / 不变式校验 → 「消融档可写出来」红。**这条是刻意的反向用例**：
	//      批 15.1 参数面拍板配置层不校验（理由 → readSsrBlock 注释），将来谁想补校验必须先推翻
	//      那段理由并同步改本用例，不能悄悄加。
	//   ④ 出厂默认值被改 → 「缺块回落」红（断言的是字面量，不是 SsrTuning{} 的字段）。
	{  // 缺块 = 出厂系数（红线 A 的配置层前提：出厂 runtime.lua 的 ssr 块只写 enabled）
		TempLua f("rt_ssr_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->ssrEnabled == false);
		// ⚠ 字面量手抄（与 test_ssr_params 的默认值用例同源）：thicknessPx = 15.3C 重定值 12.0，
		// 其余四枚 = 批 15.1 shader 常量原值。写成 SsrTuning{} 的字段就成了"默认值等于默认值"的空断言。
		CHECK(r->ssr.maxDistanceRadii == 0.52f);
		CHECK(r->ssr.thicknessPx == 12.0f);
		CHECK(r->ssr.biasPx == 0.6f);
		CHECK(r->ssr.roughFull == 0.15f);
		CHECK(r->ssr.roughCutoff == 0.40f);
		CHECK(r->ssr.blurScale == 8.0f);  // 批 15.3B 第六枚（出厂 = 螺旋半径系数标定值）
	}
	{  // 块内六枚键名逐个命中（探针值互不相同、且都不等于任何默认值）
		TempLua f("rt_ssr_full", R"lua(return { ssr = {
			enabled = true,
			max_distance_radii = 1.25, thickness_px = 2.5, bias_px = 0.75,
			rough_full = 0.05, rough_cutoff = 0.9, blur_scale = 12.5,
		} })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->ssrEnabled == true);  // 创建期量与系数同块不同键，互不干扰
		CHECK(r->ssr.maxDistanceRadii == 1.25f);
		CHECK(r->ssr.thicknessPx == 2.5f);
		CHECK(r->ssr.biasPx == 0.75f);
		CHECK(r->ssr.roughFull == 0.05f);
		CHECK(r->ssr.roughCutoff == 0.9f);
		CHECK(r->ssr.blurScale == 12.5f);
	}
	{  // 只写一枚 = 其余保默认（块内逐键可选，不是整块覆盖；先例 = fsr 块同款）
		TempLua f("rt_ssr_half", R"lua(return { ssr = { thickness_px = 3.0 } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->ssr.thicknessPx == 3.0f);
		CHECK(r->ssr.maxDistanceRadii == 0.52f);
		CHECK(r->ssr.biasPx == 0.6f);
	}
	{  // 🔴 **反向消融档必须写得出来**（变异③）：bias ≥ thickness 与 thickness = 0 都是
	   // 合法档（闭式期望 = 凸包内覆盖率恰为 0）。配置层若钳制/拒绝，消融就静默变成另一档。
		TempLua f("rt_ssr_ablate", R"lua(return { ssr = {
			bias_px = 8.0, thickness_px = 6.0,
		} })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->ssr.biasPx == 8.0f);        // 违反不变式：原样透传，不 warn 不 clamp
		CHECK(r->ssr.thicknessPx == 6.0f);
		TempLua g("rt_ssr_zero", R"lua(return { ssr = { thickness_px = 0.0 } })lua");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->ssr.thicknessPx == 0.0f);  // 0 不是"缺键"哨兵，写 0 就得是 0
		// 批 15.3B：blur_scale = 0 同为合法消融档（纯双线性上采样），同一条不钳制纪律。
		TempLua h("rt_ssr_blur0", R"lua(return { ssr = { blur_scale = 0.0 } })lua");
		auto r3 = loadRuntimeConfig(h.pathStr());
		REQUIRE(r3.has_value());
		CHECK(r3->ssr.blurScale == 0.0f);
	}
	{  // **没有**扁平键的兼容双读（两个真相源 = 本项目反复登记的反模式）：顶层写
	   // ssr_thickness_px 必须**什么都不发生**，否则旧键与新块并存 = 静默用哪个说不清。
		TempLua f("rt_ssr_flat", R"lua(return { ssr_thickness_px = 9.0, ssr_bias_px = 9.0 })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->ssr.thicknessPx == 12.0f);  // 出厂默认（15.3C 重定值）
		CHECK(r->ssr.biasPx == 0.6f);
	}
}

TEST_CASE("runtime_config：wet 块（批 15.2A 湿面参数）——缺块回落默认、逐键命中、消融档可写出、无扁平键双读") {
	// 判据来源 = 实读 runtime_config_impl::readWetBlock / readFloatKey（缺键 = 不写目标字段）。
	// 本用例是湿面参数链的**上游一半**；下游一半（tuning → scene data 字节）= test_wet_params。
	// 两半合起来才是「lua 文本 → 字节」整链——分开测是因为中间隔着 registry。
	//
	// 变异红线声明：
	//   ① readWetBlock 漏读某枚键 → 该键的"显式命中"红（默认值 ≠ 本用例写的探针值）。
	//   ② 键名打错（lua 侧或 C++ 侧）→ 同上红（回落默认，探针值读不到）。
	//   ③ 配置层加了 clamp / 不变式校验 → 「消融档 strength=0 可写出」红。**这条是刻意的
	//      反向用例**：批 15.2A 拍板配置层不校验（理由 → readWetBlock 注释，与 readSsrBlock
	//      同判），将来谁想补校验必须先推翻那段理由并同步改本用例，不能悄悄加。
	//   ④ 出厂默认值被改 → 「缺块回落」红（断言的是字面量，不是 WetTuning{} 的字段）。
	{  // 缺块 = 出厂系数（红线 A 的配置层前提；strength 默认 1.0 = 「湿面默认开」拍板的钉，
	   // 与 test_wet_params 的默认值用例同源——字面量手抄，写成 WetTuning{} 就是空断言）。
		TempLua f("rt_wet_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->wet.strength == 1.0f);
		CHECK(r->wet.dark == 0.6f);
		CHECK(r->wet.roughLo == 0.05f);
		CHECK(r->wet.roughHi == 0.35f);
		CHECK(r->wet.rippleAmp == 0.3f);
		CHECK(r->wet.puddleFreqRadii == 12.0f);
	}
	{  // 块内六枚键名逐个命中（探针值互不相同、且都不等于任何默认值）
		TempLua f("rt_wet_full", R"lua(return { wet = {
			strength = 0.5, dark = 0.75, rough_lo = 0.01, rough_hi = 0.5,
			ripple_amp = 0.25, puddle_freq_radii = 8.0,
		} })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->wet.strength == 0.5f);
		CHECK(r->wet.dark == 0.75f);
		CHECK(r->wet.roughLo == 0.01f);
		CHECK(r->wet.roughHi == 0.5f);
		CHECK(r->wet.rippleAmp == 0.25f);
		CHECK(r->wet.puddleFreqRadii == 8.0f);
	}
	{  // 只写一枚 = 其余保默认（块内逐键可选，不是整块覆盖；先例 = fsr/ssr 块同款）
		TempLua f("rt_wet_half", R"lua(return { wet = { dark = 0.5 } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->wet.dark == 0.5f);
		CHECK(r->wet.strength == 1.0f);
		CHECK(r->wet.roughHi == 0.35f);
	}
	{  // 🔴 **消融档必须写得出来**（变异③）：strength = 0 是合法档（湿面关 = 因果泄漏恒等式
	   // 的门关档）。配置层若钳制/拒绝，消融就静默变成另一档。
		TempLua f("rt_wet_ablate", R"lua(return { wet = { strength = 0.0 } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->wet.strength == 0.0f);  // 0 不是"缺键"哨兵，写 0 就得是 0
		CHECK(r->wet.dark == 0.6f);      // 消融只关总开关，其余系数保默认（无联动）
	}
	{  // **没有**扁平键的兼容双读（两个真相源 = 本项目反复登记的反模式）：顶层写
	   // wet_strength 必须**什么都不发生**，否则旧键与新块并存 = 静默用哪个说不清。
		TempLua f("rt_wet_flat", R"lua(return { wet_strength = 9.0, wet_dark = 9.0 })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->wet.strength == 1.0f);
		CHECK(r->wet.dark == 0.6f);
	}
}

TEST_CASE("runtime_config：water 块（水面 v0）——缺块回落默认、逐键命中、消融档可写出、无扁平键双读") {
	// 判据来源 = 实读 runtime_config_impl::readWaterBlock / readFloatKey / readDouble3Key。
	// 本用例是水面参数链的**上游一半**；下游一半（tuning + 掩码 → scene data 十六个 vec4）=
	// test_water_params。两半合起来才是「lua 文本 → 字节」整链。
	//
	// 变异红线声明：
	//   ① readWaterBlock 漏读某枚键 → 该键的"显式命中"红（默认值 ≠ 探针值）。
	//   ② 键名打错 → 回落默认，探针值读不到，红。
	//   ③ 配置层给 refraction / foam_strength 加 clamp/拒绝 → 消融档用例红（0 是合法关档）。
	//   ④ 出厂默认值被改 → 「缺块回落」红（断言字面量，不写 WaterTuning{}）。
	{  // 缺块 = 出厂默认（enabled=false = 图里没有 water pass）
		TempLua f("rt_water_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->water.enabled);
		CHECK(r->water.level == 0.35f);
		CHECK(r->water.waveScale == 1.6f);
		CHECK(r->water.waveSpeed == 1.2f);
		CHECK(r->water.normalStrength == 0.18f);
		CHECK(r->water.refraction == 0.004f);
		CHECK(r->water.absorptionDistance == 1.0f);
		CHECK(r->water.absorptionColor == std::array<double, 3>{0.45, 0.20, 0.10});
		CHECK(r->water.shallowColor == std::array<double, 3>{0.10, 0.35, 0.38});
		CHECK(r->water.deepColor == std::array<double, 3>{0.02, 0.07, 0.12});
		CHECK(r->water.reflectionColor == std::array<double, 3>{0.55, 0.70, 0.85});
		CHECK(r->water.roughness == 0.08f);
		CHECK(r->water.reflectionGain == 20.0f);
		CHECK(r->water.f0 == 0.02f);
		CHECK(r->water.depthScale == 3.0f);
		CHECK(r->water.foamDepth == 0.15f);
		CHECK(r->water.foamStrength == 0.35f);
		CHECK(r->water.maskFeather == 0.4f);
		CHECK(r->water.maskShapes[0].radius == 0.0f);  // 空槽 = 掩码关闭
	}
	{  // 17 枚键逐个命中（探针值互不相同、且都不等于默认值）
		TempLua f("rt_water_full", R"lua(return { water = {
			enabled = true, level = 0.7, wave_scale = 2.2, wave_speed = 1.8,
			normal_strength = 0.3, refraction = 0.01, absorption_distance = 2.0,
			absorption_color = { 0.4, 0.2, 0.1 },
			shallow_color = { 0.1, 0.3, 0.4 },
			deep_color = { 0.02, 0.05, 0.1 },
			reflection_color = { 0.5, 0.6, 0.8 },
			roughness = 0.22,
			reflection_gain = 4.5,
			f0 = 0.04, depth_scale = 4.0, foam_depth = 0.2, foam_strength = 0.5,
			mask_feather = 0.3,
			mask_shapes = {
				{ ax = 1.0, az = 2.0, bx = 3.0, bz = 4.0, radius = 2.0 },
				{ ax = -1.0, radius = 1.5 },
			},
		} })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->water.enabled);
		CHECK(r->water.level == 0.7f);
		CHECK(r->water.waveScale == 2.2f);
		CHECK(r->water.waveSpeed == 1.8f);
		CHECK(r->water.normalStrength == 0.3f);
		CHECK(r->water.refraction == 0.01f);
		CHECK(r->water.absorptionDistance == 2.0f);
		CHECK(r->water.absorptionColor == std::array<double, 3>{0.4, 0.2, 0.1});
		CHECK(r->water.shallowColor == std::array<double, 3>{0.1, 0.3, 0.4});
		CHECK(r->water.deepColor == std::array<double, 3>{0.02, 0.05, 0.1});
		CHECK(r->water.reflectionColor == std::array<double, 3>{0.5, 0.6, 0.8});
		CHECK(r->water.roughness == 0.22f);
		CHECK(r->water.reflectionGain == 4.5f);
		CHECK(r->water.f0 == 0.04f);
		CHECK(r->water.depthScale == 4.0f);
		CHECK(r->water.foamDepth == 0.2f);
		CHECK(r->water.foamStrength == 0.5f);
		CHECK(r->water.maskFeather == 0.3f);
		CHECK(r->water.maskShapes[0].ax == 1.0f);
		CHECK(r->water.maskShapes[0].az == 2.0f);
		CHECK(r->water.maskShapes[0].bx == 3.0f);
		CHECK(r->water.maskShapes[0].bz == 4.0f);
		CHECK(r->water.maskShapes[0].radius == 2.0f);
		CHECK(r->water.maskShapes[1].ax == -1.0f);
		CHECK(r->water.maskShapes[1].radius == 1.5f);
		CHECK(r->water.maskShapes[1].az == 0.0f);  // 缺省字段保持 0
		CHECK(r->water.maskShapes[2].radius == 0.0f);  // 没写的槽 = 空
	}
	{  // 只写两枚 = 其余保默认（块内逐键可选）
		TempLua f("rt_water_half", R"lua(return { water = { enabled = true, level = 0.5 } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->water.enabled);
		CHECK(r->water.level == 0.5f);
		CHECK(r->water.waveScale == 1.6f);
		CHECK(r->water.foamStrength == 0.35f);
	}
	{  // 🔴 消融档必须写得出来：refraction=0 / foam_strength=0 是合法关档
		TempLua f("rt_water_ablate", R"lua(return { water = {
			enabled = true, refraction = 0.0, foam_strength = 0.0,
		} })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->water.refraction == 0.0f);
		CHECK(r->water.foamStrength == 0.0f);
		CHECK(r->water.depthScale == 3.0f);  // 消融只关这两枚，其余保默认
	}
	{  // 没有扁平键双读：顶层 water_level 必须什么都不发生
		TempLua f("rt_water_flat", R"lua(return { water_level = 9.0, water_enabled = true })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->water.enabled);
		CHECK(r->water.level == 0.35f);
	}
}

TEST_CASE("runtime_config：vfx 块（P2 图形侧）——缺块默认关、双向显式值、类型错 fail-fast、块内拼错键出声") {
	// 判据来源 = 实读 runtime_config_impl::readVfxBlock（首版只有创建期门 enabled）。
	// 变异红线声明：
	//   ① readVfxBlock 漏读 enabled（或键名打错）→「显式 true」红；
	//   ② 类型错被静默当缺键 →「类型错 fail-fast」红（门写错 = 以为开了其实没开，日志零行）；
	//   ③ 出厂默认被改成 true →「缺块默认关」红；
	//   ④ 键表漏登记 vfx.enabled → 块内拼错键的 lint 用例红（不下钻就喊不出 vfx.enabld）。
	{  // 缺块 = 出厂默认关（图里没有 vfx pass）
		TempLua f("rt_vfx_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->vfx.enabled);
	}
	{  // 双向显式值：true 开、false 关（创建期门不是"只读一次 true"）
		TempLua on("rt_vfx_on", "return { vfx = { enabled = true } }\n");
		auto r = loadRuntimeConfig(on.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->vfx.enabled);
		TempLua off("rt_vfx_off", "return { vfx = { enabled = false } }\n");
		auto r2 = loadRuntimeConfig(off.pathStr());
		REQUIRE(r2.has_value());
		CHECK_FALSE(r2->vfx.enabled);
	}
	{  // 类型错 = fail-fast 且点名键
		TempLua f("rt_vfx_badtype", "return { vfx = { enabled = \"yes\" } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("vfx.enabled") != std::string::npos);
	}
	{  // 没有扁平键双读：顶层 vfx_enabled 什么都不发生
		TempLua f("rt_vfx_flat", "return { vfx_enabled = true }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->vfx.enabled);
	}
	{  // 块内拼错键：键表登记 vfx. 前缀 ⟹ 未知键 lint 下钻一层并出声
		LogTailer log;
		TempLua f("rt_vfx_typo", "return { vfx = { enabld = true } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->vfx.enabled);
		CHECK(hasUnknownKeyWarn(log.delta(), "runtime", "vfx.enabld"));
	}
}

TEST_CASE("runtime_config：meshlet 块（★0-b1 簇路径总门）——缺块 = true、显式关门、无扁平键双读") {
	// 判据来源 = 实读 runtime_config:failfast 的 readMeshletBlock / readBoolKey（缺键 = 不写目标字段）。
	// 🔴 ★18-C 起默认 **true**（用户拍板「默认开 D=5」）。P5「门关 = 逐位不变」仍是硬护栏，
	// 只是**门关不再是出厂态** ⟹ 本用例钉的是「缺块落到出厂默认 true」，而「显式关掉必须生效」
	// 由「块内键名命中」那条钉。
	// 🔴 翻默认同时必须**翻探针方向**：默认变 true 后探针若还写 true，则「键被读到」与
	// 「键被静默忽略」都得到 true ⟹ 用例失去判别力（翻默认最容易留下的假绿形态）。
	// 变异红线声明：
	//   ① 默认值翻回 false → 「缺块回落」与「RuntimeConfig{} 成员初始化」两条断言红。
	//   ② readMeshletBlock 漏读 assets / 键名打错 → 「显式关门」红（探针值 false 读不到 = 恒 true）。
	//   ③ 加了扁平键双读兼容 → 「顶层 meshlet_enable = false 什么都不发生」红（两个真相源反模式）。
	{  // 成员初始化默认路径（不看 lua 文件的默认值 = 主 agent 验收口径）
		CHECK(RuntimeConfig{}.meshletAssets == true);
	}
	{  // 缺块 = 出厂默认（★18-C 起 = 开）
		TempLua f("rt_meshlet_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletAssets == true);
	}
	{  // 块内键名命中（🔴 探针值 **false** ≠ 默认 true：漏读即恒 true，显式关门会静默失效）
		TempLua f("rt_meshlet_off", R"lua(return { meshlet = { assets = false } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletAssets == false);
	}
	{  // **没有**扁平键的兼容双读（两个真相源 = 本项目反复登记的反模式）
		// 探针取 false：默认已是 true，取 true 就分不出「忽略」与「读到」。
		TempLua f("rt_meshlet_flat", R"lua(return { meshlet_enable = false })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletAssets == true);
	}
}

TEST_CASE("runtime_config：meshlet.mode（债-129 S2 三值选路位）——默认 off、三值命中、"
          "未知值 fail-fast 点名全部合法值、旧两布尔无兼容双读") {
	// 被测 = applyMeshletModeKey（形态先例 = applyMeshletInstrumentKey / applyMeshletCoplanarKey /
	// applyAaKey）。判据来源 = 实读解析器。三值 = off/overlay/switch（原 meshlet.overlay +
	// meshlet.switch 两布尔合并，「同真 ⟹ 运行期裁决、switch 赢」的互斥态**写不出来** = 本键的
	// 存在理由；实测证据 = 合并前基线第四行与 switch 单开逐位同而 warnings 1→2，
	// /tmp/opencode/o3b_premerge_anchors.txt）。🔴 配置串 "switch" ↔ 枚举值 inplaceSwitch
	// （C++ 关键字让位的只有枚举名，用户写的东西不让位）。
	// 变异红线声明：
	//   ① 成员初始化默认翻成 overlay/inplaceSwitch → 「成员初始化」与「缺块」两条断言红
	//      （出厂白付叠加段 +1.59ms / 出厂即取代 = 逐位护栏失效）。
	//   ② 解析器键名打错（mode → mdoe）→ 「三值命中」红（探针值读不到 = 回落 off）。
	//   ③ 未知值回落成默认（删 else 分支）→ 「未知值 fail-fast」红；失效形态 = 选错路而
	//      截图判据全绿（instrument/coplanar 假绿同族）。
	//   ④ 错误文本漏点名某个合法值 → 对应 CHECK 红（报错必须教人怎么改，aa 先例）。
	//   ⑤ 加旧键 overlay/switch 的兼容双读 → 「无兼容双读」红（两个真相源 = 本仓反模式；
	//      迁移安全网是未知键护栏——warn 点名那条在下方债-129 S2 变异红线用例）。
	//   ⑥ "switch" 档错映射到 overlay（else-if 链写串）→ 「三值命中」的 switch 行 + 谓词
	//      同步断言红（谓词是消费侧唯一入口）。
	{  // 成员初始化默认路径（不看 lua 文件）= 出厂不叠加不取代（债-105「不白付」+ P5 护栏）
		CHECK(RuntimeConfig{}.meshletMode == MeshletMode::off);
		CHECK(RuntimeConfig{}.modeIsOverlay() == false);
		CHECK(RuntimeConfig{}.modeIsSwitch() == false);
	}
	{  // 缺块 / 缺键 = 保持默认 off
		TempLua f("rt_mode_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletMode == MeshletMode::off);
		TempLua g("rt_mode_nokey", R"lua(return { meshlet = { assets = true } })lua");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->meshletMode == MeshletMode::off);
	}
	{  // 三个合法值各自命中（探针值 ≠ 默认，漏读即红）+ 谓词与枚举同步（谓词是消费侧唯一入口）
		struct Row { const char* lua; MeshletMode want; };
		const Row rows[]{{"off", MeshletMode::off},
			{"overlay", MeshletMode::overlay}, {"switch", MeshletMode::inplaceSwitch}};
		int seen = 0;
		for (const auto& row : rows) {
			const std::string body =
				std::string("return { meshlet = { mode = \"") + row.lua + "\" } }\n";
			TempLua f("rt_mode_val", body);
			auto r = loadRuntimeConfig(f.pathStr());
			REQUIRE(r.has_value());
			CHECK(r->meshletMode == row.want);
			CHECK(r->modeIsOverlay() == (row.want == MeshletMode::overlay));
			CHECK(r->modeIsSwitch() == (row.want == MeshletMode::inplaceSwitch));
			++seen;
		}
		CHECK(seen == 3);  // 前置守卫：三档都真跑了（空列表假绿防线）
	}
	{  // 未知值 = **启动失败**且错误点名键名 + 全部合法值 + 回显写错的值（不静默回落）
		TempLua f("rt_mode_bad", R"lua(return { meshlet = { mode = "both" } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		CHECK_FALSE(r.has_value());
		if (!r) {
			const std::string& msg = r.error().message;
			CHECK(msg.find("meshlet.mode") != std::string::npos);
			CHECK(msg.find("\"off\"") != std::string::npos);      // 错误文本列出合法值
			CHECK(msg.find("\"overlay\"") != std::string::npos);
			CHECK(msg.find("\"switch\"") != std::string::npos);
			CHECK(msg.find("both") != std::string::npos);         // 且回显写错的值本体
		}
		// 大小写敏感 + 空串不合法（shadow mode / instrument 同口径）
		for (const char* bad : {R"lua(return { meshlet = { mode = "Off" } })lua",
		                        R"lua(return { meshlet = { mode = "" } })lua"}) {
			TempLua f("rt_mode_bad2", bad);
			CHECK_FALSE(loadRuntimeConfig(f.pathStr()).has_value());
		}
	}
	{  // 🔴 已知限制（与先例 instrument / coplanar / shadow_lod_fallback 共有，实机对照同形）：
	   // 值写成**非字符串**时 `LuaValue::asString()` 读成 nullopt = 走缺键保默认，**不**报错。
	   // （旧布尔时代的「非布尔即失败」严格面随键形态一起退役；未知键护栏管不到**值**类型。）
		TempLua f("rt_mode_bool", R"lua(return { meshlet = { mode = true } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletMode == MeshletMode::off);
	}
	{  // 🔴 旧两布尔键**无兼容双读**（硬切红线）：顶层扁平键与块内旧键都不被解析器读——
	   // 块内旧键的「出声」由未知键护栏负责（变异红线用例在下方 meshlet.overlay warn 那条），
	   // 本条钉的是「就算不喊，旧键也**绝不**被当成新键读」（双读 = 两个真相源）。
		TempLua f("rt_mode_flat", R"lua(return { meshlet_mode = "switch" })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletMode == MeshletMode::off);
		TempLua g("rt_mode_old_overlay_block", R"lua(return { meshlet = { overlay = true } })lua");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->meshletMode == MeshletMode::off);  // 旧键**绝不**被映射进新字段
		TempLua h("rt_mode_old_switch_block", R"lua(return { meshlet = { switch = true } })lua");
		auto r3 = loadRuntimeConfig(h.pathStr());
		REQUIRE(r3.has_value());
		CHECK(r3->meshletMode == MeshletMode::off);
	}
	{  // 本档**不**与 assets 焊死：assets=false + mode="overlay" 读到的仍是 overlay
	   // （孤立组合按装配层事实出声，配置层不做隐含耦合 = 债-105 交付物 (1) 的红线）
		TempLua f("rt_mode_orphan",
		          R"lua(return { meshlet = { assets = false, mode = "overlay" } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->modeIsOverlay() == true);
		CHECK(r->meshletAssets == false);
	}
	{  // 同块其余布尔键同享严格面（★1-a1ii-β-1 起整块严格；债-129 S2 起 overlay/switch 两布尔
	   // 并成 mode 三态字符串键，严格面兄弟换成 cull/mdi_shadow）
		TempLua f("rt_mode_strict_siblings", R"lua(return { meshlet = { assets = "on" } })lua");
		CHECK_FALSE(loadRuntimeConfig(f.pathStr()).has_value());
		TempLua g("rt_mode_strict_mdi", R"lua(return { meshlet = { mdi_shadow = 0 } })lua");
		CHECK_FALSE(loadRuntimeConfig(g.pathStr()).has_value());
		TempLua h("rt_mode_strict_cull", R"lua(return { meshlet = { cull = "yes" } })lua");
		CHECK_FALSE(loadRuntimeConfig(h.pathStr()).has_value());
	}
}

TEST_CASE("runtime_config：meshlet.instrument（债-129 S2 三值仪器位）——默认 none、三值命中、"
          "未知值 fail-fast 点名全部合法值、旧两布尔无兼容双读") {
	// 被测 = applyMeshletInstrumentKey（形态先例 applyMeshletCoplanarKey / applyAaKey）。
	// 判据来源 = 实读解析器。三值 = none/offset/tint（原 meshlet.debug + meshlet.tint 两布尔
	// 合并，「同真 ⟹ tint 优先」的让位态**写不出来** = 本键的存在理由）。
	// 变异红线声明：
	//   ① 成员初始化默认翻成 offset/tint → 「成员初始化」与「缺块」两条断言红（出厂白烘仪器变体）。
	//   ② 解析器键名打错（instrument → instrumnt）→ 「三值命中」红（探针值读不到 = 回落 none）。
	//   ③ 未知值回落成默认（删 else 分支）→ 「未知值 fail-fast」红；失效形态 = 仪器臂根本没跑
	//      而截图判据全绿（coplanar 四臂假绿同族）。
	//   ④ 错误文本漏点名某个合法值 → 对应 CHECK 红（报错必须教人怎么改，shadow mode 先例）。
	//   ⑤ 加旧键 debug/tint 的兼容双读 → 「无兼容双读」两条红（两个真相源 = 本仓反模式；
	//      迁移安全网是未知键护栏，不是双读——warn 点名那条见债-129 未知键用例）。
	{  // 成员初始化默认路径（不看 lua 文件）= 出厂不选仪器变体
		CHECK(RuntimeConfig{}.meshletInstrument == MeshletInstrument::none);
		CHECK(RuntimeConfig{}.instrumentIsOffset() == false);
		CHECK(RuntimeConfig{}.instrumentIsTint() == false);
	}
	{  // 缺块 / 缺键 = 保持默认 none
		TempLua f("rt_instr_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletInstrument == MeshletInstrument::none);
		TempLua g("rt_instr_nokey", R"lua(return { meshlet = { assets = true } })lua");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->meshletInstrument == MeshletInstrument::none);
	}
	{  // 三个合法值各自命中（探针值 ≠ 默认，漏读即红）+ 谓词与枚举同步（谓词是消费侧唯一入口）
		struct Row { const char* lua; MeshletInstrument want; };
		const Row rows[]{{"none", MeshletInstrument::none},
			{"offset", MeshletInstrument::offset}, {"tint", MeshletInstrument::tint}};
		int seen = 0;
		for (const auto& row : rows) {
			const std::string body =
				std::string("return { meshlet = { instrument = \"") + row.lua + "\" } }\n";
			TempLua f("rt_instr_val", body);
			auto r = loadRuntimeConfig(f.pathStr());
			REQUIRE(r.has_value());
			CHECK(r->meshletInstrument == row.want);
			CHECK(r->instrumentIsOffset() == (row.want == MeshletInstrument::offset));
			CHECK(r->instrumentIsTint() == (row.want == MeshletInstrument::tint));
			++seen;
		}
		CHECK(seen == 3);  // 前置守卫：三档都真跑了（空列表假绿防线）
	}
	{  // 未知值 = **启动失败**且错误点名键名 + 全部合法值 + 回显写错的值（不静默回落）
		TempLua f("rt_instr_bad", R"lua(return { meshlet = { instrument = "debug" } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		CHECK_FALSE(r.has_value());
		if (!r) {
			const std::string& msg = r.error().message;
			CHECK(msg.find("meshlet.instrument") != std::string::npos);
			CHECK(msg.find("\"none\"") != std::string::npos);   // 错误文本列出合法值
			CHECK(msg.find("\"offset\"") != std::string::npos);
			CHECK(msg.find("\"tint\"") != std::string::npos);
			CHECK(msg.find("debug") != std::string::npos);      // 且回显写错的值本体
		}
		// 大小写敏感 + 空串不合法（shadow mode / coplanar 同口径）
		for (const char* bad : {R"lua(return { meshlet = { instrument = "None" } })lua",
		                        R"lua(return { meshlet = { instrument = "" } })lua"}) {
			TempLua f("rt_instr_bad2", bad);
			CHECK_FALSE(loadRuntimeConfig(f.pathStr()).has_value());
		}
	}
	{  // 🔴 已知限制（与先例 coplanar / shadow_lod_fallback 共有，实机对照同形）：值写成**非
	   // 字符串**时 `LuaValue::asString()` 读成 nullopt = 走缺键保默认，**不**报错。
		TempLua f("rt_instr_bool", R"lua(return { meshlet = { instrument = true } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletInstrument == MeshletInstrument::none);
	}
	{  // 🔴 旧两布尔键**无兼容双读**（硬切红线）：顶层扁平键与块内旧键都不被解析器读——
	   // 块内旧键的「出声」由未知键护栏负责（变异红线用例在下方 meshlet.debug warn 那条），
	   // 本条钉的是「就算不喊，旧键也**绝不**被当成新键读」（双读 = 两个真相源）。
		TempLua f("rt_instr_flat", R"lua(return { meshlet_instrument = "offset" })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletInstrument == MeshletInstrument::none);
		TempLua g("rt_instr_old_debug_flat", R"lua(return { meshlet_debug = true })lua");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->meshletInstrument == MeshletInstrument::none);
	}
}

TEST_CASE("runtime_config：meshlet.shadow_lod（★18-B1 阴影段选级）——默认 7、三态取值、严格整数面") {
	// 判据来源 = 实读 readMeshletBlock / readStrictIntKey。🔴 ★18-C 曾默认 5（2026-10-12 拍板
	// 「默认开 D=5」）；**N10 起默认 7**（2026-10-20 用户拍板转默认，依据 = shadow_proxy_plan.md
	// 数 8 四臂实测：D=7 + 钉段比出厂快 0.121ms、画质判据不劣化；与 assets = true、
	// shadow_proxy = true 成对给默认，拆开转会把 D=7 的画质风险裸露）。
	// −1 / 0 / N≥1 是三条**语义不同**的档（−1 = 关、0 = §18.6 判据 2 的阳性对照 L0 臂、
	// N≥1 = uniform 选级），解析层必须原样透传、不得合并。
	// 🔴 探针一律避开默认值 7（取 4）：默认 = 探针 ⟹ 「读到」与「静默忽略」不可区分。
	// 变异红线声明：
	//   ① 默认值翻成 0 → 「成员初始化」「缺块」「缺键」三条红（出厂即开阳性对照臂）。
	//   ② 解析层把 0 当「关」（写成 `if (v <= 0)` 而非 `< 0`）→ 「0 = L0 臂」红。
	//      🔴 这条最要紧：0 被吞掉 ⟹ §18.6 判据 2 根本跑不出来，而截图与门关逐位同 = 假绿。
	//   ③ 退回宽容的 readFloatKey/readBoolKey 式读法（类型错静默当缺键）→ 「非整数即失败」
	//      四条红（字符串/布尔/小数/越界各一条，小数与越界钉的是"截断"这条独立漂移）。
	//   ④ 加扁平键双读兼容 → 「顶层 meshlet_shadow_lod = 4 什么都不发生」红（两个真相源反模式）。
	{  // 成员初始化默认路径（不看 lua 文件的默认值 = 主 agent 验收口径）
		CHECK(RuntimeConfig{}.meshletShadowLod == 7);
	}
	{  // 缺块 / 缺键 = 出厂默认（N10 起 = 7）
		TempLua f("rt_mlod_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowLod == 7);
		TempLua g("rt_mlod_nokey", R"lua(return { meshlet = { assets = true } })lua");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->meshletShadowLod == 7);
	}
	{  // 三态取值原样透传（探针值 4 / 0 / −3 互不相同且 ≠ 默认 7，漏读或错并即红）
		TempLua a("rt_mlod_four", R"lua(return { meshlet = { shadow_lod = 4 } })lua");
		auto r = loadRuntimeConfig(a.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowLod == 4);
		TempLua b("rt_mlod_zero", R"lua(return { meshlet = { shadow_lod = 0 } })lua");
		auto r0 = loadRuntimeConfig(b.pathStr());
		REQUIRE(r0.has_value());
		CHECK(r0->meshletShadowLod == 0);  // 🔴 0 是合法档（阳性对照 L0 臂），不是"关"
		TempLua c("rt_mlod_neg3", R"lua(return { meshlet = { shadow_lod = -3 } })lua");
		auto r3 = loadRuntimeConfig(c.pathStr());
		REQUIRE(r3.has_value());
		CHECK(r3->meshletShadowLod == -3);  // 解析层不解释语义：只有 < 0 这一件事由消费方读
	}
	{  // 非整数 = **启动失败**并点名键（严格面，同 readStrictBoolKey 的实测纪律）
		for (const char* bad : {R"lua(return { meshlet = { shadow_lod = "5" } })lua",
		                        "return { meshlet = { shadow_lod = true } }\n",
		                        "return { meshlet = { shadow_lod = 5.5 } }\n",
		                        "return { meshlet = { shadow_lod = 3000000000 } }\n"}) {
			TempLua f("rt_mlod_bad", bad);
			auto r = loadRuntimeConfig(f.pathStr());
			CHECK_FALSE(r.has_value());
		}
	}
	{  // **没有**扁平键的兼容双读（探针 4 ≠ 默认 7，否则「忽略」与「读到」不可区分）
		TempLua f("rt_mlod_flat", "return { meshlet_shadow_lod = 4 }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowLod == 7);
	}
}

TEST_CASE("runtime_config：meshlet.shadow_lod_near（★18-B2 近级 c0 分立 D）——默认 6、-1=继承、严格整数面") {
	// 判据来源 = 实读 readMeshletBlock 的第二枚 readStrictIntKey + RuntimeConfig::meshletShadowLodNear。
	// 🔴 默认 **6** = 出厂档（2026-11-20 拍板：c0 用 D=7 时街面路缘成片假自遮挡；6 把假条纹能量
	// 降到 7 的 9.5%、c0 成本 +0.009 ms）；显式 **-1** 的语义是**继承 shadow_lod**（装配层落地点 =
	// main:shadow_lod 的 ShadowLodLevels::fromConfig）。「键缺省 = 6」与「键写 -1 = 继承」是两件事，
	// 别把 -1 写成缺省语义（那会让出厂回到有梳齿的 D=7）。
	// 0 / N≥1 是与 shadow_lod 同形的三态（0 = c0 用 L0 前缀、N = c0 用 D=N），解析层原样透传。
	// 🔴 探针一律避开默认 6（取 3）：默认 = 探针 ⟹ 「读到」与「静默忽略」不可区分。
	// 变异红线声明：
	//   ① 默认值翻成 -1（回退到继承）→ 「成员初始化」「缺块」「缺键」三条红（出厂退回 D=7 = 梳齿回来）。
	//   ② 解析层把 0 当「继承」（写成 `if (v <= 0)` 而非 `< 0`）→ 「0 = c0 用 L0」红。
	//      🔴 这条与先例 shadow_lod 的第②条同权重：0 被吞掉 ⟹ 「c0 用 L0 前缀」这臂根本跑不出来，
	//      而截图与缺省逐位同 = 假绿。
	//   ③ 退回宽容读法（类型错静默当缺键）→ 「非整数即失败」四条红（字符串/布尔/小数/越界）。
	//   ④ 加扁平键双读兼容 → 「顶层 meshlet_shadow_lod_near = 3 什么都不发生」红。
	//   ⑤ 键只登记进 `kRuntimeKeys` 而解析器不读（或反之）→ 「债-11 runtime 覆盖率护栏」红。
	{  // 成员初始化默认路径（= 出厂档 6 的机器说法）
		CHECK(RuntimeConfig{}.meshletShadowLodNear == 6);
	}
	{  // 缺块 / 缺键 = 保持 6（出厂档）
		TempLua f("rt_mlnear_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowLodNear == 6);
		TempLua g("rt_mlnear_nokey", R"lua(return { meshlet = { shadow_lod = 5 } })lua");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->meshletShadowLodNear == 6);
		CHECK(r2->meshletShadowLod == 5);  // 另一枚键照常读到（两块 readStrictIntKey 互不串台）
	}
	{  // 三态取值原样透传（探针 3 / 0 / -4 互不相同且 ≠ 默认 6，漏读或错并即红）
		TempLua a("rt_mlnear_three", R"lua(return { meshlet = { shadow_lod_near = 3 } })lua");
		auto r = loadRuntimeConfig(a.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowLodNear == 3);
		TempLua b("rt_mlnear_zero", R"lua(return { meshlet = { shadow_lod_near = 0 } })lua");
		auto r0 = loadRuntimeConfig(b.pathStr());
		REQUIRE(r0.has_value());
		CHECK(r0->meshletShadowLodNear == 0);  // 🔴 0 是合法档（c0 用 L0 前缀），不是"继承"也不是"关"
		TempLua c("rt_mlnear_neg4", R"lua(return { meshlet = { shadow_lod_near = -4 } })lua");
		auto r3 = loadRuntimeConfig(c.pathStr());
		REQUIRE(r3.has_value());
		CHECK(r3->meshletShadowLodNear == -4);  // 解析层不解释语义：只有「< 0 = 继承」由消费方读
	}
	{  // 与 shadow_lod 同时给 = 两枚互不覆盖（装配层据此出 D_far / D_near）
		TempLua f("rt_mlnear_pair", R"lua(return { meshlet = { shadow_lod = 7, shadow_lod_near = 0 } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowLod == 7);
		CHECK(r->meshletShadowLodNear == 0);
	}
	{  // 非整数 = **启动失败**并点名键（严格面，同 readStrictBoolKey / shadow_lod 的实测纪律）
		for (const char* bad : {R"lua(return { meshlet = { shadow_lod_near = "5" } })lua",
		                        "return { meshlet = { shadow_lod_near = true } }\n",
		                        "return { meshlet = { shadow_lod_near = 5.5 } }\n",
		                        "return { meshlet = { shadow_lod_near = 3000000000 } }\n"}) {
			TempLua f("rt_mlnear_bad", bad);
			auto r = loadRuntimeConfig(f.pathStr());
			CHECK_FALSE(r.has_value());
		}
	}
	{  // **没有**扁平键的兼容双读（探针 3 ≠ 默认 6，否则「忽略」与「读到」不可区分）
		TempLua f("rt_mlnear_flat", "return { meshlet_shadow_lod_near = 3 }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowLodNear == 6);
	}
}

TEST_CASE("runtime_config：meshlet.shadow_proxy（N10 钉段表门）——默认 true、严格布尔面、显式 false 生效") {
	// N10 P3 后转默认开（2026-10-20 用户拍板，依据 → shadow_proxy_plan.md 数 8）。严格布尔面
	// 纪律同 meshlet 块全部键（写成字符串/数字 = 启动失败点名键，readStrictBoolKey）。
	// 变异红线：默认翻成 false → 「成员初始化」「缺块」红；退回宽容 readBoolKey → 非布尔两条红。
	{
		CHECK(RuntimeConfig{}.meshletShadowProxy == true);
		TempLua f("rt_mproxy_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowProxy == true);
	}
	{  // 显式 false 生效（门关三脚配方的一半；探针 false ≠ 默认 true）
		TempLua f("rt_mproxy_off", R"lua(return { meshlet = { shadow_proxy = false } })lua");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowProxy == false);
	}
	{  // 非布尔 = 启动失败点名键（严格面）
		for (const char* bad : {R"lua(return { meshlet = { shadow_proxy = "true" } })lua",
		                        "return { meshlet = { shadow_proxy = 1 } }\n"}) {
			TempLua f("rt_mproxy_bad", bad);
			CHECK_FALSE(loadRuntimeConfig(f.pathStr()).has_value());
		}
	}
}

TEST_CASE("runtime_config：meshlet.shadow_lod_fallback（★18-B1 回落策略）——两半各钉 + 未知值 fail-fast") {
	// 判据来源 = 实读 applyMeshletShadowLodFallbackKey（形态先例 = applyMeshletCoplanarKey）。
	// 🔴 两半各一条用例（不是"测一个代表值"）：deepest 与 l0 在 D=7 上差 10 倍成本
	// （§18.2：3.32% vs 34.97% 的 L0 三角），只钉默认那侧的话，另一侧的映射写错无人发现。
	// 变异红线声明：
	//   ① 默认值翻成 l0 → 「成员初始化」「缺块」「缺键」三条红。
	//   ② "l0" 分支映射错（写成 deepest）→ 「显式命中 l0」红（默认也是 deepest，故必须显式给）。
	//   ③ 未知字符串静默回落 → 「未知字符串即失败」三条红（拼错值 / 大小写错 / 空串）。
	//      这条是本键最坏的失效：静默回落成默认 = 成本判据整批读错的臂，而日志一切正常。
	//      ⚠ 覆盖面 = 字符串值；**数字值**走「缺键保默认」不报错（`LuaValue::asString()` 对
	//      number 给 nullopt，与先例 coplanar 共有）——该限制由下方最后一条用例显式钉住。
	CHECK(MeshletLodFallbackMode::deepest != MeshletLodFallbackMode::l0);  // 两档必须可区分
	{  // 成员初始化默认路径
		CHECK(RuntimeConfig{}.meshletShadowLodFallback == MeshletLodFallbackMode::deepest);
	}
	{  // 缺块 / 缺键 = deepest
		TempLua f("rt_mfb_default", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowLodFallback == MeshletLodFallbackMode::deepest);
		TempLua g("rt_mfb_nokey", R"lua(return { meshlet = { shadow_lod = 5 } })lua");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->meshletShadowLodFallback == MeshletLodFallbackMode::deepest);
	}
	{  // 两半各钉：显式 deepest / 显式 l0（探针值 ≠ 默认，漏读或错映射即红）
		TempLua a("rt_mfb_deepest",
			R"lua(return { meshlet = { shadow_lod_fallback = "deepest" } })lua");
		auto r = loadRuntimeConfig(a.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowLodFallback == MeshletLodFallbackMode::deepest);
		TempLua b("rt_mfb_l0", R"lua(return { meshlet = { shadow_lod_fallback = "l0" } })lua");
		auto r2 = loadRuntimeConfig(b.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->meshletShadowLodFallback == MeshletLodFallbackMode::l0);
	}
	{  // 未知**字符串** = **启动失败**并点名键，不静默回落（两半之外的值都要落这条）
		for (const char* bad : {R"lua(return { meshlet = { shadow_lod_fallback = "shallowest" } })lua",
		                        R"lua(return { meshlet = { shadow_lod_fallback = "L0" } })lua",
		                        R"lua(return { meshlet = { shadow_lod_fallback = "" } })lua"}) {
			TempLua f("rt_mfb_bad", bad);
			auto r = loadRuntimeConfig(f.pathStr());
			CHECK_FALSE(r.has_value());
		}
	}
	{  // 🔴 已知限制（**与先例 coplanar 共有，实机对照过**）：值写成**数字**时
		// `LuaValue::asString()` 给 nullopt ⟹ 走「缺键保默认」那条，**不**报错。
		// 本用例把它钉成显式行为而不是留白：① 别误以为本键有 readStrictIntKey 那种全类型严格面
		// （那枚走的是 `LuaValue::get_type()`，另一条代码形状）；② 将来若把字符串键也换成
		// 类型严格读，本断言会红 ⟹ 逼改的人显式裁决，而不是悄悄多覆盖一种输入。
		TempLua f("rt_mfb_number_is_missing_key",
			"return { meshlet = { shadow_lod_fallback = 0 } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->meshletShadowLodFallback == MeshletLodFallbackMode::deepest);
	}
}

TEST_CASE("骨骼动画 B1b：animation.enabled 门默认关 + 键表登记 + 显式 true/false 解析") {
	// SceneAnimation 是 registry ctx，默认必须由结构体初始化钉成 false（出厂逐位不变的前提）；
	// RuntimeConfig.animationEnabled 是它的配置源，缺块/缺键保默认 false，显式 true 读得出
	//（反向用例：解析器漏读该键时显式 true 那条红）。键表成员断言 = 未知键 lint/--set 的真相源。
	CHECK(SceneAnimation{}.enabled == false);
	{
		const auto known = runtimeConfigKnownKeys();
		CHECK(std::ranges::find(known, "animation.enabled") != known.end());
	}
	{
		TempLua empty("rt_anim_empty", "return {}\n");
		auto r = loadRuntimeConfig(empty.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->animationEnabled == false);  // 缺块 = 默认门关
		TempLua block("rt_anim_block_empty", "return { animation = {} }\n");
		auto r2 = loadRuntimeConfig(block.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->animationEnabled == false);  // 空块 = 默认门关
	}
	{
		TempLua on("rt_anim_true", "return { animation = { enabled = true } }\n");
		auto r = loadRuntimeConfig(on.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->animationEnabled == true);  // 反向用例：真读到了
		TempLua off("rt_anim_false", "return { animation = { enabled = false } }\n");
		auto r2 = loadRuntimeConfig(off.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->animationEnabled == false);
	}
}

TEST_CASE("骨骼动画 B2：animation 块 clip/speed/frame_driven/frame_seconds 显式值 + 缺省保持默认 + 字符串键不吞") {
	// 变异红线：readAnimationBlock 漏读任一子键 → 对应显式值断言红；成员初始化漂移 →
	// 缺省断言红；键表漏登记 → rt_cov 覆盖率红；字符串值被当成块吞掉 → "全键都在场"红。
	const SceneAnimation d{};
	CHECK(d.enabled == false);
	CHECK(d.clipName.empty());
	CHECK(d.speed == doctest::Approx(1.0f));
	CHECK(d.frameDriven == false);
	CHECK(d.frameSeconds == doctest::Approx(1.0f / 60.0f));
	CHECK(d.time == doctest::Approx(0.0f));
	CHECK(d.stepIndex == 0u);  // T1b-1：帧驱动计数器已改 u64 步号
	{
		const auto known = runtimeConfigKnownKeys();
		for (const char* k : {"animation.clip", "animation.speed",
			"animation.frame_driven", "animation.frame_seconds"})
			CHECK(std::ranges::find(known, k) != known.end());
	}
	{	// 缺块 / 空块 = 成员默认
		TempLua empty("rt_anim_b2_empty", "return {}\n");
		auto r = loadRuntimeConfig(empty.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->animationClip.empty());
		CHECK(r->animationSpeed == doctest::Approx(1.0f));
		CHECK(r->animationFrameDriven == false);
		CHECK(r->animationFrameSeconds == doctest::Approx(1.0f / 60.0f));
		TempLua block("rt_anim_b2_block", "return { animation = {} }\n");
		auto r2 = loadRuntimeConfig(block.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->animationClip.empty());
		CHECK(r2->animationSpeed == doctest::Approx(1.0f));
	}
	{	// 显式值全读得出；字符串 clip 不吞后面的兄弟键
		TempLua all("rt_anim_b2_all", "return { animation = { enabled = true, clip = \"Walk\", "
			"speed = 2.0, frame_driven = true, frame_seconds = 0.05 } }\n");
		auto r = loadRuntimeConfig(all.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->animationEnabled == true);
		CHECK(r->animationClip == "Walk");
		CHECK(r->animationSpeed == doctest::Approx(2.0f));
		CHECK(r->animationFrameDriven == true);
		CHECK(r->animationFrameSeconds == doctest::Approx(0.05f));
	}
	{	// 类型不对的 clip = 保持默认，但不吞兄弟键（与 readBoolKey/readFloatKey 同边界）
		TempLua wrong("rt_anim_b2_wrongtype", "return { animation = { clip = 123, "
			"enabled = true, speed = 3.0 } }\n");
		auto r = loadRuntimeConfig(wrong.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->animationClip.empty());
		CHECK(r->animationEnabled == true);
		CHECK(r->animationSpeed == doctest::Approx(3.0f));
	}
}

TEST_CASE("runtime_config：coordinate.rebase 门（缺省 **true = 门开**、显式 false 读得出、块内拼错键被喊）") {
	// 被测 = readCoordinateBlock（嵌套块 + readBoolKey，形态先例 = readFsrBlock）。
	// **门开 = 默认 = 出厂态**（2026-10-26 翻，依据 = docs/相对坐标地基_plan.md §3 批 5 的
	// 「不坏」+「变好」两条图像判据都转绿）；门关 = 显式写 `rebase = false`，是阴影归因的
	// 对照态。门开的行为（projectionSystem 生产动态原点，粒度算不出来才抛错）
	// 不在配置层——tests/test_render_origin.cppm 钉那条，本用例只钉「键读得对」。
	// 变异红线（每条实测，读数 → 交付报告；2026-10-25 立、2026-10-26 随翻默认换方向）：
	//   ① 成员初始化 coordinateRebase 翻成 false → 「成员初始化」「缺块」「缺键」三条红
	//      （默认漂移 = 出厂悄悄退回门关，而三台批 5 仪器都自己显式设门、看不见这件事）；
	//   ② 解析器键名 "rebase" 漂了 → 「显式 false」红（读不到 → 保 true）；
	//   ③ readCoordinateBlock 整个不接进 loadRuntimeConfig → **编译红**（static 函数未用
	//      = -Werror=unused-function，编译器直接拦死，形态上不可能静默存在）；
	//   ④ kRuntimeKeys 漏登记 "coordinate.rebase" → rt_cov「表撒谎」红 + 本用例的
	//      下钻/未知键三条红（coordinate 块不再被下钻，顶层表名反被喊未知）；
	//   ⑤ 块内拼错的子键不喊（下钻判据坏）→ 最后一条 LogTailer 用例红
	//      （实测经 ④ 的形态触发：键表没前缀 ⟹ hasUnknownKeyWarn 拿不到 warn 行）。
	//   ⑥ `readBoolKey` 改成「nullopt 也写 false」（把「不给值」当成「读到 false」）→
	//      「缺块/缺键」三条红 + 新增的「类型不符」四条红（默认 true 被冲成 false）。
	//      这条是 2026-11-10 sol2→lua_cpp 迁移点名的边界：false 与「没有值」不可混。
	{  // 成员初始化默认路径（不经 lua 文件）
		CHECK(RuntimeConfig{}.coordinateRebase == true);
	}
	{  // 缺块 / 空块 / 缺键 = true（三种「没写」形态同判 = 都落到结构体默认）
		TempLua f("rt_coord_empty", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->coordinateRebase == true);
		TempLua g("rt_coord_block_empty", "return { coordinate = {} }\n");
		auto r2 = loadRuntimeConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->coordinateRebase == true);
		TempLua h("rt_coord_nokey", "return { coordinate = { other_g5 = 1 } }\n");
		// other_g5 是块内未知键 → 未知键 warn（判据本体在下方 LogTailer 用例钉），
		// 这里只要求它**不改门**且加载不炸。
		auto r3 = loadRuntimeConfig(h.pathStr());
		REQUIRE(r3.has_value());
		CHECK(r3->coordinateRebase == true);
	}
	{  // 显式 true / 显式 false 都读得出（反向用例：漏读与错映射在两条上各红一次）
		TempLua t("rt_coord_true", "return { coordinate = { rebase = true } }\n");
		auto r = loadRuntimeConfig(t.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->coordinateRebase == true);  // 配置层**不拦** true（拦 = 静默形态；响亮失败在 projectionSystem）
		TempLua f2("rt_coord_false", "return { coordinate = { rebase = false } }\n");
		auto r2 = loadRuntimeConfig(f2.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->coordinateRebase == false);  // 🔴 门关态**必须**还能显式到达（阴影归因的对照臂）
	}
	{  // 🔴 值类型不符 = 与缺键同形（保默认、不报错）。`readBoolKey` 只在 `asBool()` 给值时才写
		// 目标，所以 `"yes"` / `1` / `0` / 表 全都落回默认。本块把这件事钉成**显式行为**而不是留白：
		// ① 别误以为布尔键有 `readStrictIntKey` 那种全类型严格面（那枚走 `get_type()`，另一条代码形状）；
		// ② 将来若把布尔键也改成类型严格，本断言红 ⟹ 逼改的人显式裁决，而不是悄悄多覆盖一种输入。
		// 句柄层「为什么非布尔不给值」→ tests/test_lua_config.cppm（那里钉 asBool，这里钉消费方）。
		// 选本键是因为默认是 **true**：默认 false 的键上「回落」与「读成 false」不可分，测不出东西。
		struct { const char* tag; const char* value; } bad[] = {
			{"str", R"("yes")"}, {"one", "1"}, {"zero", "0"}, {"tab", "{ true }"},
		};
		for (const auto& b : bad) {
			INFO("tag = " << b.tag);
			TempLua f((std::string("rt_coord_type_") + b.tag).c_str(),
				"return { coordinate = { rebase = " + std::string(b.value) + " } }\n");
			auto r = loadRuntimeConfig(f.pathStr());
			REQUIRE(r.has_value());                     // 不报错 = 本条的一半
			CHECK(r->coordinateRebase == true);         // 保默认 = 另一半
		}
	}
	{  // 🔴 拼错的标识符 = **装载错误**（lua_cpp 严格全局，ADR-0011 的 embedding 侧）。
		// 旧行为：`flase` 读成未定义全局 = nil ⟹ 键在但值是 nil ⟹ 保默认，笔误静默通过。
		// 现在 embedding 与 CLI 同档严格：未声明全局的**读**也是解析错误，消息带文件:行。
		// 这比"值类型不符"更好：`rebase = flase` 是笔误，不是刻意给一个非布尔值。
		TempLua f("rt_coord_typo_global", "return { coordinate = { rebase = flase } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(!r.has_value());
		CHECK(r.error().message.find("flase") != std::string::npos);
		CHECK(r.error().message.find("not declared") != std::string::npos);
	}
	// 🔴 未知键仍被拦（任务点名的那条）：coordinate 块被键表声明了点分前缀 ⟹ collectPresentKeys
	// 下钻一层，块内拼错的子键以 `coordinate.子键` 精确成员判据出声（债-129 第三刀口径）。
	// 阳性锚点（lintUnknownRuntimeKeys 接线被删 → 前两条 CHECK 红，同债-11 既有用例的判据形状）。
	LogTailer log;
	TempLua typo("rt_coord_typo", "return { coordinate = { rebse = true } }\n");
	RuntimeKeyTrace trace;
	auto rTypo = loadRuntimeConfig(typo.pathStr(), &trace);
	REQUIRE(rTypo.has_value());
	const std::string delta = log.delta();
	CHECK(hasUnknownKeyWarn(delta, "runtime", "coordinate.rebse"));   // 拼错的子键点名喊
	CHECK(delta.find("未知键 'coordinate'") == std::string::npos);     // 表名 = 前缀命中，不喊
	CHECK(std::ranges::find(trace.present, "coordinate.rebse") != trace.present.end());
	CHECK(rTypo->coordinateRebase == true);  // 拼错键不改门（也不炸）
}

// ═══════════════════════════════════════════════════════════════════════════
// diagnostics
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("diagnostics：空表 = 全默认（N6b 起无阴影字段；texelCanary=MAX）") {
	TempLua f("dg_empty", "return {}\n");
	auto r = loadDiagnosticsConfig(f.pathStr());
	REQUIRE(r.has_value());
	CHECK(r->texelCanary == ~uint64_t{0});
	CHECK(r->frameStats == 0u);
	CHECK(r->profiler == 0u);
	CHECK(r->textureForceSize == 0u);
	CHECK(r->rpcPort == 8788u);
	CHECK(r->rpc == false);
	CHECK(r->imgui == false);
	// N6b：阴影九字段（shadowPass / shadowPcss / shadowEvssm / pcss* / izb*）已从
	// DiagnosticsConfig 删除——交付形态的真相搬到 ShadowConfig（其默认值由下方
	// shadow_config 那组用例钉），这里只余「diagnostics 侧不再有阴影字段」的事实。
	// 缺文件同样全默认 + warn（不报错）
	std::string missing = (std::filesystem::temp_directory_path() / "kdx_cfg_no_such_diag.lua").string();
	auto m = loadDiagnosticsConfig(missing);
	REQUIRE(m.has_value());
	CHECK(m->texelCanary == ~uint64_t{0});
	CHECK(m->frameStats == 0u);
}

TEST_CASE("diagnostics：数值门负数=关哨兵（texel_canary=−1→MAX、frame_stats=−5→0）；正数原样") {
	{  // texel_canary：−1 → ~0（MAX=关）；0 是合法帧号（首帧）；正数原样
		TempLua f("dg_texel", "return { texel_canary = -1, frame_stats = -5, profiler = -2, texture_force_size = -1 }\n");
		auto r = loadDiagnosticsConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->texelCanary == ~uint64_t{0});
		CHECK(r->frameStats == 0u);   // max(0, −5)
		CHECK(r->profiler == 0u);     // max(0, −2)
		CHECK(r->textureForceSize == 0u);  // max(0, −1)
	}
	{  // 阳性对照：正数值原样进字段（负数夹取分支不是恒取 0）
		TempLua f("dg_pos", "return { texel_canary = 0, frame_stats = 30, profiler = 120, texture_force_size = 64 }\n");
		auto r = loadDiagnosticsConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->texelCanary == 0u);  // 0 = 合法帧号，不是"关"
		CHECK(r->frameStats == 30u);
		CHECK(r->profiler == 120u);
		CHECK(r->textureForceSize == 64u);
	}
}

TEST_CASE("diagnostics：rpc_host 合法 IPv4/主机名原样，非法值明确回落 loopback") {
	{
		TempLua f("dg_rpc_host_any", "return { rpc_host = \"0.0.0.0\" }\n");
		CHECK(loadDiagnosticsConfig(f.pathStr())->rpcHost == "0.0.0.0");
		TempLua g("dg_rpc_host_name", "return { rpc_host = \"localhost\" }\n");
		CHECK(loadDiagnosticsConfig(g.pathStr())->rpcHost == "localhost");
		TempLua h("dg_rpc_host_lan", "return { rpc_host = \"192.168.1.20\" }\n");
		CHECK(loadDiagnosticsConfig(h.pathStr())->rpcHost == "192.168.1.20");
	}
	{  // 非法（越界段 / 空白 / 空串 / IPv6 字面量）一律回落 loopback，但不 fail-fast。
		TempLua f("dg_rpc_host_bad", "return { rpc_host = \"999.1.1.1\" }\n");
		CHECK(loadDiagnosticsConfig(f.pathStr())->rpcHost == "127.0.0.1");
		TempLua g("dg_rpc_host_space", "return { rpc_host = \" 127.0.0.1\" }\n");
		CHECK(loadDiagnosticsConfig(g.pathStr())->rpcHost == "127.0.0.1");
		TempLua h("dg_rpc_host_empty", "return { rpc_host = \"\" }\n");
		CHECK(loadDiagnosticsConfig(h.pathStr())->rpcHost == "127.0.0.1");
		TempLua i("dg_rpc_host_v6", "return { rpc_host = \"::1\" }\n");
		CHECK(loadDiagnosticsConfig(i.pathStr())->rpcHost == "127.0.0.1");
	}
}

TEST_CASE("diagnostics：rpc_port 越界回落 8788（0/70000），合法值原样；bool 门双向可写（解析是活的）") {
	{
		TempLua f("dg_port0", "return { rpc_port = 0 }\n");
		CHECK(loadDiagnosticsConfig(f.pathStr())->rpcPort == 8788u);
		TempLua g("dg_port_hi", "return { rpc_port = 70000 }\n");
		CHECK(loadDiagnosticsConfig(g.pathStr())->rpcPort == 8788u);
		TempLua h("dg_port_ok", "return { rpc_port = 9999 }\n");
		CHECK(loadDiagnosticsConfig(h.pathStr())->rpcPort == 9999u);
	}
	{  // bool 门两侧：imgui / rpc（默认 false）可写 true、imgui 显式写 false 也生效。
	   // 若 bool 解析坏掉恒读默认，这些断言必红——纯默认值测试永远绿不了坏读取器。
	   // （N6a 起 shadow_pass 不再可用：旧阴影键出现 = 启动失败，见下方 fail-fast 用例；
	   //   「默认 true 的门可写 false」方向由 shadow_config 的 izb 用例接管。）
		TempLua f("dg_bools", "return { imgui = true, rpc = true, no_vvl = true }\n");
		auto r = loadDiagnosticsConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->imgui == true);
		CHECK(r->rpc == true);
		CHECK(r->noVvl == true);
		TempLua g("dg_bools_off", "return { imgui = false }\n");
		auto r2 = loadDiagnosticsConfig(g.pathStr());
		REQUIRE(r2.has_value());
		CHECK(r2->imgui == false);
	}
	{  // camera_probe 子表：数值字段 + 单字母键（SDL3 SDLK_A='a' 基，见 camera_config 组
	   // 注释："d"→SDLK_A+3=100）；非单字母 warn+忽略
		TempLua f("dg_probe", "return { camera_probe = { frame = 12, holdFrames = 3, key = \"d\" } }\n");
		auto r = loadDiagnosticsConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->cameraProbeFrame == 12u);
		CHECK(r->cameraProbeHold == 3u);
		CHECK(r->cameraProbeKey == 100u);  // SDLK_A(97) + 3
		TempLua g("dg_probe_bad", "return { camera_probe = { frame = 5, key = \"ab\" } }\n");
		auto r2 = loadDiagnosticsConfig(g.pathStr());
		REQUIRE(r2.has_value());  // warn 不报错
		CHECK(r2->cameraProbeKey == 0u);   // 非法键被忽略
		CHECK(r2->cameraProbeHold == 8u);  // **实际行为**：缺省回落 8
	}
}

TEST_CASE("diagnostics：dgc_static 空表回落 = false（默认关）+ 显式 true 被解析（批 12.3d · B2）") {
	// 契约（diagnostics.cppm:28）：RADV 静态 shader DGC spike 门**默认关**（实测性能亏
	// 1.85×，git:docs/archive/radv_static_dgc_spike.md）。解析实文（diagnostics_impl.cppm:141）：
	// cfg.dgcStatic = readBool("dgc_static", cfg.dgcStatic)——缺失回落 = 结构体默认值。
	{  // 空表 → false（变异红线：结构体默认翻成 true → 红）
		TempLua f("dg_dgc_def", "return {}\n");
		auto r = loadDiagnosticsConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->dgcStatic == false);
	}
	{  // 显式 true 生效（变异红线：bool 解析恒读默认 / key "dgc_static" 漂移 → 红）
		TempLua f("dg_dgc_on", "return { dgc_static = true }\n");
		auto r = loadDiagnosticsConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->dgcStatic == true);
	}
}

TEST_CASE("diagnostics：setDiagnostics → diagnostics() 单例往返（main 启动期唯一的填充路径）") {
	DiagnosticsConfig c;
	c.frameStats = 77;
	c.textureForceSize = 32;
	c.picking = true;  // N6b：原来这里用 shadowPass，字段已删；换任意标量门等价
	setDiagnostics(c);
	CHECK(diagnostics().frameStats == 77u);
	CHECK(diagnostics().textureForceSize == 32u);
	CHECK(diagnostics().picking == true);
	// 还原全默认，避免污染同进程其它用例（单例 = 进程级状态，谁改谁负责收尾）
	setDiagnostics(DiagnosticsConfig{});
	CHECK(diagnostics().frameStats == 0u);
}

TEST_CASE("shadow_config：setShadowConfig → shadowConfig() 单例往返（N6b 回灌路径）") {
	// 消费点全部经 shadowConfig() 读形态（六处签名不穿参数）⟹ 这条往返 = 那条回灌
	// 路径唯一的单测覆盖点。变异红线：main 的 setShadowConfig 删掉 → 交付时单例恒为
	// 出厂默认，本用例仍绿（它测的是 setter/getter 契约），但 just smoke 的
	// 「shadow: mode=…」回显行会与 configs/shadow.lua 不符。
	ShadowConfig c;
	c.mode = ShadowMode::evssm;
	c.izb = false;
	c.evssm.searchRadius = 41.0;
	setShadowConfig(c);
	CHECK(shadowConfig().mode == ShadowMode::evssm);
	CHECK(shadowConfig().izb == false);
	CHECK(shadowConfig().evssm.searchRadius == 41.0);
	// 还原出厂形态（单例 = 进程级状态，谁改谁负责收尾）
	setShadowConfig(ShadowConfig{});
	CHECK(shadowConfig().mode == ShadowMode::csm);
	CHECK(shadowConfig().izb == false);  // 交付默认关（2026-10-10 换红线，理由见 ShadowConfig 头注）
}

TEST_CASE("shadowFormPlan：形态决策表逐档四件事（N6b 选路判断的唯一收口）") {
	// 表本体是纯函数（不读单例）⟹ 这里逐档钉，加一档漏改一行立刻红。
	// 口径权威 = docs/shadow_routes_plan.md §2；本文件不抄表（红线 4），只钉**行为**。
	const auto planOf = [](ShadowMode m, bool izb) {
		const ShadowConfig c{.mode = m, .izb = izb};
		return shadowFormPlan(c);
	};
	// drawAtlas：none 之外三档都画（pcss/evssm 的软影建立在同一张 CSM 图集上）
	CHECK(shadowFormPlan(ShadowConfig{.mode = ShadowMode::none}).drawAtlas == false);
	for (const auto m : {ShadowMode::csm, ShadowMode::pcss, ShadowMode::evssm})
		CHECK(planOf(m, false).drawAtlas == true);
	// spvSuffix：只有两档软影有变体后缀（门关 = 零后缀 = 零变体的逐位红线）
	CHECK(planOf(ShadowMode::none, false).spvSuffix == "");
	CHECK(planOf(ShadowMode::csm, false).spvSuffix == "");
	CHECK(planOf(ShadowMode::pcss, false).spvSuffix == "_PCSS_SOFT");
	CHECK(planOf(ShadowMode::evssm, false).spvSuffix == "_EVSSM_SOFT");
	// buildEvssmMoments：只有 evssm 档建矩图（pcss 档图集照画但不建矩图）
	CHECK(planOf(ShadowMode::pcss, true).buildEvssmMoments == false);
	CHECK(planOf(ShadowMode::evssm, false).buildEvssmMoments == true);
	// consumeIzbMask：**只看 izb**，刻意不掺 drawAtlas（债-32 的收口 = IzbShadow 在
	// mode=none 下也构造、也每帧无条件清零）。变异红线：掺上 drawAtlas → 本断言红。
	CHECK(planOf(ShadowMode::none, true).consumeIzbMask == true);
	CHECK(planOf(ShadowMode::csm, false).consumeIzbMask == false);
	// contactShadow（债-178）：**只看 cfg.contactShadow**，同样刻意不掺 drawAtlas，且与 izb /
	// mode **正交**（三格各自独立）。变异红线：① 掺上 drawAtlas → 下面 `mode = none` 那条红
	// （接触阴影是独立的光照遮挡源，mode=none 时阴影图不画而太阳照旧，那一圈照样缺）；
	// ② 与 izb 串档 → 最后那条红；③ 表里漏填 → 前两条红。
	// 🔴 三档化（2026-11-07）后这里断的是**档位透传**而不是布尔：`ss` 与 `rt` 两档都要各自钉住
	// 「决策表不吞档」（吞成同一个值 = 装配层选错 SPV，而图上看不出区别）。
	{
		using CSM = ContactShadowMode;
		CHECK(shadowFormPlan(ShadowConfig{.contactShadow = CSM::off}).contactShadow == CSM::off);
		CHECK(shadowFormPlan(ShadowConfig{.contactShadow = CSM::screenSpace}).contactShadow
		      == CSM::screenSpace);
		CHECK(shadowFormPlan(ShadowConfig{.contactShadow = CSM::rayTraced}).contactShadow
		      == CSM::rayTraced);
		CHECK(shadowFormPlan(ShadowConfig{.mode = ShadowMode::none, .contactShadow = CSM::rayTraced})
		          .contactShadow == CSM::rayTraced);
		CHECK(shadowFormPlan(ShadowConfig{.mode = ShadowMode::evssm, .contactShadow = CSM::screenSpace})
		          .contactShadow == CSM::screenSpace);
		// 默认构造 = off（出厂形态：图里根本没有这条 pass，出厂锚的前提）
		CHECK(shadowFormPlan(ShadowConfig{}).contactShadow == CSM::off);
		// izb 与 contactShadow 各自独立：开 izb 不会带出接触阴影，反之亦然
		CHECK(planOf(ShadowMode::csm, true).contactShadow == CSM::off);
		CHECK(shadowFormPlan(ShadowConfig{.mode = ShadowMode::csm, .contactShadow = CSM::rayTraced})
		          .consumeIzbMask == false);
	}
	// **本用例刻意不测"本档的调参块"**：那个量在运行期没有消费者（两个 scene data 区
	// 同时被写、各自只有一个 shader 变体会读），给它写断言 = 自指绿例。调参按档分立的
	// 真护栏在 tests/test_render_list_shadow.cppm 的同名用例（串档即红）。
}

namespace {
bool containsKey(const std::vector<std::string>& v, std::string_view k) {
	for (const auto& s : v)
		if (s == k)
			return true;
	return false;
}
}  // namespace

TEST_CASE("diagnostics 回显覆盖率护栏：解析器读过的键集合 == 回显表键集合（双向）") {
	// 回显此前是手写子集（37 门只列 ~11 个，连默认开的阴影总开关都不出现）。
	// 本用例是防漂移护栏（git:docs/archive/gate_lint_plan.md §3-B）：两个方向都断——
	//   回显表删一行 / 解析器漏记一键 / 两处任一侧改拼写 → set 相等立刻红。
	// 探针子表字段只在表存在时才被读 → 测试文件写全三张探针表。
	// 变异红线：kGateEcho 删任一条目或 readBool/readI64 删记录行 → 本用例红。
	TempLua f("dg_keys", R"lua(
return {
  picking_probe = { frame = 0, x = 0, y = 0 },
  ui_click_probe = { frame = 0, x = 0, y = 0 },
  camera_probe = { frame = 0, key = "W", holdFrames = 8 },
}
)lua");
	DiagnosticsKeyTrace trace;
	auto r = loadDiagnosticsConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	const auto echo = diagnosticsEchoKeys();
	CHECK(echo.size() == 40u);            // 钉死门数：加门不更新回显表 → 这里先红
	CHECK(trace.read.size() == 40u);      // 解析器恰好读一遍（重复读 = 记录点放错层）
	for (const auto& k : echo)
		CHECK(containsKey(trace.read, k));    // 回显有而解析器不读 = 陈旧键
	for (const auto& k : trace.read)
		CHECK(containsKey(echo, k));          // 解析器读而回显不列 = 撒谎行（原病灶）
}

TEST_CASE("diagnostics 未知键：拼错的顶层键被记录且不在读集（lint 判据成立）；正确键不误报") {
	TempLua f("dg_typo", "return { no_vvvl = true, shadow_pas = true, no_vvl = true }\n");
	DiagnosticsKeyTrace trace;
	auto r = loadDiagnosticsConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	CHECK(trace.present.size() == 3u);
	CHECK(containsKey(trace.present, "no_vvvl"));
	CHECK(containsKey(trace.present, "shadow_pas"));
	// 反向用例（常错的 lint = 被静音的 lint）：拼写正确的键必须**在**读集里，
	// 探针表名本身不算未知键（前缀 = 子表字段键的表名前缀）
	CHECK(containsKey(trace.read, "no_vvl"));
	CHECK_FALSE(containsKey(trace.read, "no_vvvl"));
	CHECK_FALSE(containsKey(trace.read, "shadow_pas"));
	// 解析本身不受影响：正确键照常生效
	CHECK(r->noVvl == true);
}

TEST_CASE("diagnostics 未知键（探针子表）：探针表名不算未知键——前缀判据的正向对照；债-129 第三刀下钻后子键走精确成员") {
	// 若判据写成「回显键名全名 == 顶层键」，三张探针表名会全被误报（子表字段的
	// 回显拼写是 `表名.字段`）。本用例钉住「表名 → 前缀命中 → 不喊」。债-129 第三刀：
	// picking_probe 被下钻，present 多出 `picking_probe.frame`（合法子键 = 精确成员，
	// 不喊）。变异红线：下钻段删掉 → present.size() 红；精确成员判据写成前缀 → 本用例
	// 仍绿但「探针子表内拼错」用例（见下方第三刀 diagnostics 嵌套阳性锚点）红。
	TempLua f("dg_probetab", "return { picking_probe = { frame = 5 }, rpc_port = 9999 }\n");
	DiagnosticsKeyTrace trace;
	auto r = loadDiagnosticsConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	REQUIRE(trace.present.size() == 3u);  // picking_probe / picking_probe.frame / rpc_port
	CHECK(containsKey(trace.present, "picking_probe.frame"));
	for (const auto& key : trace.present) {
		// 与 lintUnknownDiagnosticsKeys 同判据（债-129 第三刀口径）：含 `.` = 回显表
		// 精确成员；不含 `.` = 任一回显键名的 `.` 前缀等于它（判据的表 = 回显表本身）
		const bool dotted = key.find('.') != std::string::npos;
		bool known = false;
		for (const auto& e : diagnosticsEchoKeys()) {
			std::string_view ev{e};
			if (dotted ? (ev == key) : (ev.substr(0, ev.find('.')) == key))
				known = true;
		}
		CHECK(known);  // known = false 会被解析器 warn，但 warn 测不到——这里测判据本体
	}
	CHECK(r->rpcPort == 9999u);  // 合法值照常生效（lint 不改解析结果）
}

TEST_CASE("diagnostics cull_replay：三态各自生效 + 缺键回落 cpu + 未知值 fail-fast") {
	// 债-30 方案 C（docs/cpu_perf_plan.md §4）。为什么未知值必须启动失败而不是回落默认：
	// 回落的失效形态 = "你以为在测 GPU 剔除路，其实跑的是 CPU 路"，而两种读数看起来都
	// 合理（present_mode / aa 的同一条纪律）。反向用例（合法值不误拒）逐态各钉一条。
	auto load = [](std::string_view body) {
		TempLua f("dg_cullreplay", body);
		return loadDiagnosticsConfig(f.pathStr(), nullptr);
	};
	CHECK(load("return {}\n")->cullReplay == CullReplayMode::cpu);  // 缺键 = 出厂默认
	CHECK(load("return { cull_replay = \"cpu\" }\n")->cullReplay == CullReplayMode::cpu);
	CHECK(load("return { cull_replay = \"gpu_lagged\" }\n")->cullReplay == CullReplayMode::gpuLagged);
	CHECK(load("return { cull_replay = \"gpu_sync\" }\n")->cullReplay == CullReplayMode::gpuSync);
	const auto bad = load("return { cull_replay = \"gpu\" }\n");  // 前缀命中也不算合法
	CHECK_FALSE(bad.has_value());
	if (!bad)
		CHECK(bad.error().message.find("cull_replay") != std::string::npos);
	// 回显 = 配置名本身，且差集语义下默认值不喊（默认配置写进 lua 也不狂喊）
	const DiagnosticsConfig d;
	CHECK(describeDiagnosticsGates(d, d).find("cull_replay") == std::string::npos);
	DiagnosticsConfig c;
	c.cullReplay = CullReplayMode::gpuSync;
	CHECK(describeDiagnosticsGates(c, d) == "cull_replay=gpu_sync");
	CHECK(std::string_view{cullReplayName(CullReplayMode::gpuLagged)} == "gpu_lagged");
}

TEST_CASE("diagnostics material_debug：五态各自生效 + 缺键回落 off + 未知值 fail-fast") {
	// A3d-1：与 cull_replay 同一纪律（未知值不静默回落 = 以为在拍某标定视图，其实拍空门）。
	auto load = [](std::string_view body) {
		TempLua f("dg_material_debug", body);
		return loadDiagnosticsConfig(f.pathStr(), nullptr);
	};
	CHECK(load("return {}\n")->materialDebug == MaterialDebugView::off);
	CHECK(load("return { material_debug = \"off\" }\n")->materialDebug
		== MaterialDebugView::off);
	CHECK(load("return { material_debug = \"diffuse_base\" }\n")->materialDebug
		== MaterialDebugView::diffuseBase);
	CHECK(load("return { material_debug = \"spec_f0\" }\n")->materialDebug
		== MaterialDebugView::specF0);
	CHECK(load("return { material_debug = \"transmission\" }\n")->materialDebug
		== MaterialDebugView::transmission);
	CHECK(load("return { material_debug = \"roughness\" }\n")->materialDebug
		== MaterialDebugView::roughness);
	const auto bad = load("return { material_debug = \"diffuse\" }\n");
	CHECK_FALSE(bad.has_value());
	if (!bad)
		CHECK(bad.error().message.find("material_debug") != std::string::npos);
	// 回显名 / shader push 编码：off=0，四视图 1..4（与 shader kMaterialDebug* 常量同序）
	CHECK(std::string_view{materialDebugViewName(MaterialDebugView::off)} == "off");
	CHECK(std::string_view{materialDebugViewName(MaterialDebugView::diffuseBase)}
		== "diffuse_base");
	CHECK(std::string_view{materialDebugViewName(MaterialDebugView::specF0)} == "spec_f0");
	CHECK(std::string_view{materialDebugViewName(MaterialDebugView::transmission)}
		== "transmission");
	CHECK(std::string_view{materialDebugViewName(MaterialDebugView::roughness)} == "roughness");
	CHECK(materialDebugViewShaderCode(MaterialDebugView::off) == 0u);
	CHECK(materialDebugViewShaderCode(MaterialDebugView::diffuseBase) == 1u);
	CHECK(materialDebugViewShaderCode(MaterialDebugView::specF0) == 2u);
	CHECK(materialDebugViewShaderCode(MaterialDebugView::transmission) == 3u);
	CHECK(materialDebugViewShaderCode(MaterialDebugView::roughness) == 4u);
	DiagnosticsConfig c;
	c.materialDebug = MaterialDebugView::specF0;
	CHECK(describeDiagnosticsGates(c, DiagnosticsConfig{}) == "material_debug=spec_f0");
}

TEST_CASE("diagnostics 回显 describe：全默认 = 空串；改动只列改动门（info 差集语义）；debug 全量") {
	const DiagnosticsConfig d;
	// 反向用例：全默认一个都不喊（configs 写满默认值不狂喊的实现基础）
	CHECK(describeDiagnosticsGates(d, d).empty());
	DiagnosticsConfig c;
	c.textureForceSize = 32;
	c.picking = true;  // N6b：原来这里改的是 izbShadow / shadowPass（字段已删，改判任意标量门）
	const std::string s = describeDiagnosticsGates(c, d);
	CHECK(s.find("texture_force_size=32") != std::string::npos);
	CHECK(s.find("picking=true") != std::string::npos);
	CHECK(s.find("no_vvl") == std::string::npos);       // 未动的门不出现
	CHECK(s.find("texel_canary") == std::string::npos); // 未动的哨兵门不出现
	const std::string all = describeAllDiagnosticsGates(d);
	// 全量表 = 39 段 `k=v`（空格分隔），抽查首、中、尾与两个特殊格式条目
	CHECK(std::ranges::count(all, '=') == 40);
	CHECK(all.find("no_vvl=false") != std::string::npos);
	CHECK(all.find("cull_replay=cpu") != std::string::npos);
	CHECK(all.find("fault_poll=false") != std::string::npos);  // device fault masked 轮询门
	CHECK(all.find("gpuav_compat=false") != std::string::npos);  // VVL GPU-AV 兼容模式门
	CHECK(all.find("heap_slot_audit=false") != std::string::npos);  // heap 槽内容对账门
	// 债-140 H3 毒化实验两枚键（poison_scope 是**字符串值**门，回显形态与 bool 门不同）
	CHECK(all.find("poison_gpu_mem=false") != std::string::npos);
	CHECK(all.find("poison_scope=all") != std::string::npos);
	CHECK(all.find("texel_canary=off") != std::string::npos);  // MAX 哨兵出可读文本
	CHECK(all.find("camera_probe.key=none") != std::string::npos);
	CHECK(all.find("camera_probe.holdFrames=0") != std::string::npos);
	// N6b：阴影九键不在 diagnostics 回显里（配置面 = configs/shadow.lua，回显由
	// describeAllShadowGates 承担，见下方 shadow 侧用例）
	CHECK(all.find("shadow") == std::string::npos);
	CHECK(all.find("izb") == std::string::npos);
	CHECK(all.find("pcss") == std::string::npos);
}

// ═══════════════════════════════════════════════════════════════════════════
// shadow_config（批 N6a，docs/shadow_routes_plan.md §2 定案的配置面）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("shadow_config：mode 四值各自解析正确 + 缺键回落交付默认 + 配置名往返（回显=配置名）") {
	auto load = [](std::string_view body) {
		TempLua f("sh_mode", body);
		return loadShadowConfig(f.pathStr());
	};
	// 回落断言的基准 = ShadowConfig{} 符号本身（不把默认值抄第二遍当断言）；
	// 「默认 = 交付形态（mode=csm、izb=false，2026-10-10 换红线）」由结构体定义承载（shadow_config.cppm）。
	const ShadowConfig def;
	{
		auto r = load("return {}\n");
		REQUIRE(r.has_value());
		CHECK(r->mode == def.mode);
		CHECK(r->izb == def.izb);
		CHECK(r->izbGrid == def.izbGrid);
		CHECK(r->izbDumpFrame == def.izbDumpFrame);
		CHECK(r->pcss.sunDegrees == def.pcss.sunDegrees);
		CHECK(r->evssm.maxPenumbra == def.evssm.maxPenumbra);
	}
	// 四值逐个命中（反向用例：合法值不误拒）
	CHECK(load("return { mode = \"none\" }\n")->mode == ShadowMode::none);
	CHECK(load("return { mode = \"csm\" }\n")->mode == ShadowMode::csm);
	CHECK(load("return { mode = \"pcss\" }\n")->mode == ShadowMode::pcss);
	CHECK(load("return { mode = \"evssm\" }\n")->mode == ShadowMode::evssm);
	// 名字往返：shadowModeName → parseShadowMode 同集合（cullReplayName 同一条护栏形状）
	for (const auto m : {ShadowMode::none, ShadowMode::csm, ShadowMode::pcss, ShadowMode::evssm}) {
		auto p = parseShadowMode(shadowModeName(m));
		REQUIRE(p.has_value());
		CHECK(*p == m);
	}
	CHECK(std::string_view{shadowModeName(ShadowMode::evssm)} == "evssm");
}

TEST_CASE("shadow_config：未知 mode fail-fast 且错误列出全部合法值（不静默回落）") {
	// 回落的失效形态 = "你以为在测 EVSSM 其实跑的是 CSM"（cull_replay / present_mode / aa
	// 的同一条纪律）。变异红线：解析表加 else 回落 → 本用例红。
	TempLua f("sh_badmode", "return { mode = \"evssm2\" }\n");
	auto r = loadShadowConfig(f.pathStr());
	CHECK_FALSE(r.has_value());
	if (r)
		return;  // 上面已红；下面解引用 error() 只在失败路径成立
	const std::string& msg = r.error().message;
	CHECK(msg.find("mode") != std::string::npos);
	CHECK(msg.find("\"none\"") != std::string::npos);   // 错误文本列出合法值
	CHECK(msg.find("\"csm\"") != std::string::npos);
	CHECK(msg.find("\"pcss\"") != std::string::npos);
	CHECK(msg.find("\"evssm\"") != std::string::npos);
	CHECK(msg.find("evssm2") != std::string::npos);     // 且回显写错的值本体
	// parseShadowMode 独立面：大小写敏感（"CSM" 不合法）、空串不合法、四合法值不误拒
	CHECK_FALSE(parseShadowMode("CSM").has_value());
	CHECK_FALSE(parseShadowMode("").has_value());
	CHECK(parseShadowMode("none").has_value());
	CHECK(parseShadowMode("csm").has_value());
	CHECK(parseShadowMode("pcss").has_value());
	CHECK(parseShadowMode("evssm").has_value());
}

TEST_CASE("shadow_config：缺文件回落交付默认（warn 不报错，与 diagnostics 同口径）") {
	std::string missing =
		(std::filesystem::temp_directory_path() / "kdx_cfg_no_such_shadow.lua").string();
	auto m = loadShadowConfig(missing);
	REQUIRE(m.has_value());
	CHECK(m->mode == ShadowConfig{}.mode);
	CHECK(m->izb == ShadowConfig{}.izb);
	CHECK(m->pcss.searchRadius == ShadowConfig{}.pcss.searchRadius);
}

TEST_CASE("shadow_config：数值键 clamp 边界（sun_degrees [0,5]、两半径 [1,64]）；pcss/evssm 按档分立不串味") {
	// clamp 口径 = 旧 pcss_* 三键原样（diagnostics_impl applyScalarGates 的 std::clamp 界）。
	{  // 下界外 → 界值（不是 0、不是原值）
		TempLua f("sh_clamp_lo",
			"return { pcss = { sun_degrees = -1.0, search_radius = 0.5, max_penumbra = 0.0 } }\n");
		auto r = loadShadowConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->pcss.sunDegrees == 0.0);
		CHECK(r->pcss.searchRadius == 1.0);
		CHECK(r->pcss.maxPenumbra == 1.0);
	}
	{  // 上界外 → 界值
		TempLua f("sh_clamp_hi",
			"return { pcss = { sun_degrees = 99.0, search_radius = 100.0, max_penumbra = 65.0 } }\n");
		auto r = loadShadowConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->pcss.sunDegrees == 5.0);
		CHECK(r->pcss.searchRadius == 64.0);
		CHECK(r->pcss.maxPenumbra == 64.0);
	}
	{  // 界内原样（clamp 不是恒取界）
		TempLua f("sh_inrange",
			"return { pcss = { sun_degrees = 2.5, search_radius = 16.0, max_penumbra = 32.0 } }\n");
		auto r = loadShadowConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->pcss.sunDegrees == 2.5);
		CHECK(r->pcss.searchRadius == 16.0);
		CHECK(r->pcss.maxPenumbra == 32.0);
	}
	{  // 按档分立（债-16⑤ 的消账锚点）：pcss 写值不串 evssm，evssm 未写键保默认
		TempLua f("sh_split",
			"return { pcss = { sun_degrees = 1.0 }, evssm = { sun_degrees = 2.0, search_radius = 8.0 } }\n");
		auto r = loadShadowConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->pcss.sunDegrees == 1.0);
		CHECK(r->evssm.sunDegrees == 2.0);
		CHECK(r->evssm.searchRadius == 8.0);
		CHECK(r->pcss.searchRadius == ShadowConfig{}.pcss.searchRadius);  // 未写键 = 默认
		CHECK(r->evssm.maxPenumbra == ShadowConfig{}.evssm.maxPenumbra);
	}
}

TEST_CASE("shadow_config：izb 子表形态（on+grid+dump_frame；grid clamp [64,2048]、类型错与扁平布尔 fail-fast）") {
	{  // 扁平布尔 = 报错（硬切 2026-10-17：布尔/表双读 = 「扁平键双读兼容 = 两个真相源」
	   // 红线的活体违反，被债-129 第三刀嵌套键护栏照出后主 agent 裁删）。两向都要钉：
	   // 变异红线：applyIzbKey 的 boolean 分支加回来 → 本块两条红。
		TempLua f("sh_izb_flat0", "return { izb = false }\n");
		auto r = loadShadowConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("izb must be a table") != std::string::npos);
		TempLua g("sh_izb_flat1", "return { izb = true }\n");
		CHECK_FALSE(loadShadowConfig(g.pathStr()).has_value());
	}
	{  // 子表三键各命中
		TempLua f("sh_izb_tab", "return { izb = { on = false, grid = 1024, dump_frame = 7 } }\n");
		auto r = loadShadowConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->izb == false);
		CHECK(r->izbGrid == 1024u);
		CHECK(r->izbDumpFrame == 7u);
	}
	{  // 子表缺 on = 保默认 **false**（交付默认，2026-10-10）；grid 越界夹 [64,2048]；
	   // dump_frame 负数 = 0（旧 izb_* 口径）
		TempLua f("sh_izb_clamp", "return { izb = { grid = 10, dump_frame = -3 } }\n");
		auto r = loadShadowConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->izb == false);  // 只写 grid/dump_frame 不动开关 = 保交付默认
		CHECK(r->izbGrid == 64u);
		CHECK(r->izbDumpFrame == 0u);
		TempLua g("sh_izb_big", "return { izb = { grid = 99999 } }\n");
		CHECK(loadShadowConfig(g.pathStr())->izbGrid == 2048u);
	}
	{  // 类型错 = 报错不静默（"配置写了、什么都没发生"是本项目最怕的失效形态）
		TempLua f("sh_izb_str", "return { izb = \"yes\" }\n");
		CHECK_FALSE(loadShadowConfig(f.pathStr()).has_value());
	}
}

TEST_CASE("shadow_config：csm.slope_bias（斜率深度偏置）——出厂 16、显式值生效、clamp [0,64]、0 不被吞") {
	// 判据来源 = 本批实测（出厂默认 16 的读数 → ShadowCsmTuning::slopeBias 注释）+ 闭式口径
	// 「clamp 不是恒取界、0 是合法档（= 关闭）」。
	// 变异红线（实测形态，逐条跑过）：① 默认值 16.0 改成 15.0 → 「出厂默认」两条红；
	// ② std::clamp 整条删掉 → 上下界两条红；③ 把 `v ? *v : into.slopeBias` 写成真值判据
	// `v && *v ? …`（= 「0 当缺省」）→ 「0 不被吞」红（0 = 关闭档，被读成缺省 = 门关红线从此
	// 关不拢）；④ 键轨迹里的键名改拼写 → 回显覆盖率护栏红（🔴 不能整行删：`trace` 会变成
	// 未用参数被 -Werror=unused-parameter 拦下，拿到的是"编译红"而不是"判据红"，同 skill
	// 「谓词类变异要保留参数使用」）；⑤ 回显表删掉本行 → 覆盖率护栏 + 本用例的 present 断言红。
	const auto load = [](std::string_view body) {
		TempLua f("sh_csm", body);
		return loadShadowConfig(f.pathStr());
	};
	{  // 出厂默认 = 0.0（🔴 这里**刻意写字面量**而不是 `ShadowConfig{}` 符号：本键的出厂值是
	   // 红线锚的取数口径，只钉符号 = 「默认值被人改了」测不出来；其余回落断言仍吃符号。
	   // 为什么是 8 不是 16 → `ShadowCsmTuning::slopeBias` 注释里的定档表：16 那一档靶上
	   // 闭式真实影带存活率 = 0%，等于拿真影子换读数）
		CHECK(ShadowConfig{}.csm.slopeBias == 0.0);
		auto r = load("return {}\n");
		REQUIRE(r.has_value());
		CHECK(r->csm.slopeBias == 0.0);
		TempLua g("sh_csm_empty", "return { csm = { } }\n");  // 空块 = 回落（预留块的老形态）
		auto e = loadShadowConfig(g.pathStr());
		REQUIRE(e.has_value());
		CHECK(e->csm.slopeBias == 0.0);
	}
	{  // 显式给值生效（界内原样 + 上界 clamp）
		CHECK(load("return { csm = { slope_bias = 6.5 } }\n")->csm.slopeBias == 6.5);
		CHECK(load("return { csm = { slope_bias = 64.0 } }\n")->csm.slopeBias == 64.0);
		// ⚠ 出厂值 = 0 之后，**两条曾经有效的断言退化成恒真，已删**（2026-10-19）：
		//   ① 「显式 0 不被当缺省吞掉」——默认就是 0，吞与不吞同值；
		//   ② 「clamp 下界 −1 → 0」——夹到 0 与回落默认 0 同值，结果分不出来。
		//   别把它们"顺手补回来"当成覆盖率：那种断言红了也不指向任何缺陷。
		//   门关（本键 = 0）的真实证据在**消费点**（`test_state_kit` 断言 `depthBiasEnable ==
		//   false`）与截图逐位对拍（skill kdx-verify 的门关口径），不在解析器里。
		CHECK(load("return { csm = { slope_bias = -1 } }\n").has_value());  // 越界不被拒（只夹）
	}
	{  // 反向用例（clamp 上界；下界见上方说明——默认 0 下不可判，已删）：
	   // 越界**夹到界值**——不是被拒（解析仍成功），也不是原样通过
		auto hi = load("return { csm = { slope_bias = 1000 } }\n");
		REQUIRE(hi.has_value());
		CHECK(hi->csm.slopeBias == 64.0);
	}
	{  // csm 存在但不是表 = 报错不静默（"配置写了、什么都没发生"是本项目最怕的失效形态；
	   // 判据本体 = checkTableOrAbsent，csm 自本批起与 pcss/evssm 同吃这道闸门）
		TempLua f("sh_csm_scalar", "return { csm = 5 }\n");
		auto r = loadShadowConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("csm must be a table") != std::string::npos);
	}
	{  // 块内拼错的子键：进 present（下钻采集）、不进读集、**不落到字段上**
	   // （批 N6a 时代 csm 无点分成员 ⟹ 不钻，"写了不认识的子键"既不报错也不生效；
	   //  填入第一枚键后 declaresNestedKeys 认它 ⟹ 本用例钉的是"从此会喊"）
		TempLua f("sh_csm_typo", "return { csm = { slope_bia = 5 } }\n");
		ShadowKeyTrace trace;
		auto r = loadShadowConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(containsKey(trace.present, "csm.slope_bia"));
		CHECK_FALSE(containsKey(trace.read, "csm.slope_bia"));
		CHECK(r->csm.slopeBias == 0.0);  // 拼错的键没被当成 slope_bias 读进来（回落出厂 0）
	}
}

TEST_CASE("shadow_config：csm.force_cascade（强制选级诊断键）——出厂 -1、0 不被吞、clamp [-1,7]") {
	// 判据来源 = 本键的契约（-1 = 关 / 0..count-1 = 钉级 / 越界只夹不拒），口径与 slope_bias
	// 那条同形。变异红线（逐条对应下面哪一臂）：① 默认值 -1 改成 0 → 「出厂默认」两条红
	// （0 = 钉第 0 级，出厂画面从此不是出厂画面）；② `f ? *f : …` 写成真值判据 `f && *f`
	// → 「0 不被吞」红（钉级 0 被读成关，量具最要紧的「级 0 vs 级 3」差分从此变成「关 vs 级 3」）；
	// ③ clamp 上界
	// 7 改成 64 → 「写 99 夹到 7」红；下界 -1 改成 -64 → 「写 -5 夹到 -1」红；④ clamp 整条
	// 删掉 → 两条越界臂都红；⑤ 键轨迹漏记 / 回显表漏行 → 覆盖率护栏红（键数钉 14 先红）。
	const auto load = [](std::string_view body) {
		TempLua f("sh_fc", body);
		return loadShadowConfig(f.pathStr());
	};
	{  // 出厂默认 = -1（**写字面量**而不是 `ShadowConfig{}` 符号：本键的出厂值是"门关逐位
	   // 不变"红线的取数口径，只钉符号 = 默认值被人改了测不出来）
		CHECK(ShadowConfig{}.csm.forceCascade == -1);
		CHECK(load("return {}\n")->csm.forceCascade == -1);
		TempLua e("sh_fc_empty", "return { csm = { } }\n");  // 空块 = 回落
		CHECK(loadShadowConfig(e.pathStr())->csm.forceCascade == -1);
		TempLua b("sh_fc_noblock", "return { mode = \"csm\" }\n");  // 整块缺失 = 回落
		CHECK(loadShadowConfig(b.pathStr())->csm.forceCascade == -1);
	}
	{  // 显式给值生效；🔴 0 是**合法档**（钉第 0 级），不许被当缺省吞掉
		CHECK(load("return { csm = { force_cascade = 0 } }\n")->csm.forceCascade == 0);
		CHECK(load("return { csm = { force_cascade = 2 } }\n")->csm.forceCascade == 2);
		CHECK(load("return { csm = { force_cascade = 3 } }\n")->csm.forceCascade == 3);
		// 与 slope_bias 同时给：两键各读各的，互不串（同块两键的接线判据）
		CHECK(load("return { csm = { slope_bias = 6.5, force_cascade = 2 } }\n")->csm.slopeBias == 6.5);
		CHECK(load("return { csm = { slope_bias = 6.5, force_cascade = 2 } }\n")->csm.forceCascade == 2);
	}
	{  // 越界**夹到界值**（不是被拒，也不是原样通过）；-5 夹回 -1 = 夹回"关"这一侧
		auto hi = load("return { csm = { force_cascade = 99 } }\n");
		REQUIRE(hi.has_value());
		CHECK(hi->csm.forceCascade == 7);
		auto lo = load("return { csm = { force_cascade = -5 } }\n");
		REQUIRE(lo.has_value());
		CHECK(lo->csm.forceCascade == -1);
		// 夹完仍是整数语义：写 1.7 → 截断为 1（消费端按整数比射程，不四舍五入到 2）
		CHECK(load("return { csm = { force_cascade = 1.7 } }\n")->csm.forceCascade == 1);
	}
	{  // 块内拼错的子键：进 present、不进读集、不落到字段上（同 slope_bias 那条的形态）
		TempLua f("sh_fc_typo", "return { csm = { force_cascad = 2 } }\n");
		ShadowKeyTrace trace;
		auto r = loadShadowConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(containsKey(trace.present, "csm.force_cascad"));
		CHECK_FALSE(containsKey(trace.read, "csm.force_cascad"));
		CHECK(r->csm.forceCascade == -1);  // 拼错的键没被当成 force_cascade 读进来
	}
}

TEST_CASE("shadow_config：contact_shadow（债-178 接触阴影）——出厂 off、三档各自生效、非字符串与旧布尔报错") {
	// 判据来源 = 本键的契约（顶层**档位字符串**，默认 "off" = 出厂截图锚不动）。
	// 变异红线（逐条对应下面哪一臂）：
	// ① `ShadowConfig::contactShadow` 默认改成非 off → 「出厂默认」两条红（出厂画面从此多一条 pass）；
	// ② 类型闸门整条删掉、改回 `LuaValue::asString()` 宽松直读 → 「旧布尔必须拒」那组红
	//    （`contact_shadow = false` 被静默读成 off 而**不报错**：一个已配好接触阴影的配置目录
	//    看起来一切正常，而它其实什么都没接 = 本仓最怕的「配置写了、什么都没发生」）；
	// ③ 键轨迹漏记 `contact_shadow` / 回显表漏行 → 覆盖率护栏红（键数钉 15 先红）；
	// ④ 解析器读了但没写进 cfg → 「显式档生效」红；
	// ⑤ `contactShadowModeName` 与 `parseContactShadowMode` 集合漂移 → 下面的**往返**断言红。
	using CSM = ContactShadowMode;
	const auto load = [](std::string_view body) {
		TempLua f("sh_contact", body);
		return loadShadowConfig(f.pathStr());
	};
	{  // 出厂默认 = off（**写枚举字面量**而不是 `ShadowConfig{}` 符号：本键的出厂值是出厂截图锚
	   // a7f66306a94ffb6e 的取数口径，只钉符号 = 默认值被人改了测不出来）
		CHECK(ShadowConfig{}.contactShadow == CSM::off);
		auto r = load("return {}\n");
		REQUIRE(r.has_value());
		CHECK(r->contactShadow == CSM::off);
		// 显式 "off" 与缺省同值（这条不是恒真断言：它钉的是「写了 off 确实关掉」）
		CHECK(load("return { contact_shadow = \"off\" }\n")->contactShadow == CSM::off);
	}
	{  // 三档各自生效（**逐档**，不是"非 off 即开"：装配层按档位选 SPV，吞档 = 选错 frag）
		CHECK(load("return { contact_shadow = \"ss\" }\n")->contactShadow == CSM::screenSpace);
		// 🔴 `"rt"` 是**有效档**（2026-11-07 恢复原名）。它一度被改名 `"rt-experimental"` 并拒绝
		// 旧名，理由「向阳侧方向错误，根因挂 TLAS/BLAS 几何」——归因已推翻，真根因是
		// `RtgiGridTuning::rtOrigin` 零值哨兵（债-187）。见 configs/shadow.lua 的键注释。
		CHECK(load("return { contact_shadow = \"rt\" }\n")->contactShadow == CSM::rayTraced);
		// 与其它键互不串（同文件其它键照常回落，本键照常生效）
		TempLua g("sh_contact_mix",
			"return { mode = \"pcss\", contact_shadow = \"ss\", izb = { on = true } }\n");
		auto m = loadShadowConfig(g.pathStr());
		REQUIRE(m.has_value());
		CHECK(m->mode == ShadowMode::pcss);
		CHECK(m->izb == true);
		CHECK(m->contactShadow == CSM::screenSpace);
	}
	{  // **回显 = 配置名**往返（钉住 contactShadowModeName 与 parseContactShadowMode 同集合）：
	   // 解析出来的档，用回显打出来的名字再解析一次必须回到同一档。
	   // 变异红线：把 "ss" 的名字改成 "screen_space" 而解析表没改 → 本组红（日志里的名字
	   // 与配置里能写的名字分叉 = 用户照着日志改配置，改完静默失效）。
		for (CSM mode : {CSM::off, CSM::screenSpace, CSM::rayTraced}) {
			const std::string name = contactShadowModeName(mode);
			auto back = parseContactShadowMode(name);
			REQUIRE(back.has_value());
			CHECK(*back == mode);
		}
	}
	{  // 非法值 = **报错不静默**。两组：① 未知字符串（拼错）；② 非字符串（含**旧布尔形态**）。
	   // 🔴 ② 里的 `false` / `true` 两行是三档化之后的**新增判据**：本键从布尔换成枚举，
	   // 旧配置里的布尔必须响亮拒绝并点名新写法（静默读成 off = 已经配好的门看起来开了其实没开）。
		for (const char* body : {
				 "return { contact_shadow = \"SS\" }\n",
				 "return { contact_shadow = \"screen_space\" }\n",
				 "return { contact_shadow = \"raytrace\" }\n",
				 // 2026-11-07 那一轮短暂用过的改名，已随根因改判一起撤销 ⟹ 它**不是**合法值
				 // （钉住"只有一个 rt 配置名"，避免改名残留成两个都能写的双真相源）
				 "return { contact_shadow = \"rt-experimental\" }\n",
				 "return { contact_shadow = 0 }\n",
				 "return { contact_shadow = { on = true } }\n" }) {
			auto r = load(body);
			REQUIRE_FALSE(r.has_value());
			CHECK(r.error().message.find("contact_shadow must be") != std::string::npos);
		}
		for (const char* body : {
				 "return { contact_shadow = false }\n",
				 "return { contact_shadow = true }\n" }) {
			auto r = load(body);
			REQUIRE_FALSE(r.has_value());
			CHECK(r.error().message.find("不再是布尔") != std::string::npos);
		}
	}
	{  // 键轨迹：读了（进 read，覆盖率护栏的输入）；拼错的顶层键进 present 而不进 read
		TempLua f("sh_contact_trace", "return { contact_shadow = \"rt\" }\n");
		ShadowKeyTrace trace;
		auto r = loadShadowConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(containsKey(trace.read, "contact_shadow"));
		CHECK(containsKey(trace.present, "contact_shadow"));
		// 顶层标量**不下钻**（declaresNestedKeys 只认有点分成员的块）——写个子表也不会被钻，
		// 而它上面那条类型闸门会先报错，所以这里钉的是「present 里就是裸键名」这一格。
		CHECK_FALSE(containsKey(trace.present, "contact_shadow.on"));
	}
	{  // 回显差集：偏离出厂值时**必须**带出这一行（gate_lint / 启动日志的"这台机器开了什么"）。
	   // 拼写 = **档位名**（`contactShadowModeName` 的 "ss" / "rt"），不是 0/1、不是 true/false。
	   // 🔴 三档化后这里钉的是「日志里打出来的名字 == 配置里能写的名字」：日志读起来是
	   // `contact_shadow=ss`，用户就去配置里写 `"ss"`；回显若打成枚举序号或全名，这条链就断，
	   // 而断了不报错——上面那组「回显 = 配置名」往返断言钉的是同一件事的另一半。
		const ShadowConfig ss{.contactShadow = CSM::screenSpace};
		CHECK(describeShadowGates(ss, ShadowConfig{}).find("contact_shadow=ss")
			!= std::string::npos);
		const ShadowConfig rt{.contactShadow = CSM::rayTraced};
		CHECK(describeShadowGates(rt, ShadowConfig{}).find("contact_shadow=rt")
			!= std::string::npos);
		CHECK(describeShadowGates(ShadowConfig{}, ShadowConfig{}).empty());
		// 全量回显恒列（debug 级那一行是"阴影门到底是什么状态"的一行真相）
		CHECK(describeAllShadowGates(ShadowConfig{}).find("contact_shadow=off")
			!= std::string::npos);
	}
}

TEST_CASE("shadow_config：point_shadows 五档 + point_shadow_policy（默认/解析/校验/回显）") {
	// 变异红线（逐条对应下面哪一臂）：
	// ① ShadowConfig::pointShadows 默认改成 rt → 「代码默认 off」红（QA 靶目录不写本键就会
	//    凭空多一条 pass，逐位锚全破）；
	// ② 类型闸门删掉、改用 asString() 宽松直读 → 「布尔/数字必须拒」那组红（静默回落 off）；
	// ③ 键轨迹漏记 / 回显表漏行 → 覆盖率护栏红（键数钉 27）；
	// ④ 解析器读了但没写进 cfg → 「显式档生效」红；
	// ⑤ pointShadowModeName / Backend / LayerMetric 与各自 parse 集合漂移 → 往返断言红；
	// ⑥ PointShadowPolicy 默认值被改 → 「策略默认」那组红（hybrid preset 的交付默认）；
	// ⑦ 策略类型闸门/取值域校验删掉 → 「非法策略 fail-fast」逐条红（配置写错不许静默跑别的档）；
	// ⑧ overrides 的 light 必填判据删掉 → 「缺 light」红（否则静默覆盖 0 号灯）；
	// ⑨ 旧档被做成「不解析新块」→ 「off/rt 带策略块仍加载且策略已解析」红。
	using PSM = PointShadowMode;
	using PSB = PointShadowBackend;
	using PSL = PointShadowLayerMetric;
	const auto load = [](std::string_view body) {
		TempLua f("sh_point_shadows", body);
		return loadShadowConfig(f.pathStr());
	};
	{  // 出厂代码默认 off（**枚举字面量**而不是 ShadowConfig{} 符号本身：默认值被人改了要红）
		CHECK(ShadowConfig{}.pointShadows == PSM::off);
		auto r = load("return {}\n");
		REQUIRE(r.has_value());
		CHECK(r->pointShadows == PSM::off);
		CHECK(load("return { point_shadows = \"off\" }\n")->pointShadows == PSM::off);
	}
	{  // 五档各自生效 + 与其它键互不串
		CHECK(load("return { point_shadows = \"rt\" }\n")->pointShadows == PSM::rt);
		CHECK(load("return { point_shadows = \"rt_ssp\" }\n")->pointShadows == PSM::rtSsp);
		CHECK(load("return { point_shadows = \"evssm\" }\n")->pointShadows == PSM::evssm);
		CHECK(load("return { point_shadows = \"hybrid\" }\n")->pointShadows == PSM::hybrid);
		TempLua g("sh_point_mix",
			"return { mode = \"pcss\", contact_shadow = \"ss\", point_shadows = \"hybrid\" }\n");
		auto m = loadShadowConfig(g.pathStr());
		REQUIRE(m.has_value());
		CHECK(m->mode == ShadowMode::pcss);
		CHECK(m->contactShadow == ContactShadowMode::screenSpace);
		CHECK(m->pointShadows == PSM::hybrid);
	}
	{  // 回显 = 配置名往返（钉住 name 与 parse 同集合）
		for (PSM mode : {PSM::off, PSM::rt, PSM::rtSsp, PSM::evssm, PSM::hybrid}) {
			const std::string name = pointShadowModeName(mode);
			auto back = parsePointShadowMode(name);
			REQUIRE(back.has_value());
			CHECK(*back == mode);
		}
		for (PSB backend : {PSB::off, PSB::rtSsp, PSB::evssm}) {
			const std::string name = pointShadowBackendName(backend);
			auto back = parsePointShadowBackend(name);
			REQUIRE(back.has_value());
			CHECK(*back == backend);
		}
		for (PSL metric : {PSL::viewDepth}) {
			const std::string name = pointShadowLayerMetricName(metric);
			auto back = parsePointShadowLayerMetric(name);
			REQUIRE(back.has_value());
			CHECK(*back == metric);
		}
	}
	{  // 策略默认值（hybrid preset 的交付默认；逐字段钉，不靠符号）
		const PointShadowPolicy d;
		CHECK(d.nearBackend == PSB::rtSsp);
		CHECK(d.farBackend == PSB::evssm);
		CHECK(d.layerMetric == PSL::viewDepth);
		CHECK(d.nearDistance == doctest::Approx(18.0));
		CHECK(d.nearSsp == 16u);
		CHECK(d.evssmMaxLights == 4u);
		CHECK(d.evssmFaceResolution == 256u);
		CHECK(d.evssmExponent == doctest::Approx(5.5));
		CHECK(d.evssmSearchRadius == doctest::Approx(16.0));
		CHECK(d.evssmMaxPenumbra == doctest::Approx(32.0));
		CHECK(d.overrides.empty());
		CHECK(ShadowConfig{}.pointShadowPolicy.nearBackend == PSB::rtSsp);  // 字段真挂在 ShadowConfig 上
	}
	{  // 完整策略块逐字段解析 + overrides（首项全填；次项只填 light = 其余用默认/全局）
		TempLua f("sh_point_policy",
			"return { point_shadows = \"hybrid\", point_shadow_policy = {\n"
			"  backend_near = \"evssm\", backend_far = \"rt_ssp\", layer_metric = \"view_depth\",\n"
			"  near_distance = 6.5, near_ssp = 24, evssm_max_lights = 8,\n"
			"  evssm_face_resolution = 128, evssm_exponent = 4.5,\n"
			"  evssm_search_radius = 12.0, evssm_max_penumbra = 20.0,\n"
			"  overrides = { { light = 1, backend = \"evssm\", ssp = 32, near_distance = 3.0 },\n"
			"                { light = 2 } },\n"
			"} }\n");
		auto r = loadShadowConfig(f.pathStr());
		REQUIRE(r.has_value());
		const PointShadowPolicy& p = r->pointShadowPolicy;
		CHECK(p.nearBackend == PSB::evssm);
		CHECK(p.farBackend == PSB::rtSsp);
		CHECK(p.layerMetric == PSL::viewDepth);
		CHECK(p.nearDistance == doctest::Approx(6.5));
		CHECK(p.nearSsp == 24u);
		CHECK(p.evssmMaxLights == 8u);
		CHECK(p.evssmFaceResolution == 128u);
		CHECK(p.evssmExponent == doctest::Approx(4.5));
		CHECK(p.evssmSearchRadius == doctest::Approx(12.0));
		CHECK(p.evssmMaxPenumbra == doctest::Approx(20.0));
		REQUIRE(p.overrides.size() == 2u);
		CHECK(p.overrides[0].lightIndex == 1u);
		CHECK(p.overrides[0].backend == PSB::evssm);
		CHECK(p.overrides[0].ssp == 32u);
		CHECK(p.overrides[0].nearDistance == doctest::Approx(3.0));
		CHECK(p.overrides[1].lightIndex == 2u);
		CHECK(p.overrides[1].backend == PSB::rtSsp);  // 缺省
		CHECK(p.overrides[1].ssp == 0u);              // 0 = 用全局
		CHECK(p.overrides[1].nearDistance == doctest::Approx(-1.0));  // <0 = 用全局
	}
	{  // 旧档 off/rt 带策略块：仍然加载，且策略被解析（运行期忽略是后续 Phase 的事）。
	   // 变异 ⑨：若有人把"旧档不读新块"实现成"旧档不解析新块"，这里 nearSsp 会停在默认 16。
		for (const char* mode : {"off", "rt"}) {
			const std::string body = std::string("return { point_shadows = \"") + mode
				+ "\", point_shadow_policy = { near_ssp = 32 } }\n";
			auto r = load(body);
			REQUIRE(r.has_value());
			CHECK(r->pointShadowPolicy.nearSsp == 32u);
		}
	}
	{  // 非法档位值 = 报错不静默（未知串、布尔、数字、表）
		for (const char* body : {
				 "return { point_shadows = \"RT\" }\n",
				 "return { point_shadows = \"raytraced\" }\n",
				 "return { point_shadows = 0 }\n",
				 "return { point_shadows = { on = true } }\n" }) {
			auto r = load(body);
			REQUIRE_FALSE(r.has_value());
			CHECK(r.error().message.find("point_shadows must be") != std::string::npos);
		}
		for (const char* body : {
				 "return { point_shadows = false }\n",
				 "return { point_shadows = true }\n" }) {
			auto r = load(body);
			REQUIRE_FALSE(r.has_value());
			CHECK(r.error().message.find("不是布尔") != std::string::npos);
		}
	}
	{  // 非法策略：类型错 / 未知枚举 / 越界数值 / 坏覆盖项，逐条 fail-fast（不 clamp 不回落）
		struct BadPolicy {
			const char* lua;
			const char* needle;
		};
		static constexpr BadPolicy kBad[] = {
			{"return { point_shadow_policy = 3 }\n", "point_shadow_policy must be a table"},
			{"return { point_shadow_policy = { backend_near = 3 } }\n", "backend_near must be a string"},
			{"return { point_shadow_policy = { backend_far = \"bogus\" } }\n", "backend must be"},
			{"return { point_shadow_policy = { layer_metric = 3 } }\n", "layer_metric must be a string"},
			{"return { point_shadow_policy = { layer_metric = \"screen\" } }\n", "layer_metric must be \"view_depth\""},
			{"return { point_shadow_policy = { near_distance = -1 } }\n", "near_distance must be finite and >= 0"},
			{"return { point_shadow_policy = { near_distance = \"x\" } }\n", "near_distance must be a number"},
			{"return { point_shadow_policy = { near_ssp = 0 } }\n", "near_ssp must be in [1, 64]"},
			{"return { point_shadow_policy = { near_ssp = 65 } }\n", "near_ssp must be in [1, 64]"},
			{"return { point_shadow_policy = { near_ssp = 16.5 } }\n", "near_ssp must be a non-negative integer"},
			{"return { point_shadow_policy = { evssm_max_lights = 0 } }\n", "evssm_max_lights must be >= 1"},
			{"return { point_shadow_policy = { evssm_max_lights = 9 } }\n", "evssm_max_lights must be <= 8"},
			{"return { point_shadow_policy = { evssm_face_resolution = 32 } }\n", "power of two in [64, 1024]"},
			{"return { point_shadow_policy = { evssm_face_resolution = 200 } }\n", "power of two in [64, 1024]"},
			{"return { point_shadow_policy = { evssm_face_resolution = 2048 } }\n", "power of two in [64, 1024]"},
			{"return { point_shadow_policy = { evssm_exponent = 0 } }\n", "evssm_exponent must be in (0, 8]"},
			{"return { point_shadow_policy = { evssm_exponent = 9 } }\n", "evssm_exponent must be in (0, 8]"},
			{"return { point_shadow_policy = { evssm_search_radius = 0 } }\n", "evssm_search_radius must be finite and > 0"},
			{"return { point_shadow_policy = { evssm_max_penumbra = -1 } }\n", "evssm_max_penumbra must be finite and > 0"},
			{"return { point_shadow_policy = { overrides = 3 } }\n", "overrides must be an array of tables"},
			{"return { point_shadow_policy = { overrides = { light = 1 } } }\n", "overrides must be an array of tables"},
			{"return { point_shadow_policy = { overrides = { 3 } } }\n", "overrides[0] must be a table"},
			{"return { point_shadow_policy = { overrides = { {} } } }\n", "overrides[0].light is required"},
			{"return { point_shadow_policy = { overrides = { { light = -1 } } } }\n", "light must be a non-negative integer"},
			{"return { point_shadow_policy = { overrides = { { light = 1.5 } } } }\n", "light must be a non-negative integer"},
			{"return { point_shadow_policy = { overrides = { { light = 0, backend = \"x\" } } } }\n", "backend must be"},
			{"return { point_shadow_policy = { overrides = { { light = 0, ssp = 65 } } } }\n", "ssp must be 0 or in [1, 64]"},
		};
		for (const BadPolicy& b : kBad) {
			auto r = load(b.lua);
			REQUIRE_FALSE(r.has_value());
			CHECK(r.error().message.find(b.needle) != std::string::npos);
		}
	}
	{  // 覆盖表容量 = 策略块 `overrides[8]`（scene data 契约数组长度，schema 常量
	   // kPointShadowOverrideCapacity）：8 条合法、9 条 fail-fast（不静默截断）。
	   // 变异：容量校验删掉 → 9 条那臂变成 has_value。
		auto eight = load("return { point_shadow_policy = { overrides = {"
			"{ light = 0 },{ light = 1 },{ light = 2 },{ light = 3 },"
			"{ light = 4 },{ light = 5 },{ light = 6 },{ light = 7 } } } }\n");
		REQUIRE(eight.has_value());
		CHECK(eight->pointShadowPolicy.overrides.size() == 8u);
		auto nine = load("return { point_shadow_policy = { overrides = {"
			"{ light = 0 },{ light = 1 },{ light = 2 },{ light = 3 },"
			"{ light = 4 },{ light = 5 },{ light = 6 },{ light = 7 },{ light = 8 } } } }\n");
		REQUIRE_FALSE(nine.has_value());
		CHECK(nine.error().message.find("at most 8 entries") != std::string::npos);
	}
	{  // 键轨迹：读 + present 都记裸键名，顶层标量不下钻；策略块下钻一层，
	   //   拼错的子键进 present 不进 read（未知键 lint 的输入成立）。
		TempLua f("sh_point_trace",
			"return { point_shadows = \"rt\", point_shadow_policy = { near_ssp = 24, near_sspp = 1,"
			" overrides = { { light = 0 } } } }\n");
		ShadowKeyTrace trace;
		auto r = loadShadowConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(containsKey(trace.read, "point_shadows"));
		CHECK(containsKey(trace.present, "point_shadows"));
		CHECK_FALSE(containsKey(trace.present, "point_shadows.on"));
		CHECK(containsKey(trace.read, "point_shadow_policy.near_ssp"));
		CHECK(containsKey(trace.present, "point_shadow_policy.near_ssp"));
		CHECK(containsKey(trace.present, "point_shadow_policy.overrides"));
		CHECK(containsKey(trace.read, "point_shadow_policy.overrides"));
		CHECK(containsKey(trace.present, "point_shadow_policy.near_sspp"));
		CHECK_FALSE(containsKey(trace.read, "point_shadow_policy.near_sspp"));
	}
	{  // 回显差集：偏离代码默认才喊，拼写 = 档位/策略名
		CHECK(describeShadowGates(ShadowConfig{.pointShadows = PSM::rt}, ShadowConfig{})
			.find("point_shadows=rt") != std::string::npos);
		ShadowConfig changed;
		changed.pointShadowPolicy.nearSsp = 24;
		changed.pointShadowPolicy.farBackend = PSB::rtSsp;
		const std::string diff = describeShadowGates(changed, ShadowConfig{});
		CHECK(diff.find("point_shadow_policy.near_ssp=24") != std::string::npos);
		CHECK(diff.find("point_shadow_policy.backend_far=rt_ssp") != std::string::npos);
		CHECK(diff.find("point_shadow_policy.backend_near") == std::string::npos);  // 未动的不喊
		CHECK(describeShadowGates(ShadowConfig{}, ShadowConfig{}).empty());
		const std::string all = describeAllShadowGates(ShadowConfig{});
		CHECK(all.find("point_shadow_policy.backend_near=rt_ssp") != std::string::npos);
		CHECK(all.find("point_shadow_policy.backend_far=evssm") != std::string::npos);
		CHECK(all.find("point_shadow_policy.layer_metric=view_depth") != std::string::npos);
		CHECK(all.find("point_shadow_policy.near_distance=18") != std::string::npos);
		CHECK(all.find("point_shadow_policy.near_ssp=16") != std::string::npos);
		CHECK(all.find("point_shadow_policy.evssm_max_lights=4") != std::string::npos);
		CHECK(all.find("point_shadow_policy.evssm_face_resolution=256") != std::string::npos);
		CHECK(all.find("point_shadow_policy.evssm_exponent=5.5") != std::string::npos);
		CHECK(all.find("point_shadow_policy.evssm_search_radius=16") != std::string::npos);
		CHECK(all.find("point_shadow_policy.evssm_max_penumbra=32") != std::string::npos);
		CHECK(all.find("point_shadow_policy.overrides=0") != std::string::npos);
	}
}

TEST_CASE("shadow_config 回显覆盖率护栏：解析器读过的键集合 == 回显表键集合（双向）+ 未知键判据") {
	// diagnostics 同形护栏（git:docs/archive/gate_lint_plan.md §3-B）：回显表删一行 / 解析器漏记一键 /
	// 两处任一侧改拼写 → set 相等立刻红。变异红线：kShadowEcho 删任一条目 → 本用例红。
	TempLua f("sh_keys", "return { mode = \"csm\", izb = { on = true }, csm = { slope_bias = 16.0, force_cascade = 2 }, pcss = { }, evssm = { } }\n");
	ShadowKeyTrace trace;
	auto r = loadShadowConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	const auto echo = shadowConfigEchoKeys();
	// 14 → **15**（债-178 加顶层 `contact_shadow` 一枚门；2026-11-07 由布尔换成三档枚举，
	// 键数**不变**——档位是那一枚键的取值域，不是新键）→ **16**（加顶层 `point_shadows`
	// 两档枚举）→ **27**（I2 Phase 1a：`point_shadows` 五档仍是同一枚键；新增
	// `point_shadow_policy` 的 11 枚：10 个字段 + overrides 计数行）。钉死键数：加键不更新
	// 回显表 → 这里先红。
	CHECK(echo.size() == 27u);
	CHECK(trace.read.size() == 27u);   // 解析器恰好读一遍（重复读 = 记录点放错层）
	for (const auto& k : echo)
		CHECK(containsKey(trace.read, k));  // 回显有而解析器不读 = 陈旧键
	for (const auto& k : trace.read)
		CHECK(containsKey(echo, k));        // 解析器读而回显不列 = 撒谎行
	// csm 块：顶层表名在 present 里（未知键 lint 的前缀判据认它），字段键 `csm.slope_bias`
	// 既在 present（下钻采集）也在读集（= 回显成员）
	CHECK(containsKey(trace.present, "csm"));
	CHECK(containsKey(trace.present, "csm.slope_bias"));
	CHECK(containsKey(trace.read, "csm.slope_bias"));
	// 同块第二枚键（强制选级诊断键）同形：present + read 都在。漏记一键 → 上面的 size 钉先红；
	// 只漏 present 侧的采集 → 这两条红（"回显有、解析器不读"与"读了、下钻没采"是两种坏法）。
	CHECK(containsKey(trace.present, "csm.force_cascade"));
	CHECK(containsKey(trace.read, "csm.force_cascade"));
	{  // 未知键判据：拼错的顶层键进 present 而不进 read（lint 的输入成立）；正确键不误报
		TempLua g("sh_typo", "return { mode2 = \"csm\", mod = \"csm\", mode = \"csm\" }\n");
		ShadowKeyTrace t2;
		auto r2 = loadShadowConfig(g.pathStr(), &t2);
		REQUIRE(r2.has_value());
		CHECK(t2.present.size() == 3u);
		CHECK(containsKey(t2.present, "mode2"));
		CHECK(containsKey(t2.read, "mode"));            // 正确键照常生效
		CHECK_FALSE(containsKey(t2.read, "mode2"));
		CHECK_FALSE(containsKey(t2.read, "mod"));
		CHECK(r2->mode == ShadowMode::csm);
	}
}

TEST_CASE("shadow_config 回显 describe：全默认 = 空串；改动只列改动键（info 差集语义）；debug 全量 27 段") {
	const ShadowConfig d;
	CHECK(describeShadowGates(d, d).empty());  // 反向用例：全默认一个都不喊
	ShadowConfig c;
	c.mode = ShadowMode::evssm;
	c.izb = true;  // 默认已关 ⟹ 开回来才是"改动"，才会进 info 差集
	c.evssm.searchRadius = 48.0;
	const std::string s = describeShadowGates(c, d);
	CHECK(s.find("mode=evssm") != std::string::npos);
	CHECK(s.find("izb.on=true") != std::string::npos);
	CHECK(s.find("evssm.search_radius=48") != std::string::npos);
	CHECK(s.find("pcss.sun_degrees") == std::string::npos);  // 未动的键不出现
	const std::string all = describeAllShadowGates(d);
	CHECK(std::ranges::count(all, '=') == 27);  // 全量 = 27 段 k=v（14 → 15 contact_shadow → 16 point_shadows → 27 I2 策略块 11 枚）
	CHECK(all.find("mode=csm") != std::string::npos);
	CHECK(all.find("izb.on=false") != std::string::npos);
	// 债-178 接触阴影出厂关（差集语义下不喊，但全量必须列 = "这台机器的阴影门到底是什么状态"）。
	// 三档化后出厂值是档位名 "off"（不是布尔 false）——这一条与上面那组「回显 = 配置名」同判据。
	CHECK(all.find("contact_shadow=off") != std::string::npos);
	CHECK(all.find("point_shadows=off") != std::string::npos);  // 代码默认 off（出厂 lua 翻 rt，差集会喊）
	CHECK(all.find("csm.slope_bias=0") != std::string::npos);  // 出厂值出可读文本（差集语义下不喊）
	// 诊断键出厂 -1 也在回显里（钉级跑两臂时日志必须看得见那枚键与它的值，否则差分图的归因
	// 只能靠「我记得我写了 --set」——那是回忆不是证据）。
	// 🔴 期望写的是**拼好的文本**而不是数字比较：回显漏挂一行时这里红，而不是"数对不上"。
	CHECK(all.find("csm.force_cascade=-1") != std::string::npos);
	// 差集语义：钉到第 2 级才是"改动"，才会进 info 那一份（门关档不喊 = 出厂日志零噪声）
	ShadowConfig f;
	f.csm.forceCascade = 2;
	CHECK(describeShadowGates(f, d).find("csm.force_cascade=2") != std::string::npos);
	CHECK(describeShadowGates(d, d).find("force_cascade") == std::string::npos);
}

TEST_CASE("diagnostics 旧阴影键 fail-fast：9 键逐个出现 = 启动失败并指路 configs/shadow.lua；无旧键文件正常") {
	// N6a 红线 2（docs/shadow_routes_plan.md §2）：不静默映射。每个旧键单独出现都要炸，
	// 且报错**点名旧键 + 指路新落点**（指到能直接抄的程度）。反向用例（无旧键不误拒）
	// 钉底——常炸的 fail-fast = 被静音的 fail-fast。
	struct OldKey {
		const char* key;
		const char* value;
	};
	static constexpr std::array<OldKey, 9> oldKeys{{
		{"shadow_pass", "true"},
		{"shadow_pcss", "false"},
		{"shadow_evssm", "false"},
		{"pcss_sun_degrees", "0.53"},
		{"pcss_search_radius", "16.0"},
		{"pcss_max_penumbra", "32.0"},
		{"izb_shadow", "true"},
		{"izb_grid", "512"},
		{"izb_dump_frame", "0"},
	}};
	for (const auto& [key, value] : oldKeys) {
		const std::string body = "return { " + std::string(key) + " = " + value + " }\n";
		TempLua f("dg_movedkey", body);
		auto r = loadDiagnosticsConfig(f.pathStr());
		CHECK_FALSE(r.has_value());
		if (!r) {
			CHECK(r.error().message.find(key) != std::string::npos);           // 点名旧键
			CHECK(r.error().message.find("shadow.lua") != std::string::npos);  // 指路新落点
		}
	}
	// 反向：不含旧键的文件正常加载（fail-fast 不是恒拒）
	TempLua ok("dg_movedok", "return { no_vvl = true, rpc_port = 9000 }\n");
	auto r = loadDiagnosticsConfig(ok.pathStr());
	REQUIRE(r.has_value());
	CHECK(r->noVvl == true);
	CHECK(r->rpcPort == 9000u);
}

// ═══════════════════════════════════════════════════════════════════════════
// 债-11：scene/runtime/camera 三份 loader 的键轨迹 + 未知键 lint + 覆盖率护栏
// （diagnostics/shadow 已建好的解法回灌；判据形状照 tests 里 diagnostics 的既有
//  覆盖率护栏，不另立第二套。与 diagnostics 既有用例的**一处加强**：那边"warn 测不到
// ——只测判据本体"，本组用 LogTailer 把 warn 本身钉住 = lint 接线被删必须红。）
// ═══════════════════════════════════════════════════════════════════════════

namespace {

/** 三份 loader 的键轨迹护栏共用的覆盖率断言（双向 set 相等 + 恰好读一遍）。 */
template <typename Trace, typename Loader, typename KeysFn>
void expectFullCoverage(Loader&& load, KeysFn&& knownKeys, std::string_view tag) {
	TempLua f(std::string(tag) + "_cov", "return {}\n");
	Trace trace;
	REQUIRE(load(f.pathStr(), &trace).has_value());
	const auto keys = knownKeys();
	CHECK_FALSE(keys.empty());              // 键表为空 = 判据不存在，先钉扫描面
	CHECK(trace.read.size() == keys.size());  // 解析器恰好读一遍（重复读 = 记录点放错层）
	for (const auto& k : keys)
		CHECK(containsKey(trace.read, k));  // 表列了而解析器不读 = 陈旧键
	for (const auto& k : trace.read)
		CHECK(containsKey(keys, k));        // 解析器读了而表不列 = 表撒谎
}

}  // namespace

TEST_CASE("债-11 scene 覆盖率护栏：读过的键集合 == 键表键集合（双向）") {
	// 变异红线：kSceneKeys 删任一条目 → 「陈旧键」方向红；解析器删任一 emplace_back →
	// 「表撒谎」方向红；两处任一侧改拼写 → 两侧同时红。
	expectFullCoverage<SceneKeyTrace>(
		[](std::string_view p, SceneKeyTrace* t) { return loadSceneConfig(p, t); },
		sceneConfigKnownKeys, "sc_cov");
}

TEST_CASE("债-11 runtime 覆盖率护栏：读过的键集合 == 键表键集合（双向）") {
	// 变异红线同 scene 侧（kRuntimeKeys / emplace_back 任一侧动 = 对应方向红）。
	expectFullCoverage<RuntimeKeyTrace>(
		[](std::string_view p, RuntimeKeyTrace* t) { return loadRuntimeConfig(p, t); },
		runtimeConfigKnownKeys, "rt_cov");
}

TEST_CASE("债-11 camera 覆盖率护栏：读过的键集合 == 键表键集合（双向）") {
	// 变异红线同 scene 侧（kCameraKeys / emplace_back 任一侧动 = 对应方向红）。
	expectFullCoverage<CameraKeyTrace>(
		[](std::string_view p, CameraKeyTrace* t) { return loadCameraConfig(p, t); },
		cameraConfigKnownKeys, "cm_cov");
}

TEST_CASE("债-11 scene 未知键阳性锚点：拼错的键**真的打出 warn**（日志增量捕获）；正确键不误报") {
	// 阳性锚点（kdx-test-discipline）：如果 lint 接线从未生效，本用例绿吗？——不：
	// delta 里不会出现 warn 行 → 红。变异红线：lintUnknownSceneKeys 函数体删空 /
	// loadSceneConfig 里的调用删掉 → 前两条 CHECK 红。
	LogTailer log;
	TempLua f("sc_typo", "return { explosure_g5 = 2.0, spin2_g5 = true, spin = false }\n");
	SceneKeyTrace trace;
	auto r = loadSceneConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	const std::string delta = log.delta();
	CHECK(hasUnknownKeyWarn(delta, "scene", "explosure_g5"));
	CHECK(hasUnknownKeyWarn(delta, "scene", "spin2_g5"));
	// 反向用例（常错的 lint = 被静音的 lint）：拼写正确的键不喊（带闭引号精确匹配，
	// 不被 'spin2_g5' 的行前缀命中）
	CHECK(delta.find("未知键 'spin'") == std::string::npos);
	// 解析本身不受影响：正确键照常生效
	CHECK(r->spin == false);
	// 判据本体（present 采集 + 读集边界）同步钉住
	CHECK(trace.present.size() == 3u);
	CHECK_FALSE(containsKey(trace.read, "explosure_g5"));
	CHECK(containsKey(trace.read, "spin"));
}

TEST_CASE("债-11 runtime 未知键阳性锚点：拼错的键**真的打出 warn**；未声明点分前缀的表名不钻只喊顶层（债-129 第三刀口径）") {
	// 变异红线：lintUnknownRuntimeKeys 函数体删空 / loadRuntimeConfig 里的调用删掉 → 红。
	// meshlet2_g5 键表里没有 `meshlet2_g5.` 点分名 ⟹ 不钻（present 不增子键），顶层名照喊。
	LogTailer log;
	TempLua f("rt_typo", "return { velocity_feeld_g5 = true, meshlet2_g5 = { enable = true }, headless = true }\n");
	RuntimeKeyTrace trace;
	auto r = loadRuntimeConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	const std::string delta = log.delta();
	CHECK(hasUnknownKeyWarn(delta, "runtime", "velocity_feeld_g5"));
	CHECK(hasUnknownKeyWarn(delta, "runtime", "meshlet2_g5"));  // 未知**表名**同样喊
	CHECK(delta.find("未知键 'headless'") == std::string::npos);
	CHECK(r->headless == true);  // 正确键照常生效
	CHECK(trace.present.size() == 3u);
}

TEST_CASE("债-11 camera 未知键阳性锚点：拼错的键**真的打出 warn**；fps/trackball 表名本身不算未知键") {
	// 变异红线：lintUnknownCameraKeys 函数体删空 / loadCameraConfig 里的调用删掉 → 红。
	// fps/trackball 是 `表名.字段` 键名的表名前缀 → 前缀判据的正向对照。债-129 第三刀：
	// 两表被下钻，present 各多一枚合法子键（fps.speed / trackball.sensitivity，精确成员不喊）。
	LogTailer log;
	TempLua f("cm_typo", "return { fovvDegrees_g5 = 60.0, fps = { speed = 0.01 }, trackball = { sensitivity = 0.01 } }\n");
	CameraKeyTrace trace;
	auto r = loadCameraConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	const std::string delta = log.delta();
	CHECK(hasUnknownKeyWarn(delta, "camera", "fovvDegrees_g5"));
	CHECK(delta.find("未知键 'fps'") == std::string::npos);        // 表名 = 前缀命中，不喊
	CHECK(delta.find("未知键 'trackball'") == std::string::npos);  // 同上
	CHECK(trace.present.size() == 5u);  // 顶层 3 + 下钻合法子键 2
	CHECK(containsKey(trace.present, "fps.speed"));
	CHECK(containsKey(trace.present, "trackball.sensitivity"));
}

TEST_CASE("债-11 扫描面非空 + 交付 configs 零 warn：configs/{scene,runtime,camera}.lua 实文件实测") {
	// 护栏静默失效比没有更坏（rules_layers 同款纪律）：若 collectPresentKeys 在某种
	// 排版下扫出零个键，未知键 warn 永远不响 = 假绿。本用例把「扫描面非空」钉在**交付
	// 配置实文件**上（CWD = 仓库根，`just test` 保证；LogTailer 注释同一条 CWD 依赖），
	// 并顺带完成「交付 configs 零 warn」断言（改了交付配置引入拼错键 → 这里红）。
	// 变异红线：collectPresentKeys 函数体删空 → present 空 → 三条 REQUIRE 全红；
	// 交付配置塞任一拼错顶层键 → delta 含 warn → 红。
	struct DeliveryConfig {
		const char* file;
		const char* probeKey;  // 该文件必有的特征顶层键（扫描面内容哨兵）
	};
	static constexpr std::array<DeliveryConfig, 3> configs{{
		// 场景档迁移（docs/场景档_plan.md）：entities 已从全局 scene.lua 下沉到
		// configs/scenes/<name>.lua；默认运行场景/机位选择随后归 configs/playground.lua
		// （shader_playground 子系统），scene.lua 的 scene_profile/model 只留空占位真键。
		// 特征顶层键改钉仍在场的诊断旋钮 spin_frame_angle，否则这个"扫描面非空 + 扫到
		// 对的东西"的阳性锚点会因为**配置改对了**而红。
		{"configs/scene.lua", "spin_frame_angle"},
		{"configs/runtime.lua", "meshlet"},
		{"configs/camera.lua", "fovDegrees"},  // keys 段已迁到 input.lua
	}};
	for (const auto& cfg : configs) {
		LogTailer log;
		SceneKeyTrace sceneTrace;
		RuntimeKeyTrace runtimeTrace;
		CameraKeyTrace cameraTrace;
		std::vector<std::string> present;
		if (std::string_view{cfg.file}.ends_with("scene.lua")) {
			auto r = loadSceneConfig(cfg.file, &sceneTrace);
			REQUIRE(r.has_value());
			present = sceneTrace.present;
		} else if (std::string_view{cfg.file}.ends_with("runtime.lua")) {
			auto r = loadRuntimeConfig(cfg.file, &runtimeTrace);
			REQUIRE(r.has_value());
			present = runtimeTrace.present;
		} else {
			auto r = loadCameraConfig(cfg.file, &cameraTrace);
			REQUIRE(r.has_value());
			present = cameraTrace.present;
		}
		// ① 扫描面非空（假绿守卫）+ 特征键在场（扫到了**对的东西**，不只是"扫到了什么"）
		CHECK_FALSE(present.empty());
		CHECK(containsKey(present, cfg.probeKey));
		// ② 交付配置上未知键 warn **零条**（warn 走日志，这里读的就是日志增量本体）
		CHECK(log.delta().find("未知键") == std::string::npos);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 债-129 第三刀：嵌套未知键护栏（拍板 A「meshlet.assets 改名」的硬前置，旧名按拍板原文引）
// collectPresentKeys 对**键表声明了 `块.` 点分前缀**的块下钻一层记 `块.子键`；
// lint 对点分名走键表精确成员、无点名保持顶层前缀语义。五个 loader 同治。
// 🔴 变异红线（整组）：① 下钻段注释掉 → 五条阳性锚点全红；② 前缀条件去掉（无条件钻）
// → 「开放 map 不钻」用例红（deferred_styles.pbr 被喊）；③ 精确成员判据弱化回前缀 → 五条
// 阳性锚点全红（meshlet.ovrelay 会被 meshlet.mode 之外的同块键前缀命中而漏喊）。
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("债-129 runtime 嵌套阳性锚点：meshlet 块内拼错 → warn 点名 meshlet.ovrelay 全名；合法嵌套键零 warn") {
	// 断言钉**完整点分名**（hasUnknownKeyWarn 带闭引号）——只钉 "ovrelay" 子串会被
	// 「只报了顶层块名 meshlet」假通过。反向用例先跑：合法 meshlet.mode 零 warn。
	// 🔴 债-129 S2 起 `overlay = true` 本身已是**旧键**（合并进 mode）——本用例的合法嵌套键
	// 换成 mode = "overlay"，拼错探针 ovrelay 同形保留（它验的是护栏的下钻+精确成员判据，
	// 与键名本体无关；旧键点名那条红线在下方 S2 变异用例）。
	LogTailer log;
	{  // 反向：合法嵌套键不得产生任何未知键 warn
		TempLua ok("rt_nested_ok", "return { meshlet = { mode = \"overlay\" } }\n");
		auto r = loadRuntimeConfig(ok.pathStr(), nullptr);
		REQUIRE(r.has_value());
		CHECK(r->modeIsOverlay());  // 键真的被解析（否则"不 warn"是假绿）
		CHECK(log.delta().find("未知键") == std::string::npos);
	}
	{  // 阳性：块内拼错点名全名
		TempLua f("rt_nested_typo",
		          "return { meshlet = { ovrelay = true, mode = \"overlay\" } }\n");
		RuntimeKeyTrace trace;
		auto r = loadRuntimeConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(hasUnknownKeyWarn(log.delta(), "runtime", "meshlet.ovrelay"));
		CHECK(log.delta().find("未知键 'meshlet.mode'") == std::string::npos);  // 合法子键不喊
		CHECK(containsKey(trace.present, "meshlet.ovrelay"));  // 判据本体：下钻采集到点分名
		CHECK(r->modeIsOverlay());  // lint 不改解析：同块合法键照常生效
	}
}

TEST_CASE("债-129 S2 变异红线：残留旧键 meshlet.debug/tint/overlay/switch → 启动 warn 点名（硬切护栏）") {
	// 🔴 本用例是「instrument + mode 两次合并 = 硬切、无旧键双读兼容」的**迁移安全网本体**
	// （S2 段验收原文：配置里留一枚 meshlet.debug = true → 启动 warn 点名它；债-129 S2 第二件
	// 追加 overlay/switch 两枚——主 agent 合并前基线的第四行「overlay=true switch=true」在
	// 新配置面**写不出来**，残留旧键必须出声而不是静默消失）。护栏为本次合并背书的证明。
	// 变异红线声明：
	//   ① 把 kRuntimeKeys 里 `meshlet.instrument` 改回 `meshlet.debug`（= 偷偷恢复旧键）→
	//      第一条 warn 断言红（未知键判据不再喊它 = 双读的静默形态复活）。
	//   ② 解析器加旧键双读（debug → instrument / overlay → mode 映射）→ 「保持默认」红。
	//   ③ 未知键 lint 下钻射程缩回顶层（declaresNestedKeys 失效）→ present 不含点分名 →
	//      containsKey 红（债-129 第三刀护栏同锚）。
	//   ④ 🔴 把 kRuntimeKeys 里 `meshlet.mode` 改回 `meshlet.overlay`（本刀点名的变异）→
	//      阳性③ 的 warn 断言红（残留 overlay = true 静默消失 = 硬切红线破防）。
	// 反向（常错的 lint = 被静音的 lint）：新键出厂写法**零 warn**，
	// 且键真的被解析（「不 warn」不是漏扫的假绿）。
	// ⚠ LogTailer::delta() = 自**构造**起的增量 ⟹ 每块各立一个（共用一个时反向块会读到
	// 阳性块的 warn，先跑顺序也救不了「谁先谁进账」的语义）。
	{  // 阳性①：块内残留 debug = true → warn 点名 'meshlet.debug' 全名，且**不被**当新键读
		LogTailer log;
		TempLua f("rt_s2_oldkey_debug",
			R"lua(return { meshlet = { mode = "overlay", debug = true } })lua");
		RuntimeKeyTrace trace;
		auto r = loadRuntimeConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(hasUnknownKeyWarn(log.delta(), "runtime", "meshlet.debug"));
		CHECK(containsKey(trace.present, "meshlet.debug"));  // 判据本体：下钻采集到点分名
		CHECK(r->meshletInstrument == MeshletInstrument::none);  // 旧键**绝不**被映射进新字段
		CHECK(r->modeIsOverlay());  // lint 不改解析：同块合法键照常生效
	}
	{  // 阳性②：tint 同形
		LogTailer log;
		TempLua f("rt_s2_oldkey_tint",
			R"lua(return { meshlet = { mode = "overlay", tint = true } })lua");
		RuntimeKeyTrace trace;
		auto r = loadRuntimeConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(hasUnknownKeyWarn(log.delta(), "runtime", "meshlet.tint"));
		CHECK(containsKey(trace.present, "meshlet.tint"));
		CHECK(r->meshletInstrument == MeshletInstrument::none);
	}
	{  // 阳性③（债-129 S2 第二件）：块内残留 overlay = true → warn 点名 'meshlet.overlay'
	   // 全名，且**不被**当 mode 读（mode 保持 off = 「同真写不出来」的机器形态半边）
		LogTailer log;
		TempLua f("rt_s2_oldkey_overlay",
			R"lua(return { meshlet = { overlay = true } })lua");
		RuntimeKeyTrace trace;
		auto r = loadRuntimeConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(hasUnknownKeyWarn(log.delta(), "runtime", "meshlet.overlay"));
		CHECK(containsKey(trace.present, "meshlet.overlay"));
		CHECK(r->meshletMode == MeshletMode::off);  // 旧键**绝不**被映射进新字段
	}
	{  // 阳性④：switch 同形（另一半：旧「同真」组合如今只剩一条 warn 通道点名第一个旧键，
	   // 第二枚旧键同样被点名——两枚都不被读 = 互斥态写不出来）
		LogTailer log;
		TempLua f("rt_s2_oldkey_switch",
			R"lua(return { meshlet = { switch = true } })lua");
		RuntimeKeyTrace trace;
		auto r = loadRuntimeConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(hasUnknownKeyWarn(log.delta(), "runtime", "meshlet.switch"));
		CHECK(containsKey(trace.present, "meshlet.switch"));
		CHECK(r->meshletMode == MeshletMode::off);
	}
	{  // 反向：出厂写法 mode = "off" + instrument = "none" 零未知键 warn，且键真的被解析
		LogTailer log;
		TempLua ok("rt_s2_newkey_ok",
			R"lua(return { meshlet = { mode = "off", instrument = "none" } })lua");
		auto r = loadRuntimeConfig(ok.pathStr(), nullptr);
		REQUIRE(r.has_value());
		CHECK(r->meshletInstrument == MeshletInstrument::none);
		CHECK(r->meshletMode == MeshletMode::off);
		CHECK(log.delta().find("未知键") == std::string::npos);
	}
}

TEST_CASE("债-129 camera 嵌套阳性锚点：fps 块内拼错 → warn 点名 fps.speend 全名；合法嵌套键零 warn") {
	LogTailer log;
	{  // 反向：trackball.sensitivity 合法 → 零 warn 且生效
		TempLua ok("cm_nested_ok", "return { trackball = { sensitivity = 0.02 } }\n");
		auto r = loadCameraConfig(ok.pathStr(), nullptr);
		REQUIRE(r.has_value());
		expectNear(r->camera.trackballSensitivity, 0.02, 0.0, 1e-6);
		CHECK(log.delta().find("未知键") == std::string::npos);
	}
	{  // 阳性：fps 块内拼错点名全名（keys 块已迁到 input.lua，不再下钻）
		TempLua f("cm_nested_typo", "return { fps = { speend = 0.02, speed = 0.1 } }\n");
		CameraKeyTrace trace;
		auto r = loadCameraConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(hasUnknownKeyWarn(log.delta(), "camera", "fps.speend"));
		CHECK(log.delta().find("未知键 'fps.speed'") == std::string::npos);
		CHECK(containsKey(trace.present, "fps.speend"));
		expectNear(r->camera.fpsSpeed, 0.1, 0.0, 1e-6);
	}
}

TEST_CASE("债-129 diagnostics 嵌套阳性锚点：探针子表拼错 → warn 点名 picking_probe.frmae 全名；合法嵌套键零 warn") {
	LogTailer log;
	{  // 反向：picking_probe.frame 合法 → 零 warn 且生效
		TempLua ok("dg_nested_ok", "return { picking_probe = { frame = 7 } }\n");
		auto r = loadDiagnosticsConfig(ok.pathStr(), nullptr);
		REQUIRE(r.has_value());
		CHECK(r->pickingProbeFrame == 7u);
		CHECK(log.delta().find("未知键") == std::string::npos);
	}
	{  // 阳性：探针子表内拼错点名全名
		TempLua f("dg_nested_typo", "return { picking_probe = { frmae = 5, frame = 7 } }\n");
		DiagnosticsKeyTrace trace;
		auto r = loadDiagnosticsConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(hasUnknownKeyWarn(log.delta(), "diagnostics", "picking_probe.frmae"));
		CHECK(log.delta().find("未知键 'picking_probe.frame'") == std::string::npos);
		CHECK(containsKey(trace.present, "picking_probe.frmae"));
	}
}

TEST_CASE("债-129 scene 嵌套阳性锚点：environment 块内拼错 → warn 点名 environment.intensy 全名；合法嵌套键零 warn") {
	LogTailer log;
	{  // 反向：environment.intensity 合法 → 零 warn 且生效
		TempLua ok("sc_nested_ok", "return { environment = { intensity = 2.0 } }\n");
		auto r = loadSceneConfig(ok.pathStr(), nullptr);
		REQUIRE(r.has_value());
		expectNear(r->environment.intensity, 2.0, 0.0, 1e-6);
		CHECK(log.delta().find("未知键") == std::string::npos);
	}
	{  // 阳性：environment 块内拼错点名全名
		TempLua f("sc_nested_typo", "return { environment = { intensy = 1.0, intensity = 2.0 } }\n");
		SceneKeyTrace trace;
		auto r = loadSceneConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(hasUnknownKeyWarn(log.delta(), "scene", "environment.intensy"));
		CHECK(log.delta().find("未知键 'environment.intensity'") == std::string::npos);
		CHECK(containsKey(trace.present, "environment.intensy"));
	}
}

TEST_CASE("债-129 shadow 嵌套阳性锚点：pcss 块内拼错 → warn 点名 pcss.sun_degreess 全名；合法嵌套键零 warn") {
	LogTailer log;
	{  // 反向：pcss.sun_degrees 合法 → 零 warn 且生效
		TempLua ok("sh_nested_ok", "return { pcss = { sun_degrees = 0.7 } }\n");
		auto r = loadShadowConfig(ok.pathStr(), nullptr);
		REQUIRE(r.has_value());
		expectNear(r->pcss.sunDegrees, 0.7, 0.0, 1e-6);
		CHECK(log.delta().find("未知键") == std::string::npos);
	}
	{  // 阳性：pcss 块内拼错点名全名
		TempLua f("sh_nested_typo", "return { pcss = { sun_degreess = 1.0, sun_degrees = 0.7 } }\n");
		ShadowKeyTrace trace;
		auto r = loadShadowConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		CHECK(hasUnknownKeyWarn(log.delta(), "shadow", "pcss.sun_degreess"));
		CHECK(log.delta().find("未知键 'pcss.sun_degrees'") == std::string::npos);
		CHECK(containsKey(trace.present, "pcss.sun_degreess"));
	}
}

TEST_CASE("债-129 开放 map 不钻（前缀条件的判据本体）：scene deferred_styles 用户自起子键**不得** warn") {
	// 🔴 本用例 = declaresNestedKeys 前缀条件存在的理由：deferred_styles 的键表条目是
	// **裸表名**（无 `deferred_styles.` 点分名）⟹ 不钻。变异红线：前缀条件去掉（无条件钻）
	// → deferred_styles.pbr / deferred_styles.my_style_z1 全被喊 → 红。
	// （原 styles 表是本判据的第二个样本，已随刀②.2 删除；scene.lua 里剩下的开放 map 只有
	//  deferred_styles 一枚——样本少一枚，判据本体不变。）
	LogTailer log;
	TempLua f("sc_openmap",
		"return { deferred_styles = { opaque_pbr = \"deferred_geometry\", "
		"unlit_emissive = \"deferred_geometry_unlit\" } }\n");
	SceneKeyTrace trace;
	auto r = loadSceneConfig(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	// 零 warn 断言在**全 delta** 上（不只钉"没喊某个点分名"——任何一条未知键 warn 都算违反红线）
	CHECK(log.delta().find("未知键") == std::string::npos);
	// 解析照常：可读 mode 名在装载边界转成数值键（否则"不 warn"是假绿）
	CHECK(r->deferredModeMap.size() == 2u);
	CHECK(r->deferredModeMap.at(RenderMode::UnlitEmissive) == "deferred_geometry_unlit");
	// 判据本体：present 里只有裸表名，没有任何 deferred_styles.* 点分名
	CHECK(containsKey(trace.present, "deferred_styles"));
	CHECK_FALSE(containsKey(trace.present, "deferred_styles.opaque_pbr"));
	CHECK_FALSE(containsKey(trace.present, "deferred_styles.unlit_emissive"));
}

TEST_CASE("material wiring 刀2：scene.lua 同目录有接线档则覆盖四段；无则不碰（qa/测试回落默认）") {
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / "kdx_wiring_overlay_cfg";
	fs::create_directories(dir);
	const fs::path scenePath = dir / "scene.lua";
	const fs::path wiringPath = dir / "material_wiring.lua";
	{
		(void)Knodax::file_io::writeText(scenePath, "--!role config engine\nreturn { spin = false }\n");
		(void)Knodax::file_io::writeText(wiringPath, R"(--!role config engine

return {
  fallback = { deferred = "d0", transparent = "t0" },
  specs = {
    { name = "d0", mesh = "m.spv", frag = "d0.spv" },
    { name = "t0", mesh = "m.spv", frag = "t0.spv" },
  },
  routes = {
    { mode = "opaque_pbr", family = "deferred", spec = "d0" },
    { mode = "opaque_pbr", family = "transparent", spec = "t0" },
  },
}
)");
	}
	auto over = loadSceneConfig(scenePath.string());
	REQUIRE(over.has_value());
	// 两段被数据档覆盖：数据档 2 specs = 2 条；两族各 1 条（按数值 RenderMode 键）。
	CHECK(over->pipelines.size() == 2);
	CHECK(over->pipelines[0].name == "d0");
	CHECK(over->pipelines[1].name == "t0");
	CHECK(over->deferredModeMap.size() == 1);
	CHECK(over->deferredModeMap.at(RenderMode::OpaquePbr) == "d0");
	CHECK(over->transparentModeMap.size() == 1);
	CHECK(over->transparentModeMap.at(RenderMode::OpaquePbr) == "t0");

	// 同目录接线档删掉 → 回落 C++ 默认（3 管线 + 空 deferred + 1 透明 unlit），不报错。
	fs::remove(wiringPath);
	auto plain = loadSceneConfig(scenePath.string());
	REQUIRE(plain.has_value());
	CHECK(plain->pipelines.size() == 3);
	CHECK(plain->deferredModeMap.empty());
	CHECK(plain->transparentModeMap.size() == 1);

	// 坏接线档 → unexpected（不静默用默认）。
	(void)Knodax::file_io::writeText(wiringPath, "return { fallback = {} }\n");
	auto broken = loadSceneConfig(scenePath.string());
	CHECK_FALSE(broken.has_value());

	fs::remove(scenePath);
	fs::remove(wiringPath);
	fs::remove(dir);
}

// ═══════════════════════════════════════════════════════════════════════════
// S3d：解析 mode 覆盖配置 mode（装配事实只设一次）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("S3d shadowFormPlan(cfg, mode) 覆盖 cfg.mode；active 回落/覆盖/复位") {
	setShadowConfig(ShadowConfig{});
	CHECK_FALSE(resolvedShadowMode().has_value());  // 前置自证：单例干净

	ShadowConfig cfg{.mode = ShadowMode::csm};
	const auto pcss = shadowFormPlan(cfg, ShadowMode::pcss);
	CHECK(pcss.drawAtlas);
	CHECK(pcss.spvSuffix == "_PCSS_SOFT");
	CHECK_FALSE(pcss.buildEvssmMoments);
	const auto evssm = shadowFormPlan(cfg, ShadowMode::evssm);
	CHECK(evssm.spvSuffix == "_EVSSM_SOFT");
	CHECK(evssm.buildEvssmMoments);
	const auto none = shadowFormPlan(cfg, ShadowMode::none);
	CHECK_FALSE(none.drawAtlas);
	CHECK(none.spvSuffix.empty());
	// izb / contactShadow / pointShadows 仍直通 cfg（override 只改 mode 那三件事）
	cfg.izb = true;
	cfg.contactShadow = ContactShadowMode::rayTraced;
	cfg.pointShadows = PointShadowMode::rt;
	const auto direct = shadowFormPlan(cfg, ShadowMode::pcss);
	CHECK(direct.consumeIzbMask);
	CHECK(direct.contactShadow == ContactShadowMode::rayTraced);
	CHECK(direct.pointShadows == PointShadowMode::rt);

	// active：未设置回落 cfg.mode；设置后用解析档；换 base 配置复位回落到新 cfg.mode
	setShadowConfig(ShadowConfig{.mode = ShadowMode::pcss});
	CHECK(activeShadowFormPlan().spvSuffix == "_PCSS_SOFT");
	setResolvedShadowMode(ShadowMode::evssm);
	CHECK(activeShadowFormPlan().spvSuffix == "_EVSSM_SOFT");
	REQUIRE(resolvedShadowMode().has_value());
	CHECK(*resolvedShadowMode() == ShadowMode::evssm);
	setShadowConfig(ShadowConfig{});
	CHECK_FALSE(resolvedShadowMode().has_value());
	CHECK(activeShadowFormPlan().drawAtlas);  // 回落出厂 csm
	CHECK(activeShadowFormPlan().spvSuffix.empty());
	setShadowConfig(ShadowConfig{});  // 收尾恢复出厂形态，免得串到别的用例
}

}  // namespace Knodax
