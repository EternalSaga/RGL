// This file is part of the Knodax compute reflection contract layer.
//
// compute shader **执行元数据**的值类型契约（kdxbase 纯值，零设备、零生成器依赖）：
// `ComputePushField` / `ComputeShaderExecMeta`。`ComputePushFieldKind` 封闭词表仍住在
// `math_view`（单一来源，不在此重复声明）。
//
// ## 为什么单独成模块（拆的判据 = 职责边界）
//
// compute-push 执行元数据生成物有两批 disjoint 名单：基础 exec metadata
// （`compute_exec_metadata_generated`，kdxbase 内建）与训练自持表
// （`training_compute_exec_metadata_generated`，kdxsub_training 归属）。两批表项形状必须
// 一致（编译器查表与 push 字段消费共用一条路径），但同名类型各定义一份 = 同一 TU 同时
// import 两个生成模块时非限定名字二义。类型抽进本契约后，两侧生成物只
// `export import compute_exec_contract;`，类型身份全进程一份。
//
// 本模块只承载类型，不含表/查询：查询函数仍随各自生成物导出（名字按 symbol prefix 区分），
// 跨表查询由编译器注册表（compute_reflection_registry）按「内建基础表 → 扩展注册序」拼接。
export module compute_exec_contract;

import kdxstd;
import math_view;  // ComputePushFieldKind（封闭词表单一来源；不在此重复声明）

namespace Knodax {

	/**
	 * 一个 push 字段：名 + 编译器实查偏移/尺寸 + 类型档 + 是否显式 padding。
	 */
	export struct ComputePushField {
		std::string_view name;
		uint32_t offset;
		uint32_t size;
		ComputePushFieldKind typeKind;
		bool padding;
	};

	/** 一枚 shader 入口的执行元数据。 */
	export struct ComputeShaderExecMeta {
		std::string_view shader;
		std::string_view entry;
		std::string_view stage;
		bool hasThreadGroup;
		std::array<uint32_t, 3> threadGroup;
		std::string_view pushStruct;
		uint32_t pushSize;
		std::span<const ComputePushField> pushFields;
	};

}  // namespace Knodax
