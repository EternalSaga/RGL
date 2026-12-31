module;
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
//
// upscale_param_registry —— 自家上采样可训练/候选参数注册表（kdxbase，零设备）。
//
// ## 为什么单独一个模块（拆的判据 = 职责边界，不是文件余量）
//
// 之前只有 `UpscaleTunables` 这个 5+2 字段的运行期值组；shader 里还有大量编译期常量
// 与内联数值（阈值/权重/尺度）没有统一清单。本模块把它们收成**唯一清单**：
// 名称 / 消费 pass / 默认值 / 合法域 / 当前存储位置 / 可导分类 / 是否首期训练 /
// 单一来源锚。它不持有运行期值、不读配置、不新增 `fsr.tunables` 键，只做声明表。
//
// 单一来源约定：
//  · 5 旋钮 + sharpness + enableSharpening 的默认值直接引用 `UpscaleTunables{}`
//    （其五枚又引用 `FsrTuning{}`），本模块不另抄数字；
//  · shader 常量的默认值仍以 shader 源码为准，本表只带用于对账的数值与源码锚；
//    单测 `tests/test_upscale_param_registry.cppm` 逐条校验「源码锚存在 + 数值对账」。
//
// 固定梯度表（8 pass 非可导点与反向代理）见 `docs/FSR纳入自身_规范.md` §3.4。

export module upscale_param_registry;

import kdxstd;

namespace Knodax {

/** 参数消费的 pass / 共享组（与 `UpscalePass` 8 项 + shared/host 对应）。 */
export enum class UpscaleParamGroup : uint8_t {
	prepareInputs = 0,
	lumaPyramid = 1,
	shadingChangePyramid = 2,
	shadingChange = 3,
	prepareReactivity = 4,
	lumaInstability = 5,
	accumulateSharpen = 6,
	rcas = 7,
	shared = 8,
	host = 9,
};

/** 当前存储位置（不是未来目标位置）：CB/push、RCAS 常量、宿主调度、shader 编译期常量。 */
export enum class UpscaleParamStorage : uint8_t {
	pushConstant = 0,    ///< 已在各 pass push/CB（从 UpscaleTunables 来）
	rcasConfigPush = 1,  ///< 经主机 upscaleRcasConfig → UpscaleRcasPush
	hostDispatch = 2,    ///< 宿主调度/装配期门，不进 shader CB
	shaderConstant = 3,  ///< 当前是 shader static const / 内联数值（未来候选参数缓冲）
};

/** 作为可训练参数时的可导分类（计划 §3.4 的七类）。 */
export enum class UpscaleParamDiffClass : uint8_t {
	smooth = 0,
	kink = 1,
	hardGate = 2,
	quantize = 3,
	index = 4,
	bitTrick = 5,
	constant = 6,
};

/** 一条参数/常量登记项（纯值、零运行期状态）。 */
export struct UpscaleParamSpec {
	std::string_view name;           ///< 注册表键（旋钮用配置 snake_case，其余用源码名或描述名）
	UpscaleParamGroup group;         ///< 消费 pass / 共享组
	UpscaleParamStorage storage;     ///< 当前存储位置
	UpscaleParamDiffClass diffClass; ///< 可导分类（若暴露为参数）
	bool firstPhaseTrainable;        ///< 是否进入首期训练（5 旋钮 + sharpness）
	uint8_t componentCount;          ///< 1/2/3 分量
	std::array<double, 3> defaultValue; ///< 默认值（分量；未用槽为 0）
	double domainMin;                ///< 合法域下界（闭区间；≤ defaultValue）
	double domainMax;                ///< 合法域上界（闭区间；可为 +inf）
	std::string_view sourceFile;     ///< 源码文件（仓库相对路径）
	std::string_view sourceAnchor;   ///< 源码中必须出现的唯一锚片段
	std::string_view valueFormula;   ///< 默认值公式（对账用；旋钮为空 = 引用 UpscaleTunables）
	std::string_view storageDetail;  ///< 当前存储位置说明（push 字段/CB/源码常量名）
};

/** 全部登记项（顺序稳定 = 表内顺序）。 */
export std::span<const UpscaleParamSpec> upscaleParamSpecs();

/**
 * 按名字查一项；未登记返回 nullptr。
 * @param name 注册表键
 * @return 命中项或 nullptr
 */
export const UpscaleParamSpec* findUpscaleParam(std::string_view name);

/**
 * 值是否落在该项合法域内（逐分量；NaN 一律拒）。
 * @param spec  登记项
 * @param value 待判值
 * @return true = 有限且落在 [domainMin, domainMax]
 */
export bool upscaleParamInDomain(const UpscaleParamSpec& spec, double value);

}  // namespace Knodax
