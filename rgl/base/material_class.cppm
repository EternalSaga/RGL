module;
export module material_class;

import rlstd;
import scene_forward_types_generated;  // MaterialClass（反射生成的 C++ enum，case 值真相源 = schema）

/**
 * material_class —— 材质类别的 C++ 侧派生（纯函数，零 VkDevice ⟹ rlbase，可进 just test）。
 *
 * 与 shader 侧 `material_class.slang` 的 enum 同一个类型（都来自 reflection 生成物）：
 * shader 侧用 `MaterialClass` 做具名谓词，C++ 侧用同一个 enum 做写端派生，case 值只有
 * schema 一处真相（生成物 enum class + 反射面 3 对 shader 锚点）。半魔数只有这里的
 * 风格键字符串比较——那是资产 sidecar 登记的既有字符串形态（"unlit"/"vegetation"/"light"），
 * 与 resolvePipelineSpecName 的查序同源（unlit 元数据优先）。
 */
namespace RGL {

/**
 * 从 GltfPrimitive 的装载期字段派生材质类别。查序与 `resolvePipelineSpecName` 的风格键部分一致：
 * unlit 元数据（KHR_materials_unlit）→ Unlit；sidecar 精确名登记的风格键（style）→ 对应类；
 * 材质名 pattern 兜底（未登记资产的兼容层，出厂为空）→ 对应类；否则 Pbr。
 *
 * 程序化材质风格键（`proc_*`，见 configs/material_wiring.lua）同在这条查序上：植物类
 * （proc_leaf / proc_grass / proc_waterweed）归 Vegetation，光照侧据此强制电介质；
 * 石/木/砖/漆/金属/皮革/茅草是普通不透明 Pbr 面（茅草是干草，不按活植被算）。
 * @param unlit  KHR_materials_unlit 存在性（优先级最高，资产自身元数据）
 * @param style  sidecar 登记的风格键（nullopt = 未登记）
 * @param name   glTF material 名（pattern 兜底用）
 */
export inline MaterialClass classFromStyle(bool unlit,
	std::optional<std::string_view> style, std::string_view name) {
	if (unlit)
		return MaterialClass::Unlit;
	const auto match = [](std::string_view s) -> MaterialClass {
		if (s == "vegetation") return MaterialClass::Vegetation;
		if (s == "light") return MaterialClass::Light;
		if (s == "unlit") return MaterialClass::Unlit;
		// 程序化材质风格键：植物三件套归植被（光照侧 forcesDielectric），其余落 Pbr。
		if (s == "proc_leaf" || s == "proc_grass" || s == "proc_waterweed")
			return MaterialClass::Vegetation;
		return MaterialClass::Pbr;
	};
	if (style)
		return match(*style);
	// pattern 兜底（出厂 materialRules 为空 = 恒不命中；与 resolvePipelineSpecName 同语义）。
	if (name.find("Foliage") != std::string_view::npos)
		return MaterialClass::Vegetation;
	if (name.find("Emissive") != std::string_view::npos)
		return MaterialClass::Light;
	return MaterialClass::Pbr;
}

}  // namespace RGL
