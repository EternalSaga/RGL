module;
/**
 * scene_render_config —— 「渲染该用哪份 SPV」这一小撮配置事实（kdxbase，零设备）。
 *
 * ## 这条缝是什么
 *
 * `shader_registry`（kdxframe）要的只有 `PipelineSpec`：规格名 + mesh/frag/task 的 SPV 路径。
 * 而它原先吃的是整份 `scene_config` —— 那份模块同时装着场景构成（entities）、灯、环境、
 * TAA 调参，**并且 import 物理**（entities[].physics 段要 `PhysicsMotion` /
 * `PhysicsShapeKind`）。⟹ 「kdxframe 的 import 闭包看得见物理」这条边不是谁写错的，
 * 是**顺带**带进来的（docs/物理模块化_plan.md §1.2 点名的第一条易漏边）。
 *
 * ## 为什么按职责切，而不是让调用方传参数进来
 *
 * 判据 = 消费时机与失效形态：本模块的字段在**启动期装配管线表**时一次消费完
 * （ShaderRegistry 构造 → 烘成条目），失效形态 = 「选错 SPV 对」；`scene_config` 剩下的是
 * 「场景里有什么、长什么样」，失效形态 = 「实体没注册 / 参数没生效」，且它归 Lua 装载器。
 * 两类改动原因不重合；混在一处时 kdxframe 每加一条渲染条目都要跟着重编一份场景配置 BMI。
 *
 * ## 消费者
 *
 * - `shader_registry` 与它的实现分区（唯一直接消费者）；
 * - `scene_config` 用 `export import` 重新导出 ⟹ 原先经 `import scene_config;` 拿
 *   `PipelineSpec` 的地方（main:* / tests）零改动。
 */
export module scene_render_config;

import kdxstd;

namespace Knodax {

/**
 * 一条 pipeline 规格：shader 风格的 SPV 路径（由 configs/scene.lua 传入，
 * 取代原 vkrenderer.cppm 里写死的 SPV 文件名）。
 */
export struct PipelineSpec {
	std::string name;    // 条目名（如 "deferred_geometry" / "model"）
	std::string meshSpv; // mesh shader SPV 相对路径
	std::string fragSpv; // fragment shader SPV 相对路径
	/** task stage 的 SPV 相对路径（★M-3T-a，docs/mdi_plan.md §19.16）。
	 *  🔴 **空 = 无 task stage**（= 改前形态：两条 createInfo + `NO_TASK_SHADER_BIT`）。
	 *  本字段是聚合**末尾**追加 + 带默认成员初始化器 ⟹ 既有全部三元素 brace-init 点不到它。
	 *  🔴 `= {}` 不是可选写法：本构建开 `-Werror,-Wmissing-field-initializers`，不带 DMI 则
	 *  20 处三元素 brace-init 当场编不过（实测；带 DMI 后该规则不对"有默认值的成员"出声）。 */
	std::string taskSpv = {};
};

}  // namespace Knodax
