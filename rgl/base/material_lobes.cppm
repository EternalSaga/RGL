module;
#include <glm/glm.hpp>  // glm 值类型（rlstd 不导出 glm ⟹ 与其它 rlbase 模块同形，GMF 直接进）
export module material_lobes;

import rlstd;
import material_class;               // resolveSurfaceModel 读既有管线类别（不新增运行期枚举）
import scene_forward_types_generated;  // MaterialClass 枚举本体（material_class 不导出它）

/**
 * material_lobes —— 材质光瓣分账的 **C++ 镜像**（W-A1）。
 *
 * ## 它是什么、不是什么
 *
 * **运行期真相源是 shader `rgl/shaders/material_lobes.slang`**：同一份契约（SurfaceModel /
 * CanonicalMaterial / WetFilmParams / MaterialLobes）与同一个派生函数住那里，GPU 探针
 * `tests/shaders/material_lobes.comp.slang` import 的是**真模块**。
 * 本模块存在的唯一理由：纯函数要能在 `just test`（零设备）里直测闭式用例、边界与
 * 「水膜 amount=0 零位恒等」，并给资产诊断（A2）一个可调用的 C++ 入口。它**不是**第二
 * 真相源——改语义必须两边一起改，且 shader 侧是基准。
 *
 * ## 为什么住 rlbase
 *
 * 分层判据（AGENTS.md）：这段逻辑需不需要一个 VkDevice 才能跑。不需要——进出全是值，
 * 零 Vulkan、零 ECS、零 I/O。
 *
 * ## 逐位纪律
 *
 * 算式与运算次序逐条对齐 shader（同一个表达式文本、同一结合序）。插值刻意写成显式
 * `x·(1−a) + y·a` 而不是 `lerp`：后者降成 SPIR-V `FMix`，其下放由驱动决定（实测 NVIDIA
 * RTX 5090 上 `FMix(x,y,1) != y`，差 2 ulp）。**不保证**逐位的地方只剩 FMA 收缩
 *（GPU 与 CPU 的 `-ffp-contract=fast` 都可能融合乘加）。单测因此只用二进制可精确表示的
 * 向量（t ∈ {0, 0.5, 1}、二进小数输入），让各种译法给出同一结果；跨实现的逐位对拍由
 * GPU 探针负责（它比 shader 与独立的 C++ 契约实现，不经过本镜像）。
 */
namespace RGL {

/**
 * 显式表面模型：只回答「这层表面属于哪类非 BRDF 行为」，数值仍全来自 canonical 参数。
 *
 * 值必须与 shader `material_lobes.slang` 的 `kSurfaceModel*` 锚点逐值一致
 * （`tests/test_material_lobes.cppm` 从 shader 源文本对账）。这是 A1 的纯契约枚举，
 * **不**进任何配置文件 / 运行期枚举真相源。
 */
export enum class SurfaceModel : uint32_t {
	OpaquePbr = 0,        ///< 标准不透明 PBR
	TransmissivePbr = 1,  ///< 标准透射（玻璃 / 灯罩）
	Vegetation = 2,       ///< 植被（强制电介质；环境镜面由消费者策略归零）
	UnlitEmissive = 3,    ///< unlit（无光照，只出自发光）
	WaterBody = 4,        ///< 水面（独立 pass，不参与 SSGI/GTAO 分账）
};

/**
 * 五个 `SurfaceModel` 的完整清单（枚举值 → 名称的遍历面）。
 * 用途：字符串映射的往返测试与错误消息里的「可取值」列表都由它生成，
 * 不手抄第二份名单（漏一枚 ⟹ `surfaceModelName` 的穷尽 switch 先红）。
 */
export inline constexpr std::array<SurfaceModel, 5> kSurfaceModels{
	SurfaceModel::OpaquePbr, SurfaceModel::TransmissivePbr, SurfaceModel::Vegetation,
	SurfaceModel::UnlitEmissive, SurfaceModel::WaterBody};

/**
 * `SurfaceModel` → 资产 sidecar 的 canonical 拼写（snake_case）。
 *
 * 🔴 **唯一字符串映射**：`asset_profile:material` 的解析器、错误消息与 tests 都消费本函数，
 * 不许在别处再写一张「枚举 ↔ 字符串」表（表一多，改一处漏一处，资产侧拼写与枚举就各说各话）。
 * shader 不认识这些字符串（它只有枚举值）⟹ 本映射只在 C++ 资产侧存在，不是 shader 镜像的一部分。
 */
export [[nodiscard]] inline std::string_view surfaceModelName(SurfaceModel model) {
	switch (model) {
	case SurfaceModel::OpaquePbr: return "opaque_pbr";
	case SurfaceModel::TransmissivePbr: return "transmissive_pbr";
	case SurfaceModel::Vegetation: return "vegetation";
	case SurfaceModel::UnlitEmissive: return "unlit_emissive";
	case SurfaceModel::WaterBody: return "water_body";
	}
	return {};
}

/**
 * canonical 拼写 → `SurfaceModel`（**大小写敏感的精确匹配**：不是 find、不小写化、不猜）。
 * 未知名 / 空串 = nullopt；错误口径由调用方决定（sidecar 解析器 = 启动错误，
 * 运行期回落才允许 nullopt）。
 */
export [[nodiscard]] inline std::optional<SurfaceModel> surfaceModelFromName(std::string_view name) {
	for (const SurfaceModel m : kSurfaceModels)
		if (surfaceModelName(m) == name)
			return m;
	return std::nullopt;
}

/**
 * 五个 canonical 名的可读列表（`/` 分隔；错误消息用）。
 * 由 kSurfaceModels + surfaceModelName 生成 ⟹ 与解析判据同源，不手抄名单。
 */
export [[nodiscard]] inline std::string surfaceModelList() {
	std::string out;
	for (const SurfaceModel m : kSurfaceModels) {
		if (!out.empty())
			out += '/';
		out += surfaceModelName(m);
	}
	return out;
}

/**
 * authored canonical 材质参数（作者值，未 clamp；镜像 shader 同名 struct）。
 *
 * 刻意不含纹理 / normal map / alpha：那是几何与透明的事实，不是材质光瓣参数。
 */
export struct CanonicalMaterial {
	glm::vec3 albedo{0.0f};              ///< 基础色（线性）
	float metallic = 0.0f;               ///< 金属度（作者值）
	float roughness = 0.0f;              ///< 粗糙度（作者值）
	glm::vec3 emissive{0.0f};            ///< 自发光（不是光瓣：消费者直接读 canonical）
	float ior = 0.0f;                    ///< 折射率
	float transmission = 0.0f;           ///< 透射权重（作者值）
	float clearcoat = 0.0f;              ///< 清漆权重
	float clearcoatRoughness = 0.0f;     ///< 清漆粗糙度
	glm::vec3 sheenColor{0.0f};          ///< 织物 sheen 颜色（颜色的模即权重）
	float sheenRoughness = 0.0f;         ///< sheen 粗糙度
};

/**
 * 可选水膜 overlay 的输入（镜像 shader 同名 struct）。全零 = 中性：`amount <= 0` 时
 * `applyWetFilmToCanonical` 原样返回（零位恒等，不做任何算术）。
 *
 * 字段语义（唯一实现在 `applyWetFilmToCanonical`）：`amount` 掩膜；
 * `absorption` 每单位厚度吸收系数（负分量按 0）；`thickness` 膜厚（负数按 0）；
 * `ior` / `roughness` 是膜面的**目标值**。
 */
export struct WetFilmParams {
	float amount = 0.0f;         ///< 覆盖掩膜（实际用 saturate）
	float thickness = 0.0f;      ///< 膜厚（>= 0）
	glm::vec3 absorption{0.0f};  ///< 每单位厚度吸收系数（Beer–Lambert）
	float ior = 0.0f;            ///< 膜的目标 IOR（max(ior, 1)）
	float roughness = 0.0f;      ///< 膜的目标粗糙度（clamp 0.04..1）

	/**
	 * 值语义（C++ 侧独有，shader 镜像没有）：资产去重与装载期金丝雀要逐字段比较。
	 */
	bool operator==(const WetFilmParams&) const = default;
};

/**
 * 派生输出：光瓣权重 / 掩膜（镜像 shader 同名 struct，字段顺序一致）。
 *
 * `specBase` 是 F0 颜色，粗糙度单独在 `specRoughness`（计划措辞
 * `specBase = F0 + roughness` 的 `+` 是「同分支一起给」，不是把标量混进颜色）。
 * `water_body` / `unlit_emissive`：除 `wetFilm` 外全零 = 不参与分账的哨兵，
 * 不是物理粗糙度。
 */
export struct MaterialLobes {
	glm::vec3 diffuseBase{0.0f};   ///< 漫反射基色（估计器只乘它；AO 只压它）
	glm::vec3 specBase{0.0f};      ///< 镜面 F0 颜色
	float specRoughness = 0.0f;    ///< 镜面粗糙度（已 clamp 0.04..1）
	float clearcoat = 0.0f;        ///< 清漆权重（saturate）
	float clearcoatRoughness = 0.0f;  ///< 清漆粗糙度（已 clamp 0.04..1）
	glm::vec3 sheenColor{0.0f};    ///< sheen 颜色 = 权重（saturate）
	float sheenRoughness = 0.0f;   ///< sheen 粗糙度（已 clamp 0.04..1）
	float transmission = 0.0f;    ///< 透射 / 折射通路权重（saturate）
	float wetFilm = 0.0f;          ///< 水膜掩膜（saturate(amount)）
};

namespace detail {

/** `saturate`：与 shader 的 `saturate` 同为 clamp(x, 0, 1)（标量）。 */
inline float lobeSaturate(float x) { return glm::clamp(x, 0.0f, 1.0f); }

/** `saturate` 的逐分量版（shader 侧对 float3 一次调用）。 */
inline glm::vec3 lobeSaturate(glm::vec3 v) { return glm::clamp(v, glm::vec3(0.0f), glm::vec3(1.0f)); }

/** 标量插值 `x·(1−a) + y·a` 的显式算术（刻意不用会降成 FMix 的内建：其下放由驱动决定）。 */
inline float lobeLerp(float x, float y, float a) { return x * (1.0f - a) + y * a; }

/** 向量 lerp：同标量版，逐分量。 */
inline glm::vec3 lobeLerp(glm::vec3 x, glm::vec3 y, float a) {
	return glm::vec3(x * (1.0f - a) + y * a);
}

/** 逐分量 `max(v, 0)`（shader 侧 `max(v, float3(0.0))`）。 */
inline glm::vec3 lobeMaxZero(glm::vec3 v) { return glm::max(v, glm::vec3(0.0f)); }

/** 逐分量 `exp`（shader 侧 `exp(float3)` 是逐分量内建）。 */
inline glm::vec3 lobeExp(glm::vec3 v) {
	return glm::vec3(std::exp(v.x), std::exp(v.y), std::exp(v.z));
}

}  // namespace detail

/**
 * IOR → 法向入射 F0（标准 glTF 近似 `((ior − 1)/(ior + 1))²`；ior < 1 按 1 夹住）。
 *
 * 🔴 与 shader `material_lobes.slang::iorToF0` 同一算式；shader 侧 `transmission.slang`
 * 的 `transmissionF0` 只是转发它。不要在别处再写第三份。
 */
export [[nodiscard]] inline glm::vec3 iorToF0(float ior) {
	const float clamped = std::max(ior, 1.0f);
	const float f = (clamped - 1.0f) / (clamped + 1.0f);
	return glm::vec3(f * f);
}

/**
 * 水膜参数的有限性守卫：任一字段非有限 ⟹ 回落中性（amount = 0 = 精确 no-op）。
 * 镜像 shader `sanitizeWetFilm`：`saturate(NaN)` 仍是 NaN，坏数据的最小恶是忽略水膜而不是
 * 把像素染成 NaN。有限输入逐位不变。
 */
export [[nodiscard]] inline WetFilmParams sanitizeWetFilm(WetFilmParams wet) {
	const bool finite = std::isfinite(wet.amount) && std::isfinite(wet.thickness)
		&& std::isfinite(wet.absorption.x) && std::isfinite(wet.absorption.y)
		&& std::isfinite(wet.absorption.z) && std::isfinite(wet.ior) && std::isfinite(wet.roughness);
	if (!finite)
		return WetFilmParams{};  // 全零 = 中性
	return wet;
}

/**
 * 把水膜 overlay 施加到 canonical 参数，返回新的 canonical（入参不改）。
 *
 * 精确公式（只调制 albedo / roughness / ior）：
 *   wet = sanitizeWetFilm(wet)；a = saturate(amount)；a <= 0 ⟹ 原样返回（零位恒等）
 *   film = exp(-max(absorption, 0) * max(thickness, 0))
 *   albedo'    = lerp(albedo,    albedo * film,  a)
 *   roughness' = lerp(roughness, clamp(roughnessTarget, 0.04, 1), a)
 *   ior'       = lerp(ior,       max(iorTarget, 1), a)
 *
 * @param c   输入 canonical（作者值）
 * @param wet 水膜参数（全零 = 无覆盖）
 * @return 施加水膜后的 canonical
 */
export [[nodiscard]] inline CanonicalMaterial applyWetFilmToCanonical(CanonicalMaterial c, WetFilmParams wet) {
	wet = sanitizeWetFilm(wet);
	const float a = detail::lobeSaturate(wet.amount);
	if (a <= 0.0f)
		return c;  // 精确 no-op：先于任何算术，保证零位恒等
	const glm::vec3 film = detail::lobeExp(-detail::lobeMaxZero(wet.absorption) * std::max(wet.thickness, 0.0f));
	c.albedo = detail::lobeLerp(c.albedo, c.albedo * film, a);
	c.roughness = detail::lobeLerp(c.roughness, glm::clamp(wet.roughness, 0.04f, 1.0f), a);
	c.ior = detail::lobeLerp(c.ior, std::max(wet.ior, 1.0f), a);
	return c;
}

/**
 * 唯一派生点：canonical + 显式模型 + 可选水膜 → 光瓣权重（镜像 shader
 * `deriveMaterialLobes`，语义逐条见该文件头注释）。
 *
 * 阶段 A 保现行算式：`diffuseBase = albedo·(1−m)·(1−T)`；
 * `OpaquePbr` 的 `specBase = lerp(0.04, albedo, m)`；
 * `TransmissivePbr` 的 `specBase = lerp(lerp(0.04, albedo, m), iorToF0(ior), T)`；
 * `Vegetation` 忽略 metallic（强制电介质）、`specBase = 0.04`、`transmission = 0`；
 * `UnlitEmissive` / `WaterBody` 除 `wetFilm` 外全零。
 *
 * @param c     canonical 参数（作者值）
 * @param model 显式表面模型
 * @param wet   可选水膜 overlay
 * @return 已归一化的光瓣权重 / 掩膜
 */
export [[nodiscard]] inline MaterialLobes deriveMaterialLobes(CanonicalMaterial c, SurfaceModel model,
	WetFilmParams wet) {
	wet = sanitizeWetFilm(wet);  // 非有限 ⟹ 中性；下面的 wetFilm 掩膜也吃守卫后的值
	c = applyWetFilmToCanonical(c, wet);

	MaterialLobes o;
	o.wetFilm = detail::lobeSaturate(wet.amount);

	if (model == SurfaceModel::UnlitEmissive || model == SurfaceModel::WaterBody)
		return o;  // 全零：不参与 SSGI/GTAO 分账（水面走独立 pass）

	const float m = glm::clamp(c.metallic, 0.0f, 1.0f);
	const float T = detail::lobeSaturate(c.transmission);

	o.clearcoat = detail::lobeSaturate(c.clearcoat);
	o.clearcoatRoughness = glm::clamp(c.clearcoatRoughness, 0.04f, 1.0f);
	o.sheenColor = glm::vec3(detail::lobeSaturate(c.sheenColor));
	o.sheenRoughness = glm::clamp(c.sheenRoughness, 0.04f, 1.0f);
	o.specRoughness = glm::clamp(c.roughness, 0.04f, 1.0f);

	if (model == SurfaceModel::Vegetation) {
		o.diffuseBase = c.albedo;
		o.specBase = glm::vec3(0.04f);
		o.transmission = 0.0f;
		return o;
	}

	o.diffuseBase = c.albedo * (1.0f - m) * (1.0f - T);
	o.transmission = T;
	const glm::vec3 dielectricF0 = detail::lobeLerp(glm::vec3(0.04f), c.albedo, m);
	o.specBase = model == SurfaceModel::TransmissivePbr
		? detail::lobeLerp(dielectricF0, iorToF0(c.ior), T)
		: dielectricF0;
	return o;
}

/**
 * 兼容层：显式 `SurfaceModel` 优先，否则按既有事实回落（A2 资产读入口用）。
 *
 * 回落次序（每一条都对应现行消费者的真实分支，不按材质名猜）：
 *   1. `legacyClass == Unlit` → `UnlitEmissive`（KHR_materials_unlit 资产元数据，
 *      现行由独立 SPV 特化承载）；
 *   2. `saturate(transmission) > 0` → `TransmissivePbr`（transparent.frag 的透射分支判据）；
 *   3. `legacyClass == Vegetation` → `Vegetation`；
 *   4. 其余 → `OpaquePbr`。
 *
 * `WaterBody` **只能显式声明**，本函数永不返回它（水面不靠材质名猜）。
 * `MaterialClass::Light` 也落 `OpaquePbr`：灯是发光的光照类别，不是 unlit 表面；
 * 自发光在 canonical `emissive`，光照类别仍由 material_class 管线类别承载。
 * 未知名 `MaterialClass` 同样落 `OpaquePbr`（保守回落，不静默变成 unlit）。
 *
 * @param explicitModel 资产显式声明的模型（nullopt = 未声明）
 * @param legacyClass   既有管线材质类别
 * @param transmission  材质扩展里的 transmission 作者值
 * @return 解析出的表面模型（显式声明永远优先）
 */
export [[nodiscard]] inline SurfaceModel resolveSurfaceModel(std::optional<SurfaceModel> explicitModel,
	MaterialClass legacyClass, float transmission) {
	if (explicitModel)
		return *explicitModel;
	if (legacyClass == MaterialClass::Unlit)
		return SurfaceModel::UnlitEmissive;
	if (detail::lobeSaturate(transmission) > 0.0f)
		return SurfaceModel::TransmissivePbr;
	if (legacyClass == MaterialClass::Vegetation)
		return SurfaceModel::Vegetation;
	return SurfaceModel::OpaquePbr;
}


/**
 * W-A3c-0：行为差异位（镜像 shader `material_transport.slang` 的 kMaterialBehavior*）。
 * 这些差异不能只由 `diffuseBase/specBase/roughness` 数值反推。
 */
export inline constexpr uint32_t kMaterialBehaviorNone = 0u;
export inline constexpr uint32_t kMaterialBehaviorVegetationEnvSpecZero = 1u << 0;
export inline constexpr uint32_t kMaterialBehaviorUnlit = 1u << 1;
export inline constexpr uint32_t kMaterialBehaviorWaterBody = 1u << 2;
export inline constexpr uint32_t kMaterialBehaviorTransmission = 1u << 3;
export inline constexpr uint32_t kMaterialBehaviorClearcoat = 1u << 4;
export inline constexpr uint32_t kMaterialBehaviorSheen = 1u << 5;
export inline constexpr uint32_t kMaterialBehaviorWetFilm = 1u << 6;

/** 消费者最小无损传输切片（镜像 shader `SurfaceMaterial`；由 MaterialLobes 折出）。 */
export struct SurfaceMaterial {
	glm::vec3 diffuseBase{0.0f};
	glm::vec3 specBase{0.0f};
	float roughness = 0.0f;
	float transmission = 0.0f;
	uint32_t surfaceModel = 0u;
	uint32_t behaviorFlags = 0u;
};

/** 时空复用兼容性键（镜像 shader `MaterialCompatibility`；与 MaterialLobes 分轴）。 */
export struct MaterialCompatibility {
	float roughness = 0.0f;
	float reflectivity = 0.0f;
	float diffuseLuma = 0.0f;
	uint32_t surfaceModel = 0u;
	uint32_t behaviorFlags = 0u;
};

/** Rec.709 亮度（与 shader `materialLuminance` 同系数）。 */
export [[nodiscard]] inline float materialLuminance(glm::vec3 v) {
	return v.x * 0.2126f + v.y * 0.7152f + v.z * 0.0722f;
}

/** 行为差异位（唯一实现；与 shader 的 kMaterialBehavior* 逐位对齐）。 */
export [[nodiscard]] inline uint32_t materialBehaviorFlagsOf(const MaterialLobes& lobes,
	SurfaceModel model) {
	uint32_t flags = kMaterialBehaviorNone;
	if (model == SurfaceModel::Vegetation)
		flags |= kMaterialBehaviorVegetationEnvSpecZero;
	if (model == SurfaceModel::UnlitEmissive)
		flags |= kMaterialBehaviorUnlit;
	if (model == SurfaceModel::WaterBody)
		flags |= kMaterialBehaviorWaterBody;
	if (model == SurfaceModel::TransmissivePbr || lobes.transmission > 0.0f)
		flags |= kMaterialBehaviorTransmission;
	if (lobes.clearcoat > 0.0f)
		flags |= kMaterialBehaviorClearcoat;
	if (lobes.sheenColor.x != 0.0f || lobes.sheenColor.y != 0.0f || lobes.sheenColor.z != 0.0f)
		flags |= kMaterialBehaviorSheen;
	if (lobes.wetFilm > 0.0f)
		flags |= kMaterialBehaviorWetFilm;
	return flags;
}

/** MaterialLobes + 模型 → 最小传输切片（不重新派生材质）。 */
export [[nodiscard]] inline SurfaceMaterial surfaceMaterialFromLobes(const MaterialLobes& lobes,
	SurfaceModel model) {
	SurfaceMaterial m;
	m.diffuseBase = lobes.diffuseBase;
	m.specBase = lobes.specBase;
	m.roughness = std::max(lobes.specRoughness, 0.03f);
	m.transmission = detail::lobeSaturate(lobes.transmission);
	m.surfaceModel = static_cast<uint32_t>(model);
	m.behaviorFlags = materialBehaviorFlagsOf(lobes, model);
	return m;
}

/** 时空复用兼容性键（唯一构造点）。 */
export [[nodiscard]] inline MaterialCompatibility materialCompatibilityOf(
	const SurfaceMaterial& m) {
	MaterialCompatibility c;
	c.roughness = m.roughness;
	c.reflectivity = materialLuminance(m.specBase);
	c.diffuseLuma = materialLuminance(m.diffuseBase);
	c.surfaceModel = m.surfaceModel;
	c.behaviorFlags = m.behaviorFlags;
	return c;
}

/** 相对容差判点（与 shader `materialWithinRelativeTolerance` 同式）。 */
export [[nodiscard]] inline bool materialWithinRelativeTolerance(float reference, float candidate,
	float tolerance) {
	if (tolerance <= 0.0f)
		return true;
	return std::abs(reference - candidate) <= tolerance * std::max(reference, candidate);
}

/** 复用兼容性判据（规格 §2.8 三条 + surfaceModel/behaviorFlags 必须一致）。 */
export [[nodiscard]] inline bool materialCompatible(const MaterialCompatibility& a,
	const MaterialCompatibility& b) {
	if (a.surfaceModel != b.surfaceModel)
		return false;
	if (a.behaviorFlags != b.behaviorFlags)
		return false;
	if (!materialWithinRelativeTolerance(a.roughness, b.roughness, 0.5f))
		return false;
	if (std::abs(a.reflectivity - b.reflectivity) > 0.25f)
		return false;
	if (std::abs(a.diffuseLuma - b.diffuseLuma) > 0.25f)
		return false;
	return true;
}

}  // namespace RGL
