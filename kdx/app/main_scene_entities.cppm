module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <fmt/format.h>

// 入口模块 main 的分区实现单元（module main:scene_entities;）——**scene.lua → 实体**这一族：
// 物理形状推断 / 刚体挂载 / 模型与预设 entity 注册 / 灯 entity 注册 / 脚本模板捕获。
//
// 【为什么从 main:scene 拆出来】main:scene 再次顶到「单文件代码行 ≤ 500」上限（G1 bloom 接线后
// 实测 514）。缝在这里：本单元回答"**scene.lua 里的实体怎么进 registry**"，main:scene 剩下的
// 函数回答"**渲染后端怎么拼起来**"（后处理链条目 + 候选表 + GpuCull + DGC + Renderer）。
// 两族的失效形态不同轴：这边错了是实体/组件缺或挂错，那边错了是条目/槽/链头错。
//
// 入口 `registerSceneEntities` 的声明仍在主接口（main.cppm），main:impl 的调用点不变；本分区
// 只提供定义与它的私有 helpers。纯搬移：函数体逐行原样（判据 = 非注释行多重集差 0）。

module main:scene_entities;

import main;  // 分区实现单元必须显式 import 主接口（modelDedupKeyOf 的声明在这里）
import kdxstd;
import gltf_loader;
import model_importer;       // registerScene
import physics_types;       // PhysicsShape / PhysicsMotion
import physics_scene_types; // PhysicsMeshTemplates / PhysicsMeshTemplate
import physics_presets;     // physicsShapeOfPreset
import procedural_presets;  // proceduralPresetOf
import scene_config;        // SceneConfig / SceneEntityDesc / wetSceneAnchorOf
import scene_context;       // WetAnchor / NextObjectSlot / Light 等组件
import scene_data;          // kSceneMatrixCapacity
import asset_table;         // AssetTable / UploadedAssets
import vk_resources;        // Resources
import kdxlogger;

namespace Knodax {

namespace {

/** 按实体类型推断碰撞形状（proc_* 预设数据档；其他类型 = nullopt）。 */
std::optional<PhysicsShape> inferPhysicsShape(const SceneEntityDesc& ent) {
	return physicsShapeOfPreset(ent.type, ent.scale);
}

/** 解析盒形状：显式 half_extents 优先，否则继承推断值；都没有 = 抛。 */
PhysicsShape boxPhysicsShape(const SceneEntityDesc& ent, const PhysicsEntityDesc& phys,
	const std::optional<PhysicsShape>& inferred) {
	PhysicsShape shape;
	shape.kind = PhysicsShapeKind::box;
	if (phys.halfExtents.x > 0.0f) {
		shape.halfExtents = phys.halfExtents;
	} else if (inferred && inferred->kind == PhysicsShapeKind::box) {
		shape.halfExtents = inferred->halfExtents;
	} else {
		throw std::runtime_error(fmt::format(
			"scene: entity type '{}' physics box needs half_extents (no preset box geometry)",
			ent.type));
	}
	return shape;
}

/** 解析球形状：显式 radius 优先，否则继承推断值；都没有 = 抛。 */
PhysicsShape spherePhysicsShape(const SceneEntityDesc& ent, const PhysicsEntityDesc& phys,
	const std::optional<PhysicsShape>& inferred) {
	PhysicsShape shape;
	shape.kind = PhysicsShapeKind::sphere;
	if (phys.radius > 0.0f) {
		shape.radius = phys.radius;
	} else if (inferred && inferred->kind == PhysicsShapeKind::sphere) {
		shape.radius = inferred->radius;
	} else {
		throw std::runtime_error(fmt::format(
			"scene: entity type '{}' physics sphere needs radius (no preset sphere geometry)",
			ent.type));
	}
	return shape;
}

/**
 * 把一条 `entities[].physics` 解析成碰撞形状（注册期一次；渲染几何与碰撞体同源）。
 *
 * 优先级：显式 `shape` → 显式几何（half_extents / radius）→ 类型推断（proc_* 数据档，
 * 如 proc_box 的盒）。任何"既没有显式几何、也推断不出"的组合都**抛**（启动期点名实体类型），
 * 不猜一个和渲染几何对不上的碰撞体——那会让画面有箱子、物理里是个更小/更大的箱子，
 * 而两者都不报错（本项目最忌的形态）。
 * @param ent 场景 entity 声明（`physics` 必非空；调用方保证）
 * @return 局部空间碰撞形状（scale 已折入半轴/半径）
 * @throw std::runtime_error 类型不支持 auto 且未给显式几何
 */
PhysicsShape resolvePhysicsShape(const SceneEntityDesc& ent) {
	const PhysicsEntityDesc& phys = *ent.physics;
	const std::optional<PhysicsShape> inferred = inferPhysicsShape(ent);
	if (phys.shape && *phys.shape == PhysicsShapeKind::box)
		return boxPhysicsShape(ent, phys, inferred);
	if (phys.shape && *phys.shape == PhysicsShapeKind::sphere)
		return spherePhysicsShape(ent, phys, inferred);
	if (phys.halfExtents.x > 0.0f)
		return boxPhysicsShape(ent, phys, inferred);
	if (phys.radius > 0.0f)
		return spherePhysicsShape(ent, phys, inferred);
	if (inferred)
		return *inferred;
	throw std::runtime_error(fmt::format(
		"scene: entity type '{}' has physics but no inferable shape; set physics.shape "
		"and half_extents/radius", ent.type));
}

/**
 * 给一枚 primitive entity 挂刚体（注册期；`body` 句柄留 0 由 `registerPhysicsBodies` 填）。
 * @param rg 场景 registry
 * @param target 承载 Transform + MeshRef + CullSphere 的 primitive entity
 * @param ent 场景 entity 声明（`physics` 必非空）
 */
void attachRigidBody(entt::registry& rg, entt::entity target, const SceneEntityDesc& ent) {
	if (!ent.physics)
		return;
	auto& rb = rg.emplace<RigidBody>(target);
	rb.shape = resolvePhysicsShape(ent);
	rb.motion = ent.physics->motion;
	rb.mass = ent.physics->mass;
	rb.friction = ent.physics->friction;
	rb.restitution = ent.physics->restitution;
	rb.initialAbsolute = rg.get<Transform>(target).absolute;
}

/**
 * 模型/preset entity → 它唯一的 primitive child（第一版物理/脚本模板只支持单 primitive）。
 *
 * 为什么先找 child 而不是挂在场景根：现行 ECS 无层级求值，根 Transform 不会传给子节点
 * （见 scene_context::RigidBody 说明）。多 primitive 模型要物理时另开一刀，**不在这里
 * 静默只动第一个 child**——那会让另外几个 primitive 留在原地，看起来像"模型裂开"。
 * @param rg 场景 registry
 * @param root `registerScene` 返回的场景根
 * @param ent 场景 entity 声明（错误消息用）
 * @return 唯一 primitive entity
 * @throw std::runtime_error primitive 数 != 1
 */
entt::entity findSinglePrimitive(entt::registry& rg, entt::entity root,
	const SceneEntityDesc& ent) {
	entt::entity only = entt::null;
	uint32_t count = 0;
	rg.view<Relationship, Transform, MeshRef, CullSphere>().each(
		[&](entt::entity e, const Relationship& rel, const Transform&, const MeshRef&,
			const CullSphere&) {
			if (rel.parent != root)
				return;
			only = e;
			++count;
		});
	if (count != 1)
		throw std::runtime_error(fmt::format(
			"scene: entity type '{}' has {} primitives ({}); physics / script templates "
			"need single-primitive models", ent.type, count, ent.file));
	return only;
}

/** 记录 proc_box / proc_sphere 的渲染资产模板（供 physics_script 用 FFI spawn 实体）。 */
void capturePhysicsTemplate(entt::registry& rg, entt::entity primitive, std::string_view type) {
	PhysicsMeshTemplates* templates = rg.ctx().find<PhysicsMeshTemplates>();
	if (!templates)
		templates = &rg.ctx().emplace<PhysicsMeshTemplates>();
	PhysicsMeshTemplate tmpl;
	tmpl.meshAsset = rg.get<MeshRef>(primitive).asset;
	tmpl.materialAsset = rg.get<MaterialRef>(primitive).material;
	const auto& cull = rg.get<CullSphere>(primitive);
	tmpl.cullCenter = cull.center;
	tmpl.cullRadius = cull.radius;
	tmpl.valid = true;
	if (type == "proc_box")
		templates->box = tmpl;
	else if (type == "proc_sphere")
		templates->sphere = tmpl;
}

/** 模型 / 合成 preset entity 注册（含 physics 挂载与脚本模板捕获；非 model/preset = 跳过）。 */
void registerModelEntities(entt::registry& registry, const UploadedAssets& assets,
	const SceneConfig& scene, Resources& resources, AssetTable& table) {
	for (const auto& ent : scene.entities) {
		const std::optional<std::string> synthKey = modelDedupKeyOf(ent);
		if (ent.type != "model" && !synthKey)
			continue;
		auto& um = assets.models[assets.modelOf.at(synthKey ? *synthKey : ent.file)];
		// unitScale = 该模型 sidecar 的资产单位修正（债-161 批 B；无 sidecar = 1.0f = 逐位不变，
		// 恒等由 applyUnitScale 的早退保证，见 scene_config::rootTransformOf 头注释）
		const entt::entity root = registerScene(registry, *um.model,
			std::span<const uint32_t>(um.assetIds),
			std::span<const uint32_t>(um.textureIds.base),
			std::span<const uint32_t>(um.textureIds.orm), resources, table,
			rootTransformOf(ent, um.unitScale()),
			ent.motion.value_or(glm::dvec3{0.0}), ent.visibilityGroup);
		const bool templateType = ent.type == "proc_box" || ent.type == "proc_sphere";
		if (!ent.physics && !templateType)
			continue; // 旧场景（bistro 等）连 child 都不找，逐位不变
		const entt::entity only = findSinglePrimitive(registry, root, ent);
		attachRigidBody(registry, only, ent); // 缺省 physics = 首行早退
		if (templateType)
			capturePhysicsTemplate(registry, only, ent.type);
	}
}


}  // namespace

/** C2/C2b：模型/预设/灯 entity 注册 + 实例矩阵槽容量契约。 */
void registerSceneEntities(entt::registry& registry, const UploadedAssets& assets,
						   const SceneConfig& scene, Resources& resources, AssetTable& table) {
	// 湿面图案的**世界锚**（债-152）：装配期算一次并 emplace，运行期只读——锚必须逐帧恒量
	// （锚随帧变 = 图案换一种方式滑），做成每帧量就是把「按构造不会变」降级成「目前没变」。
	// 放本函数而不是 main：这里已经在遍历 `scene.entities`（根平移 = 锚的唯一样本），且
	// main_impl 的 `main()` 与文件代码行都贴着上限。缺它则 renderListSystem 的
	// get<WetAnchor>() 当场抛，不静默按零锚跑（零锚 = 远工作点上图案又跟着原点走）。
	registry.ctx().emplace<WetAnchor>(WetAnchor { .position = wetSceneAnchorOf(scene) });

	// C2：场景实体注册（per **entity**——同文件各实例独立 rootTransform/矩阵槽；
	// 材质经 addMaterial find-or-add 去重，重复注册返回既有 id）
	// 批 12.6 T4：aa_target 与 model 同路（差别只在去重键 = 合成模型的固定键）
	// RTGI 批 2：全部 proc_* 预设同理（清单 = procedural_presets.cppm）。键**必须**与 main:assets
	// 的上传循环算出同一个值，故两边都调 modelDedupKeyOf（各写一份 type == 链 = 两份真相，
	// 漏改一处即 modelOf.at() 抛）
	registerModelEntities(registry, assets, scene, resources, table);
	// scene data 容量契约（Phase 5 批次 2，Phase 6 instancing 改**实例矩阵槽**计数
	//——资产共享后 meshSize < 槽数才是常态）：对象矩阵表按实例槽索引，超容量 =
	// 矩阵表越界写（staging 上传处有防御报错，此处启动期先拦截）
	if (const uint32_t slotCount = registry.ctx().get<NextObjectSlot>().next;
		slotCount > kSceneMatrixCapacity)
		throw std::runtime_error(fmt::format(
			"scene instances ({}) exceed object matrix capacity ({})",
			slotCount, kSceneMatrixCapacity));
	if (auto logger = KDXLogger::getInstance())
		logger->info("instancing: {} unique models / {} primitive instances (matrix slots)",
			assets.models.size(), registry.ctx().get<NextObjectSlot>().next);

	// C2b：灯 entity 注册（Phase 7 灯 entity 化，ECS 规范 3：画不画 = 实体有无）。
	// 数据源 = scene.lights（scene_config 保证非空：lights 段缺 → 回落 [light]）。
	// 每灯一个 entity + Light 组件；index = lights 列表位（正序契约：index 0 = 主光
	// 进 scene data @0 头单灯，全数组按 index 落灯数组区）。灯无资产/上传/矩阵槽，逻辑内联最简。
	for (uint32_t i = 0; i < scene.lights.size(); ++i) {
		auto e = registry.create();
		auto& L = registry.emplace<Light>(e);
		L = scene.lights[i];
		L.index = i;
	}
}
}  // namespace Knodax
