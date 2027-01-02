module;
// This file is part of the Knodax math view / graph compiler layer.
/**
 * compute_reflection_registry —— 编译器查询面的**中性反射扩展注册表**（Stage 6，债-242）。
 *
 * ## 拆的判据 = 职责边界（查询面 vs 数据归属）
 *
 * compute shader 的执行元数据与 binding 名→号表按归属分住在两个目标：基础表（kdxbase 内建，
 * `compute_exec_metadata_generated` / `compute_bindings_generated`）与训练自持表
 * （kdxsub_training，`training_compute_*_generated`）。图编译器（kdxsub_graph_compiler）不能
 * import 训练模块（反向依赖），但配方编译必须能查到训练 shader 的 entry/workgroup/push 字段
 * 与 binding 行。本模块就是那条中性缝：**内建基础表是 fallback，外部子系统在启动期显式登记
 * 自己的表（span 由调用方保活）**，查询按「内建 → 扩展注册序」拼接。编译器只 import 本模块，
 * 不认识任何子系统名字；注册/注销由扩展生命周期的 onRegister/onUnregister 驱动。
 *
 * ## 进程级单实例（函数内 static，无全局构造自注册）
 *
 * 注册表住在 kdxsub_graph_compiler SHARED 里，全进程一份。函数内 static 避免全局构造顺序
 * 问题；没有「构造期自动登记」——未显式注册时行为逐位等于只有内建基础表。
 *
 * ## 查表口径（与未拆分前逐位一致）
 *
 *   · 执行元数据：基础表在前、扩展按注册序；
 *   · binding 表：base 表行在前、扩展表按注册序（第一个匹配胜出）；
 *   · shader 存在性 = binding 表并集里的 shader 键（与旧 `computeShaderNames()` 语义同）。
 */
export module compute_reflection_registry;

import kdxstd;
import compute_access_log;
import compute_exec_contract;
import compute_bindings_generated;        // 内建基础表（已不含训练条目）
import compute_exec_metadata_generated;  // 内建基础执行元数据

export import compute_access_log;
export import compute_exec_contract;

namespace Knodax {

namespace {

/** 一份已登记扩展：id + 指向调用方保活的只读表（span 不复制数据）。 */
struct ComputeReflectionExtension {
	std::string id;
	std::span<const ComputeShaderExecMeta> execMeta;
	std::span<const RgComputeShaderBindings> bindingTables;
};

/** 进程级注册表（函数内 static，无全局构造自注册）。 */
std::vector<ComputeReflectionExtension>& computeReflectionExtensions() {
	static std::vector<ComputeReflectionExtension> extensions;
	return extensions;
}

}  // namespace

/**
 * 登记一份外部 compute 反射扩展（启动期显式注册）。
 * @param id            唯一扩展 id（空/重复抛 std::runtime_error）
 * @param execMeta      执行元数据表（调用方保活；通常指向生成物的静态 constexpr 数组）
 * @param bindingTables binding 表行（调用方保活；同上）
 * @throw std::runtime_error 空 id / 重复 id
 */
export void registerComputeReflectionExtension(std::string_view id,
	std::span<const ComputeShaderExecMeta> execMeta,
	std::span<const RgComputeShaderBindings> bindingTables) {
	if (id.empty())
		throw std::runtime_error("compute reflection extension id must not be empty");
	auto& extensions = computeReflectionExtensions();
	for (const auto& entry : extensions)
		if (entry.id == id)
			throw std::runtime_error(
				"compute reflection extension '" + std::string{id} + "' already registered");
	extensions.push_back(ComputeReflectionExtension{std::string{id}, execMeta, bindingTables});
}

/**
 * 注销扩展（按 id 移除；未登记 = no-op，供 onUnregister 的失败回滚安全调用）。
 * @param id 扩展 id
 */
export void unregisterComputeReflectionExtension(std::string_view id) {
	auto& extensions = computeReflectionExtensions();
	for (auto it = extensions.begin(); it != extensions.end(); ++it) {
		if (it->id == id) {
			extensions.erase(it);
			return;
		}
	}
}

/** 测试隔离：清空全部扩展（不触碰内建基础表）。 */
export void clearComputeReflectionExtensionsForTests() {
	computeReflectionExtensions().clear();
}

/**
 * 按 shader 键查执行元数据（内建基础表 → 扩展注册序；未命中返回 nullptr）。
 * @param shader shader 文件名（basename，如 "training_loss.comp.slang"）
 */
export const ComputeShaderExecMeta* computeReflectionFindExecMeta(std::string_view shader) {
	if (const ComputeShaderExecMeta* base = findComputeShaderExecMeta(shader); base != nullptr)
		return base;
	for (const auto& extension : computeReflectionExtensions())
		for (const ComputeShaderExecMeta& entry : extension.execMeta)
			if (entry.shader == shader)
				return &entry;
	return nullptr;
}

/**
 * 按 shader 键查 binding 行（内建基础表行 → 扩展表行，第一个匹配胜出；未命中 = 空 span）。
 * @param shader shader 文件名（basename）
 */
export std::span<const RgComputeBinding> computeReflectionBindings(std::string_view shader) {
	for (const auto& row : computeBindingTableRows())
		if (row.shader == shader)
			return row.bindings;
	for (const auto& extension : computeReflectionExtensions())
		for (const auto& row : extension.bindingTables)
			if (row.shader == shader)
				return row.bindings;
	return {};
}

/**
 * shader 是否在 binding 表族里（内建基础表行 ∪ 扩展表行）。
 * @param shader shader 文件名（basename）
 */
export bool computeReflectionShaderKnown(std::string_view shader) {
	for (const auto& row : computeBindingTableRows())
		if (row.shader == shader)
			return true;
	for (const auto& extension : computeReflectionExtensions())
		for (const auto& row : extension.bindingTables)
			if (row.shader == shader)
				return true;
	return false;
}

/**
 * 全部已知 shader 名（内建基础表 → 扩展注册序；去重、保序）。
 * @return shader 名清单（元素指向静态表字符串，寿命 = 表寿命）
 */
export std::vector<std::string_view> computeReflectionShaderNames() {
	std::vector<std::string_view> names;
	for (const auto& row : computeBindingTableRows())
		names.push_back(row.shader);
	for (const auto& extension : computeReflectionExtensions())
		for (const auto& row : extension.bindingTables)
			if (std::ranges::find(names, row.shader) == names.end())
				names.push_back(row.shader);
	return names;
}

}  // namespace Knodax
