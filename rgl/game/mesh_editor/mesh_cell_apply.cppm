module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <fmt/format.h>
/**
 * mesh_cell_apply —— 把 CellMap 的摆放（Placement）投影到 ECS primitive 的 Transform（rlgame）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * `mesh_cell_map` 只答"doc 说了什么"（摆放在哪格、占几格、朝向、缩放），`mesh_cell_session`
 * 只答"哪一步可撤、何时发哪一版"，本模块只答"这份摆放落到 ECS 上长什么样"。它需要
 * entt::registry 与内核 `Transform` / `MeshRef` 组件，但**不需要 VkDevice**；本模块是
 * 游戏领域层的只读投影，依赖方向只有 `rlgame → rlbase`，不 import 编辑器层（通道/会话/UI），
 * 内核零反向边。接线与 UI 住 rleditor/app，本模块既不读通道槽、也不碰 configs/渲染/qa。
 *
 * ## 池子识别：Placement.asset 直接指定，不再猜"数量 == 格数"
 * 内核没有"作者 id"字段，也不给实体挂新组件。本模块扫 `view<MeshRef>`，按 `asset` 分组、
 * 组内按 `objectSlot` 升序；`Placement.asset` 指向的那一组就是它的槽池。构建期只校验被摆放
 * 引用的 asset 都有非空池；容量在 apply 前统一查（摆放会变、池子不变）。识别/归因失败时
 * 错误里带**实际 asset→数量分布**，不静默挑一组。
 * 多图元资产（一个 glTF 文件多枚物理图元）由目录的 `primAssets` 成员表聚成**资产组**：
 * 一个实例 = 一个场景 root 子树，池槽 = root，容量按实例数（见 `CellMapRuntime::Pool`）。
 *
 * ## 摆放的几何：玩法占格定位置，两组尺寸定视觉
 * footprint 来自 `footprintOf`（yaw 90/270 交换 w/d）；中心 x/z = origin + (格 + 半足迹)*unit，
 * 中心 y = baseY + level*levelHeight + 视觉高度/2（几何 AABB 中心 = 原点 ⟹ 桩底贴该层表面）。
 * `PlacementAssetInfo` 因此带**两组**尺寸：想要的视觉 (width,depth,height) 与 mesh 原生
 * (geomWidth,geomDepth,geomHeight)；矩阵缩放 = 视觉 ÷ 原生（逐轴），中心抬升量 = 视觉。
 * 原生缺省 1.0 = 中心在原点的单位盒（proc_box 先例）⟹ 除 1.0 逐位不变，旧路零特判；
 * 真资产（sidecar `asset.size`）两组同值 ⟹ 缩放恰等于 `placement.scale`。
 * 真实资产 AABB 由调用方填进 PlacementAssetInfo，本模块不查/不生成 mesh。地形仍是场景里的
 * ground 实体，`CellMap.level` 只决定摆放的 y，不会在这里生成地形 mesh。
 *
 * ## `PlacementAssetCatalog` 是装配期传进来的，不是这里猜的
 * 目录（哪些 asset 有登记的盒子）由 `main:placement_catalog` 扫 UploadedModels 的 sidecar 建好、
 * emplace 进 registry.ctx()，`main:cell_map` 取它替代硬编码原型表。空目录 = ctx 里没这个类型
 * = 编辑器回落原型表（qa/configs/mesh_cell 那条 proc_box 路径的门关半边）。轴序映射
 * （`asset.size` 的 x/y/z → 本模块的 width/height/depth）只有 `placementInfoFromNativeSize`
 * 一份——两处各写一遍的漂移形态是"高与深互换"，画面上看得出来而没有任何东西会喊。
 *
 * ## 真相源与槽位
 * 真正进 render_list 矩阵表的是 primitive 的 `Transform::absolute`（经 toRelativeModel），
 * 所以写 `absolute = m`、`world = mat4(absolute)`、`local = world`；CullSphere 不改（它按
 * modelMatrix 变换球心并按 worldScale 缩放，再写一份就是两份真相）。一次 apply 先把每个池的
 * **全部槽**停到 y=-50 的地下停靠点（保留装配期尺度），再按 placement id 升序依次取槽 0、1…
 * ——换图/删摆放后槽位可重排，画面仍一致。所有失败都在写任何 Transform 之前判定。
 *
 * 判据 = tests/test_mesh_cell_apply.cppm（M1–M22 变异红线）。
 */
export module mesh_cell_apply;

import rlstd;
import mesh_cell_map;      // CellMap / Placement / footprintOf
import scene_context;      // Transform / MeshRef（内核组件，只读组件契约、不写内核代码）

namespace RGL {
/**
 * 一类资产的两组尺寸（米）：`(width,depth,height)` = **想要的视觉尺寸**，
 * `(geomWidth,geomDepth,geomHeight)` = **mesh 自己的原生尺寸**。由调用方从真实资产 AABB 填入，
 * 本模块不查 GPU 资源。
 *
 * ## 为什么需要两组数（单位盒先例的隐含假设）
 * 摆放矩阵要写进 render list 的是「mesh 要缩放多少」。几何是中心在原点的**单位盒**（proc_box
 * 的 ±0.5）时，缩放系数就等于视觉尺寸；几何已经是真 glb（宽 1m / 高 0.8m / 深 8cm 的栅栏）时
 * 再乘一遍视觉尺寸 = 把尺寸**乘两遍**：>1m 的轴被放大、<1m 的轴被压扁（那条栅栏会变成 64cm 高、
 * 6.4mm 厚的薄片）。所以缩放 = 视觉 ÷ 原生，逐轴。
 * 🔴 `geom* = 1.0`（缺省）就是单位盒那条旧路：x/1.0 逐位 = x（本机实测 2×10⁷ 枚随机位型加
 * ±0 / ±inf / 次正规 / 最大正规数全部位形态不变），所以 qa/configs/mesh_cell 的 proc_box 画面
 * **不需要**任何特判就逐位相同。真资产目录里两组同值（`placementInfoFromNativeSize`）
 * ⟹ 缩放 = (W×scale)/W ≈ scale（一般不是逐位，所以闭式用例走 `Approx`）。
 */
export struct PlacementAssetInfo {
	/**
	 * 逻辑资产 id = `Placement.asset` 的匹配键，也是目录/面板/池的排序键。
	 * 装配期按模型在场景里的**首现序**登记（`UploadedAssets::models` 下标，地形也占号）：
	 * cell_map 的 asset id 从村庄第一天起就是这个口径。
	 * 🔴 它**不必等于** MeshRef.asset：多图元模型一个文件占多枚物理 id，`primAssets` 才是
	 * 成员表；`primAssets` 为空时才是老形态（本 id 就是物理 MeshRef id，回落原型表）。
	 */
	uint32_t asset = 0;
	/**
	 * 展示短名（面板下拉/状态行用；空 = 调用方按 asset id 显示）。
	 * 由装配期从模型文件路径派生（main:placement_catalog），本模块不读文件名、也不解析它。
	 * `= {}`（而非裸声明）是为了不让既有的指定初始化器触发
	 * -Wmissing-field-initializers（-Werror 下会红）。
	 */
	std::string name = {};
	/**
	 * 资产组标志（sidecar `asset.groupId`；空 = 单图元回落/老调用方）。
	 * 语义 = 「这些图元在玩法上是同一个可摆放对象」的**显式**依据（用户拍板：分组必须显式，
	 * 不许按文件序/图元序猜）。本模块只用它做展示与目录唯一性断言；成员关系看下面的
	 * `primAssets`（装配层按模型真实图元序填，不靠顺序猜）。
	 */
	std::string groupId = {};
	/**
	 * 该资产组的**全部图元物理 asset id**（= UploadedModel::assetIds，图元序）。
	 * 空 = 老形态：`asset` 本身就是 MeshRef.asset（回落原型表与旧测试夹具走这条）。
	 * 非空 = 本条目代表一个模型，成员逐一列在这里。
	 * 🔴 为什么需要它：多图元模型一个文件占多枚 AssetTable id，而 cell_map 的
	 * `Placement.asset` 一直是「模型首现序」一枚模型一枚 id（地形也占号）——两者在多图元
	 * 场景里不再相等。只按第一枚物理 id 认池，摆放会落到别的模型上（村庄预览实测过）。
	 */
	std::vector<uint32_t> primAssets = {};
	double width = 1.0;              ///< 想要的视觉 x 方向尺寸（米，= 摆放盒的宽）
	double depth = 1.0;              ///< 想要的视觉 z 方向尺寸（米，= 摆放盒的深）
	double height = 1.0;             ///< 想要的视觉 y 方向尺寸（米；中心抬升量取它的一半）
	double geomWidth = 1.0;          ///< mesh 原生 x 尺寸（米）；1.0 = 单位盒（proc_box 先例）
	double geomDepth = 1.0;          ///< mesh 原生 z 尺寸（米）；1.0 = 单位盒
	double geomHeight = 1.0;         ///< mesh 原生 y 尺寸（米）；1.0 = 单位盒

	/** 逐字段相等（返回给调用方对账用；浮点按值比，不设容差）。 */
	bool operator==(const PlacementAssetInfo&) const = default;
};

/**
 * 由资产**原生 AABB 尺寸**构造一条可摆放资产：视觉尺寸 = 原生尺寸（scale 因此就是世界尺度
 * 的等比倍数），轴序映射只在这里一份。
 * 🔴 轴序是本函数存在的主要理由：sidecar 的 `asset.size` 是 `[宽x, 高y, 深z]`，而
 * `PlacementAssetInfo` 的字段序是 `width/depth/height`（x/z/y）。两处各写一遍必漂，漂成的样子
 * 是"高与深互换"——画面里房子躺倒或悬空半米，而没有任何东西会喊。判据见
 * tests/test_mesh_cell_apply.cppm 的「placementInfoFromNativeSize 钉轴序」那条（逐字段断言，
 * 三轴取值互不相等，互换任何两轴都红）。
 * @param asset       逻辑资产 id（目录条目的匹配键；单图元老形态下 = 该 primitive 的 MeshRef.asset）
 * @param sizeMeters  原生尺寸 [x, y, z]（米；= `AssetProfile::Asset::size` 原值）
 * @return 三枚都有限且 > 0 = 条目；否则 nullopt（调用方点名文件拒装配，不进目录）
 */
export std::optional<PlacementAssetInfo> placementInfoFromNativeSize(uint32_t asset,
	const std::array<double, 3>& sizeMeters) {
	for (const double v : sizeMeters)
		if (!std::isfinite(v) || v <= 0.0)
			return std::nullopt;
	// 指定初始化按声明序写（width→depth→height），轴序映射本身 = x→宽、y→高、z→深
	return PlacementAssetInfo{
		.asset = asset,
		.width = sizeMeters[0], .depth = sizeMeters[2], .height = sizeMeters[1],
		.geomWidth = sizeMeters[0], .geomDepth = sizeMeters[2], .geomHeight = sizeMeters[1],
	};
}

/**
 * 一个已上传模型进摆放目录前的形态输入（装配层 `main:assets` 填；本模块不读文件、
 * 不查 GPU、不认识 AssetProfile）。
 */
export struct PlacementModelShape {
	uint32_t asset = 0;                   ///< 逻辑摆放 id（= 模型在场景里的首现序）
	std::vector<uint32_t> primAssets = {}; ///< 全部图元物理 asset id（= UploadedModel::assetIds）
	std::array<double, 3> nativeSize{};    ///< sidecar `asset.size`（米，x/y/z）
	std::string name = {};                ///< 展示短名（面板/日志）
	std::optional<std::string> groupId = {}; ///< sidecar 显式组标志（多图元必填）
	std::string fallbackGroupId = {};      ///< 未登记时的文件名基名（仅内部/展示，向后兼容）
};

/**
 * 一个已上传模型 → 一条摆放盒目录条目，或一条**点名到文件**的拒启动理由。
 *
 * 三条判据（顺序即失败优先级）：
 *  ① 至少要有一个图元 asset id（空模型已在装配层更早处被 diagnoseUploadableModel 拦下，
 *    这里是防"有人绕过它手填 shape"的兜底）；
 *  ② 🔴 **多图元必须有 groupId**：一个 glTF 文件里的图元属于同一个可摆放对象，但这件事
 *    只有 DCC 导出时登记的组标志能说清。没登记就进目录 ⟹ 池按单个图元裂开、摆放只落一个
 *    部件、其余停在装配期位姿——这种静默错位比拒启动难查一个量级，所以炸在登记处。
 *     不许按文件顺序/图元顺序猜分组（用户拍板）；修法只有补 groupId 或拆模型两条。
 *  ③ `asset.size` 三枚必须有限且 > 0（值域判据本体在 placementInfoFromNativeSize，
 *    这里只负责把文件点名加进消息）。
 *
 * @param shape 形态输入（成员、尺寸、名字、组标志）
 * @param file  模型路径（只进错误消息）
 * @return 目录条目；失败 = 可读的拒启动理由（调用方 main:assets 抛 runtime_error）
 */
export std::expected<PlacementAssetInfo, std::string> placementEntryForModel(
	const PlacementModelShape& shape, std::string_view file);

/**
 * 目录级 groupId 唯一性断言（装配期调用一次）。同组标志分给两个模型 = 摆放分不清该动
 * 哪一个，且高亮/面板/日志都会把两者混成一条 ⟹ 启动错误，消息点名两者（asset + 展示名）。
 * 空 groupId 不参与（老调用方/回落原型表没登记组）。
 * @param entries 已建好的目录条目
 * @return 重复 = 错误串；否则 ok
 */
export std::expected<void, std::string> validateGroupIds(
	std::span<const PlacementAssetInfo> entries);

/**
 * 装配期从资产 sidecar 建出来的**可摆放资产目录**（rlgame 的类型，两侧经 registry.ctx() 传递：
 * `main:assets` 建并 emplace、`main:cell_map` 取用）。
 * 语义 = 「本场景里哪些资产有登记的盒子」；`entries` 按 asset 升序 = 池绑定与日志的稳定序。
 * 🔴 空目录 = **不建**（ctx 里根本没有这个类型）⟹ 编辑器回落硬编码原型表；这条是
 * qa/configs/mesh_cell 那条 proc_box 路径逐位不变的门关半边（另一半边 = geom=1 除 1 逐位不变）。
 */
export struct PlacementAssetCatalog {
	std::vector<PlacementAssetInfo> entries;  ///< 按 asset 升序
};

/**
 * 一条 placement → 池槽的绑定（选中/高亮要的是实体 + 槽号，不是数组下标）。
 * 资产组槽是实例 root（没有 MeshRef）：`entity` = root（高亮按子树展开，组内图元全亮），
 * `objectSlot` = 首成员槽号（只作读数/点选窗口，不承担高亮正确性）。
 */
export struct PlacementBinding {
	uint32_t id = 0;                 ///< placement id
	entt::entity entity = entt::null; ///< 承载该摆放的池槽实体（单图元 = primitive；组 = root）
	uint32_t objectSlot = 0;         ///< 单图元 = 自己的 MeshRef；组 = 首成员槽号
};

/** 一次构建的资产池快照：组装期只读 registry，apply 期只读本对象。 */
export struct CellMapRuntime {
	/**
	 * 组实例的一员（只有多图元资产组才有）：图元实体 + 它相对实例 root 的装配期矩阵。
	 * `relativeToRoot` = root.absolute⁻¹ × member.absolute（构建期从 registry 读一次），
	 * apply/park 时写成 `摆放矩阵 × relativeToRoot`——这样一条摆放只写一份组矩阵，
	 * 每个图元保住自己的部件偏移（各写一遍全矩阵会把所有部件叠到同一点）。
	 */
	struct GroupMember {
		entt::entity entity = entt::null; ///< 图元实体（带 Transform + MeshRef）
		glm::dmat4 relativeToRoot{1.0};   ///< 相对实例 root 的装配期矩阵（模型空间）
		uint32_t objectSlot = 0;          ///< MeshRef.objectSlot（绑定/高亮的读数）
	};
	/**
	 * 一个资产的槽池。单图元与资产组共用同一形态，差别只在 members：
	 *  - 单图元（老形态）：slots = primitive 实体，members[i] 为空，apply 直接写那个 primitive；
	 *  - 资产组（多图元）：slots = **实例 root**（一条摆放占一个实例），members[i] = 该实例
	 *    全部图元（按 objectSlot 升序）。root 自身没有 MeshRef，绑定时 objectSlot 取首成员。
	 */
	struct Pool {
		uint32_t asset = 0;              ///< 逻辑资产 id（= Placement.asset）
		std::vector<entt::entity> slots; ///< 该池全部槽（按槽号序）
		std::vector<glm::dvec3> baseScales; ///< 装配期尺度（闲置槽停靠用；组 = root 的）
		/**
		 * 装配期原始世界矩阵（与 slots 平行；编辑器「场景实体 → Placement」转换与撤销回原
		 * 位姿的唯一真相）。旧手工夹具可留空 = 不做恢复/转换（保持旧行为）。
		 */
		std::vector<glm::dmat4> baseTransforms;
		std::vector<std::vector<GroupMember>> members; ///< 与 slots 平行；单图元槽 = 空
	};

	std::vector<Pool> pools;      ///< 被摆放引用的池，按 asset 升序
	std::string distribution;     ///< 实际 asset→数量（识别失败时点名，不猜）
};

/**
 * 把世界矩阵写进 primitive 的三份 Transform：`absolute` 是真相源，`world`/`local` 是派生。
 *
 * 🔴 这是"写一个 primitive 的世界矩阵"的**唯一**拼写处（导出而非文件内静态）：摆放投影
 * （本模块 apply 路径）与试玩层（`main:play` 每帧挪主角）必须写同一份三份量，否则其中一条
 * 只更新 `absolute` 就会让渲染读到旧 `world`（`render_list` 读的是 world，绝对层归原点用）。
 * @param rg         场景 registry（取该实体的 Transform 组件；缺组件 = UB，调用方先验）
 * @param primitive  目标实体（单图元槽 = primitive 本身；资产组槽 = 实例 root）
 * @param m          本帧世界矩阵（绝对层 double）
 */
export void writeTransform(entt::registry& rg, entt::entity primitive, const glm::dmat4& m) {
	auto& tf = rg.get<Transform>(primitive);
	tf.absolute = m;             // 真相源（绝对层 double）
	tf.world = glm::mat4(m);     // 派生：world = mat4(absolute)
	tf.local = tf.world;         // 本 spike 无层级求值，primitive 的 local 无消费者
}
/**
 * 从 registry 建一次 CellMap→池子的绑定。按逻辑 `asset` 分组，`Placement.asset` 指向哪组就用哪组。
 *
 * `assets` 是"本编辑器可能摆放的资产"声明：**即使当前地图一条摆放都没有，也要为它们建池**
 * （否则空图启动后放第一栋建筑会因为"runtime 里没有池"被拒）；地图实际引用的 asset 也一并
 * 收录，让"缺 info"与"缺池"保持两条可区分的错误。任何被收录的 asset 找不到非空池 = Error，
 * 消息带实际分布。
 *
 * 两种池形态由目录条目的成员数决定（`primAssets`）：一枚 = 老的单图元池（槽 = primitive 实体，
 * 组内按 objectSlot 升序）；多枚 = **资产组实例池**（槽 = 实例 root，一条摆放占一个实例，
 * 容量按实例数）。成员关系来自目录的显式成员表 + Relationship 结构，不靠图元顺序猜。
 */
export std::expected<CellMapRuntime, std::string> buildCellMapRuntime(
	entt::registry& rg, const CellMap& map,
	std::span<const PlacementAssetInfo> assets);

/**
 * 游戏领域层的应用结果（不含编辑器通道的发布序号）。
 * `failedItemId` = 失败点名的对象/槽位/资产诊断串（如 `id=1` / `asset=5[0]`），不是 doc id；
 * 成功时为空。编辑器侧适配器把它包成 `ApplyReport` 并补上发布序号——游戏领域层不 import
 * 编辑器通道类型。
 */
export struct CellMapApplyResult {
	bool ok = true;              ///< 是否应用成功
	std::string failedItemId;    ///< 失败时的对象/槽位/资产诊断串（成功时为空）
	std::string reason;          ///< 失败事由（成功时为空）
};

/**
 * 应用一张 CellMap：每个池的全部槽先停到 y=-50（保留装配期尺度），再按 placement id 升序
 * 把摆放写进槽 0、1…。失败在写任何 Transform 之前判定（见 validateApplyInputs），不留半应用
 * 画面。`bindings` 非空时按 id 升序回填 {id, entity, objectSlot}。
 */
export CellMapApplyResult applyCellMap(entt::registry& rg, const CellMap& map,
	const CellMapRuntime& runtime, std::span<const PlacementAssetInfo> assets,
	std::vector<PlacementBinding>* bindings);

/**
 * 不写 registry 的纯查询版：返回与 apply 相同的 id→entity→objectSlot 映射，给拾取/选中用。
 * 只校验容量与池的健全性（不查 asset info），任一摆放缺池/超容量/槽失效都返回 Error。
 */
export std::expected<std::vector<PlacementBinding>, std::string> bindCellMapPlacements(
	const entt::registry& rg, const CellMap& map, const CellMapRuntime& runtime);

}  // namespace RGL
