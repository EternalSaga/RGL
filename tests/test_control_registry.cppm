module;
#include <doctest/doctest.h>
export module test_control_registry;

import kdxstd;
import control_dispatch;
import controller_registry;

/**
 * 控制器清单与校验契约（被测 = kdx/base/input/controller_registry.cppm + _impl.cppm，纯 CPU 零设备）。
 *
 * 设计稿 = docs/控制入口与编辑器协议_设计.md §3.1/§3.2：清单是**声明**，不是调度器；
 * Legacy 是统一兜底桶（无正式模式、必须写 legacyReason、不参与正式域承诺）。
 *
 * 变异红线（改哪一行会红，逐条自证）：
 *  V1  kControllers 少一条 / 多一条                       → 清单完整性用例红
 *  V2  legacy.physics.demo 的 domain 改成 Field 并给 {Playtest} → 域分类用例红（Legacy 查询也会少一条）
 *  V3  controllersForMode 不过滤（Legacy 也返回）          → Legacy 不进正式模式查询用例红
 *  V4  findController 恒返回第一条                        → 缺失 id 返回空用例红
 *  V5  validate 删 LegacyMissingReason 检查                → 对应坏表用例红
 *  V6  validate 删 LegacyHasFormalMode 检查                → 对应坏表用例红
 *  V7  validate 删 LuaMissingScript 检查                   → 对应坏表用例红
 *  V8  validate 删 NativeHasScript 检查                    → 对应坏表用例红
 *  V9  validate 删 DuplicateId 检查                        → 对应坏表用例红
 *  V10 validate 删 MissingFormalMode / MissingConsumer     → 对应坏表用例红
 *  V11 validate 删 DuplicateMode 检查                      → 对应坏表用例红
 *  V12 validate 删 EmptyId 检查                            → 对应坏表用例红
 *  V13 默认表的 legacyReason 清空                          → 默认表零问题用例红
 *  V14 native.follow_camera 的 order 改到 field.play 之前  → 时序用例红（跟随必须读新位姿）
 *  V15 native.follow_camera 的 inputs 加 look_y/orbit      → 固定高度/不抢键用例红
 */

namespace Knodax {
namespace {

constexpr std::array<ControlMode, 1> kEditorMode{ControlMode::Editor};
constexpr std::array<ControlMode, 2> kDuplicateModes{ControlMode::Editor, ControlMode::Editor};

/** 把默认清单复制成可改的坏表（span 仍指向模块里的静态表，生命周期安全）。 */
std::vector<ControllerDesc> copiedDefaults() {
	const std::span<const ControllerDesc> defaults = defaultControllers();
	return std::vector<ControllerDesc>(defaults.begin(), defaults.end());
}

/** @return id 在表里的下标；不存在 = size() */
size_t indexOf(const std::vector<ControllerDesc>& table, std::string_view id) {
	for (size_t i = 0; i < table.size(); ++i)
		if (table[i].id == id)
			return i;
	return table.size();
}

/** @return 该条目是否声明了某动作/通道 */
bool declares(const ControllerDesc& desc, std::string_view input) {
	for (const std::string_view declared : desc.inputs)
		if (declared == input)
			return true;
	return false;
}

/** @return 问题表里是否有某类问题、且归因到某 id */
bool hasIssue(const std::vector<ControllerIssue>& issues, ControllerIssueKind kind,
	std::string_view id) {
	for (const ControllerIssue& issue : issues)
		if (issue.kind == kind && issue.id == id)
			return true;
	return false;
}

/** @return 某类问题的条数（正反读数用） */
size_t countIssues(const std::vector<ControllerIssue>& issues, ControllerIssueKind kind) {
	size_t count = 0;
	for (const ControllerIssue& issue : issues)
		if (issue.kind == kind)
			++count;
	return count;
}

/** 断言：恰好一条某类问题、归因到 id、消息非空。 */
void expectSingleIssue(const std::vector<ControllerIssue>& issues, ControllerIssueKind kind,
	std::string_view id) {
	CHECK(hasIssue(issues, kind, id));
	CHECK(countIssues(issues, kind) == 1);
	for (const ControllerIssue& issue : issues)
		if (issue.kind == kind)
			CHECK_FALSE(issue.message.empty());
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：清单完整性与稳定序
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("controller_registry：清单完整且顺序稳定（当前全部控制器条目存在）") {
	const std::span<const ControllerDesc> controllers = defaultControllers();
	CHECK(controllers.size() == 6);
	// 显式 order 严格升序（顺序来自字段，不来自容器）
	for (size_t i = 1; i < controllers.size(); ++i)
		CHECK(controllers[i - 1].order < controllers[i].order);
	// 每个 id 恰好一次，且 findController 查得到
	const std::array<std::string_view, 6> expectedIds{"native.camera", "native.editor_tool",
		"field.play", "native.follow_camera", "legacy.physics.demo", "legacy.physics.input"};
	for (const std::string_view id : expectedIds) {
		const ControllerDesc* desc = findController(id);
		REQUIRE(desc != nullptr);
		CHECK(desc->id == id);
		size_t occurrences = 0;
		for (const ControllerDesc& candidate : controllers)
			if (candidate.id == id)
				++occurrences;
		CHECK(occurrences == 1);
	}
	// 未知 id 返回空（不静默回落第一条）
	CHECK(findController("no.such.controller") == nullptr);
	CHECK(findController("") == nullptr);
	// 重复调用一致：同一份静态表
	const std::span<const ControllerDesc> again = defaultControllers();
	CHECK(again.data() == controllers.data());
	CHECK(again.size() == controllers.size());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：域分类
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("controller_registry：域分类（physics 演示进 Legacy，play 进 Field，native 条目在 Native）") {
	const ControllerDesc* camera = findController("native.camera");
	REQUIRE(camera != nullptr);
	CHECK(camera->domain == ControllerDomain::Native);
	CHECK(camera->backend == ControllerBackend::NativeCpp);
	CHECK(camera->script.empty());
	CHECK(camera->phase == ControllerPhase::Camera);
	CHECK(declares(*camera, "orbit"));   // 动作名按 camera.cppm 实际读取
	CHECK(declares(*camera, "zoom"));

	const ControllerDesc* editorTool = findController("native.editor_tool");
	REQUIRE(editorTool != nullptr);
	CHECK(editorTool->domain == ControllerDomain::Native);
	CHECK(editorTool->phase == ControllerPhase::FrameBoundary);
	CHECK(declares(*editorTool, "mouse.left"));
	CHECK(declares(*editorTool, "editor.follow_selected")); // CellMapUiDriver::tick 读面板跟随开关
	CHECK(declares(*editorTool, "editor.save"));            // Ctrl+S 保存动作

	const ControllerDesc* play = findController("field.play");
	REQUIRE(play != nullptr);
	CHECK(play->domain == ControllerDomain::Field);
	CHECK(play->backend == ControllerBackend::LuaScript);
	CHECK(play->script.find("play_demo.lua") != std::string_view::npos);
	CHECK(play->modes.size() == 1);
	CHECK(play->modes[0] == ControlMode::Playtest);
	CHECK(play->phase == ControllerPhase::PostCamera);
	CHECK(declares(*play, "interact"));  // play_demo.lua 的真实读取

	// 跟随相机 rig：Native/C++、试玩模式、在 field.play 之后（PostCamera 相位 + order 更大）。
	const ControllerDesc* follow = findController("native.follow_camera");
	REQUIRE(follow != nullptr);
	CHECK(follow->domain == ControllerDomain::Native);
	CHECK(follow->backend == ControllerBackend::NativeCpp);
	CHECK(follow->script.empty());
	CHECK(follow->modes.size() == 1);
	CHECK(follow->modes[0] == ControlMode::Playtest);
	CHECK(follow->phase == ControllerPhase::PostCamera);
	CHECK(follow->order > play->order);       // 时序：play 写位姿之后才跟随
	CHECK_FALSE(follow->consumer.empty());
	CHECK(declares(*follow, "look_x"));       // rotate=true 时的动作面
	CHECK_FALSE(declares(*follow, "look_y")); // 固定高度：不许由输入改高度/俯仰
	CHECK_FALSE(declares(*follow, "orbit"));  // 不抢 orbit 键

	const ControllerDesc* physicsDemo = findController("legacy.physics.demo");
	REQUIRE(physicsDemo != nullptr);
	CHECK(physicsDemo->domain == ControllerDomain::Legacy);
	CHECK(physicsDemo->backend == ControllerBackend::LuaScript);
	CHECK(physicsDemo->script.find("physics_demo.lua") != std::string_view::npos);
	CHECK(physicsDemo->modes.empty());  // Legacy 没有正式模式激活
	CHECK_FALSE(physicsDemo->legacyReason.empty());
	CHECK(physicsDemo->phase == ControllerPhase::PostCamera);
	CHECK(declares(*physicsDemo, "physics.throw"));

	const ControllerDesc* physicsInput = findController("legacy.physics.input");
	REQUIRE(physicsInput != nullptr);
	CHECK(physicsInput->domain == ControllerDomain::Legacy);
	CHECK(physicsInput->backend == ControllerBackend::NativeCpp);
	CHECK(physicsInput->modes.empty());
	CHECK_FALSE(physicsInput->legacyReason.empty());
	CHECK(physicsInput->phase == ControllerPhase::PreCamera);
	CHECK(declares(*physicsInput, "physics.throw"));  // InputActions 边沿，不再是遗留 InputEvents
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：按模式查询（Legacy 永不出现）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("controller_registry：Legacy 不进正式模式查询") {
	const std::vector<const ControllerDesc*> playtest = controllersForMode(ControlMode::Playtest);
	REQUIRE(playtest.size() == 2);
	CHECK(playtest[0]->id == "field.play");
	CHECK(playtest[1]->id == "native.follow_camera");  // 清单序 = order 升序

	const std::vector<const ControllerDesc*> editor = controllersForMode(ControlMode::Editor);
	REQUIRE(editor.size() == 2);
	CHECK(editor[0]->id == "native.editor_tool");
	CHECK(editor[1]->id == "native.camera");

	// 两个正式模式里都不许出现 Legacy
	for (const ControllerDesc* desc : editor)
		CHECK(desc->domain != ControllerDomain::Legacy);
	for (const ControllerDesc* desc : playtest)
		CHECK(desc->domain != ControllerDomain::Legacy);

	// Legacy 查询恰好两条，且都没有正式模式
	const std::vector<const ControllerDesc*> legacy = legacyControllers();
	REQUIRE(legacy.size() == 2);
	CHECK(legacy[0]->id == "legacy.physics.input");
	CHECK(legacy[1]->id == "legacy.physics.demo");
	for (const ControllerDesc* desc : legacy)
		CHECK(desc->modes.empty());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：校验（默认表零问题 + 合成坏表逐项被抓）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("controller_registry：默认清单校验零问题（同一校验器对坏表必须出声）") {
	const std::vector<ControllerIssue> issues = validateControllers(defaultControllers());
	CHECK(issues.empty());
	// 阳性锚点：同一校验器对故意坏掉的表必须报，否则上面的“零问题”可能只是校验器恒空
	std::vector<ControllerDesc> broken = copiedDefaults();
	broken[0].id = {};
	const std::vector<ControllerIssue> brokenIssues = validateControllers(broken);
	CHECK_FALSE(brokenIssues.empty());
}

TEST_CASE("controller_registry：合成坏表逐项被抓（每条只改一处）") {
	// 空 id
	{
		std::vector<ControllerDesc> table = copiedDefaults();
		table[0].id = {};
		expectSingleIssue(validateControllers(table), ControllerIssueKind::EmptyId, {});
	}
	// 重复 id
	{
		std::vector<ControllerDesc> table = copiedDefaults();
		table[1].id = table[0].id;
		expectSingleIssue(validateControllers(table), ControllerIssueKind::DuplicateId,
			table[0].id);
	}
	// Legacy 却声明正式模式
	{
		std::vector<ControllerDesc> table = copiedDefaults();
		table[indexOf(table, "legacy.physics.demo")].modes = kEditorMode;
		expectSingleIssue(validateControllers(table),
			ControllerIssueKind::LegacyHasFormalMode, "legacy.physics.demo");
	}
	// Legacy 却没有 legacyReason
	{
		std::vector<ControllerDesc> table = copiedDefaults();
		table[indexOf(table, "legacy.physics.demo")].legacyReason = {};
		expectSingleIssue(validateControllers(table),
			ControllerIssueKind::LegacyMissingReason, "legacy.physics.demo");
	}
	// 非 Legacy 却没有正式模式
	{
		std::vector<ControllerDesc> table = copiedDefaults();
		table[indexOf(table, "native.camera")].modes = {};
		expectSingleIssue(validateControllers(table), ControllerIssueKind::MissingFormalMode,
			"native.camera");
	}
	// 非 Legacy 却没有 consumer
	{
		std::vector<ControllerDesc> table = copiedDefaults();
		table[indexOf(table, "native.camera")].consumer = {};
		expectSingleIssue(validateControllers(table), ControllerIssueKind::MissingConsumer,
			"native.camera");
	}
	// Lua 控制器没有 script
	{
		std::vector<ControllerDesc> table = copiedDefaults();
		table[indexOf(table, "field.play")].script = {};
		expectSingleIssue(validateControllers(table), ControllerIssueKind::LuaMissingScript,
			"field.play");
	}
	// Native 控制器带了 script
	{
		std::vector<ControllerDesc> table = copiedDefaults();
		table[indexOf(table, "native.camera")].script = "data/bogus.lua";
		expectSingleIssue(validateControllers(table), ControllerIssueKind::NativeHasScript,
			"native.camera");
	}
	// 同一条目的 modes 重复
	{
		std::vector<ControllerDesc> table = copiedDefaults();
		table[indexOf(table, "native.camera")].modes = kDuplicateModes;
		expectSingleIssue(validateControllers(table), ControllerIssueKind::DuplicateMode,
			"native.camera");
	}
}

}  // namespace Knodax
