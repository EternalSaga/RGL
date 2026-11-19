module;
#include <entt/entt.hpp>
#include <fmt/format.h>
/**
 * 入口模块 main 的**物理装配**分区实现单元（module main:physics;）——`main()` 启动流里
 * 「实体注册之后、后端装配之前」那一格：按 scene.lua 的 `entities[].physics` 建刚体世界，
 * 再按 `physics.script` 装脚本 system。
 *
 * 【2026-11-18 拆分区】合并 restir-standard 后 main:impl 508/500（主线把 C1 前的消费者堆槽
 * 抽成 `wirePreBakeConsumerSlots`，物理支线又加了 `wirePhysicsScene`）。判据 = **生命周期阶段**：
 * 本分区只回答"什么时候把 ECS 事实交给 Jolt、脚本什么时候跑 on_start"，与 main:impl 的
 * "进程怎么活起来"（窗口/设备/主循环节奏）、main:scene 的"实体怎么注册 + 后端怎么装配"
 * 失效形态互不重叠。接口面零新增：`wirePhysicsScene` 在主接口早已是启动流的一格，只是
 * 定义搬到了叶子单元。
 *
 * 三入口的帧内时序（`physicsInputSystem` / `physicsSystem`）**不在这里**——它们在
 * `physics_scene`（rlscene 的胶水层），本单元只在启动期调用其中的 `registerPhysicsBodies`。
 */
module main:physics;

import main;  // 分区 impl 单元显式 import 主接口（clang 不给隐式）
import rlstd;
import physics;         // PhysicsWorld（刚体世界；纯 CPU，registry ctx 持有）
import physics_scene;   // registerPhysicsBodies（scene.lua 有 physics 段时才建）
import physics_script;  // PhysicsScript（scene.lua 的 physics.script；lua_cpp FFI 脚本 system）
import scene_config;    // SceneConfig（只读 entities[].physics 判门）
import scene_context;   // NextObjectSlot（脚本 spawn 的对象矩阵槽核对）
import scene_data;      // kSceneMatrixCapacity（同上）

namespace RGL {

/**
 * 刚体物理装配（`main()` 的启动期一格；scene.lua 有 `entities[].physics` 才建）。
 *
 * 时序契约（三条都不是可选的）：
 * ① **实体注册之后**——`RigidBody` 组件由 `registerSceneEntities` 挂在 primitive 上；
 * ② **后端装配之前**——运行时球池实体要进 GpuCull 候选表快照（`assembleBackEnd` 读注册表）；
 * ③ 全部刚体创建失败 = 不留空世界（`physicsSystem` 的门是 "ctx 在不在"，不是配置意图）。
 *
 * @param registry 场景 registry（写 PhysicsWorld / 球池 / PhysicsActions ctx）
 * @param scene    场景配置（只读 `entities[].physics` 判门）
 */
void wirePhysicsScene(entt::registry& registry, const SceneConfig& scene) {
	bool sceneHasPhysics = false;
	for (const auto& ent : scene.entities) {
		if (ent.physics) {
			sceneHasPhysics = true;
			break;
		}
	}
	if (!sceneHasPhysics)
		return;
	auto& physicsWorld = registry.ctx().emplace<PhysicsWorld>();
	const uint32_t bodyCount = registerPhysicsBodies(registry, physicsWorld);
	if (bodyCount == 0) {
		registry.ctx().erase<PhysicsWorld>(); // 全部创建失败 = 门关，不留空世界
		return;
	}
	// 脚本 system（可选）：必须在 registerPhysicsBodies 之后（球池/网格模板就位）、
	// assembleBackEnd 之前（on_start 里 spawn 的实体要进 GpuCull 候选表快照）。
	// 配置点名了脚本却没跑 = 启动期抛（不静默降级成"场景少一座塔"）。
	if (scene.physicsScript.empty())
		return;
	auto& script = registry.ctx().emplace<PhysicsScript>();
	std::string error;
	if (!script.load(scene.physicsScript, registry, physicsWorld, error))
		throw std::runtime_error(fmt::format("physics script '{}': {}",
			scene.physicsScript, error));
	if (const uint32_t slots = registry.ctx().get<NextObjectSlot>().next;
		slots > kSceneMatrixCapacity)
		throw std::runtime_error(fmt::format(
			"physics script spawned entities beyond object matrix capacity ({} > {})",
			slots, kSceneMatrixCapacity));
}

} // namespace RGL
