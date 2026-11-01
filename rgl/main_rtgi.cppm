module;
#include <entt/entt.hpp>   // entt::registry（实例遍历）
#include <glm/glm.hpp>     // glm::vec3 / vec4
#include <fmt/format.h>    // 装配期拒绝消息
module main:rtgi;

import main;  // 分区 impl 单元显式 import 主接口（clang 不给隐式）
import rlstd;
import scene_context;  // MeshRef / MaterialRef / Transform
import asset_table;    // MaterialAsset::baseColor / MeshAsset::vertexBuffer
import rt_assembly;    // RtAssembly::tlasWorldMatrices
import rtgi_bake;      // RtgiInstanceGeometry
import VmaRaii;        // VmaBuffer::getDeviceAddress（顶点池 BDA）

namespace RGL {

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
 * M1：每实例的几何访问表（命中处读顶点池拿 UV 的唯一来源）。
 *
 * 与 `collectRtgiInstanceColors` 同形同序：`objectSlot` 是稠密 0..M-1（决定 A），数组下标就是
 * 它。多一道校验（顶点 buffer 非空 / 步长非 0）——这两样缺了，命中处会读到 0 地址或错步长，
 * 而画面"看起来还行"（UV 只喂给 alpha-test 与后续纹理），正是最难归因的形态。
 * @param rtAssembly 已建 TLAS（实例数 = 稠密槽上界）
 * @param rg 场景 registry（`MeshRef` + `Transform`）
 * @param assets 资产表（`MeshRef.asset` → 顶点池）
 * @return 下标 = objectSlot 的几何表；失败 = 抛（槽越界 / 重复 / 未领取 / 顶点 buffer 缺失）
 */
std::vector<RtgiInstanceGeometry> collectRtgiInstanceGeometries(const RtAssembly& rtAssembly,
	entt::registry& rg, const AssetTable& assets) {
	const uint32_t instanceCount = static_cast<uint32_t>(rtAssembly.tlasWorldMatrices().size());
	std::vector<RtgiInstanceGeometry> geoms(instanceCount);
	std::vector<bool> filled(instanceCount, false);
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
		geoms[slot] = RtgiInstanceGeometry{
			.vertexAddress = mesh.vertexBuffer->getDeviceAddress() + mesh.vertexOffset,
			.vertexStride = mesh.vertexStride,
			.objectSlot = slot,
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
 * M1b：每实例的 MASK 判定输入（命中处 alpha-test 的纹理与 cutoff）。
 *
 * 与颜色/几何表同序同长。`textureId` 直接当**纹理段数组索引**（烘焙 shader 的
 * `g_textures[textureId]`，绑定 = 纹理段首槽）：纹理段连续分配，所以不需要第二张映射表。
 * 无纹理 = `kInvalidTextureId`（按不透明算，白纹理 alpha 恒 1，两种落法等价）。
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

}  // namespace RGL
