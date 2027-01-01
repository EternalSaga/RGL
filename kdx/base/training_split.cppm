module;
/**
 * training_split —— 外置训练/留出（split）列表的读取/校验与查询（kdxbase，零设备）。
 *
 * 不改 `gt-dynamic-seq-v1` manifest schema：训练/验证划分住独立 JSON 文件
 * （`schema = "gt-split-v1"`，根键白名单恰好 `schema`/`train`/`validation`，无其它可选键）：
 *
 * ```
 * {"schema":"gt-split-v1","train":["<序列 id 或相对路径>",...],"validation":[...]}
 * ```
 *
 * 严格解析（缺/错/空/重复/重叠一律 `ConfigLoadFailed`，消息点名路径 + 列表 + 项）：
 *   · `schema` 精确 `gt-split-v1`；未知根键拒；
 *   · `train`/`validation` 均非空数组、元素非空字符串；
 *   · 同一列表内重复项拒（**归一化后**比较）；`train` 与 `validation` 重叠拒（留出隔离
 *     硬判据）；
 *   · 项必须是相对路径（不得以 `/`/`\\` 开头）且不得越出列表根（`..` 弹出越过根拒）。
 *
 * **词法归一化口径**（`trainingSplitNormalize`，装载与查询共用同一份）：
 *   1. `\\` → `/`；
 *   2. 连续 `/` 折叠、尾部 `/` 去掉（`a//b/` ≡ `a/b`）；
 *   3. `./` 与 `.` 段丢弃（`./a` ≡ `a`）；
 *   4. `..` 弹出前一段（`a/../b` ≡ `b`；无法弹出时保留前导 `..`，装载期按「越出根」拒）；
 *   5. 不做文件系统解析/不要求路径存在、不做大小写折叠、不做 Unicode 归一化。
 *
 * 本刀只做数据侧：不接 `TrainingConfig`/训练循环。实现住实现分区 `training_split:impl`
 * （接口只给值类型/声明）。
 */
export module training_split;

import kdxstd;
import vkerror;

namespace Knodax {

/** 一个序列键在列表里的角色。 */
export enum class TrainingSplitRole {
	kNone,        ///< 不在任何列表
	kTrain,       ///< train
	kValidation,  ///< validation（留出集）
};

/** 训练/留出划分列表（装载后元素已按 `trainingSplitNormalize` 归一化，顺序保留）。 */
export struct TrainingSplitList {
	std::vector<std::string> train;       ///< 训练序列键（相对路径，已归一化）
	std::vector<std::string> validation;  ///< 留出序列键（相对路径，已归一化，与 train 不相交）
};

/**
 * 词法归一化一个序列键/相对路径（纯函数，无文件系统访问；口径见模块头注释）。
 * @param key 原始键（可含 `./`、重复/尾部斜杠、`\\`、`..`）
 * @return 归一化后的相对键
 */
export [[nodiscard]] std::string trainingSplitNormalize(std::string_view key);

/**
 * 查询 `sequenceId` 在列表中的角色（查询键与列表项都经同一份归一化后比较）。
 * 绝对路径/空/越根键一律 `kNone`（与装载期拒绝口径一致，不会与合法相对键误碰）。
 * @param list 划分列表（空表 = 全部 `kNone`）
 * @param sequenceId 待查序列 id/相对路径
 * @return 角色
 */
export [[nodiscard]] TrainingSplitRole trainingSplitRole(const TrainingSplitList& list,
	std::string_view sequenceId);

/** `sequenceId` 是否在任一列表里（`trainingSplitRole(...) != kNone`）。 */
export [[nodiscard]] bool trainingSplitContains(const TrainingSplitList& list,
	std::string_view sequenceId);

/**
 * 读取并严格校验一个 `gt-split-v1` 列表文件。
 * @param path 列表 JSON 路径（不要求数据集目录存在）
 * @return 归一化后的划分列表；任何缺/错/空/重复/重叠 = ConfigLoadFailed（点名路径/项）
 */
export [[nodiscard]] std::expected<TrainingSplitList, Error> loadTrainingSplitList(
	std::string_view path);

}  // namespace Knodax
