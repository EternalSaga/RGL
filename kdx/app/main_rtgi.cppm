module;
#include <entt/entt.hpp>   // entt::registry（实例遍历）
#include <glm/glm.hpp>     // glm::vec3 / vec4
#include <fmt/format.h>    // 装配期拒绝消息
module main:rtgi;

import main;  // 分区 impl 单元显式 import 主接口（clang 不给隐式）
import kdxstd;
import scene_context;  // MeshRef / MaterialRef / Transform / Light
import scene_config;   // SceneConfig / SceneEntityDesc / rootTransformOf
import asset_table;    // MaterialAsset::baseColor / MeshAsset::vertexBuffer
import material_lobes; // A3c：MaterialLobes 派生（静态命中面材质表）
import gltf_material;  // GltfMaterialExtensions（材质扩展字段）
import rt_assembly;    // RtAssembly::tlasWorldMatrices
import coordinate_rebase;  // toRelative（gridParamsFrom：绝对层 AABB → RT 原点空间）
import rtgi_bake;      // RtgiInstanceGeometry / RtgiWetBakeParams（A3c 湿面快照）
import runtime_config;  // RuntimeConfig（wet / ssr 参数快照）
import rtgi_emissive_bake;  // buildEmissiveSamples / RtgiEmissiveSample / 采样预算
import rtgi_fixture_light; // buildEmissiveFixtureLight（真实发光图元 → 点光参数）
import gltf_loader;    // GltfPrimitive::vertices（CPU 顶点源）/ GltfModel::images / prefersClampToEdgeSampler
import image_codec;    // decodeRgba8（自发光贴图 CPU 采样：与 GPU 端 sRGB 纹理同源字节）
import VmaRaii;        // VmaBuffer::getDeviceAddress（顶点池 BDA）
import kdxlogger;       // 自发光样本采集读数

namespace Knodax {

/**
 * A3c 收尾：组装烘焙命中面湿面参数快照（与逐帧 scene data 同源）。
 *
 * `sceneRadius` 取 `aggregateSceneBounds(rg).radius`（与 `boundsSystem` 每帧同一聚合实现）——
 * 启动期首帧 boundsSystem 尚未跑，直接读 ctx 的 `SceneBounds` 会拿到空球 0，使水洼频率
 * 退化成 `max(0, 1e-6)` = 1e7，与 deferred_geometry 的频率完全分家。`wetSceneAnchor` 取
 * 装配期 emplace 的 `WetAnchor`（债-152 世界锚；缺 emplace 此处 get 当场抛，不静默零锚）。
 * @param runtime 运行配置（WetTuning 六枚 + SsrTuning 门控两枚）
 * @param rg 场景 registry（读 `Bounds` 聚合 + `WetAnchor`）
 * @return 湿面输入快照（`rtgiProbeGridWetRecord` 再与 rtOrigin 合成 GPU 记录）
 */
RtgiWetBakeParams rtgiWetBakeParamsOf(const RuntimeConfig& runtime, entt::registry& rg) {
	return RtgiWetBakeParams{
		.tuning = runtime.wet,
		.ssr = runtime.ssr,
		.sceneRadius = aggregateSceneBounds(rg).radius,
		.wetSceneAnchor = rg.ctx().get<WetAnchor>().position.value,
	};
}

/**
 * 探针网格参数：`RuntimeConfig::rtgiGrid*` → `RtgiGridParams` 的**唯一装配点**（烘焙与 GT 天空项
 * 共用）。两处各抄一遍字段映射 = 给"同一份配置"造两个可能漂的解释；网格参数是闭式侧对账的
 * 入参照，漂了之后两侧会一起错到"看起来一致"。
 *
 * 🔴 债-164：两个 corner 都经 `coordinate_rebase::toRelative` 减 `origin`（RT 原点）再返回。
 * 光追侧所有 AABB 都是 **RT 原点空间**的；调用方传的 `origin` 必须是**建 TLAS 时那一个**
 * （`RtAssembly::rtOrigin()`）——传别的值 = 网格与几何差一个平移，而 set 出来的探针位置仍在
 * "合法范围"里，闭式对账会整体偏移。
 * 住 `main:rtgi`（数据整形分区）而不是 `main:rtgi_boot`：烘焙驱动拆到 `main:rtgi_grid_bake`
 * 后两处都要用（GT 天空项 + 网格烘焙），而它是「配置/上下文 → 烘焙输入」的唯一装配点。
 */
RtgiGridParams gridParamsFrom(const RtgiGridTuning& tuning, const RuntimeConfig& runtime,
	const glm::dvec3& origin) {
	const glm::dvec3 aabbMin = tuning.aabbMin;
	const glm::dvec3 aabbMax = tuning.aabbMax;
	return RtgiGridParams{
		.aabbMin = glm::dvec3(toRelative(aabbMin, origin)),
		.aabbMax = glm::dvec3(toRelative(aabbMax, origin)),
		.resX = tuning.res.x, .resY = tuning.res.y, .resZ = tuning.res.z,
		.raysPerProbe = runtime.rtgiGridRaysPerProbe,
	};
}

/**
 * TLAS 实例数组下标的**逐实例 baseColor 表**（线性域）——烘焙与 GT 命中面项共用这一份。
 *
 * 两条自洽守卫（坏形态都在装配层这一跳发生，shader 与闭式侧都看不见）：
 * ① 同一 slot 被两枚实体领 = 排布坏了（`NextObjectSlot` 单调领取的契约被破坏）；
 * ② 有 slot 没填到颜色 = TLAS 实例数组与 registry 视图不同序。
 * 🔴 baseColor 不做任何色彩空间换算——线性域是 glTF 契约，闭式侧读的也是线性域。
 */
std::vector<glm::vec3> collectRtgiInstanceColors(const RtAssembly& rtAssembly, entt::registry& rg,
	const AssetTable& assets) {
	const uint32_t instanceCount = static_cast<uint32_t>(rtAssembly.tlasWorldMatrices().size());
	std::vector<glm::vec3> colors(instanceCount);
	std::vector<bool> filled(instanceCount, false);
	rg.view<MeshRef, MaterialRef>().each([&](const MeshRef& meshRef, const MaterialRef& matRef) {
		const uint32_t slot = meshRef.objectSlot;
		if (slot >= instanceCount)
			throw std::runtime_error(fmt::format(
				"rtgi: 颜色表越界（objectSlot {} ≥ TLAS 实例 {}）——决定 A 的稠密排布被破坏",
				slot, instanceCount));
		if (filled[slot])
			throw std::runtime_error(fmt::format(
				"rtgi: objectSlot {} 被两枚实体领取——NextObjectSlot 单调契约被破坏", slot));
		const glm::vec4& bc = assets.getMaterial(matRef.material).baseColor;
		colors[slot] = glm::vec3{bc.x, bc.y, bc.z};  // 线性域原样透传（决定 C 的同域对拍前提）
		filled[slot] = true;
	});
	for (uint32_t slot = 0; slot < instanceCount; ++slot)
		if (!filled[slot])
			throw std::runtime_error(fmt::format(
				"rtgi: TLAS 实例 {} 的 slot {} 没有实体领色——实例数组与 registry 视图不同序",
				instanceCount, slot));
	return colors;
}

/**
 * A3c：逐实例**静态派生材质表**（RtgiProbeGridColor 扩展字段）。
 *
 * 与 `collectRtgiInstanceColors` 同形同序；r/g/b 保留 baseColorFactor（旧 GT 工具/
 * 对拍面），diffuse/spec/roughness/model/behaviorFlags 由统一 `deriveMaterialLobes`
 * 从 `MaterialAsset`（canonical + 显式 SurfaceModel + 资产 wet_film）派生。
 * 🔴 静态 = 不含 UV 纹理采样结果/法线/顶点色与全局 WetTuning 空间噪声（债-169；命中 shader
 * 已在命中处采样 baseColorTexture 与 ORM 后经 `rtgi_hit_material.slang` 重派生；normal/
 * 顶点色/空间 wet 仍未接），不能在判据里读成"命中面材质已全对"。
 */
std::vector<RtgiProbeGridColor> collectRtgiInstanceMaterials(const RtAssembly& rtAssembly,
	entt::registry& rg, const AssetTable& assets) {
	const uint32_t instanceCount = static_cast<uint32_t>(rtAssembly.tlasWorldMatrices().size());
	std::vector<RtgiProbeGridColor> records(instanceCount);
	std::vector<bool> filled(instanceCount, false);
	rg.view<MeshRef, MaterialRef>().each([&](const MeshRef& meshRef, const MaterialRef& matRef) {
		const uint32_t slot = meshRef.objectSlot;
		if (slot >= instanceCount)
			throw std::runtime_error(fmt::format(
				"rtgi: 材质表越界（objectSlot {} ≥ TLAS 实例 {}）——决定 A 的稠密排布被破坏",
				slot, instanceCount));
		if (filled[slot])
			throw std::runtime_error(fmt::format(
				"rtgi: objectSlot {} 被两枚实体领取——NextObjectSlot 单调契约被破坏", slot));
		const MaterialAsset& mat = assets.getMaterial(matRef.material);
		records[slot] = rtgiMaterialRecord(mat);
		filled[slot] = true;
	});
	for (uint32_t slot = 0; slot < instanceCount; ++slot)
		if (!filled[slot])
			throw std::runtime_error(fmt::format(
				"rtgi: TLAS 实例 {} 的 slot {} 没有实体领材质——实例数组与 registry 视图不同序",
				instanceCount, slot));
	return records;
}

/**
 * M1：每实例的几何访问表（命中处读顶点池拿 UV 的唯一来源）。
 *
 * 与 `collectRtgiInstanceColors` 同形同序：`objectSlot` 是稠密 0..M-1（决定 A），数组下标就是
 * 它。多一道校验（顶点 buffer 非空 / 步长非 0）——这两样缺了，命中处会读到 0 地址或错步长，
 * 而画面"看起来还行"（UV 只喂给 alpha-test 与后续纹理），正是最难归因的形态。
 * @param rtAssembly 已建 TLAS（实例数 = 稠密槽上界）
 * @param rg 场景 registry（`MeshRef` + `Transform`）
 * @param assets 资产表（`MeshRef.asset` → 顶点池）
 * @param uploaded 可选 CPU 模型源（W-C4：给出该资产顶点字节内容键；nullptr = 无内容键）
 * @return 下标 = objectSlot 的几何表；失败 = 抛（槽越界 / 重复 / 未领取 / 顶点 buffer 缺失）
 */
std::vector<RtgiInstanceGeometry> collectRtgiInstanceGeometries(const RtAssembly& rtAssembly,
	entt::registry& rg, const AssetTable& assets, const UploadedAssets* uploaded) {
	const uint32_t instanceCount = static_cast<uint32_t>(rtAssembly.tlasWorldMatrices().size());
	std::vector<RtgiInstanceGeometry> geoms(instanceCount);
	std::vector<bool> filled(instanceCount, false);
	// W-C4：每个网格资产的 CPU 顶点字节内容键（asset id → FNV）。只给需要缓存的装配点传
	// uploaded；内容键绝不含设备地址。多 primitive 模型按 assetIds 同序映射。
	std::unordered_map<uint32_t, uint64_t> contentKeys;
	if (uploaded != nullptr) {
		for (const auto& um : uploaded->models) {
			if (!um.model)
				continue;
			const size_t n = std::min(um.assetIds.size(), um.model->primitives.size());
			for (size_t i = 0; i < n; ++i) {
				const auto& prim = um.model->primitives[i];
				const uint64_t h = rtgiHashWords(
					reinterpret_cast<const uint8_t*>(prim.vertices.data()),
					prim.vertices.size() * sizeof(prim.vertices[0]), kRtgiHashOffsetBasis);
				contentKeys.emplace(um.assetIds[i], h);
			}
		}
	}
	rg.view<MeshRef, Transform>().each([&](const MeshRef& meshRef, const Transform&) {
		const uint32_t slot = meshRef.objectSlot;
		if (slot >= instanceCount)
			throw std::runtime_error(fmt::format(
				"rtgi: 实例几何表越界（objectSlot {} ≥ TLAS 实例 {}）——决定 A 的稠密排布被破坏",
				slot, instanceCount));
		if (filled[slot])
			throw std::runtime_error(fmt::format(
				"rtgi: objectSlot {} 被两枚实体领取——NextObjectSlot 单调契约被破坏", slot));
		const MeshAsset& mesh = assets.get(meshRef.asset);
		if (!mesh.vertexBuffer)
			throw std::runtime_error(fmt::format(
				"rtgi: 实例几何表 slot {} 的资产 {} 没有顶点 buffer——命中处无法取 UV", slot,
				meshRef.asset));
		if (mesh.vertexStride == 0u)
			throw std::runtime_error(fmt::format(
				"rtgi: 实例几何表 slot {} 的资产 {} 顶点步长为 0——命中处会读同一顶点", slot,
				meshRef.asset));
		const auto keyIt = contentKeys.find(meshRef.asset);
		geoms[slot] = RtgiInstanceGeometry{
			.vertexAddress = mesh.vertexBuffer->getDeviceAddress() + mesh.vertexOffset,
			.vertexStride = mesh.vertexStride,
			.objectSlot = slot,
			.vertexCount = mesh.vertexCount,
			.triangleCount = mesh.triangleCount,
			.indexCount = mesh.indexCount,
			.meshContentKey = keyIt != contentKeys.end() ? keyIt->second : 0u,
		};
		filled[slot] = true;
	});
	for (uint32_t slot = 0; slot < instanceCount; ++slot)
		if (!filled[slot])
			throw std::runtime_error(fmt::format(
				"rtgi: TLAS 实例 {} 的 slot {} 没有实体领几何——实例数组与 registry 视图不同序",
				instanceCount, slot));
	return geoms;
}

/**
 * M1b：每实例的命中纹理输入（命中处 alpha-test 与 albedo 采样的 baseColorTexture 与 cutoff，
 * 以及 ORM 纹理）。
 *
 * 与颜色/几何表同序同长。`textureId` 直接当**纹理段数组索引**（烘焙 shader 的
 * `g_textures[textureId]`，绑定 = 纹理段首槽）：纹理段连续分配，所以不需要第二张映射表。
 * 无纹理 = `kInvalidTextureId`（MASK 按不透明算、albedo 按白 texel 回落 factor-only）。
 * @param rtAssembly 已建 TLAS（实例数 = 稠密槽上界）
 * @param rg 场景 registry（`MeshRef` + `MaterialRef`）
 * @param assets 资产表（材质 → textureId / alphaCutoff / alphaModeMask）
 * @return 下标 = objectSlot 的 MASK 表；失败 = 抛（槽越界 / 重复 / 未领取）
 */
std::vector<RtgiInstanceMask> collectRtgiInstanceMasks(const RtAssembly& rtAssembly,
	entt::registry& rg, const AssetTable& assets) {
	const uint32_t instanceCount = static_cast<uint32_t>(rtAssembly.tlasWorldMatrices().size());
	std::vector<RtgiInstanceMask> masks(instanceCount);
	std::vector<bool> filled(instanceCount, false);
	rg.view<MeshRef, MaterialRef>().each([&](const MeshRef& meshRef, const MaterialRef& matRef) {
		const uint32_t slot = meshRef.objectSlot;
		if (slot >= instanceCount)
			throw std::runtime_error(fmt::format(
				"rtgi: MASK 表越界（objectSlot {} ≥ TLAS 实例 {}）——决定 A 的稠密排布被破坏",
				slot, instanceCount));
		if (filled[slot])
			throw std::runtime_error(fmt::format(
				"rtgi: objectSlot {} 被两枚实体领取——NextObjectSlot 单调契约被破坏", slot));
		const MaterialAsset& m = assets.getMaterial(matRef.material);
		// CPU 侧透明像素比例（M1b 对拍的分母期望）。无纹理 / 没算直方图 = -1，判据侧必须
		// 把它当"不判"而不是"预期 0 拒绝"——两者在读数上同形但结论相反。
		const float alphaBelow = (m.alphaModeMask && m.textureId != kInvalidTextureId)
			? textureAlphaBelowFraction(assets.getTexture(m.textureId), m.alphaCutoff)
			: -1.0f;
		masks[slot] = RtgiInstanceMask{
			.textureId = m.textureId,
			.ormTextureId = m.ormTextureId,
			.alphaCutoff = m.alphaCutoff,
			.isMask = m.alphaModeMask,
			.alphaBelow = alphaBelow,
		};
		filled[slot] = true;
	});
	for (uint32_t slot = 0; slot < instanceCount; ++slot)
		if (!filled[slot])
			throw std::runtime_error(fmt::format(
				"rtgi: TLAS 实例 {} 的 slot {} 没有实体领 MASK 判定——实例数组与 registry 视图不同序",
				instanceCount, slot));
	return masks;
}

namespace {

/** 自发光采集用的逐实例描述（按 objectSlot 升序后消费）。 */
struct RtgiEmissiveItem {
	uint32_t slot;
	uint32_t asset;
	uint32_t material;
	const Transform* tf;
};

/** assetId → CPU 图元指针 + 所属模型（自发光贴图源在模型 images）。 */
struct RtgiEmissivePrimRef {
	const GltfPrimitive* primitive = nullptr;
	const GltfModel* model = nullptr;
};

/**
 * assetId → CPU 图元引用（自发光采样入口；缺失在实例侧显式抛）。
 * @param uploaded 已上传资产列表
 * @return assetId → {GltfPrimitive*, 所属 GltfModel*}
 */
std::unordered_map<uint32_t, RtgiEmissivePrimRef> emissivePrimitiveMap(
	const UploadedAssets& uploaded) {
	std::unordered_map<uint32_t, RtgiEmissivePrimRef> map;
	for (const auto& um : uploaded.models) {
		if (!um.model)
			continue;
		const size_t n = std::min(um.assetIds.size(), um.model->primitives.size());
		for (size_t i = 0; i < n; ++i)
			map.emplace(um.assetIds[i], RtgiEmissivePrimRef{&um.model->primitives[i], um.model.get()});
	}
	return map;
}

/**
 * 为一次自发光实例解析 CPU 侧 emissiveTexture 采样视图（无 UV/无贴图/空数据 = 空视图 → 因子-only）。
 * 解码缓存键 = (模型, image 下标)，同模型多实例共享同一份 RGBA8；解码失败显式抛（不静默退
 * 化成白，那会把坏图读成「只有 factor」）。clamp 跟随整枚 primitive 的槽选择
 * （`prefersClampToEdgeSampler`，与 GPU 纹理路径同一判据）。
 * @param prim 图元 @param model 所属模型（images）@param decodedImages 解码缓存
 * @param asset 资产 id（只进错误消息）@param slot 实例槽（只进错误消息）
 * @return 纹理视图（空指针 = 白回落）
 */
RtgiEmissiveTextureView emissiveTextureViewOf(const GltfPrimitive& prim, const GltfModel& model,
	std::map<std::pair<const GltfModel*, int>, DecodedImage>& decodedImages,
	uint32_t asset, uint32_t slot) {
	RtgiEmissiveTextureView texture{};
	const int imageIndex = prim.emissiveTextureIndex;
	if (!prim.hasUv || imageIndex < 0
		|| static_cast<size_t>(imageIndex) >= model.images.size()
		|| model.images[static_cast<size_t>(imageIndex)].data.empty())
		return texture;
	const auto key = std::make_pair(&model, imageIndex);
	auto it = decodedImages.find(key);
	if (it == decodedImages.end()) {
		const auto& img = model.images[static_cast<size_t>(imageIndex)];
		auto decoded = decodeRgba8(img.data.data(), img.data.size());
		if (!decoded)
			throw std::runtime_error(fmt::format(
				"rtgi: 自发光贴图解码失败（资产 {} 实例 slot {} / image {}）",
				asset, slot, imageIndex));
		it = decodedImages.emplace(key, std::move(*decoded)).first;
	}
	texture.rgba = it->second.rgba.data();
	texture.width = it->second.width;
	texture.height = it->second.height;
	texture.clamp = prefersClampToEdgeSampler(prim);
	return texture;
}

/** 收集 registry 中的全实例，按 objectSlot 升序（确定性）。 */
std::vector<RtgiEmissiveItem> collectEmissiveItems(entt::registry& rg) {
	std::vector<RtgiEmissiveItem> items;
	rg.view<MeshRef, MaterialRef, Transform>().each(
		[&](const MeshRef& meshRef, const MaterialRef& matRef, const Transform& tf) {
			items.push_back(RtgiEmissiveItem{meshRef.objectSlot, meshRef.asset,
				matRef.material, &tf});
		});
	std::sort(items.begin(), items.end(),
		[](const RtgiEmissiveItem& a, const RtgiEmissiveItem& b) {
			return a.slot < b.slot;
		});
	return items;
}

/** 总表超预算时均匀抽样子集并放大面积（保总发射通量；确定性）。 */
void compactEmissiveSamples(std::vector<RtgiEmissiveSample>& out) {
	if (out.size() <= kRtgiEmissiveMaxSamples)
		return;
	const size_t n = out.size();
	const size_t m = kRtgiEmissiveMaxSamples;
	std::vector<RtgiEmissiveSample> compact;
	compact.reserve(m);
	const float gain = static_cast<float>(n) / static_cast<float>(m);
	for (size_t k = 0; k < m; ++k) {
		const size_t idx = static_cast<size_t>((static_cast<unsigned long long>(k) * n) / m);
		RtgiEmissiveSample s = out[idx];
		s.area *= gain;
		compact.push_back(s);
	}
	out = std::move(compact);
}

}  // namespace

/**
 * 收集场景中材质 `emissive` 非零的图元实例，按面积分层采样成自发光发射面样本表
 * （`RtgiEmissiveSample`，位置/法向已在 RT 原点空间；`rtOrigin` 在 double 域先减再收窄）。
 * 每实例预算 `kRtgiEmissiveSamplesPerPrimitive`；总表超过 `kRtgiEmissiveMaxSamples` 时按
 * 均匀抽样压缩并同比放大每样本面积（保总通量）。按 `objectSlot` 排序后产出 ⟹ 逐位确定。
 * @param rtAssembly 已建 TLAS（取 rtOrigin）
 * @param rg 场景 registry（MeshRef/MaterialRef/Transform）
 * @param assets 资产表（MaterialAsset::emissive）
 * @param uploaded CPU 模型列表（assetId → GltfPrimitive 的顶点）
 */
std::vector<RtgiEmissiveSample> collectRtgiEmissiveSamples(const RtAssembly& rtAssembly,
	entt::registry& rg, const AssetTable& assets, const UploadedAssets& uploaded) {
	const auto primOfAsset = emissivePrimitiveMap(uploaded);
	const auto items = collectEmissiveItems(rg);
	const glm::dvec3 rtOrigin = rtAssembly.rtOrigin();
	std::vector<RtgiEmissiveSample> out;
	uint32_t emissiveInstances = 0;
	uint32_t texturedInstances = 0;
	// 解码缓存键 = (模型, image 下标)：同模型多实例共享同一份 RGBA8 解码（与 GPU 上传同字节）；
	// map 节点地址稳定 ⟹ 采样期间视图指针不悬空。
	std::map<std::pair<const GltfModel*, int>, DecodedImage> decodedImages;
	for (const auto& it : items) {
		const MaterialAsset& mat = assets.getMaterial(it.material);
		if (!(mat.emissive.r > 0.0f || mat.emissive.g > 0.0f || mat.emissive.b > 0.0f))
			continue;
		const auto pit = primOfAsset.find(it.asset);
		if (pit == primOfAsset.end())
			throw std::runtime_error(fmt::format(
				"rtgi: 自发光烘焙找不到资产 {} 的 CPU 图元（assetId 未登记进 UploadedAssets）",
				it.asset));
		const GltfPrimitive& prim = *pit->second.primitive;
		const RtgiEmissiveTextureView texture = emissiveTextureViewOf(prim, *pit->second.model,
			decodedImages, it.asset, it.slot);
		auto part = buildEmissiveSamples(prim.vertices, it.tf->absolute, rtOrigin,
			mat.emissive, kRtgiEmissiveSamplesPerPrimitive, texture);
		if (part.empty())
			continue;
		++emissiveInstances;
		if (texture.rgba != nullptr)
			++texturedInstances;
		out.insert(out.end(), std::make_move_iterator(part.begin()),
			std::make_move_iterator(part.end()));
	}
	compactEmissiveSamples(out);
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: 自发光样本采集 {} 盏发光实例（带贴图 {}）→ {} 个发射面样本（每实例 {} / 总上限 {}）",
			emissiveInstances, texturedInstances, out.size(),
			kRtgiEmissiveSamplesPerPrimitive, kRtgiEmissiveMaxSamples);
	return out;
}

/**
 * 场景档 `emissive_fixture_lights=true`：模型图元材质 emissive 非零 → 自动导出点光。
 *
 * 与 `registerScene` 完全同序地遍历模型实体/图元（NextObjectSlot 从 0 起），每个发光图元
 * 产一枚 `Light{type=1}`：灯位/色度/半径/通量来自真实发光几何与 emissiveTexture 采样
 * （`buildEmissiveFixtureLight`），强度 = 通量 × `rtgiEmissiveScale`；ownerSlot 写进
 * `Light::ownerSlot`（点光阴影跳过该实例，避免灯罩/灯泡自遮挡）。同时应用场景档
 * `rtgi_emissive_scale` 覆盖到 runtime（仅本场景；无键 = 不改）。
 * 🔴 纯烘焙模式（`rtgi.realtime=false`）：自发光已前置并入体场 F_k（`volumeIncludesEmissive`），
 * 由 `shouldExportEmissiveFixtureLights` 判据跳过点光导出（只打 info），避免主表面 0 弹射直光
 * 与体场 1..k 弹射双计。
 */
namespace {

using FixtureDecodeCache = std::map<std::pair<const GltfModel*, int>, DecodedImage>;

/** 单图元 → 点光（发光参数/贴图视图/ownerSlot 打包成一个 Light；flux 出参 = 缩放前通量）。 */
std::optional<Light> makeFixtureLight(const GltfPrimitive& prim, const GltfModel& model,
	const glm::dmat4& world, uint32_t assetId, uint32_t ownerSlot,
	FixtureDecodeCache& decodedImages, const RuntimeConfig& runtime, float range, float& fluxOut) {
	const RtgiEmissiveTextureView texture = emissiveTextureViewOf(prim, model,
		decodedImages, assetId, ownerSlot);
	const auto fixture = buildEmissiveFixtureLight(prim.vertices, world, prim.emissive,
		kRtgiEmissiveSamplesPerPrimitive, texture);
	if (!fixture)
		return std::nullopt;
	fluxOut = fixture->flux;
	Light L;
	L.type = 1u;
	L.position = fixture->position;
	L.color = fixture->chroma;
	L.intensity = fixture->flux * runtime.rtgiEmissiveScale;
	L.range = range;
	L.radius = fixture->radius;
	L.ownerSlot = static_cast<int32_t>(ownerSlot);
	return L;
}

/** 一个模型实体的所有图元：推进实例槽，发光图元追加为点光并记录其材质→flux。 */
void appendModelFixtureLights(SceneConfig& scene, const UploadedModel& um, const glm::dmat4& root,
	const RuntimeConfig& runtime, FixtureDecodeCache& decodedImages, float range, uint32_t& nextSlot,
	uint32_t& fixtureCount, uint32_t& emissivePrims, std::vector<RtgiFixtureFluxRecord>& fluxRecords) {
	for (size_t i = 0; i < um.model->primitives.size(); ++i) {
		const uint32_t ownerSlot = nextSlot++;
		const GltfPrimitive& prim = um.model->primitives[i];
		if (!glm::any(glm::greaterThan(prim.emissive, glm::vec3{0.0f})))
			continue;
		++emissivePrims;
		const uint32_t assetId = i < um.assetIds.size()
			? um.assetIds[i] : static_cast<uint32_t>(i);
		float flux = 0.0f;
		const auto light = makeFixtureLight(prim, *um.model, root * glm::dmat4(prim.nodeWorld),
			assetId, ownerSlot, decodedImages, runtime, range, flux);
		if (light) {
			scene.lights.push_back(*light);
			++fixtureCount;
			fluxRecords.push_back(RtgiFixtureFluxRecord{prim.materialName, flux});
		}
	}
}

/**
 * 灯具点光导出的必需衰减范围（米）：配置加载期已拒漏写，这里防御性兜底（不设 18.0f 缺省）。
 * @param scene 场景配置（emissive_fixture_lights 已开）
 * @return 正有限衰减范围；缺失/非正 = 抛
 */
float requireEmissiveFixtureRange(const SceneConfig& scene) {
	if (!scene.emissiveFixtureRange.has_value() || !(*scene.emissiveFixtureRange > 0.0f))
		throw std::runtime_error(
			"scene: emissive_fixture_lights = true 时必须显式声明 emissive_fixture_range（正有限数，单位米）");
	return *scene.emissiveFixtureRange;
}

/** 模型去重键 → UploadedModel 引用；未登记 = 抛（与 registerScene 同一查找）。 */
const UploadedModel& findFixtureModel(const UploadedAssets& uploaded, const std::string& key) {
	const auto mit = uploaded.modelOf.find(key);
	if (mit == uploaded.modelOf.end() || mit->second >= uploaded.models.size())
		throw std::runtime_error(fmt::format(
			"scene: 自发光灯具提取找不到模型 '{}'（modelOf 未登记）", key));
	return uploaded.models[mit->second];
}

/**
 * 按材质聚合已导出灯具的 flux 并输出一条 info 汇总（空输入 = 不打日志）。
 * 一眼看出「某类壁灯通量占 80%+ 而主吊灯只占 8%」这类倒挂；统计本体住
 * `rtgi_fixture_light`（纯 CPU 无设备，供单测共用同一口径）。
 */
void logFixtureFluxByMaterial(std::span<const RtgiFixtureFluxRecord> records) {
	auto* logger = KDXLogger::getInstance();
	if (!logger || records.empty())
		return;
	const auto groups = aggregateFixtureFluxByMaterial(records);
	double grandTotal = 0.0;
	for (const auto& g : groups)
		grandTotal += g.totalFlux;
	logger->info("scene: 自发光灯具 flux 按材质汇总（总 flux {:.3f}，按总 flux 降序）：\n{}",
		grandTotal, formatFixtureFluxByMaterial(groups));
}

}  // namespace

/** 见主接口声明：场景档 emissive_fixture_lights → 真实发光图元自动导出点光并追加进 scene.lights。 */
void appendEmissiveFixtureLights(SceneConfig& scene, RuntimeConfig& runtime,
	const UploadedAssets& uploaded) {
	if (scene.rtgiEmissiveScale.has_value())
		runtime.rtgiEmissiveScale = *scene.rtgiEmissiveScale;
	if (!scene.emissiveFixtureLights)
		return;
	// 防御性检查（配置层已拒，这里兜底）：开启灯具点光时衰减范围必须显式给出正有限数，
	// 不设任何 18.0f 兜底。
	const float range = requireEmissiveFixtureRange(scene);
	// 纯烘焙模式（rtgi.realtime=false）：自发光已前置并入体场 F_k（volumeIncludesEmissive=true），
	// 灯贡献统一走体场 1..k 弹射；不再导出灯具点光，避免主表面 0 弹射直光与体场双计（判据单点 =
	// scene_config::shouldExportEmissiveFixtureLights，与 tuning.emissiveFixtureLights 同源）。
	if (!shouldExportEmissiveFixtureLights(scene.emissiveFixtureLights, runtime.rtgiRealtime)) {
		if (auto* logger = KDXLogger::getInstance())
			logger->info("scene: rtgi.emissive_fixture_lights=true 但 rtgi.realtime=false"
				"（纯烘焙模式）——跳过灯具点光导出：自发光已并入体场 F_k（volumeIncludesEmissive=true），"
				"统一吃 F_k 的 1..k 弹射，避免主表面 0 弹射双计");
		return;
	}
	FixtureDecodeCache decodedImages;
	uint32_t nextSlot = 0u, fixtureCount = 0u, emissivePrims = 0u;
	std::vector<RtgiFixtureFluxRecord> fluxRecords;
	for (const auto& ent : scene.entities) {
		const std::optional<std::string> synthKey = modelDedupKeyOf(ent);
		if (ent.type != "model" && !synthKey)
			continue;
		const UploadedModel& um = findFixtureModel(uploaded,
			synthKey ? *synthKey : ent.file);
		if (!um.model)
			continue;
		appendModelFixtureLights(scene, um, rootTransformOf(ent, um.unitScale()), runtime,
			decodedImages, range, nextSlot, fixtureCount, emissivePrims, fluxRecords);
	}
	if (auto* logger = KDXLogger::getInstance())
		logger->info("scene: 自发光灯具点光 {} 盏（发光图元 {} / 模型实例槽 {} / scale {:.1f} / range {:.1f}m）",
			fixtureCount, emissivePrims, nextSlot, runtime.rtgiEmissiveScale, range);
	logFixtureFluxByMaterial(fluxRecords);
}

/**
 * M1b 自检的**第二份数据**：把 MASK 纹理的 alpha 平面从资产表搬到烘焙输入（按 textureId 去重）。
 *
 * 搬（不是拷）：10 张 1024² = 10MB，拷一份就同时在内存里存两份；自检只跑这一次。
 * 没算过 alpha 平面的纹理不提供——自检那边会把它记成 `skipped` 而不是"判过了"。
 * @param assets 资产表（非 const：搬空平面）
 * @param masks 逐实例 MASK 输入（同序）
 * @return textureId 去重后的 alpha 平面表
 */
std::vector<RtgiMaskAlphaMap> collectRtgiMaskAlphaMaps(AssetTable& assets,
	const std::vector<RtgiInstanceMask>& masks) {
	std::vector<RtgiMaskAlphaMap> maps;
	std::set<uint32_t> seen;
	for (const auto& m : masks) {
		if (!m.isMask || m.textureId == kInvalidTextureId || !seen.insert(m.textureId).second)
			continue;
		const TextureAsset& tex = assets.getTexture(m.textureId);
		if (tex.alphaPlane.empty())
			continue;
		maps.push_back(RtgiMaskAlphaMap{.textureId = m.textureId, .width = tex.width,
			.height = tex.height, .alpha = assets.takeAlphaPlane(m.textureId)});
	}
	return maps;
}

}  // namespace Knodax
