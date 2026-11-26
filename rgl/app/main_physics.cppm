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
 * 三入口里的两个帧内时序（`physicsInputSystem` / `physicsSystem`）**定义仍在 `physics_scene`**
 * （rlscene 的胶水层），但**帧内时序的注册在本分区**：刚体世界与脚本都建好之后，把两条 system
 * 填进 `frame_hooks` 的两个通用槽（preCamera / postCamera）。`ecs_impl` 自此只认识那两个槽，
 * 不认识物理（docs/物理模块化_plan.md §4 第 2 段）；顺序本身（谁在相机前、谁在相机后）的真相源
 * = `frame_hooks::framePhaseOrder`。第三个入口 `registerPhysicsBodies` 仍是启动期直接调用。
 */
module main:physics;

import main;  // 分区 impl 单元显式 import 主接口（clang 不给隐式）
import rlstd;
import frame_hooks;     // 两个通用帧槽（本分区是出厂唯一填写方）
import sim_config;      // SimTuning（T1a 时间参数；唯一来源 = sim.lua）
import physics;         // PhysicsWorld（刚体世界；纯 CPU，registry ctx 持有）
import physics_scene;   // registerPhysicsBodies / physicsInputSystem / physicsSystem
import physics_script;  // PhysicsScript（scene.lua 的 physics.script；lua_cpp FFI 脚本 system）
import scene_config;    // SceneConfig（只读 entities[].physics 判门）
import scene_context;   // NextObjectSlot（脚本 spawn 的对象矩阵槽核对）
import scene_data;      // kSceneMatrixCapacity（同上）

namespace RGL {

/**
 * 刚体物理装配（`main()` 的启动期一格；scene.lua 有 `entities[].physics` 才建）。
 *
 * 时序契约（四条都不是可选的）：
 * ① **实体注册之后**——`RigidBody` 组件由 `registerSceneEntities` 挂在 primitive 上；
 * ② **后端装配之前**——运行时球池实体要进 GpuCull 候选表快照（`assembleBackEnd` 读注册表）；
 * ③ 全部刚体创建失败 = 不留空世界（`physicsSystem` 的门是 "ctx 在不在"，不是配置意图）；
 * ④ **帧钩子在①②③全部成功之后才注册**——世界没建起来就不占 `frame_hooks` 的两个槽，
 *    `ecs_impl` 因此一条物理 system 都不插（旧场景零行为变化）。
 *
 * @param registry 场景 registry（写 PhysicsWorld / 球池 / PhysicsActions / FrameHooks ctx）
 * @param scene    场景配置（只读 `entities[].physics` 判门）
 * @param sim      sim.lua 解析结果（固定步 = 1/fixed_hz，追步上限 = max_sub_steps）
 */
void wirePhysicsScene(entt::registry& registry, const SceneConfig& scene,
	const SimTuning& sim) {
	bool sceneHasPhysics = false;
	for (const auto& ent : scene.entities) {
		if (ent.physics) {
			sceneHasPhysics = true;
			break;
		}
	}
	if (!sceneHasPhysics)
		return;
	auto& physicsWorld = registry.ctx().emplace<PhysicsWorld>(4096,
		PhysicsTuning{sim.fixedStepSeconds(), sim.maxSubSteps,
			sim.frameDeltaClampSeconds});
	const uint32_t bodyCount = registerPhysicsBodies(registry, physicsWorld);
	if (bodyCount == 0) {
		registry.ctx().erase<PhysicsWorld>(); // 全部创建失败 = 门关，不留空世界
		return;
	}
	// 脚本 system（可选）：必须在 registerPhysicsBodies 之后（球池/网格模板就位）、
	// assembleBackEnd 之前（on_start 里 spawn 的实体要进 GpuCull 候选表快照）。
	// 配置点名了脚本却没跑 = 启动期抛（不静默降级成"场景少一座塔"）。
	if (!scene.physicsScript.empty()) {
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
	// 帧钩子注册（**世界与脚本都成功建立之后**才注册 = 本分区不留半吊子世界）：
	// 槽位顺序的真相源在 `frame_hooks::framePhaseOrder`，本处只声明"物理占这两个位置"。
	// name 就是 profiler zone 标签，所以两个字符串**继续**是 "physics_input" / "physics"
	// （`just cpu` 的逐 zone 读数口径不断档）；函数本体仍在 physics_scene。
	// 🔴 没有 FrameHooks 的树（无物理段 / bodyCount == 0）= `ecs_impl` 不插这两条 system，
	//   与旧场景逐帧相同；旧写法里它们**无条件**在表里、靠各自首行早退，语义等价。
	auto& hooks = ensureFrameHooks(registry);
	hooks.preCamera = PreCameraHook{.name = "physics_input", .fn = &physicsInputSystem};
	hooks.postCamera = PostCameraHook{.name = "physics", .fn = &physicsSystem};
}

} // namespace RGL
