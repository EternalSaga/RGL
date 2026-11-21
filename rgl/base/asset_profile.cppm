module;
#include <glm/glm.hpp>
#include <fmt/format.h>
#include <filesystem>  // sidecarPathFor 的扩展名替换（GMF 例外清单成员，同 main_assets）
export module asset_profile;

import rlstd;
import vkerror;
import rllogger;
import lua_config;
import gltf_loader;  // GltfModel / GltfPrimitive（合并点与对账实得分的输入形态，见模块头）
export import asset_profile_scene;  // sidecar `scene` 段的 plain 类型 + 严格解析（拆的判据 → 该文件头）。
                                    // 🔴 **export** import：`AssetProfile::scene` 的公开成员就是这个
                                    // 类型，消费者（main:assets / scene_sidecar_defaults / tests）一句
                                    // import asset_profile 就该拿到它（先例 = 本仓 export import env_sh）

/**
 * asset_profile —— 每模型资产 sidecar（`models/<name>.rgl.lua`，债-161）的装载器 + 判据本体。
 *
 * ## 为什么在 rlbase
 * 判据 = 零 VkDevice：Lua 解析一张表、精确名查表、计数对账、一次乘法，全部毫秒级可测
 * （AGENTS「可测逻辑必须住进库」+ 分流判据「需不需要一个 VkDevice」）。lua_config 留在 rlbase 的
 * 先例见 lua_read.cppm（本模块的解析函数逐个 <100 行，不到拆 :impl 的门槛；若批 B 接线
 * 时膨胀再拆，缝已按职责画好：类型+判据在接口，装载在下方 loadAssetProfile）。
 *
 * ## 消费者（批 B 起有生产接线）
 * `main_assets.cppm::uploadModelFile` = 装载点（模型解析后、顶点上传前）→ 本模块的
 * `loadAssetProfile` + `reconcileAssetCounts` + `applyProfileStyles`；`scene_config` 的
 * `rootTransformOf` 吃 `applyUnitScale`；`tests/test_asset_profile.cppm` 钉判据。
 * 出厂截图三锚逐位不变 = 批 B 的硬判据（读数 → docs/还债总账.md 债-161 行）。
 *
 * ## 合并点与查序（为什么 import gltf_loader）
 * 判据的**输入形态**就是 loader 产物：`primCount` 对 `GltfModel::primitives.size()`、
 * `materialCount` 对 primitives 的 distinct materialIndex、风格按 `GltfPrimitive::materialName`
 * 精确名查表。把这三个函数写在消费侧（main_assets）= 判据住在**只有可执行文件能 import** 的
 * 分区里，`just test` 一条都打不到（同 `resolvePipelineSpecName` 当年从 main 抬进 scene_config
 * 的理由）；写在 model_importer = 对账口径的**定义处**（本文件上方）与**实现处**分两处。
 * ⟹ 缝 = 「sidecar 的事实如何投影到 loader 产物」，它天然吃 gltf_loader 的类型
 * （同 rlbase 层，无逆向边）。运行期（C1 烘焙 / 每帧）不再需要 profile 对象：风格在装载期
 * 并进 `GltfPrimitive::style`，单位修正在装载期并进 rootTransform（查序本体 → scene_config）。
 *
 * ## A6 落点（一对一裁决 + useProfile 门）
 * sidecar 与资产**严格一对一**：一个 glb 一份 `<name>.rgl.lua`，禁止 profile 反向认领资产
 * （裁决全文 → docs/资产元数据_plan.md A6）。`useProfile`（一对多的唯一合法活口 = 资产侧显式
 * 引用）**刻意不解析、不进键表**——它落在下方未知键 lint 的判据面上 = 前向兼容护栏：旧引擎
 * 遇到未来键**当场出声**（warn 点名）而非静默忽略。键表里"没有" useProfile 这件事本身就是
 * 判据，tests 钉住（变异红线：把 useProfile 加进键表 = 那条用例红）。
 *
 * ## 对账键口径（= loader 实际数的东西，不是 glTF JSON 的字面 count）
 * - `primCount` = `GltfModel::primitives.size()`：loader 逐 `meshes[].primitives[]` 展开，
 *   任一 primitive 展开失败 = 整体失败（不带部分结果），故**成功加载时恰等于 JSON 字面数**；
 *   doubleSided 是顶点副本复制、不产生额外 GltfPrimitive。
 * - `materialCount` = **primitives 引用的 distinct materialIndex 个数**——消费侧真数
 *   （`model_importer_impl.cppm::buildMaterialAssets` 按 materialIndex 去重进 AssetTable，
 *   -1「无材质」也占一格），**不是** JSON `materials` 数组字面数：未被任何 primitive 引用的
 *   材质不进资产表。两口径在 bistro 上实测一致（132 = 132，无未引用材质、无 -1），换资产
 *   先实测再登记。
 *
 * ## 键轨迹与未知键 lint（复用现成机制 = 四份 loader 的每-loader 键表形态，本模块是第五份实例）
 * 键表 / 下钻 / 判据本体逐条同 scene_config_impl（债-11 + 债-129 第三刀）：顶层键照记，键表声明
 * 了 `块.` 前缀的块下钻记 `块.子键`；🔴 **下钻深度由键表自己决定**（`declaresDeeper`）——
 * `scene.environment.hdr` 这种**两层**子键若只钻一层，present 里就只有 `scene.environment`，
 * 键表里那 6 条 `scene.environment.*` 永远不会被比对 = 未知键 lint 对这一段**静默失明**
 * （判据 = tests「scene 两层键」那条）。数组段（materials）条目子键是数字 ⟹ 下钻天然不贡献；
 * 开放 map 不存在（materials 是数组不是 map）。已知盲区（照旧）：`asset.bounds` 的二级子键
 * （center/radius）不被采集——键表里没有 `asset.bounds.center`，采集器就不往那儿钻；写错它由
 * 严格解析报错兜住（bounds 是文档性数据，**文档性但说谎**比缺失更坏，故缺分量/类型错 = 启动错误）。
 *
 * ## `scene` 段是另一条缝（为什么解析不住本文件）
 * `asset` / `materials` / `pack` 三段答「这份资产自己是什么」，产物在**装载期**就并进 loader
 * 图元与 rootTransform；`scene` 段答「这份资产在场时场景默认长什么样」，产物要到**装配期**
 * 合并进 `SceneConfig` 才被消费（时序 → docs/场景配置下沉_plan.md）。输入输出类型与生效阶段
 * 都不同 ⟹ 类型与解析住 `asset_profile_scene`，本模块只负责：在场与否（optional）、键轨迹、
 * 以及把它挂进 `AssetProfile::scene`。**合并**再下一层，住 `scene_sidecar_defaults`——那里才
 * 允许 import `scene_config`（本模块 import 它 = `scene_config:impl → asset_profile →` 环）。
 */

namespace RGL {

/**
 * 一份资产 profile（sidecar 的内存形态）。缺省值 = 现状语义：
 * 无 sidecar（loadAssetProfile 返回 nullopt）或某键缺失 = 引擎行为逐位不变。
 */
export struct AssetProfile {
	/** 包围球（文档性数据 + 剔除健全性对账的素材；本批不消费）。 */
	struct Bounds {
		glm::vec3 center{0.0f};
		float radius = 0.0f;
	};
	/** `asset` 段：资产文件自身的事实（单位修正 + 对账键 + 文档性包围球）。 */
	struct Asset {
		/**
		 * 资产单位修正（与 entities[].scale **相乘**，后者恢复"实例缩放"本义）。
		 * 消费必须走 applyUnitScale（恒等早退的结构保证写在那里）。
		 */
		float unitScale = 1.0f;
		/** 🔴 对账键：装载后与 GltfModel::primitives.size() 对账（口径见模块头）。 */
		std::optional<uint32_t> primCount;
		/** 🔴 对账键：装载后与 distinct materialIndex 个数对账（口径见模块头）。 */
		std::optional<uint32_t> materialCount;
		/** 文档性包围球（缺省 = 未登记）；语义 = loader 世界聚合球（含 nodeWorld、不含 entity scale）。 */
		std::optional<Bounds> bounds;
	};
	/** `materials` 段单条目：glTF 材质**精确名** → 风格键 + 可选外观覆写（重名在装载期已拒）。 */
	struct Material {
		std::string name;
		std::string style;
		/**
		 * 可选外观覆写（sidecar `materials` 条目逐材质给；nullopt = 不覆写 = 用 glTF 原值）。
		 * 这是**外观**覆写，不是透射/折射：alpha 直接写 `GltfPrimitive::baseColor.a`（乘在贴图
		 * alpha 上，决定 BLEND 混合强度），roughness/metallic 写同名 prim 字段（决定高光）。
		 * 取值域 [0,1]，装载期校验（越界/非数 = 启动错误，见 parseMaterialEntry）。
		 * 用途：Wine 包 7 个 BLEND 材质 baseColorFactor.a 全为 1 且无 baseColor 贴图，透明段按
		 * alpha=1 混合看起来不透明；引擎不读 KHR_materials_transmission，故用本覆写修正。
		 */
		std::optional<float> alpha = std::nullopt;
		std::optional<float> roughness = std::nullopt;
		std::optional<float> metallic = std::nullopt;
	};
	/** `pack` 段：Phase 2 起由 meshlet_pack 消费，**Phase 1 只存不读**（A4）。 */
	struct Pack {
		/** must_L0 包围对角线门槛（**源 glb 单位**，0 = 关；口径 = cmake/RglMeshlets.cmake）。 */
		std::optional<double> mustL0Diag;
	};

	Asset asset;
	std::vector<Material> materials;  ///< 有序 = 文件登记序（精确名唯一性由装载期保证）
	Pack pack;
	/**
	 * `scene` 段（场景默认：环境/主光/曝光/AO 强度；类型与校验口径 → `asset_profile_scene`）。
	 * 🔴 nullopt = **本 sidecar 没有 scene 段** ⟹ 完全不参与合并（现状逐位不变）；
	 * 有值 = 在场，块内哪个字段没写由各自的 optional 表达。
	 * 语义边界（用户拍板的扩展，判据与取舍 → `docs/场景配置下沉_plan.md`）：这里放的是
	 * 「**这份资产在场时场景默认长什么样**」，不是资产固有事实，也**不是实例属性**——
	 * 同一个模型摆进两张场景拿不到两套天空。
	 * 消费点不在本模块：合并发生在装配期 `scene_sidecar_defaults`（`main:assets` 调用），
	 * 因为要同时吃 `SceneConfig`，而那个类型不许进本模块（import 方向 → 文件头）。
	 */
	std::optional<SceneDefaults> scene;
};

/**
 * 解析器键轨迹（SceneKeyTrace / RuntimeKeyTrace 同形——每-loader 一份是既有机制，
 * 键表内容逐 loader 不同；子表字段用 `表名.字段`）。
 */
export struct AssetProfileKeyTrace {
	std::vector<std::string> read;     ///< 解析器读过的键（解析器总是全量问一遍 = 与文件内容无关）
	std::vector<std::string> present;  ///< 文件里实际出现的键名：顶层 + 固定字段块下钻一层的 `块.子键`
};

/**
 * 键表的全部键名（与 `AssetProfileKeyTrace::read` 同拼写）——tests 据此做
 * 「读过的键集合 == 键表键集合」双向覆盖率断言（同 sceneConfigKnownKeys 的角色）。
 * @return 键名列表（顺序 = 键表顺序）
 */
export std::vector<std::string> assetProfileKnownKeys();

/**
 * 从 sidecar 文件装载资产 profile。
 * 三态出口（口径 = docs/资产元数据_plan.md §3「缺省语义」+ §6 弱点①处置）：
 * - 文件缺失 → `nullopt`（门关态 = 无 sidecar，引擎走现状）+ warn 出声；
 * - 解析/类型/重名/非整数计数错误 → `unexpected`（**启动错误口径，不静默回落**——
 *   sidecar 是显式登记，登记错了必须炸在登记处）；
 * - 成功 → profile（键缺失 = 该键现状值）。
 * 沙箱与 scene_config 同禁：dofile/loadfile/package/require 置 nil。
 * 未知键 = 经键轨迹 lint 出声（warn 点名，不改变装载结果；`useProfile` 的 A6 门就落在这）。
 * @param path  sidecar 文件路径（约定 = models/<name>.rgl.lua，与 glb 同名一对一）
 * @param trace 可选出参：键轨迹（覆盖率护栏与未知键 lint 的输入；传 nullptr = 落本地不落出参，
 *              lint 仍工作——同 loadSceneConfig 口径）
 * @return 三态见上；失败返回 ConfigLoadFailed
 */
export [[nodiscard]] std::expected<std::optional<AssetProfile>, Error> loadAssetProfile(
	std::string_view path, AssetProfileKeyTrace* trace = nullptr);

/**
 * 材质精确名 → **整个 Material 条目**（**精确匹配**，`==` 不是 `find`——pattern 连连看是
 * 待退役的第二真相源，本函数是它的替代入口，docs/资产元数据_plan.md §1.1）。
 * 比 styleForMaterial 多给的是 alpha/roughness/metallic 外观覆写（合并点 projectProfileStyles
 * 要整条读）；重名在装载期已拒 ⟹ 命中至多一个，这里无需再防。
 * @param profile 已装载的 profile
 * @param name    glTF 材质名（可为空 = 未命名材质，查不到即 nullptr）
 * @return Material 条目指针（指向 profile 内部，生命周期随 profile）；未登记 = nullptr
 */
export const AssetProfile::Material* materialForName(const AssetProfile& profile, std::string_view name) {
	for (const auto& m : profile.materials)
		if (m.name == name)
			return &m;
	return nullptr;
}

/**
 * 材质精确名 → 风格键（**精确匹配**，理由同 materialForName）。保留原语义 = materialForName
 * 的薄包装，既有消费者（tests / main 接线）零改动。
 * @param profile 已装载的 profile
 * @param name    glTF 材质名（可为空 = 未命名材质，查不到即 nullptr）
 * @return 风格键指针（指向 profile 内部，生命周期随 profile）；未登记 = nullptr
 */
export const std::string* styleForMaterial(const AssetProfile& profile, std::string_view name) {
	const AssetProfile::Material* m = materialForName(profile, name);
	return m ? &m->style : nullptr;
}

/**
 * 对账键校验（纯函数；调用点在批 B 的装配期，本批只有 tests）。
 * 键在而值不符 ⟹ 错误消息**同时点名期望值与实得值**（漂了的 sidecar 要能一眼归因）；
 * 键缺省 = 跳过该键（缺省语义 = 该键不校验，不是校验 0）。
 * @param profile   已装载的 profile（asset.primCount / asset.materialCount 可选）
 * @param actualPrim  实装载图元数（= GltfModel::primitives.size()，口径见模块头）
 * @param actualMat   实装载材质数（= distinct materialIndex 个数，口径见模块头）
 * @return 不符 = ConfigLoadFailed；两键都过（或缺省）= ok
 */
export std::expected<void, Error> reconcileAssetCounts(const AssetProfile& profile,
	uint32_t actualPrim, uint32_t actualMat) {
	if (profile.asset.primCount && *profile.asset.primCount != actualPrim)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile: primCount 对账失败 —— 登记 {} 实得 {}",
				*profile.asset.primCount, actualPrim)});
	if (profile.asset.materialCount && *profile.asset.materialCount != actualMat)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile: materialCount 对账失败 —— 登记 {} 实得 {}",
				*profile.asset.materialCount, actualMat)});
	return {};
}

/**
 * 单位修正合成：实例缩放 × 资产单位修正（批 B 消费点 = entity rootTransform 的 scale 因子）。
 *
 * ## 🔴 恒等早退是结构保证，不是优化
 * `unitScale == 1.0f`（门关态 = 无 sidecar / 键缺失）⟹ **逐位返回 entityScale 本身**，
 * 不走乘法赌 IEEE 语义——与 coordinate_rebase::motionWithOriginShift「恒等早退为什么存在」
 * 同条纪律：门关逐位不变由**结构**保证，不靠「这条浮点表达式恰好舍回原值」那种要逐次重验的
 * 论证（那条先例守的是加法 `x + 0.0f` 洗掉 −0.0f；乘法对 ±0 保号、对 NaN 却可能改 payload，
 * 同族赌注同族不许）。判据 = tests/test_asset_profile.cppm「恒等早退」组（含 −0.0f/0.0f
 * 两枚逐位形态）。
 *
 * @param entityScale entities[].scale（实例缩放，> 0 由 scene_config 保证）
 * @param unitScale   profile.asset.unitScale（> 0 由装载期校验，同 entities.scale 先例）
 * @return 合成缩放（unitScale == 1.0f 时逐位 = entityScale）
 */
export float applyUnitScale(float entityScale, float unitScale) {
	if (unitScale == 1.0f)
		return entityScale;  // 门关：逐位返回入参，不引入任何新舍入
	return entityScale * unitScale;
}

/**
 * sidecar 路径约定 = 与模型**同名兄弟文件**（换扩展名为 `.rgl.lua`；A6「严格一对一」的载体。
 * 键 = 文件名，不做任何模糊匹配——模糊匹配就是本计划要杀的 pattern 连连看）。
 * `models/bistro_exterior.glb` → `models/bistro_exterior.rgl.lua`；路径段带点
 * （`models/archive.old/a.glb`）只动**文件名**的扩展名；无扩展名 = 追加。
 * @param modelFile 模型路径（CWD 相对，SceneEntityDesc::file 原值）
 * @return sidecar 路径（**不保证存在**——存在性是 loadAssetProfile 三态出口之一）
 */
export std::string sidecarPathFor(std::string_view modelFile) {
	std::filesystem::path p{std::string(modelFile)};
	p.replace_extension(".rgl.lua");
	return p.string();
}

/**
 * 对账键 `materialCount` 的**实得分**：primitives 引用的 distinct materialIndex 个数
 * （口径逐字见模块头「对账键口径」——不是 JSON `materials` 数组的字面 count）。
 * -1「无材质」占一格：`model_importer_impl::buildMaterialAssets` 真给它建一条默认材质。
 * @param model loader 产物
 * @return distinct materialIndex 个数（空模型 = 0）
 */
export uint32_t countDistinctMaterialIndices(const GltfModel& model) {
	std::set<int> distinct;
	for (const auto& prim : model.primitives)
		distinct.insert(prim.materialIndex);
	return static_cast<uint32_t>(distinct.size());
}

/**
 * **合并点本体**（plan §3「装载产物增风格字段」）：把 profile 的 materials 段按精确名投影进
 * `GltfPrimitive::style`（写入者只有本函数——字段住在 loader，判据住在这里），并把条目的可选
 * 外观覆写写进 `prim.baseColor.a` / `prim.roughness` / `prim.metallic`（外观覆写对 unlit 也写，
 * 口径见 projectProfileStyles 注释）。未命中的图元留 nullopt = 未登记，运行期查序自行回落
 * （scene_config::resolvePipelineSpecName）。
 *
 * 三条口径都不静默（plan §6 弱点①「0 命中或多命中即启动错误点名」——多命中那半边已由
 * 装载期重名检查承担）：
 *  - 🔴 **登记名 0 命中 = 启动错误**：sidecar 是显式登记，登记了资产里不存在的材质名
 *    （改名 / 抄串 / 删材质）与计数对账失配同罪——「登记即真相」的另一半是登记错了要炸。
 *  - 登记落在 `unlit` 图元上 = **warn 且不写** style：`KHR_materials_unlit` 是资产自己的
 *    元数据，优先级高于按名字登记（查序里同一条顺序，两处不会给出不同答案），
 *    静默吞掉一条登记更糟。**外观覆写不受此限**（unlit 的 alpha 仍参与混合）。
 *  - 无 profile（门关）⟹ 调用方根本不进本函数 ⟹ style 全 nullopt、外观全用 glTF 原值 =
 *    现状逐位不变。
 * @param model   loader 产物（就地写 `primitives[].style` 与三枚外观字段）
 * @param profile 已装载的 sidecar（materials 已保证精确名唯一）
 * @return 有登记名 0 命中 = ConfigLoadFailed（消息点名全部未命中名）；否则 ok
 */
export std::expected<void, Error> applyProfileStyles(GltfModel& model, const AssetProfile& profile);

namespace {

/**
 * 键表 = 「解析器认识哪些键」的单一真相源（kSceneKeys 同角色，债-11）：
 * ① 未知键 lint 的判据表；② tests 双向覆盖率断言的输入。
 * 🔴 **没有 `useProfile`，且不许加**——它的"未知"状态就是 A6 活口在前向兼容方向上的门
 * （模块头「A6 落点」）；同理，任何未来键先改键表再写解析，顺序反了 = 静默忽略新键。
 * materials 是数组段（条目字段 name/style，同 material_styles 形态）；asset.bounds 只到
 * 块名一层（二级子键不被采集 = 已知盲区，兜底 = 严格解析报错，见模块头）；scene 段是**两层**
 * 点分键（`scene.environment.hdr`）⟹ 采集器要多钻一层，且 `scene.environment` 这类中间路径
 * 由 isKnownAssetKey 认成已知（判据与「要不要再钻」同一个 declaresDeeper，两处不各写一遍）。
 */
constexpr std::string_view kAssetProfileKeys[]{
	"asset.unitScale",
	"asset.primCount",
	"asset.materialCount",
	"asset.bounds",
	"materials.name",
	"materials.style",
	// 外观覆写（逐材质可选；entry 级白名单在 parseMaterialEntry，未知键 = 启动错误）
	"materials.alpha",
	"materials.roughness",
	"materials.metallic",
	"pack.mustL0Diag",
	// scene 段（两层子键 ⟹ 采集器要多钻一层，判据 = declaresDeeper；解析本体在
	// asset_profile_scene.cppm，值域口径逐条对齐 configs/scene.lua 的全局解析）
	"scene.environment.hdr",
	"scene.environment.hdr_size",
	"scene.environment.dir",
	"scene.environment.faces",
	"scene.environment.intensity",
	"scene.light.direction",
	"scene.light.color",
	"scene.light.intensity",
	"scene.light.ambient",
	"scene.exposure",
	"scene.ao.strength",
};

/**
 * 键表里是否存在比 `prefix` **更深一层**的键（`prefix` 是中间块名，例如 `scene` 相对
 * `scene.environment.hdr`、`scene.environment` 相对同一条）。两个用途共用同一个判据：
 * ① 采集器要不要继续下钻（`scene` 两层键由此被看见，只钻一层 = 那 6 条键永远比不到）；
 * ② present 里的**点分中间名**（`scene.environment`）算不算已知键——它是采集器为了「还能再
 * 钻」而顺手记下的路径，不是用户拼错的键，喊它 = 出厂 sidecar 一装载就刷未知键 warn。
 * 「能不能钻」与「钻出来的名字认不认」因此由同一张表回答，不会出现一处认、一处不认。
 * @param prefix 已采集到的路径（不带尾点）
 */
bool declaresDeeper(std::string_view prefix) {
	for (const auto& k : kAssetProfileKeys) {
		if (k.size() > prefix.size() + 1 && k.starts_with(prefix) && k[prefix.size()] == '.')
			return true;
	}
	return false;
}

/**
 * 「文件里实际出现的键」采集（collectPresentKeys 同构），**递归深度由键表决定**（判据见
 * declaresDeeper）：记到 `块.子键` 后，只要键表里还有更深的键、且该子值真的是表，就再钻一层。
 * 数字键（materials 条目、faces 面名）取不到字符串名 ⟹ 天然不贡献，与旧的一层口径同果。
 * @param table 当前表
 * @param prefix 已走过的路径（顶层 = 空串）
 * @param trace 键轨迹（present 追加目标）
 */
void collectKeysUnder(const LuaTable& table, std::string_view prefix, AssetProfileKeyTrace& trace) {
	for (auto&& kv : table.entries()) {
		std::optional<std::string> k = kv.first.asString();
		if (!k)
			continue;
		const std::string name = prefix.empty() ? *k : fmt::format("{}.{}", prefix, *k);
		trace.present.push_back(name);
		if (kv.second.get_type() != LuaType::Table || !declaresDeeper(name))
			continue;
		collectKeysUnder(asTable(kv.second), name, trace);
	}
}

/**
 * 顶层入口（保持与 scene_config_impl 同名同签名的既有形状，调用点零改动）。
 * @param root  配置根表
 * @param trace 键轨迹（present 追加目标）
 */
void collectPresentKeys(const LuaTable& root, AssetProfileKeyTrace& trace) {
	collectKeysUnder(root, {}, trace);
}

/**
 * 单键已知判据（isKnownSceneKey 同判据）：
 *  - 含 `.` 的键 = 键表**精确成员**，或 declaresDeeper（中间块名，采集器的副产品）；
 *  - 不含 `.` 的键 = 键表任一键名的「`.` 前缀」等于它（顶层块名 asset/materials/pack/scene）。
 * @param key present 里的键名
 */
bool isKnownAssetKey(std::string_view key) {
	if (key.find('.') == std::string::npos) {
		for (const auto& k : kAssetProfileKeys)
			if (k.substr(0, k.find('.')) == key)
				return true;
		return false;
	}
	for (const auto& k : kAssetProfileKeys)
		if (k == key)
			return true;
	return declaresDeeper(key);
}

/**
 * 未知键 lint（lintUnknownSceneKeys 同判据）：present 里每个键过 isKnownAssetKey，
 * 未知 = warn 点名（出声不改装载结果；A6 门的出声通道）。
 * @param trace 解析期键轨迹
 */
void lintUnknownAssetKeys(const AssetProfileKeyTrace& trace) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	for (const auto& key : trace.present)
		if (!isKnownAssetKey(key))
			logger->warn("asset profile: 未知键 '{}'（解析器不读它，拼错？已忽略）", key);
}

/** 键缺失判据：缺键 = Nil（LuaValue 默认构造）。 */
bool isMissingKind(LuaType t) { return t == LuaType::Nil; }

/** LuaType 的白话名（错误消息用；不 switch 全枚举——-Wcovered-switch-default 红线）。 */
std::string_view luaKindName(LuaType t) {
	if (isMissingKind(t))
		return "nil（键缺失）";
	if (t == LuaType::Boolean)
		return "boolean";
	if (t == LuaType::Number)
		return "number";
	if (t == LuaType::String)
		return "string";
	if (t == LuaType::Table)
		return "table";
	return "other";
}

/** 类型错误（启动错误口径：点名键、期望类型、实得类型；不静默回落）。 */
Error typeError(std::string_view key, std::string_view want, LuaType got) {
	return Error{ErrorCode::ConfigLoadFailed,
		fmt::format("asset profile: 键 '{}' 应为 {}，实得 {}", key, want, luaKindName(got))};
}

/** 必填违例（段/条目/分量形态错 = 启动错误，键名带路径便于归因）。 */
Error shapeError(std::string_view what, std::string_view detail) {
	return Error{ErrorCode::ConfigLoadFailed,
		fmt::format("asset profile: {} {}", what, detail)};
}

/** 可选数字键：键不在 = 缺失（nullopt）；非 number = 类型错（只认 number；数字串/表/布尔在此拦下并点名）。keyPath = 错误消息里的**全路径**（段内键要点名到
 *  `段.键`，只报裸键名在 asset/pack 两段里不可归因），缺省 = 裸键名（顶层键）。 */
std::expected<std::optional<double>, Error> readNumOpt(const LuaTable& t, const char* key,
	std::string_view keyPath = {}) {
	const LuaType ty = t[key].get_type();
	if (isMissingKind(ty))
		return {std::nullopt};
	if (ty != LuaType::Number)
		return std::unexpected(typeError(keyPath.empty() ? std::string_view(key) : keyPath, "number", ty));
	return {t[key].asDouble()};
}

/** 可选计数键（对账键专用值域）：[0, 2^32) 内的整数。1591.5 / -1 / NaN 都是登记错误，
 *  不是"差不多"——截断入库 = 对账键自己先漂（弱点②的天花板管不到形态错）。 */
std::expected<std::optional<uint32_t>, Error> readCountOpt(const LuaTable& t, const char* key,
	std::string_view keyPath = {}) {
	auto num = readNumOpt(t, key, keyPath);
	if (!num)
		return std::unexpected(num.error());
	if (!*num)
		return {std::nullopt};
	const double d = **num;
	if (!(d >= 0.0 && d <= 4294967295.0) || d != static_cast<double>(static_cast<uint64_t>(d)))
		return std::unexpected(shapeError(keyPath.empty() ? std::string(key) : std::string(keyPath),
			fmt::format("计数键须为 [0, 2^32) 整数，实得 {}", d)));
	return {static_cast<uint32_t>(d)};
}

/** 段表读取：键不在 = 缺段（nullopt）；非表 = 类型错点名。 */
std::expected<std::optional<LuaTable>, Error> readSection(const LuaTable& root, const char* key,
	std::string_view keyPath = {}) {
	const LuaType ty = root[key].get_type();
	if (isMissingKind(ty))
		return {std::nullopt};
	if (ty != LuaType::Table)
		return std::unexpected(typeError(keyPath.empty() ? std::string_view(key) : keyPath, "table", ty));
	return {asTable(root[key])};
}

/** 必填字符串键：缺失/非串/空串都点名（materials 条目的 name/style 无缺省语义可言）。 */
std::expected<std::string, Error> readStrReq(const LuaTable& t, std::string_view keyPath, const char* key) {
	const LuaType ty = t[key].get_type();
	if (ty != LuaType::String)
		return std::unexpected(typeError(keyPath, "string", ty));
	std::string v = t[key].asString().value_or(std::string{});
	if (v.empty())
		return std::unexpected(shapeError(keyPath, "不得为空串"));
	return v;
}

/**
 * `asset.bounds` 子段严格解析（文档性数据不许说谎，见模块头）：bounds 在场 ⟹
 * center = 三数字表 + radius = 数字，缺任一分量/类型错 = 启动错误点名。
 * 拆成独立函数 = 认知复杂度红线（parseAssetSection 首版 23 > 15 实测），缝 = 子段边界。
 * @param asset   asset 段表（bounds 键的宿主）
 * @param profile 目标 profile（过 bounds 在场时写 asset.bounds）
 */
std::expected<void, Error> parseBounds(const LuaTable& asset, AssetProfile& profile) {
	auto b = readSection(asset, "bounds", "asset.bounds");
	if (!b)
		return std::unexpected(b.error());
	if (!*b)
		return {};  // bounds 缺省 = 未登记（不校验）
	const LuaTable bounds = **b;
	auto c = readSection(bounds, "center", "asset.bounds.center");
	if (!c)
		return std::unexpected(c.error());
	if (!*c)
		return std::unexpected(shapeError("asset.bounds.center", "bounds 在场时 center 必填"));
	AssetProfile::Bounds out;
	const LuaTable center = **c;
	for (int i = 0; i < 3; ++i) {
		const LuaType ty = center[i].get_type();
		if (ty != LuaType::Number)
			return std::unexpected(typeError(
				fmt::format("asset.bounds.center[{}]", i + 1), "number", ty));
		out.center[i] = static_cast<float>(center[i].asDouble().value_or(0.0));
	}
	auto r = readNumOpt(bounds, "radius", "asset.bounds.radius");
	if (!r)
		return std::unexpected(r.error());
	if (!*r)
		return std::unexpected(shapeError("asset.bounds.radius", "bounds 在场时 radius 必填"));
	out.radius = static_cast<float>(**r);
	profile.asset.bounds = out;
	return {};
}

/**
 * `asset` 段解析（键轨迹在段入口**无条件**记全四个字段键 = 覆盖率护栏输入，parseEntities 同口径）。
 * @return 结构/类型违例 = Error
 */
std::expected<void, Error> parseAssetSection(const LuaTable& root, AssetProfile& profile,
	AssetProfileKeyTrace& trace) {
	trace.read.emplace_back("asset.unitScale");
	trace.read.emplace_back("asset.primCount");
	trace.read.emplace_back("asset.materialCount");
	trace.read.emplace_back("asset.bounds");
	auto sec = readSection(root, "asset");
	if (!sec)
		return std::unexpected(sec.error());
	if (!*sec)
		return {};  // 缺段 = 全键现状值
	const LuaTable asset = **sec;

	auto u = readNumOpt(asset, "unitScale", "asset.unitScale");
	if (!u)
		return std::unexpected(u.error());
	if (*u) {
		// unitScale > 0：同 scene_config entities.scale 的先例（0/负 = 资产塌成点/翻面，
		// 是登记错误不是形态；炸在登记处，不炸在第 0 帧的退化矩阵上）
		if (**u <= 0.0)
			return std::unexpected(shapeError("asset.unitScale",
				fmt::format("须 > 0，实得 {}", **u)));
		profile.asset.unitScale = static_cast<float>(**u);  // Lua double 原样，落库处收窄
	}

	auto p = readCountOpt(asset, "primCount", "asset.primCount");
	if (!p)
		return std::unexpected(p.error());
	profile.asset.primCount = *p;

	auto m = readCountOpt(asset, "materialCount", "asset.materialCount");
	if (!m)
		return std::unexpected(m.error());
	profile.asset.materialCount = *m;

	return parseBounds(asset, profile);
}

/**
 * materials 条目的**键白名单**（新，覆盖 name/style 的旧缺口）：过去只认 name/style 两串，
 * 任何拼错的多余键都被顶层 lint 漏掉（materials 是数组段，条目子键是数字，采集器不往里钻），
 * 于是 `alhpa` 这类拼写错误被静默忽略 = 透明材质又变回不透明。这里把白名单做成**启动错误**，
 * 与项目「登记错了要炸在登记处」的纪律一致（不能靠 warn：warn 一多就没人看）。
 */
constexpr std::string_view kMaterialEntryKeys[]{
	"name", "style", "alpha", "roughness", "metallic"};

/**
 * 单枚键是否属于 materials 条目白名单（kMaterialEntryKeys 的精确成员判据）。
 * @param key 条目里的字符串键名
 * @return 白名单成员 = true；否则 false（= 启动错误的未知键）
 */
bool isKnownMaterialEntryKey(std::string_view key) {
	for (const auto& k : kMaterialEntryKeys)
		if (k == key)
			return true;
	return false;
}

/**
 * materials 单条目解析（name/style 两串必填 + 三枚外观覆写可选；重名检查在调用方——它要全表）。
 * 未知键 / 覆写越界 / 覆写非数 = 启动错误，消息点名到 `materials[N].<key>`。
 * @param item  条目表
 * @param i     条目序号（1 起，错误路径点名用）
 */
std::expected<AssetProfile::Material, Error> parseMaterialEntry(const LuaTable& item, int i) {
	AssetProfile::Material entry;
	// 未知键先拦（含拼写错的外观键）。数字键（数组部分）不是外观键的拼写面，跳过。
	for (auto&& kv : item.entries()) {
		const auto key = kv.first.asString();
		if (!key)
			continue;
		if (!isKnownMaterialEntryKey(*key))
			return std::unexpected(shapeError(fmt::format("materials[{}].{}", i, *key),
				"未知键（条目只认 name/style/alpha/roughness/metallic，拼错不放行）"));
	}
	// keyPath 实参 = fmt::format 临时量 → string_view 仅在同步调用内被消费
	//（Error.message 落库是拷贝），不悬空；不许把 keyPath 存进任何跨语句对象
	if (auto n = readStrReq(item, fmt::format("materials[{}].name", i), "name"); !n)
		return std::unexpected(n.error());
	else
		entry.name = *n;
	if (auto s = readStrReq(item, fmt::format("materials[{}].style", i), "style"); !s)
		return std::unexpected(s.error());
	else
		entry.style = *s;

	// 三枚外观覆写：[0,1] 的数；缺 = nullopt；非数 / 越界（含 NaN，被 >= 拦下）= 启动错误。
	auto readFactor = [&](const char* key, std::string_view path)
		-> std::expected<std::optional<float>, Error> {
		auto v = readNumOpt(item, key, path);
		if (!v)
			return std::unexpected(v.error());
		if (!*v)
			return std::nullopt;
		const double d = **v;
		if (!(d >= 0.0 && d <= 1.0))
			return std::unexpected(shapeError(path, fmt::format("须在 [0,1]，实得 {}", d)));
		return {static_cast<float>(d)};
	};
	if (auto a = readFactor("alpha", fmt::format("materials[{}].alpha", i)); !a)
		return std::unexpected(a.error());
	else
		entry.alpha = *a;
	if (auto r = readFactor("roughness", fmt::format("materials[{}].roughness", i)); !r)
		return std::unexpected(r.error());
	else
		entry.roughness = *r;
	if (auto m = readFactor("metallic", fmt::format("materials[{}].metallic", i)); !m)
		return std::unexpected(m.error());
	else
		entry.metallic = *m;
	return entry;
}

/**
 * `materials` 段解析（数组形态 = material_styles 同族：{ name=..., style=... } 逐条。
 * 🔴 为什么不是 plan §3 草案的 map 形态（材质名直接当键）：Lua 表**重复键静默覆盖**，
 * 重名检测在 map 形态下结构性写不出来，而 §6 弱点①的处置要求"多命中即启动错误点名"；
 * 数组形态让重名可检，代价 = 键名从表键变成 name 字段（精确匹配判据在 materialForName）。
 * 键轨迹在段入口无条件记 name/style/alpha/roughness/metallic 五键（覆盖率护栏输入与文件内容无关）。
 * @return 结构/类型/重名违例 = Error
 */
std::expected<void, Error> parseMaterials(const LuaTable& root, AssetProfile& profile,
	AssetProfileKeyTrace& trace) {
	trace.read.emplace_back("materials.name");
	trace.read.emplace_back("materials.style");
	trace.read.emplace_back("materials.alpha");
	trace.read.emplace_back("materials.roughness");
	trace.read.emplace_back("materials.metallic");
	auto sec = readSection(root, "materials");
	if (!sec)
		return std::unexpected(sec.error());
	if (!*sec)
		return {};
	const LuaTable mats = **sec;
	for (int i = 0; i < static_cast<int>(mats.size()); ++i) {
		const LuaType ty = mats[i].get_type();
		if (ty != LuaType::Table)
			return std::unexpected(shapeError(fmt::format("materials[{}] 条目", i + 1),
				fmt::format("应为 table，实得 {}", luaKindName(ty))));
		auto entry = parseMaterialEntry(mats.getTable(i), i + 1);
		if (!entry)
			return std::unexpected(entry.error());
		// 重名 = 装载期错误（§6 弱点①处置：多命中不静默走回落）
		for (const auto& prev : profile.materials)
			if (prev.name == entry->name)
				return std::unexpected(shapeError("材质名重复",
					fmt::format("'{}'（materials[{}] 与更早条目）", entry->name, i)));
		profile.materials.push_back(std::move(*entry));
	}
	return {};
}

/**
 * `pack` 段解析（Phase 1 只存不读 = A4 的第二车厢占位；键轨迹记 mustL0Diag）。
 * @return 类型/值域违例 = Error
 */
std::expected<void, Error> parsePack(const LuaTable& root, AssetProfile& profile,
	AssetProfileKeyTrace& trace) {
	trace.read.emplace_back("pack.mustL0Diag");
	auto sec = readSection(root, "pack");
	if (!sec)
		return std::unexpected(sec.error());
	if (!*sec)
		return {};
	const LuaTable pack = **sec;
	if (auto d = readNumOpt(pack, "mustL0Diag", "pack.mustL0Diag"); !d)
		return std::unexpected(d.error());
	else if (*d) {
		// ≥ 0（0 = 关，口径 = RglMeshlets.cmake「写 |0 关闭」）；NaN 被 >= 拦下
		if (**d < 0.0)
			return std::unexpected(shapeError("pack.mustL0Diag",
				fmt::format("须 ≥ 0（0 = 关），实得 {}", **d)));
		profile.pack.mustL0Diag = **d;
	}
	return {};
}

/**
 * `scene` 段调度（类型/校验本体在 `asset_profile_scene.cppm`；本函数只做三件事：键轨迹、
 * 段在场判断、把结果挂进 `profile.scene`）。
 * 🔴 键轨迹在段入口**无条件**记全 11 条键（parseAssetSection / parsePack 同口径：覆盖率护栏的
 * 输入必须与文件内容无关，否则「解析器读了而表不列」那一半判据就只在文件写了键时才跑）。
 * 缺段 = `profile.scene` 留 nullopt ⟹ 合并侧完全跳过 = 现状逐位不变（门关）。
 * @param root  sidecar 根表
 * @param file  来源文件名（只进错误消息）
 * @return 段形态（`scene` 不是表）/ 子键类型与值域违例 = Error
 */
std::expected<void, Error> parseSceneSection(const LuaTable& root, AssetProfile& profile,
	AssetProfileKeyTrace& trace, std::string_view file) {
	trace.read.emplace_back("scene.environment.hdr");
	trace.read.emplace_back("scene.environment.hdr_size");
	trace.read.emplace_back("scene.environment.dir");
	trace.read.emplace_back("scene.environment.faces");
	trace.read.emplace_back("scene.environment.intensity");
	trace.read.emplace_back("scene.light.direction");
	trace.read.emplace_back("scene.light.color");
	trace.read.emplace_back("scene.light.intensity");
	trace.read.emplace_back("scene.light.ambient");
	trace.read.emplace_back("scene.exposure");
	trace.read.emplace_back("scene.ao.strength");
	auto sec = readSection(root, "scene");
	if (!sec)
		return std::unexpected(sec.error());
	if (!*sec)
		return {};
	auto parsed = parseSceneDefaults(**sec, file);
	if (!parsed)
		return std::unexpected(parsed.error());
	profile.scene = *parsed;
	return {};
}

/**
 * 合并的**生效半边**：逐图元按精确名查表写 `prim.style` + 三枚外观覆写。与「存在半边」
 * （findUnregisteredNames）分成两个函数不是控复杂度：两条判据问的是不同的问题——「登记
 * 有没有落到图元上」与「登记的名字在不在资产里」，unlit 图元恰好是两者唯一不同答案的那一格。
 *
 * 🔴 style 与外观覆写的 unlit 口径**刻意不同**：style 落在 unlit 图元上 = warn 且**不写**
 * （KHR_materials_unlit 是资产元数据，优先级高于按名字登记）；外观覆写**不管 unlit 都写**——
 * alpha 对 unlit 图元同样参与 BLEND 混合（未命名/无贴图时尤其关键），roughness/metallic 对
 * unlit 无意义但无害（unlit 片元不读 PBR 参数）。两者不能因为共用一个 `continue` 而互相绑死。
 */
void projectProfileStyles(GltfModel& model, const AssetProfile& profile) {
	auto* logger = RLLogger::getInstance();
	for (auto& prim : model.primitives) {
		const AssetProfile::Material* m = materialForName(profile, prim.materialName);
		if (!m)
			continue;
		if (prim.unlit) {
			if (logger)
				logger->warn("asset profile: 材质 '{}' 登记 style='{}'，但图元带 "
					"KHR_materials_unlit ⟹ 资产元数据优先，本条 style 不生效（外观覆写仍写）",
					prim.materialName, m->style);
		} else {
			prim.style = m->style;
		}
		// 外观覆写（含 unlit）：写进 prim 字段 ⟹ buildMaterialAssets 取首图元样本、
		// checkMaterialConsistency 逐图元比对，两侧看到同一个值（任务书约束，勿改金丝雀）。
		if (m->alpha)
			prim.baseColor.a = *m->alpha;
		if (m->roughness)
			prim.roughness = *m->roughness;
		if (m->metallic)
			prim.metallic = *m->metallic;
	}
}

/**
 * 合并的**存在半边**：返回登记了、但资产里一个图元都不叫这个名字的材质名（逗号串，
 * 无未命中 = 空串）。判据 = 「资产里出现过的材质名」集合，**含 unlit 图元的名字**——
 * 登记存在性与登记生效性是两件事，后者上面已 warn，这里不该再把它报成"名字不存在"。
 */
std::string findUnregisteredNames(const AssetProfile& profile, const GltfModel& model) {
	std::set<std::string> names;
	for (const auto& prim : model.primitives)
		names.insert(prim.materialName);
	std::string missed;
	for (const auto& m : profile.materials)
		if (!names.contains(m.name))
			missed += (missed.empty() ? "" : ", ") + m.name;
	return missed;
}

}  // namespace

/** applyProfileStyles 定义（三态与出声口径见接口注释；两半本体在上方匿名 namespace）。 */
std::expected<void, Error> applyProfileStyles(GltfModel& model, const AssetProfile& profile) {
	if (profile.materials.empty())
		return {};  // 登记面为空：既无投影可做，也无 0 命中可报（空 sidecar ≠ 缺 sidecar）
	// 🔴 顺序 = 先**存在性**后**投影**：登记错了（0 命中）⟹ 一个 style 都没写，
	// 失败路径不留半成品状态（与 main_assets 里「对账在合并之前」同一条纪律）。
	if (const std::string missed = findUnregisteredNames(profile, model); !missed.empty())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile: materials 登记 0 命中（资产里没有这些材质名）：{}", missed)});
	projectProfileStyles(model, profile);
	return {};
}

/** loadAssetProfile 定义（三态契约见接口注释）：沙箱 dofile + 段调度 + 未知键 lint。 */
std::expected<std::optional<AssetProfile>, Error> loadAssetProfile(
	std::string_view path, AssetProfileKeyTrace* trace) {
	auto* logger = RLLogger::getInstance();
	// 键轨迹**总是**记录（未知键 lint 在装载期就要工作，调用方传 nullptr 也不例外）；
	// 给了出参就带出去，没给落在本地（loadSceneConfig 同口径）。
	AssetProfileKeyTrace fallback;
	if (!trace)
		trace = &fallback;

	{
		std::ifstream probe{std::string(path)};
		if (!probe.is_open()) {
			if (logger)
				logger->warn("Asset profile not found ({}), 无 sidecar（门关态 = 现状行为）",
					std::string(path));
			return std::nullopt;
		}
	}

	auto loaded = loadLuaConfigFile(path);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("asset profile ({}): {}", path, loaded.error())});
	const LuaTable root = *loaded;

	AssetProfile profile;
	collectPresentKeys(root, *trace);
	if (auto r = parseAssetSection(root, profile, *trace); !r)
		return std::unexpected(r.error());
	if (auto r = parseMaterials(root, profile, *trace); !r)
		return std::unexpected(r.error());
	if (auto r = parsePack(root, profile, *trace); !r)
		return std::unexpected(r.error());
	if (auto r = parseSceneSection(root, profile, *trace, path); !r)
		return std::unexpected(r.error());
	lintUnknownAssetKeys(*trace);
	return profile;
}

/** assetProfileKnownKeys 定义（接口注释见上；sceneConfigKnownKeys 同角色）。 */
std::vector<std::string> assetProfileKnownKeys() {
	std::vector<std::string> keys;
	keys.reserve(std::size(kAssetProfileKeys));
	for (const auto& k : kAssetProfileKeys)
		keys.emplace_back(k);
	return keys;
}

}  // namespace RGL
