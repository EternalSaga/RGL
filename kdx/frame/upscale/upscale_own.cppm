module;
// 本模块无 GMF 头：STL 经 kdxstd，Vulkan 经 kdxvk。
export module upscale_own;

/**
 * upscale_own —— 阶段 3 自家上采样（`upscale.fsr_own`）的**图内 8 节点体 + 运行时**（kdxframe）。
 *
 * ## 缝 = dispatch / 状态机 / 录制所有权那一半
 *
 * 图拥有 8 条 pass 的位置 / 23 枚图属附件规格（`render_graph` 的 `upscaleOwnAttachmentDescs`
 * 单源）与布局链/barrier；本模块拥有 `UpscaleContext` 状态机（`upscale_params`）、每帧
 * 8 套 push 常量、ping-pong 两套 shader object（8 pass × 奇偶）、16 条 clear/discard/reset
 * 动作的节点体录制（`upscale_actions` 决策 + clear 后的 General→General 自屏障）与 dispatch。
 *
 * ## 布局/同步纪律
 *
 *  · 图属附件的布局转换全由图的 barrier 计划发；本模块只在 owning pass 的 dispatch 前
 *    发 `vkCmdClearColorImage`（GENERAL 布局允许 clear；不改图属布局）并补 clear→dispatch
 *    的 General→General 访问屏障；
 *  · 8 条 pass 的 `ComputeRegistry` 条目名 = `state` = `upscale_tables` 的 `stateName`；
 *  · 门关（图里没有 `upscale_prepare_inputs`）= 不构造 runtime/节点体 = 零分配零命令。
 *
 * ## 资源
 *
 * 23 枚图属附件由 RT 缓存托管，本模块构造期按同一份图规格 ensure 取槽（`spdMips` 显式
 * 描述符链要求先于执行器存在）；16 个 shader object 归 runtime（RAII）；1×1 缺省
 * exposure/reactivity 用的是图属 reserved 附件，构造期一次性清零。
 *
 * ## 生命周期
 *
 * `registerUpscaleOwnBodies` 由装配层在终图含 `upscale_prepare_inputs` pass 时调用；8 条
 * 节点体共享一个 `std::shared_ptr<UpscaleOwnRuntime>`，所有权随 `ComputeRegistry`。
 */

import kdxstd;
import kdxvk;
import vk_device;           // DeviceContext
import vk_resources;        // Resources
import render_target_cache; // RenderTargetCache
import render_graph;        // CompiledRenderGraph（登记判据/图事实输入）
import compute_registry;    // ComputeRegistry
import runtime_config;      // FsrTunablesLive（阶段 5：fsr 块运行期旋钮活值载体）
import upscale_types;       // 阶段 3B-2b-1：UpscaleFrameParityState（跨模块相位共享）

namespace Knodax {

/**
 * 自家上采样节点体登记（8 条 `ComputePassBody`，共享一个运行时）。
 *
 * 判据 = 终图里有 `upscale_prepare_inputs` compute pass（图事实，与执行器核对同一表达式）；
 * 门关 = 不构造（零分配零命令）。色/速度场输入名从图事实查询面 `graphFsrInputs` 解析
 * （与 plan 的链头选择 / vendor `registerFsrBody` 同一个来源）。
 *
 * @param registry       compute 条注册表（条目名 = `upscale_tables` 的 stateName）
 * @param graph          终图编译产物（pass / 附件事实）
 * @param renderExtent   首建渲染分辨率
 * @param upscaleExtent  首建上屏分辨率
 * @param temporal       时域累积开关（resolveFsrTemporal 裁决后）
 * @param fsrTunablesLive 阶段 5：fsr 块运行期旋钮活值载体（每帧 build 前同步进 tunables；
 *                        热重载即时生效；`/state fsr.tunables` 读同一份）
 * @param frameParity     阶段 3B-2b-1：本帧相位共享（训练反向段读同一份；nullptr = 不发布）
 * @param optimizer       阶段 3B-2b-4：host 优化器共享上下文（nullptr = 优化器关 = 交付写者）
 * @throw std::runtime_error 图事实输入不齐 / 缺槽 / makeMappedCompute 构造期抛
 */
export void registerUpscaleOwnBodies(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, bool temporal,
	std::shared_ptr<FsrTunablesLive> fsrTunablesLive,
	std::shared_ptr<UpscaleFrameParityState> frameParity = nullptr,
	std::shared_ptr<UpscaleOptimizerState> optimizer = nullptr);

}  // namespace Knodax
