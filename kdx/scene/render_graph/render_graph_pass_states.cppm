module;
/**
 * render_graph:pass_states —— 扩展 compute pass state 词表的进程级注册表（Stage 3，债-242）。
 *
 * 为什么住 `kdxsub_graph_contracts` 的 `render_graph` 契约模块而不是 `pass_vocabulary`
 * （kdxbase STATIC）：执行器（kdxframe → exe）与图编译器/扩展（kdxsub_graph_compiler /
 * kdxsub_training 共享库）都要查同一份扩展词表；静态库会在各链接目标里各留一份单例，
 * 训练扩展写进 compiler 的副本而执行器读自己空副本 = 静默拒绝训练 pass。契约共享库
 * 保证进程内唯一份（先例 = `render_graph:buffers` 注册表）。
 *
 * 内置词表仍是 `pass_vocabulary::kComputePassStates`（constexpr）；扩展词表由
 * `render_graph_features::registerGraphExtension` 在注册描述符时转发到这里，清空扩展
 * 注册表（测试隔离）同步清空本表。声明在 `render_graph.cppm` 主接口（既有消费者零改动）。
 */
module render_graph:pass_states;

import render_graph;
import kdxstd;
import pass_vocabulary;

namespace Knodax {
namespace {

/** 进程级扩展 state 注册表（启动期单线程写、运行期只读；固定表序 = 注册序）。 */
struct ExtensionPassStateRegistry {
	std::vector<std::string_view> entries;
};

/** 注册表单例（无全局构造顺序问题）。 */
ExtensionPassStateRegistry& registry() {
	static ExtensionPassStateRegistry instance;
	return instance;
}

}  // namespace

/** 登记一组扩展声明的 compute pass state（重复值保留一次；声明/契约见主接口）。 */
void registerGraphExtensionComputePassStates(std::span<const std::string_view> states) {
	auto& entries = registry().entries;
	for (std::string_view state : states)
		if (std::ranges::find(entries, state) == entries.end())
			entries.push_back(state);
}

/** 清空扩展 state 注册表（测试隔离用；声明/契约见主接口）。 */
void clearGraphExtensionComputePassStatesForTests() {
	registry().entries.clear();
}

/** compute pass state 是否被内置或扩展词表承认（声明/契约见主接口）。 */
bool isRegisteredComputePassState(std::string_view name) {
	if (isComputePassState(name))
		return true;
	const auto& entries = registry().entries;
	return std::ranges::find(entries, name) != entries.end();
}

/** 收集已注册扩展声明的 compute pass state（声明/契约见主接口）。 */
std::vector<std::string_view> graphExtensionComputePassStates() {
	return registry().entries;
}

}  // namespace Knodax
