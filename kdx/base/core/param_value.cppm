export module param_value;

import kdxstd;

// 节点参数值（纯值，零设备、零 entt、零配置）从 render_graph_features 下沉到 kdxbase。
//
// ## 为什么这是一条缝（拆的判据 = 谁需要它，不是文件余量）
// hot 镜像表（scene_param_mirror）住在 kdxbase：它只吃「节点名 + 一枚参数值」写 SceneEnv /
// SsrTuning，两者都在 kdxbase。若 RgParamValue 仍住在 kdxscene，kdxbase 就得反向 import
// kdxscene —— 库边界会被打断，且「无设备可测」这条 kdxbase 的承诺也随之破掉。
// render_graph_features 用 `export import param_value;` 重导出，62 处既有调用点零改动。

namespace Knodax {

/** 参数值（schema 类型恰好一项有意义：number / boolean / text）。 */
export struct RgParamValue {
	std::string name;     ///< 参数名
	double number = 0.0; ///< integer/floating 值
	bool boolean = false;///< boolean 值
	std::string text;     ///< enumeration 值

	/** 值相等（事务/测试比较用）。 */
	bool operator==(const RgParamValue&) const = default;
};

}  // namespace Knodax
