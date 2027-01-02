module;
#include <doctest/doctest.h>
#include <optional>
#include <string>
#include <string_view>

/**
 * test_subsystem_playground —— `shader_playground` 子系统独立模块（kdxsub_playground）的
 * 导出面验收（纯 CPU，零设备；阶段 4a）。
 *
 * 测三件事：
 *  ① 共享库导出的 `playgroundSubsystemHooks()` 描述符 id/回调集合正确（startupProfile /
 *     afterRenderer 非空，其余相位 nullptr —— 未声明 shader_playground 零挂载的前提之一）；
 *  ② startupProfile 钩子缺 config 响亮失败（ConfigLoadFailed + 文案），带真配置路径时经
 *     共享库读出出厂 `configs/playground.lua` 的 default profile（scene_profile / anchor）；
 *  ③ 同时自证测试链接到了 kdxsub_playground 共享库导出的模块（不是重编一份源码）。
 */
export module test_subsystem_playground;
import kdxstd;
import subsystem_playground;
import subsystem_hooks;
import subsystem_manifest;
import subsystem_identity;
import vkerror;

namespace Knodax {

TEST_CASE("subsystem_playground：导出 hooks 描述符 id 与回调集合") {
	const SubsystemHooks hooks = playgroundSubsystemHooks();
	CHECK(std::string_view{hooks.id} == "shader_playground");
	REQUIRE(hooks.startupProfile != nullptr);
	REQUIRE(hooks.afterRenderer != nullptr);
	CHECK(hooks.afterEntities == nullptr);
	CHECK(hooks.afterPhysicsScene == nullptr);
	CHECK(hooks.beforeRtgi == nullptr);
	CHECK(hooks.afterRtgiBake == nullptr);
	CHECK(hooks.frameBoundary == nullptr);
	CHECK(hooks.precheckScene == nullptr);
	CHECK(hooks.effectiveEnvSource == nullptr);
	CHECK(hooks.trainingActive == nullptr);
	CHECK(hooks.trainingTemporalLoss == nullptr);
}

TEST_CASE("subsystem_playground：startupProfile 钩子缺 config 响亮失败/真配置投影") {
	const SubsystemHooks hooks = playgroundSubsystemHooks();
	REQUIRE(hooks.startupProfile != nullptr);

	const SubsystemEntry missing{.name = "shader_playground", .config = std::nullopt};
	auto missingResult = hooks.startupProfile(missing, "");
	REQUIRE_FALSE(missingResult.has_value());
	CHECK(missingResult.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(missingResult.error().message.find("requires key 'config'") != std::string::npos);

	const SubsystemEntry entry{.name = "shader_playground",
		.config = std::string{"playground.lua"}};
	auto resolved = hooks.startupProfile(entry, KDX_TEST_CONFIG_DIR);
	REQUIRE(resolved.has_value());
	REQUIRE(resolved->has_value());
	CHECK((*resolved)->profileName == "default");
	REQUIRE((*resolved)->sceneProfile.has_value());
	CHECK(*(*resolved)->sceneProfile == "bistro_exterior");
	CHECK_FALSE((*resolved)->anchor);
	CHECK_FALSE((*resolved)->rtgiDi.has_value());
}

}  // namespace Knodax
