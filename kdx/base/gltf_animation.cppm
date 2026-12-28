module;
// tinygltf 的头只在本模块 GMF；NO_STB 两枚宏必须与 gltf_loader_impl.cppm 一致（两 TU
// 对同一份头必须同配置，否则 ODR）。本模块不让 tinygltf 解像素，image loader 由
// gltf_loader_impl 注册。
#define TINYGLTF_NO_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include <tiny_gltf.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>  // localTransform：translate / scale
#include <glm/gtc/quaternion.hpp>        // node.rotation（xyzw）→ mat4_cast
#include <glm/gtc/type_ptr.hpp>          // node.matrix（列主序）→ make_mat4
export module gltf_animation;

import kdxstd;
import gltf_skin;

namespace Knodax {

/**
 * 骨骼动画 A 批（docs/骨骼动画_plan.md §3 A）—— **tinygltf 侧的骨架/动画解码**。
 *
 * 拆的判据 = 输入输出类型 + 生命周期阶段：
 *   本模块吃 tinygltf 的字节流（accessor / skin / animation），吐 gltf_skin 的纯值；
 *   gltf_loader_impl 只做几何展开 + 材质 + 包围球 + 编排。
 * 不产 ModelVertex、不碰 schema、不碰渲染路径（A 批 joints/weights 是平行数组）。
 * 拆前 gltf_loader_impl 实测 413 代码行（500 上限），新增解析不能压进它。
 *
 * ⚠ **兼容性口径**：A 批之前 loader 完全忽略 animations。因此未知 path（morph 的
 * `weights` / `KHR_animation_pointer` 的 `pointer`）与未知插值串只**跳过该条通道**并
 * 返回一条点名 warn（经 `AnimationSkipReport` → GltfModel 计数），不把整份资产判失败；
 * 整段被跳空则丢掉该 clip。CUBICSPLINE 照常接受（3× values），采样支持由 B 批决定。
 */

/** accessor 元素流定位（供本模块各 reader 共用，与 gltf_loader_impl 使用同一实现）。 */
struct AccessorStream {
	const unsigned char* base;
	size_t stride;
	size_t count;
	size_t elemSize;
};

/**
 * 定位 accessor 元素流：校验 accessor/bufferView/buffer 下标与 count，按调用方判定的
 * elemSize 算 stride 与 required 并核对数据长度；类型合法性留调用方。
 * @return nullopt = 任一环不满足（下标越界/elemSize 非法/count 为 0/数据不足）
 */
export std::optional<AccessorStream> locateAccessorStream(const tinygltf::Model& gltf,
	int accIndex, size_t elemSize) {
	if (accIndex < 0 || accIndex >= static_cast<int>(gltf.accessors.size())) return std::nullopt;
	const auto& acc = gltf.accessors[accIndex];
	if (elemSize == 0 || acc.count == 0) return std::nullopt;
	if (acc.bufferView < 0 || acc.bufferView >= static_cast<int>(gltf.bufferViews.size())) return std::nullopt;
	const auto& bv = gltf.bufferViews[acc.bufferView];
	if (bv.buffer < 0 || bv.buffer >= static_cast<int>(gltf.buffers.size())) return std::nullopt;
	const auto& data = gltf.buffers[bv.buffer].data;
	const size_t stride = bv.byteStride ? bv.byteStride : elemSize;
	const size_t required = bv.byteOffset + acc.byteOffset +
		(static_cast<size_t>(acc.count) - 1) * stride + elemSize;
	if (data.size() < required) return std::nullopt;
	return AccessorStream{data.data() + bv.byteOffset + acc.byteOffset, stride,
		static_cast<size_t>(acc.count), elemSize};
}

/** 三个 double（translation/scale）→ glm::vec3（逐项 static_cast<float>）。 */
export glm::vec3 vec3FromDoubles(const std::vector<double>& v) {
	return glm::vec3(static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]));
}

/**
 * 节点局部矩阵：node.matrix（列主序，若有 16 元素）否则 T·R·S 合成
 *（rotation 是 glTF xyzw → glm quat(w,x,y,z)；缺失分量跳过对应变换）。
 * 由 gltf_loader_impl 的 nodeWorld 求解与本模块的 restLocal 共用（单一来源）。
 */
export glm::mat4 localTransform(const tinygltf::Node& nd) {
	if (nd.matrix.size() == 16)
		// 🔴 `nd.matrix` 是 `std::vector<double>`，而 `glm::make_mat4` 按指针类型推导 ⟹
		// 返回 `mat4x4<double>` 再收窄成 `glm::mat4`。收窄必须**显式写出来**（债-147：
		// `GLM_FORCE_EXPLICIT_CTOR` 抓到的唯一一处非绝对层静默收窄）；数值与旧版逐位相同。
		return glm::mat4(glm::make_mat4(nd.matrix.data()));
	glm::mat4 m(1.0f);
	if (nd.translation.size() == 3)
		m = glm::translate(m, vec3FromDoubles(nd.translation));
	if (nd.rotation.size() == 4)
		m = m * glm::mat4_cast(glm::quat(static_cast<float>(nd.rotation[3]),
			static_cast<float>(nd.rotation[0]), static_cast<float>(nd.rotation[1]),
			static_cast<float>(nd.rotation[2])));
	if (nd.scale.size() == 3)
		m = glm::scale(m, vec3FromDoubles(nd.scale));
	return m;
}

/** node 层级 → parent 数组（首见父；越界 child 忽略；parents 预置 -1）。 */
export std::vector<int> collectNodeParents(const tinygltf::Model& gltf) {
	std::vector<int> parent(gltf.nodes.size(), -1);
	for (size_t ni = 0; ni < gltf.nodes.size(); ++ni)
		for (int child : gltf.nodes[ni].children)
			if (child >= 0 && child < static_cast<int>(parent.size()))
				parent[child] = static_cast<int>(ni);
	return parent;
}

/**
 * node 的 rest TRS 三值（glTF (x,y,z,w) / (x,y,z,0) 口径，B 批采样"未覆盖分量保留 rest"用）。
 * TRS 节点直接抄原值；`matrix` 节点**装载期分解一次**（glTF matrix 必为仿射无剪切）：
 * T = 平移列，S = 三列长度，R = 列归一化后 quat_cast；点名 warn 写进 matrixWarns 由 loader 出声。
 * 为什么不在采样时每次分解 restLocal：~1e-7 漂移会让绑定姿态的 world·inverseBind 不严格单位阵。
 */
static void nodeRestTrs(const tinygltf::Node& nd, int nodeIndex,
	glm::vec4& T, glm::vec4& R, glm::vec4& S, std::vector<std::string>* matrixWarns) {
	if (nd.matrix.size() != 16) {
		T = (nd.translation.size() == 3)
			? glm::vec4(vec3FromDoubles(nd.translation), 0.0f) : glm::vec4(0.0f);
		R = (nd.rotation.size() == 4)
			? glm::vec4(static_cast<float>(nd.rotation[0]), static_cast<float>(nd.rotation[1]),
				static_cast<float>(nd.rotation[2]), static_cast<float>(nd.rotation[3]))
			: glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		S = (nd.scale.size() == 3)
			? glm::vec4(vec3FromDoubles(nd.scale), 0.0f) : glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
		return;
	}
	if (matrixWarns)
		matrixWarns->push_back(std::string("node ") + std::to_string(nodeIndex) +
			" uses matrix — decomposed to rest TRS once (channels rebuild T·R·S)");
	const glm::mat4 m = localTransform(nd);
	T = glm::vec4(m[3][0], m[3][1], m[3][2], 0.0f);
	const glm::vec3 cols[3] = {
		glm::vec3(m[0][0], m[0][1], m[0][2]),
		glm::vec3(m[1][0], m[1][1], m[1][2]),
		glm::vec3(m[2][0], m[2][1], m[2][2])};
	glm::vec3 sv;
	for (int i = 0; i < 3; ++i) {
		sv[i] = glm::length(cols[i]);
		if (!(sv[i] > 1e-12f)) sv[i] = 1.0f;  // 零尺度列：旋转列回落单位向量
	}
	const glm::quat q = glm::quat_cast(glm::mat3(cols[0] / sv[0], cols[1] / sv[1], cols[2] / sv[2]));
	R = glm::vec4(q.x, q.y, q.z, q.w);
	S = glm::vec4(sv, 0.0f);
}

/** 全节点图的 rest 形态（绑定姿态）：parents + restLocal + names + rest TRS，逐 node 同序。 */
export GltfNodeGraph parseNodeGraph(const tinygltf::Model& gltf,
	std::vector<std::string>* matrixWarns = nullptr) {
	GltfNodeGraph graph;
	graph.parents = collectNodeParents(gltf);
	const size_t n = gltf.nodes.size();
	graph.restLocal.resize(n);
	graph.names.resize(n);
	graph.restTranslation.assign(n, glm::vec4(0.0f));
	graph.restRotation.assign(n, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
	graph.restScale.assign(n, glm::vec4(1.0f, 1.0f, 1.0f, 0.0f));
	for (size_t ni = 0; ni < n; ++ni) {
		graph.restLocal[ni] = localTransform(gltf.nodes[ni]);
		graph.names[ni] = gltf.nodes[ni].name;
		nodeRestTrs(gltf.nodes[ni], static_cast<int>(ni), graph.restTranslation[ni],
			graph.restRotation[ni], graph.restScale[ni], matrixWarns);
	}
	return graph;
}

/**
 * FLOAT accessor → 逐元素 float 流（用于动画 input/output）。
 * @param expectedType TINYGLTF_TYPE_SCALAR / VEC3 / VEC4
 * @return nullopt = 类型/组件类型/数据长度任一环不满足
 */
static std::optional<std::vector<float>> readFloatAccessor(const tinygltf::Model& gltf,
	int accIndex, int expectedType) {
	if (accIndex < 0 || accIndex >= static_cast<int>(gltf.accessors.size())) return std::nullopt;
	const auto& acc = gltf.accessors[accIndex];
	if (acc.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT || acc.type != expectedType) return std::nullopt;
	const size_t components = expectedType == TINYGLTF_TYPE_SCALAR ? 1
		: (expectedType == TINYGLTF_TYPE_VEC3 ? 3 : 4);
	const auto stream = locateAccessorStream(gltf, accIndex, components * sizeof(float));
	if (!stream) return std::nullopt;
	std::vector<float> out(stream->count * components);
	for (size_t i = 0; i < stream->count; ++i)
		std::memcpy(out.data() + i * components, stream->base + i * stream->stride, stream->elemSize);
	return out;
}

/** inverseBindMatrices（float mat4 × jointCount）→ 逐关节 glm::mat4（列主序直接 memcpy）。 */
static std::optional<std::vector<glm::mat4>> readInverseBinds(const tinygltf::Model& gltf,
	int accIndex, size_t jointCount) {
	if (accIndex < 0 || accIndex >= static_cast<int>(gltf.accessors.size())) return std::nullopt;
	const auto& acc = gltf.accessors[accIndex];
	if (acc.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT || acc.type != TINYGLTF_TYPE_MAT4 ||
		acc.count < 0 || static_cast<size_t>(acc.count) != jointCount) return std::nullopt;
	const auto stream = locateAccessorStream(gltf, accIndex, 16 * sizeof(float));
	if (!stream) return std::nullopt;
	std::vector<glm::mat4> out(stream->count);
	for (size_t i = 0; i < stream->count; ++i)
		std::memcpy(&out[i], stream->base + i * stream->stride, sizeof(glm::mat4));
	return out;
}

/**
 * glTF 插值串 → 枚举；**未知串 = nullopt（调用方跳过该通道并 warn）**，不静默当 LINEAR。
 * CUBICSPLINE 照常接受（3× values 口径不变），采样支持与否由 B 批决定。
 */
static std::optional<AnimationInterpolation> parseInterpolation(const std::string& s) {
	if (s == "STEP") return AnimationInterpolation::Step;
	if (s == "LINEAR") return AnimationInterpolation::Linear;
	if (s == "CUBICSPLINE") return AnimationInterpolation::CubicSpline;
	return std::nullopt;
}

/** glTF path 串 → 枚举；**未知串（weights / pointer / …）= nullopt（调用方跳过 + warn）**。 */
static std::optional<AnimationPath> parsePath(const std::string& s) {
	if (s == "translation") return AnimationPath::Translation;
	if (s == "rotation") return AnimationPath::Rotation;
	if (s == "scale") return AnimationPath::Scale;
	return std::nullopt;
}

/** sampler output → vec4 值流（rotation VEC4 / 其余 VEC3 补 w=0；CUBICSPLINE 3× 计数）。 */
static std::expected<std::vector<glm::vec4>, std::string> readChannelValues(
	const tinygltf::Model& gltf, int outputAcc, AnimationPath path,
	AnimationInterpolation interp, size_t timeCount, size_t chIndex) {
	const bool rotation = path == AnimationPath::Rotation;
	const size_t components = rotation ? 4 : 3;
	const int wantType = rotation ? TINYGLTF_TYPE_VEC4 : TINYGLTF_TYPE_VEC3;
	const auto values = readFloatAccessor(gltf, outputAcc, wantType);
	if (!values)
		return std::unexpected(std::string("animation channel ") + std::to_string(chIndex) +
			": malformed sampler output (want float VEC" + std::to_string(components) + ")");
	const size_t multiplier = interp == AnimationInterpolation::CubicSpline ? 3 : 1;
	if (values->size() != timeCount * multiplier * components)
		return std::unexpected(std::string("animation channel ") + std::to_string(chIndex) +
			": output/input count mismatch");
	std::vector<glm::vec4> out(values->size() / components, glm::vec4(0.0f));
	for (size_t i = 0; i < out.size(); ++i)
		out[i] = glm::vec4((*values)[i * components + 0], (*values)[i * components + 1],
			(*values)[i * components + 2], rotation ? (*values)[i * components + 3] : 0.0f);
	return out;
}

/**
 * 一处 glTF 动画通道 → AnimationChannel。
 * 🔴 **未知 path / 未知插值 = 跳过这一条通道**（返回 nullopt 并写 skipReason 供 loader warn），
 * 不再让整份资产加载失败——A 批之前 loader 完全忽略 animations，morph 动画（`weights`）
 * 与 `KHR_animation_pointer`（`pointer`）资产都能进场景，这条兼容性不能回归。
 * 其余结构错误（node / sampler 越界、accessor 畸形、时间不单调）仍是硬失败。
 * @param skipReason 非跳过时为空；跳过时为一整行点名（动画名/通道/node/path/插值/已跳过）
 */
static std::expected<std::optional<AnimationChannel>, std::string> parseAnimationChannel(
	const tinygltf::Model& gltf, const tinygltf::Animation& anim,
	const tinygltf::AnimationChannel& src, size_t chIndex, size_t nodeCount,
	std::string& skipReason) {
	const std::string at = std::string("animation '") + anim.name + "' channel " +
		std::to_string(chIndex) + " targets node " + std::to_string(src.target_node);
	// path 先于 node 校验：pointer 通道的 target_node 可能是 -1，仍应跳过而不是误判越界。
	const auto path = parsePath(src.target_path);
	if (!path) {
		skipReason = at + " with path '" + src.target_path + "' — 已跳过 (unsupported path)";
		return std::optional<AnimationChannel>{};
	}
	AnimationChannel out;
	out.node = src.target_node;
	if (out.node < 0 || out.node >= static_cast<int>(nodeCount))
		return std::unexpected(std::string("animation channel ") + std::to_string(chIndex) +
			" targets node " + std::to_string(out.node) + " out of range [" +
			std::to_string(nodeCount) + ")");
	out.path = *path;
	if (src.sampler < 0 || src.sampler >= static_cast<int>(anim.samplers.size()))
		return std::unexpected(std::string("animation channel ") + std::to_string(chIndex) +
			" has out-of-range sampler " + std::to_string(src.sampler));
	const auto& sampler = anim.samplers[src.sampler];
	const auto interp = parseInterpolation(sampler.interpolation);
	if (!interp) {
		skipReason = at + " (path '" + src.target_path + "') with interpolation '" +
			sampler.interpolation + "' — 已跳过 (unsupported interpolation)";
		return std::optional<AnimationChannel>{};
	}
	out.interpolation = *interp;
	const auto times = readFloatAccessor(gltf, sampler.input, TINYGLTF_TYPE_SCALAR);
	if (!times)
		return std::unexpected(std::string("animation channel ") + std::to_string(chIndex) +
			": malformed sampler input (want float SCALAR)");
	out.times = *times;
	for (size_t i = 1; i < out.times.size(); ++i)
		if (out.times[i] < out.times[i - 1])
			return std::unexpected(std::string("animation channel ") + std::to_string(chIndex) +
				": sampler input times not monotonic at " + std::to_string(i));
	auto values = readChannelValues(gltf, sampler.output, out.path, out.interpolation,
		out.times.size(), chIndex);
	if (!values) return std::unexpected(values.error());
	out.values = std::move(*values);
	return std::optional<AnimationChannel>(std::move(out));
}

/** models 的全部 skin → Skeleton[]（joint node 下标、inverseBind、名字、skeleton root）。 */
static std::expected<std::vector<Skeleton>, std::string> parseSkeletons(const tinygltf::Model& gltf) {
	std::vector<Skeleton> skeletons;
	for (size_t si = 0; si < gltf.skins.size(); ++si) {
		const auto& skin = gltf.skins[si];
		if (skin.joints.empty())
			return std::unexpected(std::string("skin ") + std::to_string(si) + " has no joints");
		Skeleton skel;
		skel.name = skin.name;
		skel.skeletonRootNode = skin.skeleton;
		if (skin.skeleton >= 0 && skin.skeleton >= static_cast<int>(gltf.nodes.size()))
			return std::unexpected(std::string("skin ") + std::to_string(si) +
				" has out-of-range skeleton node " + std::to_string(skin.skeleton));
		const auto binds = readInverseBinds(gltf, skin.inverseBindMatrices, skin.joints.size());
		if (!binds)
			return std::unexpected(std::string("skin ") + std::to_string(si) +
				": malformed inverseBindMatrices (want float MAT4 × joint count)");
		for (size_t ji = 0; ji < skin.joints.size(); ++ji) {
			const int node = skin.joints[ji];
			if (node < 0 || node >= static_cast<int>(gltf.nodes.size()))
				return std::unexpected(std::string("skin ") + std::to_string(si) +
					" joint " + std::to_string(ji) + " has out-of-range node " + std::to_string(node));
			skel.joints.push_back({node, (*binds)[ji], gltf.nodes[node].name});
		}
		skeletons.push_back(std::move(skel));
	}
	return skeletons;
}

/**
 * 被跳过的动画通道 / 被丢掉的空 clip，各一条已点名的 warn 文本（计数 = 数组长度）。
 * `decomposedMatrixNodes` = 用 `matrix` 而非 TRS 的节点在装载期分解一次的点名 warn
 *（B 批 rest TRS 单一来源；不进既有两条计数，不影响 A 批断言）。
 */
export struct AnimationSkipReport {
	std::vector<std::string> skippedChannels;
	std::vector<std::string> droppedClips;
	std::vector<std::string> decomposedMatrixNodes;
};

/** models 的全部 animation → AnimationClip[]；未知 path/插值的通道跳过并记账，空 clip 丢掉。 */
static std::expected<std::vector<AnimationClip>, std::string> parseAnimations(
	const tinygltf::Model& gltf, AnimationSkipReport& skips) {
	std::vector<AnimationClip> clips;
	for (size_t ai = 0; ai < gltf.animations.size(); ++ai) {
		const auto& anim = gltf.animations[ai];
		AnimationClip clip;
		clip.name = anim.name;
		for (size_t ci = 0; ci < anim.channels.size(); ++ci) {
			std::string skipReason;
			auto channel = parseAnimationChannel(gltf, anim, anim.channels[ci], ci,
				gltf.nodes.size(), skipReason);
			if (!channel) return std::unexpected(std::string("animation ") + std::to_string(ai) +
				" ('" + anim.name + "'): " + channel.error());
			if (!*channel) {
				skips.skippedChannels.push_back(std::move(skipReason));
				continue;
			}
			if (!(*channel)->times.empty())
				clip.duration = std::max(clip.duration, (*channel)->times.back());
			clip.channels.push_back(std::move(*channel).value());
		}
		if (clip.channels.empty()) {
			skips.droppedClips.push_back(std::string("animation '") + anim.name + "' (index " +
				std::to_string(ai) + ") dropped: all channels skipped — 已跳过整段空 clip");
			continue;
		}
		clips.push_back(std::move(clip));
	}
	return clips;
}

/** 节点图 + 骨架 + 动画一次解析（loadGltfModel 在几何展开前调用；skin/结构畸形 = 整体失败）。 */
export struct ParsedAssetData {
	GltfNodeGraph nodes;
	std::vector<Skeleton> skeletons;
	std::vector<AnimationClip> animations;
	AnimationSkipReport skips;
};
/**
 * 一次解析节点图 + 全部 skin + 全部 animation（loadGltfModel 在几何展开前调用）。
 * 未知 path / 未知插值的**单条通道**只跳过并记进 `skips`（不整份失败）；整段被跳空则丢 clip。
 * @param gltf 已加载的 tinygltf 模型
 * @return ParsedAssetData；skin 畸形 / 通道结构畸形（越界 node、sampler、坏 accessor）才 unexpected
 */
export std::expected<ParsedAssetData, std::string> parseAnimationData(const tinygltf::Model& gltf) {
	ParsedAssetData out;
	out.nodes = parseNodeGraph(gltf, &out.skips.decomposedMatrixNodes);
	auto skeletons = parseSkeletons(gltf);
	if (!skeletons) return std::unexpected(skeletons.error());
	out.skeletons = std::move(*skeletons);
	auto animations = parseAnimations(gltf, out.skips);
	if (!animations) return std::unexpected(animations.error());
	out.animations = std::move(*animations);
	return out;
}

/** 一个 primitive 的蒙皮平行数组（与去索引 vertices 等长同序）。 */
export struct PrimitiveSkinData {
	std::vector<glm::u16vec4> joints;
	std::vector<glm::u16vec4> weights;
	int skinIndex = -1;  // -1 = 非蒙皮（此时两数组为空）
};

/** 读 JOINTS_0（VEC4，5121=u8 / 5123=u16）→ 源顶点逐分量 uint32。 */
static std::optional<std::vector<std::array<uint32_t, 4>>> readJoints(const tinygltf::Model& gltf,
	int accIndex) {
	if (accIndex < 0 || accIndex >= static_cast<int>(gltf.accessors.size())) return std::nullopt;
	const auto& acc = gltf.accessors[accIndex];
	if (acc.type != TINYGLTF_TYPE_VEC4) return std::nullopt;
	size_t compSize = 0;
	if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE) compSize = 1;
	else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) compSize = 2;
	else return std::nullopt;
	const auto stream = locateAccessorStream(gltf, accIndex, compSize * 4);
	if (!stream) return std::nullopt;
	std::vector<std::array<uint32_t, 4>> out(stream->count);
	for (size_t i = 0; i < stream->count; ++i) {
		const unsigned char* p = stream->base + i * stream->stride;
		for (size_t k = 0; k < 4; ++k) {
			if (compSize == 1) out[i][k] = p[k];
			else { uint16_t u; std::memcpy(&u, p + k * 2, 2); out[i][k] = u; }
		}
	}
	return out;
}

/** WEIGHTS_0 单分量解码（float / normalized u8 / normalized u16 三档，拆出降嵌套）。 */
static double weightComponent(const unsigned char* p, size_t k, bool isFloat, bool isU8) {
	if (isFloat) {
		float f;
		std::memcpy(&f, p + k * 4, 4);
		return f;
	}
	if (isU8) return static_cast<double>(p[k]) / 255.0;
	uint16_t u;
	std::memcpy(&u, p + k * 2, 2);
	return static_cast<double>(u) / 65535.0;
}

/** 读 WEIGHTS_0（VEC4；5126=float / 5121|5123 须 normalized）→ 源顶点逐分量 double。 */
static std::optional<std::vector<std::array<double, 4>>> readWeights(const tinygltf::Model& gltf,
	int accIndex) {
	if (accIndex < 0 || accIndex >= static_cast<int>(gltf.accessors.size())) return std::nullopt;
	const auto& acc = gltf.accessors[accIndex];
	if (acc.type != TINYGLTF_TYPE_VEC4) return std::nullopt;
	const bool isFloat = acc.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT;
	const bool isU8 = acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE;
	const bool isU16 = acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT;
	if (!isFloat && !isU8 && !isU16) return std::nullopt;
	if (!isFloat && !acc.normalized) return std::nullopt;  // 整数权重必须归一化
	const size_t compSize = isFloat ? 4 : (isU8 ? 1 : 2);
	const auto stream = locateAccessorStream(gltf, accIndex, compSize * 4);
	if (!stream) return std::nullopt;
	std::vector<std::array<double, 4>> out(stream->count);
	for (size_t i = 0; i < stream->count; ++i) {
		const unsigned char* p = stream->base + i * stream->stride;
		for (size_t k = 0; k < 4; ++k)
			out[i][k] = weightComponent(p, k, isFloat, isU8);
	}
	return out;
}

/** skin 下标解析 + JOINTS/WEIGHTS 在场性校验（-1 = 合法的非蒙皮 primitive）。 */
static std::expected<int, std::string> resolveSkinIndex(const tinygltf::Model& gltf,
	int meshIndex, const tinygltf::Primitive& prim, int nodeIndex,
	const std::vector<Skeleton>& skeletons, bool hasJ, bool hasW) {
	const std::string at = std::string("mesh ") + std::to_string(meshIndex) + " (node " +
		std::to_string(nodeIndex) + ")";
	if (prim.attributes.count("JOINTS_1") || prim.attributes.count("WEIGHTS_1"))
		return std::unexpected(at + ": >4 influences (JOINTS_1/WEIGHTS_1) are not supported");
	if (!hasJ && !hasW) {
		const int skin = (nodeIndex >= 0 && nodeIndex < static_cast<int>(gltf.nodes.size()))
			? gltf.nodes[nodeIndex].skin : -1;
		if (skin >= 0)
			return std::unexpected(at + " references skin " + std::to_string(skin) +
				" but has no JOINTS_0/WEIGHTS_0");
		return -1;
	}
	if (!hasJ || !hasW)
		return std::unexpected(at + ": JOINTS_0 and WEIGHTS_0 must both be present");
	const int skin = (nodeIndex >= 0 && nodeIndex < static_cast<int>(gltf.nodes.size()))
		? gltf.nodes[nodeIndex].skin : -1;
	if (skin < 0 || skin >= static_cast<int>(skeletons.size()))
		return std::unexpected(at + " references invalid skin " + std::to_string(skin));
	return skin;
}

/** 源顶点蒙皮流 → 去索引展开的平行数组（逐元素解码 + 越界/零和点名失败）。 */
static std::expected<PrimitiveSkinData, std::string> expandSkinArrays(
	const std::vector<std::array<uint32_t, 4>>& joints,
	const std::vector<std::array<double, 4>>& weights, uint32_t vertexCount,
	const std::vector<uint32_t>& indices, uint32_t jointCount, int skin, int meshIndex) {
	const std::string at = std::string("mesh ") + std::to_string(meshIndex);
	if (joints.size() != vertexCount || weights.size() != vertexCount)
		return std::unexpected(at + ": JOINTS_0/WEIGHTS_0 vertex count differs from POSITION");
	PrimitiveSkinData out;
	out.skinIndex = skin;
	out.joints.resize(indices.size());
	out.weights.resize(indices.size());
	for (size_t i = 0; i < indices.size(); ++i) {
		if (indices[i] >= vertexCount)
			return std::unexpected(at + ": index " + std::to_string(indices[i]) +
				" out of range in skin arrays");
		auto decoded = decodeSkinVertex(joints[indices[i]], weights[indices[i]], jointCount);
		if (!decoded)
			return std::unexpected(at + " vertex " + std::to_string(indices[i]) + ": " + decoded.error());
		out.joints[i] = decoded->joints;
		out.weights[i] = decoded->weights;
	}
	return out;
}

/**
 * primitive 的蒙皮数据解析：node.skin → skinIndex；JOINTS_0/WEIGHTS_0 按源顶点解码，
 * 再按 indices **去索引展开**（与 GltfPrimitive::vertices 同序等长）。
 * 失败面：JOINTS_1/WEIGHTS_1（>4 influences）、skin 下标不存在、缺 JOINTS_0/WEIGHTS_0、
 * accessor 畸形、权重全 0、jointIndex 越界——全部点名，不静默截断/clamp。
 */
export std::expected<PrimitiveSkinData, std::string> parsePrimitiveSkin(const tinygltf::Model& gltf,
	int meshIndex, const tinygltf::Primitive& prim, int nodeIndex,
	const std::vector<Skeleton>& skeletons, uint32_t vertexCount,
	const std::vector<uint32_t>& indices) {
	const bool hasJ = prim.attributes.count("JOINTS_0") > 0;
	const bool hasW = prim.attributes.count("WEIGHTS_0") > 0;
	auto skin = resolveSkinIndex(gltf, meshIndex, prim, nodeIndex, skeletons, hasJ, hasW);
	if (!skin) return std::unexpected(skin.error());
	if (*skin < 0) return PrimitiveSkinData{};  // 非蒙皮：空平行数组
	const std::string at = std::string("mesh ") + std::to_string(meshIndex);
	const auto jIt = prim.attributes.find("JOINTS_0");
	const auto wIt = prim.attributes.find("WEIGHTS_0");
	const auto joints = readJoints(gltf, jIt->second);
	if (!joints) return std::unexpected(at + ": malformed JOINTS_0 (want u8/u16 VEC4)");
	const auto weights = readWeights(gltf, wIt->second);
	if (!weights) return std::unexpected(at + ": malformed WEIGHTS_0 (want float VEC4 or normalized u8/u16 VEC4)");
	const uint32_t jointCount = static_cast<uint32_t>(skeletons[*skin].joints.size());
	return expandSkinArrays(*joints, *weights, vertexCount, indices, jointCount, *skin, meshIndex);
}

}  // namespace Knodax
