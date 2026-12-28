module;
// main 接口分片（main:contract_scene_ops）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_scene_ops;
import :contract_assets;
import kdxstd;
import kdxentt;
import scene_config;
import vk_resources;
import asset_table;
import sim_config;

namespace Knodax {


/**
 * C2/C2b：场景实体注册——per **entity**：模型 / proc_* 预设 entity（rootTransform =
 * T·Rx·Ry·Rz·S，旋转应用序 X→Y→Z）+ 独立实例矩阵槽；灯 entity（index = lights 列表位，
 * 正序契约：deferred 全数组按 index 落槽）。矩阵容量契约：实例槽超
 * kSceneMatrixCapacity → 抛 std::runtime_error（对象矩阵表越界写，启动期先拦截）。
 */
export void registerSceneEntities(entt::registry& registry, const UploadedAssets& assets,
								  const SceneConfig& scene, Resources& resources, AssetTable& table);


/**
 * 刚体物理装配（启动期一格；`scene.lua` 的 `entities[].physics` 或 `physics.script` 才建）。
 *
 * 时序契约三条（理由与失效形态 → `main:physics` 文件头）：
 * ① `registerSceneEntities` **之后**（`RigidBody` 组件那时才挂上）；
 * ② `assembleBackEnd` **之前**（脚本 `on_start` spawn 的实体要进 GpuCull 候选表快照）；
 * ③ 全部刚体创建失败 = 擦掉 `PhysicsWorld`（不留"有 ctx 但没刚体"的空世界）。
 *
 * @param registry 场景 registry（写 PhysicsWorld / 球池 / PhysicsActions / PhysicsScript ctx）
 * @param scene    场景配置（只读 `entities[].physics` 与 `physics.script` 判门）
 * @param sim      sim.lua 的解析结果（固定步 / 追步上限，T1a 必填）
 * @note 脚本点名了却装载/执行失败 → 抛 std::runtime_error（启动期 fail-fast，不静默少一座塔）
 */
export void wirePhysicsScene(entt::registry& registry, const SceneConfig& scene,
	const SimTuning& sim);

}  // namespace Knodax
