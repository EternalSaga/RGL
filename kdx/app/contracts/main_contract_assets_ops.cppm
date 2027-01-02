module;
// main 接口分片（main:contract_assets_ops）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_assets_ops;
import :contract_assets;
import kdxstd;
import kdxentt;
import scene_config;
import runtime_config;
import vk_device;
import vk_resources;
import sampler_library;
import asset_table;
import meshlet_geometry;
import environment;

namespace Knodax {


/**
 * A1 模型解析+顶点上传 + A2 纹理上传（A0 内建 cube 上传已随内建几何删除）。段契约：几何分配走几何段，
 * 纹理分配走纹理段；几何段期望槽号仍由 AssetTable::expectedGeometrySlot 校验，纹理首槽
 * = 白由纹理段首槽校验。
 * ★0-b2：A1 去重循环里挂簇产物**加载**（门 = `meshletAssets` **AND** 该模型路径旁有
 * `.meshlets.bin`）；★1-a0：加载成功后同处挂 **4 段 GPU 上传**（`meshletGeometry`，
 * 键与 `meshlets` 同源 = 模型路径；🔴 容器元素是 `VmaBuffer`，调用方必须让它在
 * `MeshletAssetStore` 同一作用域存活——AGENTS 生命周期红线）。
 * 门关 = 两者一行都不执行（逐位不变构造性成立）；门开 = 只多分配 buffer + 日志，
 * 不碰上传路径、不建条目、不领 heap slot、不写描述符 ⟹ 图像仍逐位不变。
 * @note 任一加载/上传失败 → 抛 std::runtime_error（启动期 catch 退出）；
 *       簇产物是**可选加速资产**，其加载失败与 GPU 上传失败**都不抛**（WARNING + 回落，
 *       见 meshlet_asset / meshlet_geometry）
 */
export UploadedAssets uploadModelAssets(DeviceContext& device, Resources& resources,
								 SamplerLibrary& samplers, AssetTable& assets, const SceneConfig& scene,
								 bool meshletAssets, MeshletAssetStore& meshlets,
								 MeshletGeometryStore& meshletGeometry);


/**
 * entity → 它在 `UploadedAssets::modelOf` 去重表里的**键**；不走模型路（未知类型）= nullopt。
 *
 * 键的来源只有两种：`"model"` = 文件路径（`ent.file`），其余（`aa_target` 与全部 `proc_*`
 * 预设，清单 = `procedural_presets.cppm`）= 内存合成模型的**模块常量键**——合成模型没有路径，
 * 拿 `ent.file`（空串）当键会让所有合成类型互相撞键，第二枚起直接复用第一枚的几何。
 *
 * 🔴 **为什么提到主接口而不是两个分区各写一份**：`main:assets` 的上传循环与 `main:scene` 的注册
 * 循环**必须算出同一个键**——两处各写一份 `type ==` 三元链，加类型时漏改一处就是「上传了两份
 * 几何」或 `modelOf.at()` 当场抛（`UploadedAssets` 注释里那条「不另立字段 = 第二份真相」是同一条
 * 理由）。先例 = `orThrow` 因同样的跨分区共用而提到本接口。
 *
 * @param ent scene.lua 解析出的实体描述
 * @return 去重键；nullopt = 该实体不走模型路
 */
export std::optional<std::string> modelDedupKeyOf(const SceneEntityDesc& ent);


/**
 * Phase 5.5 环境 cubemap 上传（scene.lua environment 段，faces 按 Vulkan 层序 0-5）+
 * SceneEnv 回填（intensity/mipRange）。**调用序契约**：env 纹理走纹理段，白纹理首槽由段
 * 首固定校验；env 上传仍须在管线烘焙前完成（addModelEntry 查 getEnvTexture 烘焙 binding 4/5）。
 * environment.hdr 非空 = 优先 Radiance .hdr 路径（.hdr 属 gitignore 本地素材，缺失告警
 * 回落 faces 六面 PNG，干净 checkout 仍可运行）。
 * @note 文件读取 / cubemap 创建失败 → 抛 std::runtime_error
 */
export void uploadEnvironment(Resources& resources, Environment& env, DeviceContext& device,
							  const SceneConfig& scene, entt::registry& registry);


/**
 * sidecar 场景默认的**装配期接线**（规则本体不在这里，在 `scene_sidecar_defaults`）：
 * 从 `assets.models[].profile` 收集带 `scene` 段的 sidecar → 合并进 `scene`（就地改写）→
 * 把收集结果 emplace 进 registry ctx（热重载要重放的那份输入）→ **补写** `SceneEnv` 的
 * exposure / aoStrength。
 *
 * 🔴 调用时序契约 = `uploadModelAssets` **之后**（profile 是它的产物）、`uploadEnvironment`
 * 与 `registerSceneEntities` **之前**（那两步才是吃 `environment` / `lights` 的人）。
 * 为什么还要补写 ctx：`SceneEnv` 由 `wireSceneEnvContexts` 在**建后端之前**就 emplace 了，
 * 那时 scene.lua 里还没有这些值（出厂态它们已搬进 sidecar）——不补写 = 出厂 AO 强度停在
 * 引擎默认 0 = 截图锚必红（时序与六枚覆盖标志的完整论述 → docs/场景配置下沉_plan.md）。
 * @note 多模型都带 scene 段 = 抛（拒启动，消息点名两个 sidecar；orThrow 口径）
 */
export void applySceneDefaultsFromSidecars(SceneConfig& scene, const UploadedAssets& assets,
	entt::registry& registry);


/**
 * 装配期「**sidecar 派生事实**」这一段的唯一入口：把通用的步骤按固定次序串起来——
 * ① `applySceneDefaultsFromSidecars`（sidecar `scene` 段 → SceneConfig + SceneEnv 补写）
 * ② `buildPlayRequestFromSceneConfig`（scene.lua 的 `play` 块 → PlayRequest ctx）
 * ③ RTGI 网格 AABB 落地（显式 `rtgi.grid` > 模型 sidecar `asset.aabb` × 实体摆位推导 > 默认）。
 * 🔴 为什么包成一步：两者是同一条缝的两半（吃同一份 `UploadedAssets.models[].profile`，
 * 时序契约逐字相同 = uploadModelAssets 之后、wireHotReload 之前），**分开调就会有人只调一半**——
 * 少了 ① 是出厂 AO/曝光回默认（画面漂，看得见），少了 ② 是试玩静默不接（看不见）。
 * 次序在这里定死，调用点一行。
 * 子系统专属的派生事实（如可摆放资产目录 `buildPlacementCatalogFromSidecars`）当前
 * **无接线**：阶段 3a 删除了全仓无调用点的 `wireSubsystemsAfterAssets` 挂点（本体与测试
 * 保留，留待后续单独接线并做 A/B 画面锚）；届时其调用时序仍应在 `uploadModelAssets` 之后、
 * `registerSceneEntities` 之前。本接口不点名任何子系统。
 * @note 两步各自的三态与失败口径（合并冲突 = 抛 / 无登记 = 不建）在各自的声明与定义处，
 *       本函数不加任何判据。
 */
export void applySidecarDerivedFacts(SceneConfig& scene, const RuntimeConfig& runtime, const UploadedAssets& assets, entt::registry& registry);


/** 场景档 emissive_fixture_lights：真实发光图元 → 点光（追加进 scene.lights）；同时应用
 *  rtgi_emissive_scale 覆盖；必须在 uploadModelAssets 后、灯容量/实体注册前调用。 */
export void appendEmissiveFixtureLights(SceneConfig& scene, RuntimeConfig& runtime, const UploadedAssets& uploaded);

}  // namespace Knodax
