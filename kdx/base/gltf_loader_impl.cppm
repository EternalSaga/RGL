module;
// stb 全面断连（2026-09-11，图像编解码迁 image_codec 模块）：NO_STB_IMAGE +
// NO_STB_IMAGE_WRITE（tinygltf_impl.cpp 同定义，两 TU API 面一致）——tinygltf 不解码
// 像素，image 的 bufferView 原始字节由 texture_pool 走 image_codec 解码（SetImageLoader
// 注册 no-op 回调满足"有 bufferView 的 image 须有 loader"契约）
#define TINYGLTF_NO_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include <tiny_gltf.h>
#include <ranges>                        // std::views（AGENTS 例外：namespace alias 不可 re-export）
module gltf_loader:impl;
import kdxfmt;
import kdxglm;

import gltf_loader;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import gltf_animation;  // accessor 流定位 / node TRS / skin+animation 解码（同 kdxbase 叶子）
import gltf_material_parse;  // 材质扩展 / 纹理间接层+sampler / 节点 extras（P1，kdxbase 叶子）
import uv_handedness;  // UV Jacobian 手性符号的唯一实现（债-163：本文件曾有一份 static 副本）
import kdxstd;
import kdxlogger;
import vkerror;
import model_types_generated;

namespace Knodax {

// readAccessorFloats/readIndices（内部 helper）+ loadGltfModel 定义（2026-09-09
// 接口瘦身）：tinygltf 解析实现移出接口 TU；本单元是叶子边。
// 骨骼动画 A 批：accessor 流定位与 node TRS 已搬到 gltf_animation（与 skin/animation
// 解码共用同一份实现，避免两份 TRS 公式漂移），skin/animation 解析亦在那里。
// 本单元只留：几何展开 + 材质字段 + 包围球 + 编排。

/**
 * 读 accessor 的 float 数据（契约要求 float32；byteStride != 0 时按元素步进读取，
 * 0 视为紧密排列）。
 * @param gltf 已加载的 tinygltf 模型
 * @param accessorIndex accessor 下标
 * @param components 期望的每元素分量数（2 = VEC2，3 = VEC3）
 * @param out 输出：count × components 个 float
 * @return false = 任何一环不满足（下标越界/组件类型非 float/分量数不符/count 为 0/byteView 越界）
 */
static bool readAccessorFloats(const tinygltf::Model& gltf, int accessorIndex, uint32_t components,
	std::vector<float>& out) {
	if (accessorIndex < 0 || accessorIndex >= static_cast<int>(gltf.accessors.size())) return false;
	const auto& acc = gltf.accessors[accessorIndex];
	if (acc.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT) return false;
	if (components == 2 && acc.type != TINYGLTF_TYPE_VEC2) return false;
	if (components == 3 && acc.type != TINYGLTF_TYPE_VEC3) return false;
	if (components == 4 && acc.type != TINYGLTF_TYPE_VEC4) return false;
	const auto stream = locateAccessorStream(gltf, accessorIndex, static_cast<size_t>(components) * sizeof(float));
	if (!stream) return false;

	out.resize(stream->count * components);
	for (size_t i = 0; i < stream->count; ++i)
		std::memcpy(out.data() + i * components, stream->base + i * stream->stride, stream->elemSize);
	return true;
}

/**
 * 读索引 accessor（uint16/uint32 → 统一 uint32；byteStride 语义同 readAccessorFloats）。
 * @param gltf 已加载的 tinygltf 模型
 * @param accessorIndex 索引 accessor 下标
 * @param out 输出：count 个 uint32 顶点下标
 * @return false = 下标越界/组件类型非 uint16/uint32/count 为 0/bufferView 越界
 */
static bool readIndices(const tinygltf::Model& gltf, int accessorIndex, std::vector<uint32_t>& out) {
	if (accessorIndex < 0 || accessorIndex >= static_cast<int>(gltf.accessors.size())) return false;
	const auto& acc = gltf.accessors[accessorIndex];
	size_t elemSize = 0;
	if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) {
		elemSize = 2;
	} else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT) {
		elemSize = 4;
	} else {
		return false;
	}
	const auto stream = locateAccessorStream(gltf, accessorIndex, elemSize);
	if (!stream) return false;

	out.resize(stream->count);
	for (size_t i = 0; i < stream->count; ++i) {
		const unsigned char* p = stream->base + i * stream->stride;
		if (stream->elemSize == 2) {
			uint16_t u;
			std::memcpy(&u, p, 2);
			out[i] = u;
		} else {
			std::memcpy(&out[i], p, 4);
		}
	}
	return true;
}

/**
 * 迭代加深单轮扫描：解析所有"父已决或为根"的节点（world[n] = world[parent] · local[n]，
 * 根 = local），resolved 自增。
 * @return 本轮是否有推进（false = 停滞）
 */
static bool resolveNodePass(const std::vector<glm::mat4>& nodeLocal, const std::vector<int>& nodeParent,
	std::vector<glm::mat4>& nodeWorld, std::vector<uint8_t>& nodeDone, size_t& resolved) {
	bool progress = false;
	for (size_t ni = 0; ni < nodeLocal.size(); ++ni) {
		if (nodeDone[ni]) continue;
		const int p = nodeParent[ni];
		if (p < 0) { nodeWorld[ni] = nodeLocal[ni]; nodeDone[ni] = 1; ++resolved; progress = true; }
		else if (nodeDone[p]) { nodeWorld[ni] = nodeWorld[p] * nodeLocal[ni]; nodeDone[ni] = 1; ++resolved; progress = true; }
	}
	return progress;
}

/** 环防御：迭代加深停滞后的未决 node（真环成员，非法 glTF）退化为 local TRS。 */
static void fixCyclicNodes(const std::vector<glm::mat4>& nodeLocal,
	std::vector<glm::mat4>& nodeWorld, std::vector<uint8_t>& nodeDone) {
	for (size_t ni = 0; ni < nodeLocal.size(); ++ni)
		if (!nodeDone[ni]) { nodeWorld[ni] = nodeLocal[ni]; nodeDone[ni] = 1; }
}

/**
 * 节点世界矩阵求解（Phase 7：层级 TRS + 父链合成，替换旧"只取首 node 的 translation"）：
 * 根 = 无父节点；world[n] = world[parent(n)] · localTRS(n)。localTRS = node.matrix
 *（列主序，若有）否则 T·R·S（rotation 是 glTF xyzw → glm quat(w,x,y,z)）。合法 glTF
 * 层级无环；迭代加深求解并带环防御（残留 = 环 → 受影响 node 退化 local TRS + warn）。
 * @param gltf 已加载的 tinygltf 模型
 * @return nodeCount 个世界矩阵（环受影响 node = local TRS，调用方不可区分）
 */
static std::vector<glm::mat4> resolveNodeWorlds(const tinygltf::Model& gltf) {
	auto* logger = KDXLogger::getInstance();
	const size_t nodeCount = gltf.nodes.size();
	std::vector<glm::mat4> nodeLocal(nodeCount, glm::mat4(1.0f));
	std::vector<int> nodeParent = collectNodeParents(gltf);  // 与 restLocal 共用同一份实现
	for (size_t ni = 0; ni < nodeCount; ++ni)
		nodeLocal[ni] = localTransform(gltf.nodes[ni]);

	std::vector<glm::mat4> nodeWorld(nodeCount, glm::mat4(1.0f));
	std::vector<uint8_t> nodeDone(nodeCount, 0);
	size_t resolved = 0;
	for (size_t pass = 0; pass < nodeCount + 1; ++pass) {
		const bool progress = resolveNodePass(nodeLocal, nodeParent, nodeWorld, nodeDone, resolved);
		if (resolved == nodeCount) break;  // 全部解析完成（正常）
		if (!progress) {                    // 停滞且仍有未决 = 真环（非法 glTF）
			fixCyclicNodes(nodeLocal, nodeWorld, nodeDone);
			if (logger) logger->warn("glTF: node hierarchy has a cycle (illegal) — affected nodes use local TRS only");
			break;
		}
	}
	return nodeWorld;
}

/**
 * mesh → 所属 node 下标映射（取首个引用该 mesh 的 node；同 mesh 多 node 实例化暂取
 * 首个，-1 = 无 node → 调用方按 identity 处理 + warn）。
 * @param gltf 已加载的 tinygltf 模型
 * @return meshes.size() 个 node 下标（-1 = 无）
 */
static std::vector<int> buildMeshToNode(const tinygltf::Model& gltf) {
	std::vector<int> meshToNode(gltf.meshes.size(), -1);
	for (size_t ni = 0; ni < gltf.nodes.size(); ++ni) {
		const int mesh = gltf.nodes[ni].mesh;
		if (mesh >= 0 && mesh < static_cast<int>(meshToNode.size()) && meshToNode[mesh] < 0)
			meshToNode[mesh] = static_cast<int>(ni);
	}
	return meshToNode;
}

/**
 * 材质字段提取（P1 起解析本体搬去 gltf_material_parse，本函数只剩守卫 + 投影）：
 * baseColorFactor + 四个纹理槽（经 `textures[].source` 间接层解出 image 下标，各自带
 * sampler wrap/filter）+ alphaMode（BLEND/MASK/cutoff）+ doubleSided + metallic/roughness/
 * unlit 风格字段 + emissiveFactor×strength 预乘 + KHR 材质扩展参数 + 材质下标（批次 2 去重键）。
 * 拆的判据 = gltf_loader_impl 已在 500 行红线附近：解析吃 tinygltf、投影只吃值，两者失效
 * 形态不同轴（坏元数据回落并出声 vs 坏几何整体失败）。
 * @param gltf 已加载的 tinygltf 模型
 * @param materialIndex materials 数组下标（-1 = 无材质，只写 materialIndex）
 * @param out 输出 primitive（覆盖材质相关字段；纹理越界保留 -1）
 */
static void fillMaterialFields(const tinygltf::Model& gltf, int materialIndex, GltfPrimitive& out) {
	if (materialIndex < 0 || materialIndex >= static_cast<int>(gltf.materials.size()))
		return;
	out.materialIndex = materialIndex;
	applyMaterialMetadata(out, parseMaterialMetadata(gltf, materialIndex));
}

/** 可选属性读取：缺键 = present=false 且不算错；键在但数据畸形 = 点名失败。 */
static std::optional<std::string> readOptionalAttribute(const tinygltf::Model& gltf, int accIndex,
	uint32_t components, const char* name, int meshIndex, std::vector<float>& out, bool& present) {
	present = accIndex >= 0 && readAccessorFloats(gltf, accIndex, components, out);
	if (accIndex >= 0 && !present)
		return fmt::format("malformed {} attribute (mesh {})", name, meshIndex);
	return std::nullopt;
}

/**
 * TANGENT 可选属性：标准 glTF core 是 VEC4（xyz 切线 + w 手性），仓库既有 bistro 资产
 * 是历史 VEC3（无 w，手性按 UV Jacobian 推）。两种都接受；其他类型/坏数据仍整体失败。
 * VEC4 拆出 xyz 给 resolveVertexTangents 并填 bakedW；VEC3 的 tanW 留空（fillTangents 回落 UV）。
 * @return 错误描述（空 = 成功）
 */
static std::optional<std::string> readOptionalTangent(const tinygltf::Model& gltf, int accIndex,
	int meshIndex, std::vector<float>& tanXyz, std::vector<float>& tanW, bool& present) {
	present = false;
	if (accIndex < 0)
		return std::nullopt;
	if (accIndex >= static_cast<int>(gltf.accessors.size()))
		return fmt::format("malformed TANGENT attribute (mesh {})", meshIndex);
	const auto& acc = gltf.accessors[static_cast<size_t>(accIndex)];
	const bool vec4 = acc.type == TINYGLTF_TYPE_VEC4;
	const bool vec3 = acc.type == TINYGLTF_TYPE_VEC3;
	if (!vec4 && !vec3)
		return fmt::format("malformed TANGENT attribute (mesh {})", meshIndex);
	std::vector<float> raw;
	if (!readAccessorFloats(gltf, accIndex, vec4 ? 4u : 3u, raw))
		return fmt::format("malformed TANGENT attribute (mesh {})", meshIndex);
	present = true;
	const size_t stride = vec4 ? 4 : 3;
	const size_t n = raw.size() / stride;
	tanXyz.resize(n * 3);
	if (vec4) tanW.resize(n);
	for (size_t i = 0; i < n; ++i) {
		tanXyz[i * 3 + 0] = raw[i * stride + 0];
		tanXyz[i * 3 + 1] = raw[i * stride + 1];
		tanXyz[i * 3 + 2] = raw[i * stride + 2];
		if (vec4) tanW[i] = raw[i * 4 + 3];
	}
	return std::nullopt;
}

/**
 * 读取并校验 POSITION（必需）+ NORMAL（可选，A 批新契约：缺失 → 调用方在**去索引展开前**
 * 按源顶点面积加权补全）+ TEXCOORD_0（可选，D9：缺失 → uv 填 0 走白纹理，存在但数据
 * 畸形 → 整体失败）；在场的数组顶点数须一致（不一致 = 契约违例）。
 * @return 错误描述（空 = 成功；pos/nrm/uv/hasUv/hasNormal 仅成功时有意义）
 */
static std::string readVertexAttributes(const tinygltf::Model& gltf, int meshIndex,
	const tinygltf::Primitive& prim, std::vector<float>& pos, std::vector<float>& nrm,
	std::vector<float>& uv, std::vector<float>& tan, std::vector<float>& tanW, bool& hasUv,
	bool& hasTangent, bool& hasNormal) {
	auto accessorOf = [&](const char* name) -> int {
		auto it = prim.attributes.find(name);
		return it == prim.attributes.end() ? -1 : it->second;
	};
	if (!readAccessorFloats(gltf, accessorOf("POSITION"), 3, pos))
		return fmt::format("missing or malformed POSITION attribute (mesh {})", meshIndex);
	// NORMAL 缺失 = 补法线（A 批）；TEXCOORD_0 缺失 = D9 白纹理；TANGENT 缺失 = 按 UV
	// 累加生成（无 UV 才回落 Frisvad，见 resolveVertexTangents）。
	// 三者共用同一条 "缺键不算错 / 键在数据畸形即整体失败" 判据（readOptionalAttribute）。
	if (const auto e = readOptionalAttribute(gltf, accessorOf("NORMAL"), 3, "NORMAL",
		meshIndex, nrm, hasNormal)) return *e;
	if (const auto e = readOptionalAttribute(gltf, accessorOf("TEXCOORD_0"), 2, "TEXCOORD_0", meshIndex, uv, hasUv)) return *e;
	if (const auto e = readOptionalTangent(gltf, accessorOf("TANGENT"), meshIndex, tan, tanW, hasTangent)) return *e;
	const uint32_t vertexCount = static_cast<uint32_t>(pos.size() / 3);
	if ((hasNormal && vertexCount != nrm.size() / 3) ||
		(hasUv && vertexCount != uv.size() / 2) ||
		(hasTangent && vertexCount != tan.size() / 3) ||
		(hasTangent && !tanW.empty() && vertexCount != tanW.size()))
		return fmt::format("attribute vertex counts differ (mesh {})", meshIndex);
	if (!hasUv)
		uv.assign(static_cast<size_t>(vertexCount) * 2, 0.0f);
	return {};
}

/**
 * 解析 primitive 索引：有 indices accessor → 读取并逐元素校验 < vertexCount；无 → 顺序展开
 *（0..vertexCount-1）。
 * @return 错误描述（空 = 成功；indices 仅成功时有意义）
 */
static std::string resolvePrimitiveIndices(const tinygltf::Model& gltf, int meshIndex,
	const tinygltf::Primitive& prim, uint32_t vertexCount, std::vector<uint32_t>& indices) {
	if (prim.indices < 0) {
		indices.resize(vertexCount);
		for (uint32_t i = 0; i < vertexCount; ++i) indices[i] = i;
		return {};
	}
	if (!readIndices(gltf, prim.indices, indices))
		return fmt::format("malformed index data (mesh {})", meshIndex);
	for (uint32_t idx : indices)
		if (idx >= vertexCount)
			return fmt::format("index {} out of range (mesh {})", idx, meshIndex);
	return {};
}

/** 交错 float 属性 → vec3（切线只取 xyz；空输入 = 空输出）。 */
static std::vector<glm::vec3> toVec3(const std::vector<float>& f) {
	std::vector<glm::vec3> out(f.size() / 3);
	for (size_t i = 0; i < out.size(); ++i)
		out[i] = glm::vec3(f[i * 3], f[i * 3 + 1], f[i * 3 + 2]);
	return out;
}

/** 交错 float 属性 → vec2（UV）。 */
static std::vector<glm::vec2> toVec2(const std::vector<float>& f) {
	std::vector<glm::vec2> out(f.size() / 2);
	for (size_t i = 0; i < out.size(); ++i)
		out[i] = glm::vec2(f[i * 2], f[i * 2 + 1]);
	return out;
}

/**
 * 逐三角形切线落位（expandPrimitive 抽出）：xyz = resolveVertexTangents 的逐源顶点结果。
 * 手性 w：标准 glTF VEC4 TANGENT 的 w（±1，逐顶点保留，同一三角形不同顶点可不同）优先；
 * 无 w（历史 VEC3 形态 / w 为 0 或非有限）才按 uv Jacobian det 符号逐三角形推、整三角形同值
 *（有 UV 才有意义；无 UV 恒 +1）。UV 段的 det 符号由 `uv_handedness` 的唯一实现算
 *（glTF core TANGENT 不含 w，spec 约定从几何推断；bistro **逐三角 82.00% 为负** =
 * 2,322,319 / 2,832,120，2026-10-12 实测；「prim 内多数三角为负」是另一口径 = 93.5%
 * (1487/1591)，旧注释的"92%"是后者的约数而没写口径——**口径必须写**，否则换个人量出
 * 82% 会以为这里错了。DirectX Y-down 传统）。
 * @param out 输出 primitive（vertices 已按去索引展开，indices 与之对应）
 * @param indices primitive 索引
 * @param uv 顶点 UV
 * @param tangents 逐源顶点切线（resolveVertexTangents 产物）
 * @param bakedW 逐源顶点烘焙手性（仅 VEC4 TANGENT 非空）
 * @param hasBakedW 是否有烘焙手性（false = 历史 VEC3 形态，走 UV Jacobian）
 * @param hasUv 是否有 TEXCOORD_0
 */
static void fillTangents(GltfPrimitive& out, const std::vector<uint32_t>& indices,
	const std::vector<float>& uv, const std::vector<glm::vec3>& tangents,
	const std::vector<float>& bakedW, bool hasBakedW, bool hasUv) {
	const size_t triCount = indices.size() / 3;
	for (size_t t = 0; t < triCount; ++t) {
		float uvW = 1.0f;
		if (hasUv) {
			// 只做「按索引取三顶点 UV」这一步寻址，符号判定不在这里重写。
			const uint32_t i0 = indices[t * 3], i1 = indices[t * 3 + 1], i2 = indices[t * 3 + 2];
			uvW = static_cast<float>(uvTriangleHandedness(uv[i0 * 2], uv[i0 * 2 + 1],
				uv[i1 * 2], uv[i1 * 2 + 1], uv[i2 * 2], uv[i2 * 2 + 1]));
		}
		for (int k = 0; k < 3; ++k) {
			const size_t vi = t * 3 + k;
			const uint32_t src = indices[vi];
			// w：VEC4 的烘焙手性（非有限 / 0 视为坏值，回落 UV Jacobian）；VEC3 无 w ⟹ 恒走 UV。
			const bool baked = hasBakedW && src < bakedW.size()
				&& std::isfinite(bakedW[src]) && bakedW[src] != 0.0f;
			const float w = baked ? (bakedW[src] < 0.0f ? -1.0f : 1.0f) : uvW;
			out.vertices[vi].tangent = glm::vec4(tangents[src], w);
		}
	}
}

/**
 * NORMAL 缺失时的源顶点法线补全（expandPrimitive 抽出）：面积加权累加 + 点名 warn。
 * 补全**先于展开**、按源顶点下标累加（展开后累加只会得到面法线）。
 */
static void ensureSourceNormals(const std::string& path, int meshIndex, int primIndex,
	const std::vector<glm::vec3>& srcPos, const std::vector<uint32_t>& indices,
	std::vector<float>& nrm, bool hasNormal) {
	if (hasNormal) return;
	const auto synth = synthesizeVertexNormals(srcPos, indices);
	const uint32_t vertexCount = static_cast<uint32_t>(srcPos.size());
	nrm.resize(static_cast<size_t>(vertexCount) * 3);
	for (uint32_t i = 0; i < vertexCount; ++i)
		for (int k = 0; k < 3; ++k) nrm[i * 3 + k] = synth.normals[i][k];
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("glTF ({}) mesh {} primitive {}: NORMAL missing — synthesized "
			"area-weighted vertex normals from {} source vertices ({} degenerate)",
			path, meshIndex, primIndex, vertexCount, synth.degenerateCount);
}

/**
 * 切线解析 + 缺失告警（expandPrimitive 抽出）：烘焙逐位原样；缺失按 UV 累加
 * （退化才 Frisvad）。缺 TANGENT 是数据质量事实，必须出声——程序化图案/法线贴图都靠
 * 切线基，静默兜底会把图案梯度静默丢掉。
 * @return 逐源顶点切线（resolveVertexTangents 产物）
 */
static std::vector<glm::vec3> resolveSourceTangents(const std::string& path, int meshIndex,
	int primIndex, const std::vector<glm::vec3>& srcPos, const std::vector<float>& nrm,
	const std::vector<float>& uv, const std::vector<float>& tan,
	const std::vector<uint32_t>& indices, bool hasTangent, bool hasUv) {
	std::vector<glm::vec3> tangents = resolveVertexTangents(
		srcPos, toVec3(nrm), toVec2(uv), indices, toVec3(tan), hasTangent);
	if (!hasTangent) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("glTF ({}) mesh {} primitive {}: TANGENT missing — {}", path, meshIndex,
				primIndex, hasUv
					? "generated UV-accumulated tangents (degenerate vertices fall back to Frisvad)"
					: "no TEXCOORD_0, tangents fall back to Frisvad analytic basis");
	}
	return tangents;
}

/**
 * 单个 glTF primitive 去索引展开（POSITION 必需；NORMAL 缺失 → 补；TEXCOORD_0 可选 D9）：
 * 三角形 i 的 3 个连续顶点 = i*3..i*3+2；无 indices = 顺序展开；切线填充见 fillTangents。
 * 骨骼动画 A 批：蒙皮平行数组由 gltf_animation::parsePrimitiveSkin 与 vertices 同序产出；
 * 法线补全**先于展开**、按源顶点下标累加（展开后累加只会得到面法线）。
 * 材质合法性：有 normalTexture 却缺 TANGENT → 整体失败并点名（不自动补掩盖）；
 * 缺 TANGENT 的其余情况按 UV 累加生成并 warn（判据 → resolveVertexTangents）。
 * @return 错误描述（空 = 成功；调用方整体失败）
 */
static std::string expandPrimitive(const tinygltf::Model& gltf, const std::string& path,
	int meshIndex, int primIndex, const tinygltf::Primitive& prim, int nodeIndex,
	const std::vector<Skeleton>& skeletons, GltfPrimitive& out) {
	std::vector<float> pos, nrm, uv, tan, tanW;
	bool hasTangent = false, hasNormal = false;
	if (const std::string attrErr = readVertexAttributes(gltf, meshIndex, prim, pos, nrm, uv,
		tan, tanW, out.hasUv, hasTangent, hasNormal); !attrErr.empty())
		return attrErr;
	if (!hasTangent && prim.material >= 0 && prim.material < static_cast<int>(gltf.materials.size())
		&& gltf.materials[static_cast<size_t>(prim.material)].normalTexture.index >= 0) {
		return fmt::format("material '{}' provides a normal texture but primitive has no TANGENT "
			"(mesh {}): 切线基是法线贴图的前提，请导出切线或去掉法线贴图",
			gltf.materials[static_cast<size_t>(prim.material)].name, meshIndex);
	}
	const uint32_t vertexCount = static_cast<uint32_t>(pos.size() / 3);
	std::vector<uint32_t> indices;
	if (const std::string idxErr = resolvePrimitiveIndices(gltf, meshIndex, prim, vertexCount, indices); !idxErr.empty())
		return idxErr;
	const std::vector<glm::vec3> srcPos = toVec3(pos);
	// 光追索引化 BLAS 的源几何：仅当原始顶点比去索引展开少时保留（否则索引 buffer 只是白加）。
	// 顺序与去索引展开完全同源（indices 逐三展开），doubleSided 背面副本只进 vertices、不进这里。
	if (srcPos.size() < indices.size()) { out.blasPositions = srcPos; out.blasIndices = indices; }
	ensureSourceNormals(path, meshIndex, primIndex, srcPos, indices, nrm, hasNormal);
	// 切线：烘焙属性逐位原样；缺失按 UV 累加（退化才 Frisvad）。
	const std::vector<glm::vec3> tangents = resolveSourceTangents(path, meshIndex, primIndex,
		srcPos, nrm, uv, tan, indices, hasTangent, out.hasUv);
	auto skin = parsePrimitiveSkin(gltf, meshIndex, prim, nodeIndex, skeletons, vertexCount, indices);
	if (!skin) return skin.error();
	out.skinIndex = skin->skinIndex;
	out.joints = std::move(skin->joints);
	out.weights = std::move(skin->weights);
	out.vertices.reserve(indices.size());
	for (uint32_t idx : indices) {
		ModelVertex v;
		v.position = glm::vec3(pos[idx * 3 + 0], pos[idx * 3 + 1], pos[idx * 3 + 2]);
		v.normal = glm::vec3(nrm[idx * 3 + 0], nrm[idx * 3 + 1], nrm[idx * 3 + 2]);
		v.uv = glm::vec2(uv[idx * 2 + 0], uv[idx * 2 + 1]);
		out.vertices.push_back(v);
	}
	fillTangents(out, indices, uv, tangents, tanW, hasTangent, out.hasUv);
	out.triangleCount = static_cast<uint32_t>(indices.size() / 3);
	return {};
}

/**
 * Phase 8 C2：doubleSided 背面副本复制——每三角形追加一份绕序翻转（b/c 交换）+
 * 法线取反的拷贝：背面剔除下"背面"由翻转前片可见、法线已预取反，光照天然正确；
 * 动态 cull 状态零改动（盲执行器 / DGC 捕获 / cull 候选路径全不知情），
 * 与 scene.slang frontFace 翻向互补冗余（剔除开时后者恒 false）。
 * 代价 = doubleSided primitive 顶点数据 ×2（叶片量级，可忽略）。
 */
static void duplicateForDoubleSided(GltfPrimitive& prim) {
	const size_t tris = prim.vertices.size() / 3;
	if (tris == 0)
		return;
	// BLAS 只取前 tris 个原始三角形（背面副本对 ray query 是纯膨胀，见 GltfPrimitive::frontTriangleCount）。
	prim.frontTriangleCount = static_cast<uint32_t>(tris);
	// 蒙皮平行数组必须与 vertices 保持等长同序（背面副本继承源顶点的关节/权重）。
	if (!prim.joints.empty()) {
		prim.joints.reserve(prim.joints.size() + tris * 3);
		prim.weights.reserve(prim.weights.size() + tris * 3);
	}
	prim.vertices.reserve(prim.vertices.size() + tris * 3);
	for (size_t t = 0; t < tris; ++t) {
		const ModelVertex a = prim.vertices[t * 3 + 0];
		const ModelVertex b = prim.vertices[t * 3 + 1];
		const ModelVertex c = prim.vertices[t * 3 + 2];
		// tangent：xyz 保持（切线方向与正/背面无关），手性 w 翻转（绕序反 = 镜像 UV 面，
		// 副切线 B = cross(N,T)·w 须随翻转后的面重新自洽）
		prim.vertices.push_back({a.position, -a.normal, a.uv, glm::vec4(a.tangent.x, a.tangent.y, a.tangent.z, -a.tangent.w)});
		prim.vertices.push_back({c.position, -c.normal, c.uv, glm::vec4(c.tangent.x, c.tangent.y, c.tangent.z, -c.tangent.w)});
		prim.vertices.push_back({b.position, -b.normal, b.uv, glm::vec4(b.tangent.x, b.tangent.y, b.tangent.z, -b.tangent.w)});
		if (!prim.joints.empty()) {
			prim.joints.push_back(prim.joints[t * 3 + 0]);
			prim.joints.push_back(prim.joints[t * 3 + 2]);
			prim.joints.push_back(prim.joints[t * 3 + 1]);
			prim.weights.push_back(prim.weights[t * 3 + 0]);
			prim.weights.push_back(prim.weights[t * 3 + 2]);
			prim.weights.push_back(prim.weights[t * 3 + 1]);
		}
	}
	prim.triangleCount += static_cast<uint32_t>(tris);
}

/**
 * 纹理源数据收集（Phase 3）：buffer 0 原始数据 move 出（零拷贝，几何已拷入 vertices），
 * image span 以此为宿主；仅支持单 buffer（glb / 单外部 buffer），多 buffer .gltf 的
 * image 留空 span（不支持，调用方按无纹理处理）。
 * @param gltf 已加载的 tinygltf 模型
 * @param model 输出模型（填 bufferData/images）
 */
static void collectImages(const tinygltf::Model& gltf, GltfModel& model) {
	if (!gltf.buffers.empty())
		model.bufferData = std::move(gltf.buffers[0].data);
	for (size_t ii = 0; ii < gltf.images.size(); ++ii) {
		GltfImage img;
		img.mimeType = gltf.images[ii].mimeType;
		const int bvIndex = gltf.images[ii].bufferView;
		if (bvIndex >= 0 && bvIndex < static_cast<int>(gltf.bufferViews.size()) &&
			gltf.bufferViews[bvIndex].buffer == 0 && !model.bufferData.empty()) {
			const auto& bv = gltf.bufferViews[bvIndex];
			const size_t offset = bv.byteOffset;
			if (offset + bv.byteLength <= model.bufferData.size())
				img.data = std::span<const uint8_t>(model.bufferData.data() + offset, bv.byteLength);
		}
		model.images.push_back(std::move(img));
	}
}

/**
 * 包围球（保守界）：center = 点集质心（按迭代序逐点累加再除 count），radius = 质心到最远点
 * 距离（同序逐点重算距离取 max）。浮点累加序 = range 迭代序，调用方须保证与旧实现顺序一致
 *（浮点加法不满足结合律）。空点集 → {0,0}（与 BoundingSphere 默认等价）。
 * @param pts glm::vec3 点范围（可多趟迭代）
 */
template <typename Range>
static BoundingSphere enclosingSphere(Range&& pts) {
	BoundingSphere sphere;
	uint32_t count = 0;
	for (const glm::vec3& p : pts) { sphere.center += p; ++count; }
	if (count == 0) return sphere;
	sphere.center /= static_cast<float>(count);
	for (const glm::vec3& p : pts)
		sphere.radius = std::max(sphere.radius, glm::length(p - sphere.center));
	return sphere;
}

/**
 * 包围球计算：逐图元节点局部球（over raw vertices.position，**不含 nodeWorld**——
 * registerScene 存 CullSphere，render_list 每帧 modelMatrix 变换后测视锥）+ 全模型世界
 * 聚合球（center = 全部顶点世界坐标质心，radius = 质心到最远顶点距离，保守界）。
 * 两球同一 enclosingSphere 算法：世界版用 views::transform（nodeWorld 变换）+ views::join
 * 组点视图，迭代序 = primitive 序 → 顶点序，与原嵌套循环逐点一致。
 * @param model 输出模型（填 per-primitive bounds + 整体 bounds）
 */
static void computeBounds(GltfModel& model) {
	for (auto& p : model.primitives) {
		if (p.vertices.empty())
			continue;
		p.bounds = enclosingSphere(p.vertices | std::views::transform(
			[](const ModelVertex& v) { return v.position; }));
	}
	auto worldPoints = model.primitives
		| std::views::transform([](const GltfPrimitive& p) {
			return p.vertices | std::views::transform([&p](const ModelVertex& v) {
				return glm::vec3(p.nodeWorld * glm::vec4(v.position, 1.0f));
			});
		})
		| std::views::join;
	model.bounds = enclosingSphere(worldPoints);  // 空点集 → {0,0}（= 默认，与原 totalVertices>0 守卫等价）
	// 同一份世界顶点的精确 AABB（sidecar `asset.aabb` 的实得侧；与 bounds 同一空间）。
	bool any = false;
	Aabb3 box{};
	for (const auto& p : model.primitives) {
		for (const auto& v : p.vertices) {
			const auto w = glm::vec3(p.nodeWorld * glm::vec4(v.position, 1.0f));
			const glm::dvec3 wd{w};
			if (!any) {
				box.min = box.max = wd;
				any = true;
			} else {
				box.min = glm::min(box.min, wd);
				box.max = glm::max(box.max, wd);
			}
		}
	}
	model.aabb = any ? std::optional<Aabb3>{box} : std::nullopt;
}

/**
 * 展开单个 glTF primitive 为一个 GltfPrimitive：nodeWorld 取首个所属 node（同 mesh 多 node
 * 的实例化暂取首个，无 node → identity + warn），再填材质字段 + 去索引几何展开。
 * @return 错误描述（空 = 成功）
 */
static std::string expandMeshPrimitive(const tinygltf::Model& gltf, const std::string& path,
	size_t meshIndex, size_t primIndex, const tinygltf::Primitive& prim, int nodeIndex,
	const std::vector<glm::mat4>& nodeWorlds, const std::vector<Skeleton>& skeletons,
	GltfPrimitive& out) {
	// 所属 node 世界矩阵（取首个引用该 mesh 的 node；同 mesh 多 node 的实例化
	// 暂取首个，无 node → identity，见 struct 注释）
	if (nodeIndex >= 0) {
		out.nodeWorld = nodeWorlds[nodeIndex];
		// 节点 extras 可见性元数据（中性资产事实；字段坏只回落 + warn，不整体失败）。
		// 已知限制同 nodeWorld：同 mesh 多 node 实例化时只读首个 node 的 extras。
		out.visibility = parseNodeVisibility(gltf.nodes[nodeIndex], nodeIndex);
	} else if (auto* logger = KDXLogger::getInstance()) {
		logger->warn("glTF: mesh {} has no owning node, nodeWorld defaults to identity", meshIndex);
	}
	fillMaterialFields(gltf, prim.material, out);
	return expandPrimitive(gltf, path, static_cast<int>(meshIndex), static_cast<int>(primIndex),
		prim, nodeIndex, skeletons, out);
}

/** P1 元数据计数累加器（logMetadataSummary 的逐图元半边；拆开 = 认知复杂度预算）。 */
struct MetadataCounts {
	uint32_t transmission = 0, ior = 0, clearcoat = 0, sheen = 0;
	uint32_t clampSampler = 0, hideable = 0, visibilityGroups = 0;
	std::set<std::string> hideGroupNames;
	/** 累加一个图元（每个条件一条，互不嵌套）。 */
	void add(const GltfPrimitive& p) {
		if (p.materialExtensions.transmission > 0.0f) transmission++;
		if (p.materialExtensions.ior != 1.5f) ior++;
		if (p.materialExtensions.clearcoat > 0.0f) clearcoat++;
		if (p.materialExtensions.sheenColor != glm::vec3(0.0f)) sheen++;
		if (prefersClampToEdgeSampler(p)) clampSampler++;
		if (p.visibility.hideable) hideable++;
		if (!p.visibility.hideGroup.empty()) {
			visibilityGroups++;
			hideGroupNames.insert(p.visibility.hideGroup);
		}
	}
	/** @return 是否有任何一项非零（零 = 不打印，出厂老资产零新增日志）。 */
	bool any() const {
		return transmission + ior + clearcoat + sheen + clampSampler + hideable
			+ visibilityGroups > 0;
	}
};

/**
 * P1 元数据证据行（只统计、只在非零时打印）：扩展参数 / 采样器槽需求 / 可见性组。
 * 拆出独立函数 = 认知复杂度预算（logLoadSummary 加这段实测 22 > 15）。
 */
static void logMetadataSummary(KDXLogger* logger, const std::string& path, const GltfModel& model) {
	MetadataCounts c;
	for (const auto& p : model.primitives)
		c.add(p);
	if (!c.any())
		return;
	logger->info("glTF metadata ({}): transmission={} ior!=1.5={} clearcoat={} sheen={} "
		"clampSampler={} hideable={} visibilityGroups={} ({} distinct names)",
		path, c.transmission, c.ior, c.clearcoat, c.sheen, c.clampSampler, c.hideable,
		c.visibilityGroups, c.hideGroupNames.size());
}

/** 加载成功后的统计日志：逐 primitive 汇总纹理/法线/ORM 计数 + 骨架/动画数 + 总顶点数。 */
static void logLoadSummary(KDXLogger* logger, const std::string& path, const GltfModel& model) {
	uint32_t texturedPrims = 0, normalPrims = 0, ormPrims = 0, totalVertices = 0;
	for (const auto& p : model.primitives) {
		if (p.baseColorTextureIndex >= 0) texturedPrims++;
		if (p.normalTextureIndex >= 0) normalPrims++;
		if (p.metallicRoughnessTextureIndex >= 0) ormPrims++;
		totalVertices += static_cast<uint32_t>(p.vertices.size());
	}
	logger->info("glTF loaded ({}): {} primitives ({} textured / {} normal / {} orm), {} images, "
		"{} vertices (de-indexed), {} skeletons / {} animation clips "
		"({} unsupported channels skipped / {} empty clips dropped); "
		"bounds center=({}, {}, {}) radius={:.2f}; "
		"aabb min=({:.4f}, {:.4f}, {:.4f}) max=({:.4f}, {:.4f}, {:.4f})",
		path, model.primitives.size(), texturedPrims, normalPrims, ormPrims,
		model.images.size(), totalVertices, model.skeletons.size(), model.animations.size(),
		model.skippedAnimationChannels, model.droppedAnimationClips,
		model.bounds.center.x, model.bounds.center.y, model.bounds.center.z,
		model.bounds.radius,
		model.aabb ? model.aabb->min.x : 0.0, model.aabb ? model.aabb->min.y : 0.0,
		model.aabb ? model.aabb->min.z : 0.0, model.aabb ? model.aabb->max.x : 0.0,
		model.aabb ? model.aabb->max.y : 0.0, model.aabb ? model.aabb->max.z : 0.0);
	logMetadataSummary(logger, path, model);
}

/**
 * 把解析产物的节点图/骨架/动画搬进 model，并把"跳过通道 / 丢空 clip"逐条 warn 点名。
 * 拆的判据 = 生命周期阶段：这是**解析结果落库 + 观测**那一拍，与下面的几何展开/包围球
 * 无关；拆分同时把 loadGltfModel 的认知复杂度从 21 降回阈值内。
 */
static void applyParsedRig(GltfModel& model, ParsedAssetData& rig, KDXLogger* logger,
	const std::string& path) {
	model.skippedAnimationChannels = static_cast<uint32_t>(rig.skips.skippedChannels.size());
	model.droppedAnimationClips = static_cast<uint32_t>(rig.skips.droppedClips.size());
	if (logger) {
		for (const auto& msg : rig.skips.skippedChannels) logger->warn("glTF ({}): {}", path, msg);
		for (const auto& msg : rig.skips.droppedClips) logger->warn("glTF ({}): {}", path, msg);
		// B 批 rest TRS：`matrix` 节点装载期分解一次的点名 warn（不影响 A 批两条计数）
		for (const auto& msg : rig.skips.decomposedMatrixNodes) logger->warn("glTF ({}): {}", path, msg);
	}
	model.nodes = std::move(rig.nodes);
	model.skeletons = std::move(rig.skeletons);
	model.animations = std::move(rig.animations);
}

/**
 * 加载 glTF / glTF-Binary（实现体，语义/契约见接口声明）：每个 mesh 的每个
 * primitive 展开为一个 GltfPrimitive；节点世界矩阵经层级 TRS + 父链合成
 *（迭代加深求解 + 环防御）。
 */
std::expected<GltfModel, Error> loadGltfModel(const std::string& path) {
	auto* logger = KDXLogger::getInstance();

	tinygltf::Model gltf;
	std::string err, warn;
	tinygltf::TinyGLTF gltfLoader;  // v3 的类名（v2 叫 Loader）
	// NO_STB_IMAGE 下默认 loader = nullptr：带 bufferView 的 image 会报
	// "No LoadImageData callback specified"。本项目不让 tinygltf 解像素（纹理走
	// bufferView 原始字节 → texture_pool），注册 no-op loader 满足契约（v2 的
	// resolve_image_dependencies=false 参数在 v3 已移除，此为等价替代）
	gltfLoader.SetImageLoader([](tinygltf::Image*, const int, std::string*, std::string*,
		int, int, const unsigned char*, int, void*) { return true; }, nullptr);
	if (!gltfLoader.LoadBinaryFromFile(&gltf, &err, &warn, path)) {
		return std::unexpected(Error{ErrorCode::GltfLoadFailed,
			fmt::format("glTF load failed ({}): {}", path, err)});
	}
	if (!warn.empty() && logger) logger->warn("glTF ({})", warn);
	if (gltf.meshes.empty()) {
		return std::unexpected(Error{ErrorCode::GltfLoadFailed, fmt::format("glTF has no meshes: {}", path)});
	}

	GltfModel model;
	// 骨骼动画 A 批：节点图 + 骨架 + 动画一次解析（skin/通道结构畸形 = 整体失败）。
	auto rig = parseAnimationData(gltf);
	if (!rig)
		return std::unexpected(Error{ErrorCode::GltfLoadFailed,
			fmt::format("glTF ({}): {}", path, rig.error())});
	// 未知 path / 插值只跳过单条通道（或丢掉跳空的 clip），逐条 warn 点名 + 计数可断言。
	applyParsedRig(model, *rig, logger, path);
	const auto nodeWorlds = resolveNodeWorlds(gltf);
	const auto meshToNode = buildMeshToNode(gltf);
	for (size_t mi = 0; mi < gltf.meshes.size(); ++mi) {
		for (size_t pi = 0; pi < gltf.meshes[mi].primitives.size(); ++pi) {
			const auto& prim = gltf.meshes[mi].primitives[pi];
			GltfPrimitive out;
			const std::string primErr = expandMeshPrimitive(gltf, path, mi, pi, prim,
				meshToNode[mi], nodeWorlds, model.skeletons, out);
			if (!primErr.empty())
				return std::unexpected(Error{ErrorCode::GltfLoadFailed, fmt::format("glTF: {}", primErr)});
			if (out.doubleSided)  // Phase 8 C2：双面 = 背面副本（见 duplicateForDoubleSided）
				duplicateForDoubleSided(out);
			model.primitives.push_back(std::move(out));
		}
	}
	collectImages(gltf, model);
	computeBounds(model);

	if (logger) logLoadSummary(logger, path, model);
	return model;
}

}  // namespace Knodax
