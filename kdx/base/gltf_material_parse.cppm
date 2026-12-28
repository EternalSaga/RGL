module;
// tinygltf 的头只在本模块 GMF；NO_STB 两枚宏必须与 gltf_loader_impl.cppm 一致（两 TU 对
// 同一份头必须同配置，否则 ODR）。本模块不让 tinygltf 解像素。
#define TINYGLTF_NO_STB_IMAGE
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include <tiny_gltf.h>
#include <fmt/format.h>
#include <glm/glm.hpp>
export module gltf_material_parse;

import kdxstd;
import kdxlogger;
import gltf_material;

namespace Knodax {

/**
 * standard glTF 材质/节点元数据的 **tinygltf 侧解析**（gltf_material 是它的纯值层）：
 * `textures[] → images[]` 间接层 + `samplers[]`（wrap/filter）、KHR 材质扩展参数、节点
 * `extras` 可见性元数据。
 *
 * 拆的判据 = 数据流方向 + 失效形态：本模块吃 tinygltf 的 extensions/extras/纹理表，吐
 * gltf_material 的值；`gltf_loader_impl` 只负责把值挂进 GltfPrimitive。两类输入的失效口径
 * 相同——**结构性坏数据整体失败（由 loader 管），元数据字段坏只回落默认并出声**：
 * 未知 sampler 值、越界 texture/source 都按 glTF 缺省处理并 warn 一次，不让一份资产的
 * 边角瑕疵挡住整个场景。
 */

namespace {

/** 进程内一次性 warn（同类问题只喊一次；单线程装载路径，与 texture_pool 的 static bool 先例同型）。 */
void warnOnce(bool& seen, std::string_view detail) {
	if (seen)
		return;
	seen = true;
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("glTF metadata: {}", detail);
}

/** glTF sampler wrap 原始值 → 中性档（10497/33648/33071；<0 = 缺键 = 规范默认，不喊）。 */
GltfWrapMode wrapModeFromRaw(int raw) {
	switch (raw) {
		case 10497: return GltfWrapMode::Repeat;
		case 33648: return GltfWrapMode::MirroredRepeat;
		case 33071: return GltfWrapMode::ClampToEdge;
		default: break;
	}
	if (raw < 0)
		return GltfWrapMode::Repeat;
	static bool warned = false;
	warnOnce(warned, fmt::format("未知 sampler wrap 值 {}（按 glTF 缺省 REPEAT）", raw));
	return GltfWrapMode::Repeat;
}

/** magFilter 原始值 → 最近/线性（<0 = 缺键 = 规范默认 LINEAR，不喊）。 */
GltfFilter magFilterFromRaw(int raw) {
	if (raw < 0 || raw == 9729)
		return GltfFilter::Linear;
	if (raw == 9728)
		return GltfFilter::Nearest;
	static bool warned = false;
	warnOnce(warned, fmt::format("未知 sampler magFilter 值 {}（按 LINEAR）", raw));
	return GltfFilter::Linear;
}

/** minFilter 原始值 → 最近/线性（6 个标准值；mipmap 模式不进中性枚举，<0 = 缺键 = LINEAR）。 */
GltfFilter minFilterFromRaw(int raw) {
	switch (raw) {
		case 9728: case 9984: case 9986: return GltfFilter::Nearest;
		case 9729: case 9985: case 9987: return GltfFilter::Linear;
		default: break;
	}
	if (raw < 0)
		return GltfFilter::Linear;
	static bool warned = false;
	warnOnce(warned, fmt::format("未知 sampler minFilter 值 {}（按 LINEAR）", raw));
	return GltfFilter::Linear;
}

/** sampler 下标 → 中性采样状态（缺省/越界 = 规范默认 REPEAT + LINEAR，越界喊一次）。 */
GltfSampler samplerFromGltf(const tinygltf::Model& gltf, int samplerIndex) {
	GltfSampler out;
	if (samplerIndex < 0)
		return out;
	if (samplerIndex >= static_cast<int>(gltf.samplers.size())) {
		static bool warned = false;
		warnOnce(warned, fmt::format("sampler index {} 越界（samplers={}），按缺省 REPEAT+LINEAR",
			samplerIndex, gltf.samplers.size()));
		return out;
	}
	const auto& raw = gltf.samplers[static_cast<size_t>(samplerIndex)];
	out.fromSampler = true;
	out.wrapS = wrapModeFromRaw(raw.wrapS);
	out.wrapT = wrapModeFromRaw(raw.wrapT);
	out.magFilter = magFilterFromRaw(raw.magFilter);
	out.minFilter = minFilterFromRaw(raw.minFilter);
	return out;
}

/** 扩展对象数字字段读取（int 与 float 都认；缺字段/非对象/非数字 = fallback）。 */
double extNumber(const tinygltf::Value& value, const char* key, double fallback) {
	if (!value.IsObject() || !value.Has(key))
		return fallback;
	const auto& v = value.Get(key);
	if (v.IsReal())
		return v.Get<double>();
	if (v.IsInt())
		return static_cast<double>(v.Get<int>());
	return fallback;
}

/** 扩展对象三元数组字段（attenuationColor / sheenColorFactor；形态不符 = fallback）。 */
glm::vec3 extVec3(const tinygltf::Value& value, const char* key, glm::vec3 fallback) {
	if (!value.IsObject() || !value.Has(key))
		return fallback;
	const auto& v = value.Get(key);
	if (!v.IsArray() || v.ArrayLen() != 3)
		return fallback;
	glm::vec3 out(0.0f);
	for (int i = 0; i < 3; ++i) {
		const auto& c = v.Get(i);
		if (c.IsReal())
			out[i] = static_cast<float>(c.Get<double>());
		else if (c.IsInt())
			out[i] = static_cast<float>(c.Get<int>());
		else
			return fallback;
	}
	return out;
}

/** KHR 材质扩展参数（规范默认见 gltf_material::GltfMaterialExtensions 注释）。 */
GltfMaterialExtensions parseMaterialExtensions(const tinygltf::Material& mat) {
	GltfMaterialExtensions ext;
	const auto& exts = mat.extensions;
	auto find = [&exts](const char* name) { return exts.find(name); };
	if (const auto it = find("KHR_materials_transmission"); it != exts.end())
		ext.transmission = static_cast<float>(extNumber(it->second, "transmissionFactor", 0.0));
	if (const auto it = find("KHR_materials_ior"); it != exts.end())
		ext.ior = static_cast<float>(extNumber(it->second, "ior", 1.5));
	if (const auto it = find("KHR_materials_volume"); it != exts.end()) {
		ext.volumeThickness = static_cast<float>(extNumber(it->second, "thicknessFactor", 0.0));
		ext.volumeAttenuationDistance = static_cast<float>(extNumber(it->second,
			"attenuationDistance", std::numeric_limits<double>::infinity()));
		ext.volumeAttenuationColor = extVec3(it->second, "attenuationColor", glm::vec3(1.0f));
	}
	if (const auto it = find("KHR_materials_clearcoat"); it != exts.end()) {
		ext.clearcoat = static_cast<float>(extNumber(it->second, "clearcoatFactor", 0.0));
		ext.clearcoatRoughness = static_cast<float>(extNumber(it->second,
			"clearcoatRoughnessFactor", 0.0));
	}
	if (const auto it = find("KHR_materials_sheen"); it != exts.end()) {
		ext.sheenColor = extVec3(it->second, "sheenColorFactor", glm::vec3(0.0f));
		ext.sheenRoughness = static_cast<float>(extNumber(it->second, "sheenRoughnessFactor", 0.0));
	}
	return ext;
}

/** 节点 extras 字符串字段：缺键 = 不动；存在但非 string = 回落默认并点名。 */
void readStrExtra(const tinygltf::Value& extras, const char* key, std::string& out, int nodeIndex) {
	if (!extras.Has(key))
		return;
	const auto& v = extras.Get(key);
	if (!v.IsString()) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("glTF node {} extras.{} 不是 string（忽略该字段）", nodeIndex, key);
		return;
	}
	out = v.Get<std::string>();
}

/** 节点 extras 布尔字段：缺键 = 不动；存在但非 bool = 回落默认并点名。 */
void readBoolExtra(const tinygltf::Value& extras, const char* key, bool& out, int nodeIndex) {
	if (!extras.Has(key))
		return;
	const auto& v = extras.Get(key);
	if (!v.IsBool()) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("glTF node {} extras.{} 不是 bool（忽略该字段）", nodeIndex, key);
		return;
	}
	out = v.Get<bool>();
}

/** 节点 extras 三元数字数组（inward_normal）：缺键 = 不设置；形态错 = has=false + 点名。 */
void readVec3Extra(const tinygltf::Value& extras, const char* key, glm::vec3& out,
	bool& has, int nodeIndex) {
	if (!extras.Has(key))
		return;
	const auto& v = extras.Get(key);
	if (!v.IsArray() || v.ArrayLen() != 3) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("glTF node {} extras.{} 不是 3 元数字数组（忽略该字段）", nodeIndex, key);
		return;
	}
	glm::vec3 parsed(0.0f);
	for (int i = 0; i < 3; ++i) {
		const auto& c = v.Get(i);
		if (c.IsReal())
			parsed[i] = static_cast<float>(c.Get<double>());
		else if (c.IsInt())
			parsed[i] = static_cast<float>(c.Get<int>());
		else {
			if (auto* logger = KDXLogger::getInstance())
				logger->warn("glTF node {} extras.{}[{}] 不是数字（忽略该字段）", nodeIndex, key, i);
			return;
		}
	}
	out = parsed;
	has = true;
}

}  // namespace

/**
 * 纹理下标 → 真正 image 下标 + sampler 状态（标准 glTF 间接层：`textures[i].source` 才是
 * image，`textures[i].sampler` 才是采样状态；过去把 texture 下标当 image 下标用，只在
 * `source == i` 的资产上碰巧正确）。
 * 越界 texture / 越界 source = 无纹理（imageIndex 留 -1）+ warn 一次，不整体失败。
 * @param gltf tinygltf 模型（只读 textures/samplers/images 表）
 * @param textureIndex material 里登记的 texture 下标（-1 = 无纹理）
 */
export GltfTextureBinding resolveTextureBinding(const tinygltf::Model& gltf, int textureIndex) {
	GltfTextureBinding out;
	if (textureIndex < 0)
		return out;
	if (textureIndex >= static_cast<int>(gltf.textures.size())) {
		static bool warned = false;
		warnOnce(warned, fmt::format("texture index {} 越界（textures={}），纹理槽按无纹理",
			textureIndex, gltf.textures.size()));
		return out;
	}
	const auto& tex = gltf.textures[static_cast<size_t>(textureIndex)];
	if (tex.source < 0 || tex.source >= static_cast<int>(gltf.images.size())) {
		static bool warned = false;
		warnOnce(warned, fmt::format("texture {} 的 source {} 越界（images={}），纹理槽按无纹理",
			textureIndex, tex.source, gltf.images.size()));
		return out;
	}
	out.imageIndex = tex.source;
	out.sampler = samplerFromGltf(gltf, tex.sampler);
	return out;
}

/**
 * 单个 material 的完整解析（基础 PBR 字段 + 四个纹理槽的间接层/sampler + KHR 扩展参数）。
 * 所有字段都有规范缺省值：扩展缺失 = 零扩展（GltfMaterialExtensions 默认构造）。
 * @param gltf tinygltf 模型
 * @param materialIndex materials 数组下标（越界 = 全默认，调用方另有守卫）
 */
export GltfMaterialMetadata parseMaterialMetadata(const tinygltf::Model& gltf, int materialIndex) {
	GltfMaterialMetadata out;
	if (materialIndex < 0 || materialIndex >= static_cast<int>(gltf.materials.size()))
		return out;
	const auto& mat = gltf.materials[static_cast<size_t>(materialIndex)];
	const auto& f = mat.pbrMetallicRoughness.baseColorFactor;
	if (f.size() == 4)
		out.baseColor = glm::vec4(static_cast<float>(f[0]), static_cast<float>(f[1]),
			static_cast<float>(f[2]), static_cast<float>(f[3]));
	if (mat.emissiveFactor.size() == 3)
		out.emissive = glm::vec3(static_cast<float>(mat.emissiveFactor[0]),
			static_cast<float>(mat.emissiveFactor[1]), static_cast<float>(mat.emissiveFactor[2]));
	// KHR_materials_emissive_strength：CPU 端预乘进 emissiveFactor（既有语义，不改）
	if (const auto es = mat.extensions.find("KHR_materials_emissive_strength");
		es != mat.extensions.end())
		out.emissive *= static_cast<float>(extNumber(es->second, "emissiveStrength", 1.0));
	out.metallic = static_cast<float>(mat.pbrMetallicRoughness.metallicFactor);
	out.roughness = static_cast<float>(mat.pbrMetallicRoughness.roughnessFactor);
	out.unlit = mat.extensions.count("KHR_materials_unlit") > 0;
	out.alphaModeBlend = (mat.alphaMode == "BLEND");
	out.alphaModeMask = (mat.alphaMode == "MASK");
	out.alphaCutoff = static_cast<float>(mat.alphaCutoff);
	out.doubleSided = mat.doubleSided;
	out.name = mat.name;
	out.baseColorTexture = resolveTextureBinding(gltf, mat.pbrMetallicRoughness.baseColorTexture.index);
	out.normalTexture = resolveTextureBinding(gltf, mat.normalTexture.index);
	out.metallicRoughnessTexture = resolveTextureBinding(gltf,
		mat.pbrMetallicRoughness.metallicRoughnessTexture.index);
	out.emissiveTexture = resolveTextureBinding(gltf, mat.emissiveTexture.index);
	out.extensions = parseMaterialExtensions(mat);
	return out;
}

/**
 * 节点 `extras` 的可见性元数据（hide_group / hide_kind / hideable / cutaway_default_hidden /
 * inward_normal / light_persists）。缺 extras / 缺键 = 默认值；字段存在但类型错 = 忽略该字段
 * 并点名 warn，**绝不整体失败**（元数据不是几何契约，一份资产的边角登记错不该挡场景）。
 * @param node tinygltf 节点
 * @param nodeIndex 节点下标（只进错误消息）
 */
export GltfVisibilityMeta parseNodeVisibility(const tinygltf::Node& node, int nodeIndex) {
	GltfVisibilityMeta out;
	if (!node.extras.IsObject())
		return out;
	const auto& extras = node.extras;
	readStrExtra(extras, "hide_group", out.hideGroup, nodeIndex);
	readStrExtra(extras, "hide_kind", out.hideKind, nodeIndex);
	readBoolExtra(extras, "hideable", out.hideable, nodeIndex);
	readBoolExtra(extras, "cutaway_default_hidden", out.cutawayDefaultHidden, nodeIndex);
	readBoolExtra(extras, "light_persists", out.lightPersists, nodeIndex);
	readVec3Extra(extras, "inward_normal", out.inwardNormal, out.hasInwardNormal, nodeIndex);
	return out;
}

}  // namespace Knodax
