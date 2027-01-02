module;
export module training_pass;

/**
 * training_pass —— 阶段 3B-2a/3B-2b-1/3B-2b-2b/3B-2b-2c/3B-2b-2d dev-only 训练图特性（`upscale.train`）的
 * **图内 loss+反向段节点体**接口（阶段 4b 编入 `kdxsub_training` SHARED，文件仍住
 * frame/upscale zone；实现住实现分区 `training_pass:impl`，构造期装配住接口分区
 * `training_pass:runtime`）。
 *
 * 缝 = 接口瘦身：装配层（main:fsr_node）只需按图事实登记节点体，不应背训练运行时/
 * GT 读取/`shader` 工厂的整条 import 闭包（实测直接 import 实现会把 main_fsr_node 闭包
 * 53→66 撞 60 预算）。接口分区仍属同一模块，callers 只 import 本接口声明。
 *
 * 契约（完整见实现分区文件头）：图里有基础 9 条 compute pass（`training_gt_upload` /
 * `training_loss` / `training_loss_reduce` / `training_rcas_adjoint` /
 * `training_accum_adjoint` / `training_accum_lr_adjoint` / `training_instability_adjoint` /
 * `training_reactivity_adjoint` / `training_dparams_reduce`）时登记节点体；其中 5 条
 * recipe 反向 pass（rcas/accum/accum_lr/instability/reactivity）由 `training_pass:shaders`
 * 的通用 `RecipeBackwardBody` 按编译器 `RgComputeExecutionDesc` 驱动，其余为保留专用体；
 * `loss="l2_temporal"` 形态另含 6 条 compute（`training_prev_gt_upload` /
 * `training_velocity_upload` / `training_temporal_dloss` 与切片 3a 的
 * `training_temporal_prev_out_clear` / `_adjoint` / `_finalize`）+ 帧末 blit
 * `training_prev_out_commit`（图形态必须与 `TrainingConfig.loss` 一致，不符 = 硬失败）；
 * 全部都不在 = 门关零构造；只有部分 = 硬失败。
 */

import kdxstd;
import kdxvk;                // vk::Extent2D
import vk_device;            // DeviceContext
import vk_resources;         // Resources
import render_target_cache;  // RenderTargetCache
import render_graph;         // CompiledRenderGraph
import compute_registry;     // ComputeRegistry
import training_config;      // TrainingConfig（阶段 4b 自 runtime_config 迁出）
import upscale_types;        // 阶段 3B-2b-1/3B-2b-2b：UpscaleFrameParityState（相位+常量共享）

namespace Knodax {

/**
 * 登记训练 loss+反向段的 9 条图内 compute 节点体（契约见实现分区 `training_pass:impl`）。
 * @param registry       compute 条注册表（条目名 = kTraining*State）
 * @param device         设备层
 * @param resources      资源层
 * @param rtCache        RT 缓存（14 枚训练图附件托管）
 * @param graph          终图编译产物（图事实判据 + 链头色输入解析）
 * @param renderExtent   首建渲染网格
 * @param upscaleExtent  首建上屏/输出分辨率（GT 必须与它同尺寸）
 * @param config         训练子系统配置（null 或 !enabled 而图里有训练 pass = 硬失败）
 * @param optimizer      阶段 3B-2b-4：host 优化器共享上下文（非空时构造期挂 gradient 源；
 *                       `config->optimizer != none` 而实际缺训练 pass = 硬失败）
 * @param frameParity    阶段 3B-2b-1/3B-2b-2b：前向 ping-pong 相位 + 常量快照共享
 * @param gtPixels       宿主已按训练配置加载的 GT 像素（`rgba32_sfloat` 行紧凑；由装配层
 *                       用 `training_dataset` 唯一入口加载，训练图/配置未激活时为空）
 * @param gtWidth/gtHeight GT 尺寸（与输出分辨率同尺寸校验在节点体构造期）
 * @param prevGtPixels   阶段 4 切片 2：`loss="l2_temporal"` 时 `frame_index-1` 的 GT 像素
 *                       （`rgba32_sfloat`，输出分辨率；l2 时为空 ⟹ 零挂载）
 * @param velocityPixels 阶段 4 切片 2：当前帧 velocity 像素（4 通道 float，render 网格；l2 为空）
 * @param velocityWidth/velocityHeight velocity 尺寸（必须 = render 网格）
 * @throw std::runtime_error 图有训练 pass 但配置缺失/GT 读不到/尺寸不符/非有限/槽缺失/
 *        图形态与 `config->loss` 不一致
 */
export void registerTrainingBodies(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, const TrainingConfig* config,
	std::shared_ptr<UpscaleOptimizerState> optimizer,
	std::shared_ptr<UpscaleFrameParityState> frameParity, std::vector<float> gtPixels,
	uint32_t gtWidth, uint32_t gtHeight, std::vector<float> prevGtPixels,
	std::vector<float> velocityPixels, uint32_t velocityWidth, uint32_t velocityHeight);

/**
 * 终图里是否存在训练 GT 上传 pass（`training_gt_upload`，compute）。
 *
 * 为什么经本接口而不是让装配层 import 训练名字常量：`training_feature_body` 闭包已贴
 * 60 预算，主接口已 import `render_graph`（拿 `CompiledRenderGraph`），本谓词的实现住
 * `training_pass:impl`（消费训练自持的 pass 名字），装配层零新增 import（Stage 5）。
 * @param graph 编译后的终图
 * @return true = 图里有 `training_gt_upload` compute pass（训练 loss 段已挂载）
 */
export bool trainingGraphHasGtUploadPass(const CompiledRenderGraph& graph);

}  // namespace Knodax
