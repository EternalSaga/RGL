module;
export module training_pass;

/**
 * training_pass —— 阶段 3B-2a/3B-2b-1/3B-2b-2b/3B-2b-2c/3B-2b-2d dev-only 训练图特性（`upscale.train`）的
 * **图内 loss+反向段节点体**接口（kdxframe；实现住实现分区 `training_pass:impl`，构造期
 * 装配住接口分区 `training_pass:runtime`）。
 *
 * 缝 = 接口瘦身：装配层（main:fsr_node）只需按图事实登记 9 条节点体，不应背训练运行时/
 * GT 读取/`shader` 工厂的整条 import 闭包（实测直接 import 实现会把 main_fsr_node 闭包
 * 53→66 撞 60 预算）。接口分区仍属同一模块，callers 只 import 本接口声明。
 *
 * 契约（完整见实现分区文件头）：图里有 `training_gt_upload` / `training_loss` /
 * `training_loss_reduce` / `training_rcas_adjoint` / `training_accum_adjoint` /
 * `training_accum_lr_adjoint` / `training_instability_adjoint` /
 * `training_reactivity_adjoint` / `training_dparams_reduce` 九条 compute pass 时登记
 * loss+反向段节点体（GT 上传 → 占位线性 HDR RGB L2 + dL/dout → 固定顺序二段归约 →
 * rcas adjoint → pass7 adjoint replay（velocity 局部梯度 + HR 局部梯度）→ LR gather 转置
 * → pass6 图内 adjoint（mask 邻接贡献）→ pass5 4 旋钮重放 → dParams 固定顺序三段归约）；
 * 九条都不在 = 门关零构造；只有部分 = 硬失败。
 */

import kdxstd;
import kdxvk;                // vk::Extent2D
import vk_device;            // DeviceContext
import vk_resources;         // Resources
import render_target_cache;  // RenderTargetCache
import render_graph;         // CompiledRenderGraph
import compute_registry;     // ComputeRegistry
import runtime_config;       // TrainingConfig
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
 * @throw std::runtime_error 图有训练 pass 但配置缺失/GT 读不到/尺寸不符/非有限/槽缺失
 */
export void registerTrainingBodies(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, const TrainingConfig* config,
	std::shared_ptr<UpscaleOptimizerState> optimizer,
	std::shared_ptr<UpscaleFrameParityState> frameParity, std::vector<float> gtPixels,
	uint32_t gtWidth, uint32_t gtHeight);

}  // namespace Knodax
