module;
#include <glm/glm.hpp>
#include <fmt/format.h>
#include <filesystem>  // sidecarPathFor 的扩展名替换（GMF 例外清单成员，同 main_assets）
export module asset_profile;

import kdxstd;
import vkerror;
import kdxlogger;
import lua_config;
import gltf_loader;  // GltfModel / GltfPrimitive（合并点与对账实得分的输入形态，见模块头）
export import render_mode;  // RenderMode：`AssetProfile::Material` 的公开数值通道
export import material_lobes;  // WetFilmParams：`AssetProfile::Material` 的公开成员类型
                               // （sidecar `materials[].render_mode` / `wet_film` 的内存形态）⟹
                               // 消费者 import asset_profile 即见，同 asset_profile_scene 的理由
export import asset_profile_scene;  // sidecar `scene` 段的 plain 类型 + 严格解析（拆的判据 → 该文件头）。
                                    // 🔴 **export** import：`AssetProfile::scene` 的公开成员就是这个
                                    // 类型，消费者（main:assets / scene_sidecar_defaults / tests）一句
                                    // import asset_profile 就该拿到它（先例 = 本仓 export import env_sh）

/**
 * asset_profile —— 每模型资产 sidecar（`models/<name>.kdx.lua`，债-161）的装载器 + 判据本体。
 *
 * ## 为什么在 kdxbase
 * 判据 = 零 VkDevice：Lua 解析一张表、精确名查表、计数对账、一次乘法，全部毫秒级可测
 * （AGENTS「可测逻辑必须住进库」+ 分流判据「需不需要一个 VkDevice」）。lua_config 留在 kdxbase 的
 * 先例见 lua_read.cppm。
 *
 * ## 本模块有两条单元（2026-12-06 拆）
 * 这里（接口）= `AssetProfile` 类型 + 七枚**零 Lua** 的纯判据函数（含 P1 的
 * `applyProfileNormalConvention`）+ 装载入口的声明；
 * `asset_profile_impl.cppm`（`module asset_profile:impl;`）= 键表 / 键轨迹 / 未知键 lint /
 * 四个段解析器 / `loadAssetProfile` 与 `applyProfileStyles` 的定义。缝与拆的时机 → 那个文件的头注释。
 * 消费者不必知道这条缝：一句 `import asset_profile;` 两侧都用得到。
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
 * （同 kdxbase 层，无逆向边）。运行期（C1 烘焙 / 每帧）不再需要 profile 对象：风格在装载期
 * 并进 `GltfPrimitive::style`，单位修正在装载期并进 rootTransform（查序本体 → scene_config）。
 *
 * ## A6 落点（一对一裁决 + useProfile 门）
 * sidecar 与资产**严格一对一**：一个 glb 一份 `<name>.kdx.lua`，禁止 profile 反向认领资产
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
 * 开放 map 不存在（materials 是数组不是 map）。已知盲区（照旧）：`asset.aabb` 的二级子键
 * （min/max）不被采集——键表里没有 `asset.aabb.min`，采集器就不往那儿钻；写错它由
 * 严格解析报错兜住（aabb 是推导网格的元数据，**说谎**比缺失更坏，故缺分量/类型错 = 启动错误）。
 *
 * ## `scene` 段是另一条缝（为什么解析不住本文件）
 * `asset` / `materials` / `pack` 三段答「这份资产自己是什么」，产物在**装载期**就并进 loader
 * 图元与 rootTransform；`scene` 段答「这份资产在场时场景默认长什么样」，产物要到**装配期**
 * 合并进 `SceneConfig` 才被消费（时序 → docs/场景配置下沉_plan.md）。输入输出类型与生效阶段
 * 都不同 ⟹ 类型与解析住 `asset_profile_scene`，本模块只负责：在场与否（optional）、键轨迹、
 * 以及把它挂进 `AssetProfile::scene`。**合并**再下一层，住 `scene_sidecar_defaults`——那里才
 * 允许 import `scene_config`（本模块 import 它 = `scene_config:impl → asset_profile →` 环）。
 */

namespace Knodax {

/**
 * 法线贴图约定（sidecar `asset.normal_convention`，缺省 OpenGl = 标准 glTF `+Y`）。
 * `DirectX` = 旧资产的历史 flip-G 兼容标记：**显式登记**才走，不按资产名/材质名/目录猜
 *（用户拍板，docs/资产元数据_plan.md）。
 * 本枚举是中性数据；真正消费它的 flip-G 开关在 shader 端（P2 的 per-object 扩展表），
 * P1 只负责把它写进 GltfPrimitive/MaterialAsset。
 */
export enum class NormalConvention : uint8_t {
	OpenGl,   ///< 标准 glTF/OpenGL `+Y`（缺省）
	DirectX,  ///< 旧 DirectX `-Y` 兼容（sidecar 显式 `"dx"`）
};

/**
 * 一份资产 profile（sidecar 的内存形态）。缺省值 = 现状语义：
 * 无 sidecar（loadAssetProfile 返回 nullopt）或某键缺失 = 引擎行为逐位不变。
 */
export struct AssetProfile {
	/** `asset` 段：资产文件自身的事实（单位修正 + 对账键 + 精确 AABB）。 */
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
		/**
		 * 资产空间精确 AABB（sidecar `asset.aabb = { min = {x,y,z}, max = {x,y,z} }`；
		 * 含 nodeWorld、不含 entity 变换，单位 = 引擎米）。装载后与 `GltfModel::aabb` 对账
		 * （容差 `kAssetAabbToleranceMeters`）；渲染器据此按实体摆位自动推导 RTGI 网格 AABB。
		 * 缺省 nullopt = 未登记（该资产不参与推导；不按模型名猜）。
		 */
		std::optional<Aabb3> aabb;
		/**
		 * 资产**原生 AABB 尺寸**（米）：`[0]=宽 x`、`[1]=高 y`、`[2]=深 z`，引擎坐标系。
		 * 与 `bounds` 的区别不是"另一种写法"：bounds 是**文档性**球（没人消费），size 是
		 * **消费性**盒子——CellMap 编辑器在装配期拿它建摆放盒（`PlacementAssetInfo`），
		 * 错一位就画到画面上。因此在场即严格：恰好 3 个有限且 > 0 的 number，
		 * 缺/多分量、类型错、0/负/非有限 = 启动错误点名（判据在 `asset_profile:impl` 的
		 * parseAssetSize；口径同 parseBounds「登记错了炸在登记处」）。
		 * 🔴 语义前提 = 导出约定「AABB **中心在原点**、节点变换单位阵、米制」：摆放盒的中心因此
		 * 可以直接按「底贴层表面」抬升，不需要额外的中心偏移量（约定破了 → 下一刀加 center 键，
		 * 不是在这里悄悄猜一个）。缺省 nullopt = 未登记 = 该资产不进摆放盒目录（门关）。
		 */
		std::optional<std::array<double, 3>> size;
		/**
		 * 资产组标志（sidecar `asset.groupId`，字符串）：同一个 glTF 文件里的全部图元属于
		 * **一个可摆放资产组**（一栋多部件村庄房子 = 一条摆放，不是一个图元一条）。
		 *
		 * ## 为什么必须显式登记（用户拍板的分组原则）
		 * 面归哪个材质归 DCC 管（glTF 的材质划分原样尊重），但"哪些图元在玩法上是同一个
		 * 可摆放对象"不是 DCC 能从几何里推出来的事实：按文件顺序/图元顺序猜分组，改名或
		 * 重排图元就会把两栋房子的一半拼成一栋。⛔ 因此多图元资产**只有登记了本键**才允许
		 * 进 CellMap 摆放目录；没登记 = 目录层拒启动并点名文件（判据在
		 * `mesh_cell_apply::placementEntryForModel`，调用点 `main:assets`）。
		 * 单图元资产可省略：目录层回落到文件名基名（`village_fantasy_gatehouse`），
		 * 仅内部/展示用，不改变单图元的既有行为。
		 *
		 * 唯一性 = 目录级断言（同目录两个模型登记同一个 groupId = 启动错误点名两者，
		 * `mesh_cell_apply::validateGroupIds`）。空串 = 启动错误（组标志没有"空组"语义）。
		 */
		std::optional<std::string> groupId;
		/**
		 * 法线贴图约定（sidecar `asset.normal_convention`：`"gl"`（缺省）| `"dx"`）。
		 * `DirectX` = 旧资产的显式兼容标记（flip-G），由 `applyProfileNormalConvention`
		 * 投影进每个图元；缺键 = 标准 glTF `+Y`。值不是这两串（或不是字符串）= 启动错误，
		 * 消息点名键与实得值。
		 */
		NormalConvention normalConvention = NormalConvention::OpenGl;
	};
	/** `materials` 段单条目：glTF 材质**精确名** → 数值渲染模式 + 显示标签 + 可选外观覆写（重名在装载期已拒）。 */
	struct Material {
		std::string name;
		/** 显示标签（只给人和 GUI 看；不参与任何分类/管线路由）。 */
		std::string style;
		/**
		 * 可选外观覆写（sidecar `materials` 条目逐材质给；nullopt = 不覆写 = 用 glTF 原值）。
		 * 这是**外观**覆写，不是透射/折射：alpha 直接写 `GltfPrimitive::baseColor.a`（乘在贴图
		 * alpha 上，决定 BLEND 混合强度），roughness/metallic 写同名 prim 字段（决定高光）。
		 * 取值域 [0,1]，装载期校验（越界/非数 = 启动错误，见 parseMaterialEntry）。
		 * 用途：Wine 包 7 个 BLEND 材质 baseColorFactor.a 全为 1 且无 baseColor 贴图，透明段按
		 * alpha=1 混合看起来不透明；baseline 包没有 KHR_materials_transmission（引擎已支持读该扩展，
		 * 但本资产无该字段），故用本覆写修正。
		 */
		std::optional<float> alpha = std::nullopt;
		std::optional<float> roughness = std::nullopt;
		std::optional<float> metallic = std::nullopt;
		/**
		 * 可选物理参数覆写（sidecar `materials` 条目逐材质给；nullopt = 不覆写 = 用 glTF 原值）：
		 * `transmission` 写 `GltfPrimitive::materialExtensions.transmission`
		 * （KHR_materials_transmission.transmissionFactor，取值 [0,1]）；`ior` 写
		 * `materialExtensions.ior`（KHR_materials_ior.ior，有限且 >= 1）。
		 * 投影早于 `resolveRenderMode`：未显式声明 render_mode 时 transmission > 0 自动派生
		 * TransmissivePbr，并由 `sceneNeedsTransmission` 自动激活 `material.transmission` 特性——
		 * 走哪条渲染路径只吃物理参数，不按材质名/style 字符串猜。
		 */
		std::optional<float> transmission = std::nullopt;
		std::optional<float> ior = std::nullopt;
		/**
		 * 显式数值渲染模式（sidecar `materials[].render_mode`；nullopt = 未声明）。
		 * 值是 `RenderMode` 的数值枚举（严格值域校验，未知/非法 = 启动错误点名路径与值）；
		 * 与资产事实位（unlit / transmission）一起在装载边界解析一次，绝不再按材质名/style/
		 * surface_model 字符串猜。显式声明覆盖物理事实回落（Vegetation/Light/WaterBody/proc_*）。
		 */
		std::optional<RenderMode> renderMode = std::nullopt;
		/**
		 * 可选水膜 overlay（sidecar `materials[].wet_film`；nullopt = 未声明）。
		 * 声明即严格：五个字段（amount/thickness/absorption/ior/roughness）**全必填**，
		 * 无隐式默认（任何缺省字段都会变成静默 no-op：roughness 缺省 0 会被 clamp 成 0.04、
		 * ior 缺省 0 会被 max 成 1、thickness 缺省 0 = 不吸收）。`amount = 0` 是**显式**关闭
		 * （作者写了整张表），不是省略字段。值域与错误口径 → `asset_profile:material`。
		 */
		std::optional<WetFilmParams> wetFilm = std::nullopt;
		/**
		 * 可选自发光强度倍率（sidecar `materials[].emissive_strength`；nullopt = 不覆写 =
		 * 用 glTF 原值，已含 KHR_materials_emissive_strength）。装载期校验为有限且 >= 0：
		 * 0 = 显式关闭该材质发光，> 1 = 放大；负/NaN/Inf/非数 = 启动错误（见 :material）。
		 * 投影时乘进 `GltfPrimitive::emissive` ⟹ 自发光烘焙与灯具导出的 flux 同比缩放。
		 */
		std::optional<float> emissiveStrength = std::nullopt;
	};
	/** `pack` 段：Phase 2 起由 meshlet_pack 消费，**Phase 1 只存不读**（A4）。 */
	struct Pack {
		/** must_L0 包围对角线门槛（**源 glb 单位**，0 = 关；口径 = cmake/KdxMeshlets.cmake）。 */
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
 * @param path  sidecar 文件路径（约定 = models/<name>.kdx.lua，与 glb 同名一对一）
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
 * `asset.aabb` 对账容差（米）：sidecar 值来自 loader 同一份世界顶点 min/max，浮点收窄/日志
 * 小数打印的误差远小于此；真实错位（抄错资产/单位/轴）是米级。shared constant = 唯一来源。
 */
export constexpr double kAssetAabbReconcileToleranceMeters = 1e-3;

/**
 * 资产 AABB 对账（纯函数）：sidecar 登记了 `asset.aabb` 时，与 loader 实算的
 * `GltfModel::aabb` 逐分量比较；任一轴差 > `kAssetAabbReconcileToleranceMeters` = 启动错误，
 * 消息同时点名期望值与实得值。键缺省 = 跳过（该资产不参与自动推导）。
 * @param profile 已装载 sidecar
 * @param actual  loader 实算 AABB（空模型 = nullopt）
 * @return 不符 = ConfigLoadFailed；缺省或匹配 = ok
 */
export std::expected<void, Error> reconcileAssetAabb(const AssetProfile& profile,
	const std::optional<Aabb3>& actual) {
	if (!profile.asset.aabb)
		return {};
	if (!actual)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			"asset profile: asset.aabb 对账失败 —— 登记了 AABB 但模型没有顶点（实得空）"});
	const Aabb3& want = *profile.asset.aabb;
	const Aabb3& got = *actual;
	const double dMinX = std::abs(want.min.x - got.min.x);
	const double dMinY = std::abs(want.min.y - got.min.y);
	const double dMinZ = std::abs(want.min.z - got.min.z);
	const double dMaxX = std::abs(want.max.x - got.max.x);
	const double dMaxY = std::abs(want.max.y - got.max.y);
	const double dMaxZ = std::abs(want.max.z - got.max.z);
	const double worst = std::max({dMinX, dMinY, dMinZ, dMaxX, dMaxY, dMaxZ});
	if (worst <= kAssetAabbReconcileToleranceMeters)
		return {};
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("asset profile: asset.aabb 对账失败 —— 登记 min=({:.4f}, {:.4f}, {:.4f}) "
			"max=({:.4f}, {:.4f}, {:.4f}) 实得 min=({:.4f}, {:.4f}, {:.4f}) "
			"max=({:.4f}, {:.4f}, {:.4f})（最大差 {:.5f} m > 容差 {:.5f} m）",
			want.min.x, want.min.y, want.min.z, want.max.x, want.max.y, want.max.z,
			got.min.x, got.min.y, got.min.z, got.max.x, got.max.y, got.max.z, worst,
			kAssetAabbReconcileToleranceMeters)});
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
 * sidecar 路径约定 = 与模型**同名兄弟文件**（换扩展名为 `.kdx.lua`；A6「严格一对一」的载体。
 * 键 = 文件名，不做任何模糊匹配——模糊匹配就是本计划要杀的 pattern 连连看）。
 * `models/bistro_exterior.glb` → `models/bistro_exterior.kdx.lua`；路径段带点
 * （`models/archive.old/a.glb`）只动**文件名**的扩展名；无扩展名 = 追加。
 * @param modelFile 模型路径（CWD 相对，SceneEntityDesc::file 原值）
 * @return sidecar 路径（**不保证存在**——存在性是 loadAssetProfile 三态出口之一）
 */
export std::string sidecarPathFor(std::string_view modelFile) {
	std::filesystem::path p{std::string(modelFile)};
	p.replace_extension(".kdx.lua");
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
 * `GltfPrimitive::renderMode`（显式数值覆盖，唯一渲染模式来源）、显示标签 `GltfPrimitive::style`
 * 与可选外观覆写（写入者只有本函数——字段住在 loader，判据住在这里）。外观覆写写进
 * `prim.baseColor.a` / `prim.roughness` / `prim.metallic`（外观覆写对 unlit 也写，
 * 口径见 projectProfileStyles 注释）。未命中的图元保持 loader 已解析的 renderMode 默认值。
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

/**
 * 法线约定投影（sidecar `asset.normal_convention` → 每个 `GltfPrimitive::normalConventionDx`）。
 *
 * 与 applyProfileStyles 分开是判据不是控复杂度：后者在 `materials` 为空时**早退**（空登记面
 * 无投影可做），而本约定是 `asset` 段的字段，没有 materials 条目也必须生效。两者也都
 * 不写同一个字段，合并只会让"空 materials 早退"这条正确行为变成 bug。
 *
 * 幂等、无失败路径（枚举已在装载期校验过）；默认 profile（OpenGl）= 逐图元写 false =
 * 与 loader 缺省逐位相同。
 * @param model   loader 产物（就地写 primitives[].normalConventionDx）
 * @param profile 已装载的 sidecar
 */
export void applyProfileNormalConvention(GltfModel& model, const AssetProfile& profile) {
	const bool dx = profile.asset.normalConvention == NormalConvention::DirectX;
	for (auto& prim : model.primitives)
		prim.normalConventionDx = dx;
}

}  // namespace Knodax
