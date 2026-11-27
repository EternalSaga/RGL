module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <fmt/format.h>
/**
 * mesh_doc_apply —— 把一份 MeshDoc 投影到场景 registry 的 primitive transform（rlgame）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * `mesh_doc` 只答"doc 说了什么"（LuaTable → 值），`editor_channel` 只答"谁持有哪些槽"
 *（所有权/合并语义），本模块只答"这份 doc 落到 ECS 上长什么样"。它需要 entt::registry 和
 * `Transform` / `MeshRef`（内核 rlscene 的组件），但**不需要 VkDevice**；编辑器专属逻辑住
 * rlgame，依赖方向只有 `rlgame → rlscene/rlbase`，内核零反向边。
 *
 * ## 16 格怎么认：不碰内核
 * 内核没有"作者 id"字段，也不给实体挂新组件。本模块扫 `view<MeshRef>`，按 `asset` 分组，
 * 取数量恰好 == width*height 的那一组（本场景 = 1 个 ground + 16 个同 asset 的 proc_box），
 * 组内按 `objectSlot`（单调注册序）升序，索引即 doc 的 `row*width+col`。绑定由 game 侧持有
 * (`MeshDocRuntime`)，每帧 apply 直接用；识别失败时错误里带**实际 asset 分布**，不猜一组。
 *
 * ## 道具池：启动期固定、apply 只改位置
 * 道具不是 doc 创建出来的实体：`scene.lua` 预注册一组 proc_sphere，装配期按 `doc.propAsset`
 * 找到那一组（`view<MeshRef>` 按 asset 分组 + objectSlot 升序），并**记下每槽的 Transform
 * 尺度**；每次 apply 把全部槽停到地下，再按 `doc.props` 升序把前 K 个槽摆到格子上。
 * 只写平移、保留装配期尺度（场景给的外观）；超出池子容量 = apply 失败，且在写任何
 * Transform **之前**判定，不留半应用的画面。
 *
 * ## 为什么改 primitive 的 Transform.absolute
 * 现行 ECS 无层级求值：根的 Transform 不会传给子节点。真正进 render_list 矩阵表的是
 * primitive 的 `Transform::absolute`（经 toRelativeModel），所以 doc 的格子变换必须落到
 * primitive；`world = mat4(absolute)` 由生产点同步派生，`local` 同步写避免静默分叉。
 * CullSphere 不改：它是 node-local 球，render_list 用 modelMatrix 变换球心并乘
 * `worldScaleOf(modelMatrix)`，缩放自动跟随；再改一份就是两份真相源。
 */
export module mesh_doc_apply;

import rlstd;
import mesh_doc;
import editor_channel;  // ApplyReport（引擎 → 编辑器的应用事实槽）
import scene_context;    // Transform / MeshRef（内核组件，只读组件契约、不写内核代码）

namespace RGL {

/**
 * 一次 doc→ECS 绑定：`cells[id]` = doc 格子 id 对应的 primitive 实体（按 objectSlot 升序）。
 * `asset` / `distribution` 只用于日志归因：识别失败时点在错误里，不静默换一组。
 */
export struct MeshDocRuntime {
	std::vector<entt::entity> cells;
	uint32_t asset = 0;
	std::string distribution;
	std::optional<uint32_t> propAsset;       ///< 道具池 asset（doc 未提供 = 空）
	std::vector<entt::entity> propSlots;     ///< 道具槽（按 objectSlot 升序，顺序 = props 升序）
	std::vector<glm::dvec3> propScales;      ///< 每槽装配期尺度；apply 只改位置，保留外观
};

namespace {

/** asset → 实体数的可读分布（识别失败时点名实际值，不猜）。
 *  最多列 8 组：出厂场景有上千个各不相同的 asset，全列会把一条错误刷成几 KB。 */
std::string formatAssetDistribution(
	const std::map<uint32_t, std::vector<entt::entity>>& byAsset) {
	constexpr size_t kMaxListed = 8;
	std::string out;
	size_t listed = 0;
	for (const auto& [asset, ents] : byAsset) {
		if (listed == kMaxListed) {
			out += fmt::format("…（共 {} 组）", byAsset.size());
			break;
		}
		if (!out.empty())
			out += ", ";
		out += fmt::format("asset={}:{}", asset, ents.size());
		++listed;
	}
	return out.empty() ? "<无 MeshRef 实体>" : out;
}

/**
 * doc 格子 (row,col) 的世界变换：origin + (index+0.5)*spacing 定位，**足迹固定 1×1**、
 * 只在 y 上放大到 height（单位盒 ±0.5 ⟹ 底在 y=0）。
 *
 * 🔴 为什么是 (1,h,1) 而不是 uniform h：格子是网格单元，横向尺寸必须由 spacing 决定。
 * 曾按 uniform scale 写，h=4 的格子就变成 4×4 的方块，相邻格彼此吞并——画面看着像"一坨台阶"，
 * 且"高度"实际在改足迹，语义就错了。非均匀缩放的代价：world 法线按 mat3 直乘（内核已知近似
 * ②，scene_config.cppm 头注释），对轴对齐盒子方向不变、归一化后无差；斜面资产才会偏。
 */
glm::dmat4 cellTransform(const MeshDoc& doc, uint64_t id, uint32_t height) {
	const double row = static_cast<double>(id / doc.width);
	const double col = static_cast<double>(id % doc.width);
	const double x = doc.originX + (col + 0.5) * doc.spacing;
	const double z = doc.originZ + (row + 0.5) * doc.spacing;
	if (height == 0)
		// 空格沿用既有隐藏先例（physics_scene_impl 的 y=-50）：挪到地下，**不** scale 0。
		return glm::translate(glm::dmat4{1.0}, glm::dvec3{x, -50.0, z});
	glm::dmat4 m = glm::translate(glm::dmat4{1.0}, glm::dvec3{x, height * 0.5, z});
	return glm::scale(m, glm::dvec3{1.0, static_cast<double>(height), 1.0});
}

/** 把一格的世界矩阵写进 primitive 的三份 Transform：absolute 是真相源，world/local 是派生。 */
void writeTransform(entt::registry& rg, entt::entity primitive, const glm::dmat4& m) {
	auto& tf = rg.get<Transform>(primitive);
	tf.absolute = m;             // 真相源（绝对层 double）
	tf.world = glm::mat4(m);     // 派生：world = mat4(absolute)
	tf.local = tf.world;         // 本 spike 无层级求值，primitive 的 local 无消费者
}

/** 装配期读槽位尺度：三列基向量长度（apply 只改平移，保留场景给的外观）。 */
glm::dvec3 scaleOf(const Transform& tf) {
	return {glm::length(glm::dvec3(tf.absolute[0])),
		glm::length(glm::dvec3(tf.absolute[1])), glm::length(glm::dvec3(tf.absolute[2]))};
}

/**
 * 闲置槽的停靠点：doc 第一格中心 x/z、y=-50。为什么不是场景给的原位置：
 * ① 确定性（不依赖 scene.lua 里各槽的初始摆放）；② 就近（跟 doc 同一张网格）；
 * ③ y=-50 沿用现有"隐藏 = 挪到地下"的先例，被地面遮住。
 */
glm::dvec3 parkedPropCenter(const MeshDoc& doc) {
	return {doc.originX + 0.5 * doc.spacing, -50.0, doc.originZ + 0.5 * doc.spacing};
}

/** 道具 cell 的中心：x/z 同格子中心，y = 地形高度 + 半高（单位球 ±0.5·scale.y ⟹ 底贴地）。 */
glm::dvec3 propCenter(const MeshDoc& doc, uint32_t cell, double halfHeight) {
	const double row = static_cast<double>(cell / doc.width);
	const double col = static_cast<double>(cell % doc.width);
	return {doc.originX + (col + 0.5) * doc.spacing,
		static_cast<double>(doc.heights[static_cast<size_t>(cell)]) + halfHeight,
		doc.originZ + (row + 0.5) * doc.spacing};
}

/** 平移 + 装配期尺度（不改旋转/缩放；v1 池子是轴对齐单位球，没有旋转）。 */
glm::dmat4 propTransform(const glm::dvec3& center, const glm::dvec3& scale) {
	return glm::scale(glm::translate(glm::dmat4{1.0}, center), scale);
}

} // namespace

/**
 * 从 registry 建一次 doc→实体绑定。按 `asset` 分组，只认"数量恰好 == doc 格数"的唯一那组；
 * 多于一组 / 一组都没有 = Error，消息带实际分布（此时由调用方出声，绝不退回去改内核）。
 * 组内按 `objectSlot` 升序 ⟹ 注册序即 doc 的 row*width+col。
 */
export std::expected<MeshDocRuntime, std::string> buildMeshDocRuntime(
	entt::registry& rg, const MeshDoc& doc) {
	const uint64_t cells = static_cast<uint64_t>(doc.width) * doc.height;
	std::map<uint32_t, std::vector<entt::entity>> byAsset;
	for (auto&& [e, mesh] : rg.view<MeshRef>().each())
		byAsset[mesh.asset].push_back(e);
	const std::string distribution = formatAssetDistribution(byAsset);

	std::vector<uint32_t> candidates;
	for (const auto& [asset, ents] : byAsset)
		if (ents.size() == cells)
			candidates.push_back(asset);
	if (candidates.size() != 1)
		return std::unexpected(fmt::format(
			"无法按 asset 分组识别 {} 个 doc 格子（候选组 {} 个）；实际分布 = {}",
			cells, candidates.size(), distribution));

	MeshDocRuntime runtime;
	runtime.asset = candidates.front();
	runtime.distribution = distribution;
	runtime.cells = std::move(byAsset[runtime.asset]);
	std::sort(runtime.cells.begin(), runtime.cells.end(), [&rg](entt::entity a, entt::entity b) {
		return rg.get<MeshRef>(a).objectSlot < rg.get<MeshRef>(b).objectSlot;
	});
	if (doc.propAsset) {
		const auto found = byAsset.find(*doc.propAsset);
		if (found == byAsset.end() || found->second.empty())
			return std::unexpected(fmt::format(
				"道具池 asset={} 找不到或为空；实际分布 = {}", *doc.propAsset, distribution));
		runtime.propAsset = *doc.propAsset;
		runtime.propSlots = found->second;
		std::sort(runtime.propSlots.begin(), runtime.propSlots.end(),
			[&rg](entt::entity a, entt::entity b) {
				return rg.get<MeshRef>(a).objectSlot < rg.get<MeshRef>(b).objectSlot;
			});
		runtime.propScales.reserve(runtime.propSlots.size());
		for (const entt::entity e : runtime.propSlots) {
			if (!rg.all_of<Transform>(e))
				return std::unexpected(fmt::format("道具槽 {} 缺 Transform",
					static_cast<uint32_t>(e)));
			runtime.propScales.push_back(scaleOf(rg.get<Transform>(e)));
		}
	}
	return runtime;
}

/**
 * doc 格子 id → 该 primitive 的 objectSlot。
 *
 * 视图快照的选中集是 doc id（编辑器侧语义），引擎侧高亮只认 objectSlot（实例身份），
 * 这一次换算就是两者的接缝。越界 / 绑定实体缺 MeshRef 都返回 Error 并点名 id——
 * 不静默返回 0（0 可能恰好是地面的槽，会把「找不到」画成「亮地面」）。
 */
export std::expected<uint32_t, std::string> objectSlotForDocId(
	const entt::registry& rg, const MeshDocRuntime& runtime, uint64_t id) {
	if (id >= runtime.cells.size())
		return std::unexpected(fmt::format("doc id={} 越界（绑定 {} 格）",
			id, runtime.cells.size()));
	const entt::entity e = runtime.cells[static_cast<size_t>(id)];
	const auto* ref = rg.try_get<MeshRef>(e);
	if (ref == nullptr)
		return std::unexpected(fmt::format("doc id={} 的绑定实体 {} 缺 MeshRef",
			id, static_cast<uint32_t>(e)));
	return ref->objectSlot;
}

/**
 * apply 前的一次性校验，**不写任何 Transform**：绑定数 / 地形实体 / 道具容量 / props 越界 /
 * 道具槽有效性。抽成独立函数是为了让"失败必在写入之前"成为结构性质，而不是靠调用顺序记着。
 * @return 失败报告（ok=false）；全部通过 = nullopt
 */
std::optional<ApplyReport> validateApplyInputs(const entt::registry& rg, const MeshDoc& doc,
	const MeshDocRuntime& runtime) {
	const uint64_t cells = static_cast<uint64_t>(doc.width) * doc.height;
	if (runtime.cells.size() != cells)
		return ApplyReport{.ok = false,
			.failedDocId = fmt::format("id={}", std::min<uint64_t>(cells, runtime.cells.size())),
			.reason = fmt::format("绑定 {} 个实例但 doc 有 {} 格（该格找不到对应实例）",
				runtime.cells.size(), cells)};
	for (uint64_t id = 0; id < cells; ++id) {
		const entt::entity e = runtime.cells[static_cast<size_t>(id)];
		if (!rg.valid(e) || !rg.all_of<Transform>(e))
			return ApplyReport{.ok = false, .failedDocId = fmt::format("id={}", id),
				.reason = "绑定实体无效或缺 Transform"};
	}
	if (doc.props.size() > runtime.propSlots.size()
		|| (doc.propAsset && doc.props.size() > runtime.propScales.size()))
		return ApplyReport{.ok = false, .failedDocId = "props",
			.reason = fmt::format("道具数 {} 超过池子容量 {}（不截断、不半应用）",
				doc.props.size(), runtime.propSlots.size())};
	for (const uint32_t cell : doc.props) {
		if (cell >= cells)
			return ApplyReport{.ok = false, .failedDocId = fmt::format("id={}", cell),
				.reason = "props cell 越界"};
	}
	for (size_t i = 0; i < runtime.propSlots.size(); ++i) {
		const entt::entity e = runtime.propSlots[i];
		if (!rg.valid(e) || !rg.all_of<Transform>(e) || i >= runtime.propScales.size())
			return ApplyReport{.ok = false, .failedDocId = "props",
				.reason = "道具槽无效或缺 Transform"};
	}
	return std::nullopt;
}

/**
 * 应用一份 doc：地形第 id 个 primitive 写成该格世界变换（height=0 → y=-50）；道具池先全部
 * 停到地下，再按 `doc.props` 升序把前 K 个槽摆到格子上（y = 地形高度 + 半高）。
 * 🔴 所有失败都在**写任何 Transform 之前**判定（见 `validateApplyInputs`），不留半应用画面。
 * generation 留给调用方回填（apply 只认内容、不认通道消息 id）。
 */
export ApplyReport applyMeshDoc(entt::registry& rg, const MeshDoc& doc,
	const MeshDocRuntime& runtime) {
	if (const auto failure = validateApplyInputs(rg, doc, runtime))
		return *failure;
	const uint64_t cells = static_cast<uint64_t>(doc.width) * doc.height;
	for (uint64_t id = 0; id < cells; ++id)
		writeTransform(rg, runtime.cells[static_cast<size_t>(id)],
			cellTransform(doc, id, doc.heights[static_cast<size_t>(id)]));
	const glm::dvec3 parked = parkedPropCenter(doc);
	for (size_t i = 0; i < runtime.propSlots.size(); ++i)
		writeTransform(rg, runtime.propSlots[i], propTransform(parked, runtime.propScales[i]));
	for (size_t i = 0; i < doc.props.size(); ++i) {
		const uint32_t cell = doc.props[i];
		writeTransform(rg, runtime.propSlots[i],
			propTransform(propCenter(doc, cell, 0.5 * runtime.propScales[i].y),
				runtime.propScales[i]));
	}
	return ApplyReport{.ok = true};
}

}  // namespace RGL
