module render_graph_features:extensions;

import render_graph_features;
import kdxstd;
import render_graph;
import runtime_config;

// 图扩展注册表实现分区（Stage 2，债-242）。
//
// 注册表是进程级单例（与 `render_graph:buffers` 同一条先例）：启动期单线程写、之后
// 只读；显式 startup 注册，无全局构造自注册；重复 id 响亮失败；固定表序 = 注册序。
// 不放进主接口，避免给所有 `import render_graph_features` 的单元增加闭包。

namespace Knodax {
namespace {

/** 注册表本体（函数内 static = 无全局构造顺序问题）。 */
struct GraphExtensionRegistry {
	std::vector<RgGraphExtensionDesc> entries;
};

/** 进程级注册表单例。 */
GraphExtensionRegistry& registry() {
	static GraphExtensionRegistry instance;
	return instance;
}

/** 取单个扩展的词表（未声明回空）。 */
RgGraphExtensionVocabulary vocabularyOf(const RgGraphExtensionDesc& entry) {
	if (entry.vocabulary == nullptr)
		return {};
	return entry.vocabulary(entry.context.get());
}

/** 按当前注册表重建扩展 compute pass state 词表（回滚后保证无残留）。 */
void rebuildExtensionPassStates() {
	clearGraphExtensionComputePassStatesForTests();
	for (const auto& entry : registry().entries)
		registerGraphExtensionComputePassStates(vocabularyOf(entry).computePassStates);
}

/** 收集扩展词表某一档（按注册序 flatten）。 */
template <class Pick>
std::vector<std::string_view> collectExtensionWords(Pick pick) {
	std::vector<std::string_view> out;
	for (const auto& entry : registry().entries) {
		const auto words = pick(vocabularyOf(entry));
		out.insert(out.end(), words.begin(), words.end());
	}
	return out;
}

}  // namespace

/** 注册扩展（重复 id 抛 std::runtime_error；声明/契约见主接口）。 */
void registerGraphExtension(RgGraphExtensionDesc desc) {
	if (desc.id.empty())
		throw std::runtime_error("render_graph_features: graph extension id is empty");
	auto& entries = registry().entries;
	for (const auto& entry : entries)
		if (entry.id == desc.id)
			throw std::runtime_error("render_graph_features: duplicate graph extension '"
				+ std::string{desc.id} + "'");
	entries.push_back(std::move(desc));
	const auto& entry = entries.back();
	try {
		if (entry.onRegister != nullptr)
			entry.onRegister(entry.context.get());
		if (entry.vocabulary != nullptr)
			registerGraphExtensionComputePassStates(
				entry.vocabulary(entry.context.get()).computePassStates);
	} catch (...) {
		entries.pop_back();
		rebuildExtensionPassStates();
		throw;
	}
}

/** 清空扩展注册表（测试隔离用；逆序回调 onUnregister + 同步清空扩展 state/同步 buffer 词表）。 */
void clearGraphExtensionsForTests() {
	auto& entries = registry().entries;
	for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
		if (it->onUnregister == nullptr)
			continue;
		try {
			it->onUnregister(it->context.get());
		} catch (...) {
			// 清理期异常不阻断其余扩展注销与注册表清空。
		}
	}
	entries.clear();
	clearGraphExtensionComputePassStatesForTests();
	// 先例 = pass_states：扩展注销可能漏清时，测试隔离同步清空图计划同步 buffer 名册。
	clearGraphPlanSyncedBuffersForTests();
}

/** 当前注册的扩展（注册序）。 */
std::span<const RgGraphExtensionDesc> graphExtensions() {
	return registry().entries;
}

/** 收集计划脚本声明（声明/契约见主接口）。 */
std::vector<RgGraphExtensionPlanScript> graphExtensionPlanScripts(const RuntimeConfig& runtime) {
	std::vector<RgGraphExtensionPlanScript> out;
	for (const auto& entry : registry().entries) {
		if (entry.planScripts == nullptr)
			continue;
		auto scripts = entry.planScripts(entry.context.get(), runtime);
		for (auto& script : scripts)
			out.push_back(std::move(script));
	}
	return out;
}

/** 应用扩展命名能力位（声明/契约见主接口）。 */
void applyGraphExtensionCapabilities(RgCapability& capability) {
	for (const auto& entry : registry().entries) {
		if (entry.capabilityKey.empty() || entry.capabilityAvailable == nullptr)
			continue;
		capability.setExtension(entry.capabilityKey,
			entry.capabilityAvailable(entry.context.get()));
	}
}

/** 收集已注册扩展的附件/pass 名（声明/契约见主接口）。 */
std::vector<std::string_view> graphExtensionVocabularyNames() {
	return collectExtensionWords([](const RgGraphExtensionVocabulary& v) { return v.names; });
}

/** 收集已注册扩展的特性 id（声明/契约见主接口）。 */
std::vector<std::string_view> graphExtensionVocabularyFeatureIds() {
	return collectExtensionWords([](const RgGraphExtensionVocabulary& v) { return v.featureIds; });
}

}  // namespace Knodax
