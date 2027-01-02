module render_graph_features:catalog_names;

import render_graph_features;  // RgSwitchCost / RgRefusalCode / RgFeatureStatus（主接口导出枚举）
import kdxstd;

// 目录枚举 → 可读串的名称映射分区（从 :catalog 拆出，2026-12-20）。
//
// ## 为什么是一条缝（判据 = 职责，不是文件余量）
// 名称映射只吃主接口导出的枚举、不碰目录数据/意图映射；`:catalog` 在补水面 water_hist/
// water_commit 目录申报后实测 501/500 代码行，按职责把这三位纯枚举→串映射搬出，不压行数。

namespace Knodax {

/** 切换代价档名字（声明与契约见主接口）。 */
std::string_view switchCostName(RgSwitchCost cost) {
	switch (cost) {
		case RgSwitchCost::hot: return "hot";
		case RgSwitchCost::graph: return "graph";
		case RgSwitchCost::device: return "device";
		case RgSwitchCost::reload: return "reload";
	}
	return "?";
}

/** 拒绝码名字（声明与契约见主接口）。 */
std::string_view refusalCodeName(RgRefusalCode code) {
	switch (code) {
		case RgRefusalCode::none: return "none";
		case RgRefusalCode::unknownSlot: return "unknown-slot";
		case RgRefusalCode::unknownChoice: return "unknown-choice";
		case RgRefusalCode::unknownFeature: return "unknown-feature";
		case RgRefusalCode::capabilityMissing: return "capability-missing";
		case RgRefusalCode::missingFeature: return "missing-feature";
		case RgRefusalCode::invalidEdit: return "invalid-edit";
		case RgRefusalCode::overrideRejected: return "override-rejected";
		case RgRefusalCode::notRuntimeEditable: return "not-runtime-editable";
		case RgRefusalCode::missingAnchor: return "missing-anchor";
		case RgRefusalCode::ambiguousAnchor: return "ambiguous-anchor";
		case RgRefusalCode::missingRole: return "missing-role";
		case RgRefusalCode::nameCollision: return "name-collision";
		case RgRefusalCode::orderConflict: return "order-conflict";
		case RgRefusalCode::providesMismatch: return "provides-mismatch";
		case RgRefusalCode::featureNotActive: return "feature-not-active";
		case RgRefusalCode::legacyNotPlanned: return "legacy-not-planned";
		case RgRefusalCode::unknownParam: return "unknown-param";
		case RgRefusalCode::compileFailed: return "compile-failed";
		case RgRefusalCode::notCommittable: return "not-committable";
		case RgRefusalCode::revisionConflict: return "revision-conflict";
		case RgRefusalCode::count: return "count";
	}
	return "?";
}

/** 特性状态名字（声明与契约见主接口）。 */
std::string_view featureStatusName(RgFeatureStatus status) {
	switch (status) {
		case RgFeatureStatus::active: return "active";
		case RgFeatureStatus::inactive: return "inactive";
		case RgFeatureStatus::unavailable: return "unavailable";
		case RgFeatureStatus::unknown: return "unknown";
	}
	return "?";
}

}  // namespace Knodax
