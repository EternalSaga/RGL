module;
// 本模块无 GMF 头：Vulkan 类型经 kdxvk，STL 经 kdxstd（项目纪律唯一入口）。
export module upscale_own:core;

import kdxstd;
import kdxvk;
import VmaRaii;               // VmaBuffer（阶段 3B-1：参数缓冲 RAII 持有）
import upscale_types;         // UpscaleBinding / UpscalePass / UpscaleParitySlots / UpscaleFrameParityState
import upscale_params;        // UpscaleContext / UpscaleFrame / UpscaleTunables
import compute_registry;      // ComputePassBody（8 条节点体基类）
import render_graph;          // kUpscaleOwnSpdMipLevels / RgPassPlan
import frame_draw_list;       // FrameDrawList（setFrameContext 形参；不 import = 不同实体）
import vk_device;             // DeviceContext
import vk_resources;          // Resources
import render_target_cache;   // RenderTargetCache
import runtime_config;        // FsrTunablesLive（阶段 5：fsr 块五枚运行期旋钮活值载体）

// upscale_own 的内部共享面（接口分区；主接口不 re-export ⟹ 公开面零增长，形态照
// `rtgi_realtime:detail`）。
//
// ## 为什么是一条缝（判据 = 职责边界，不是文件余量）
//
// 本模块拆三块：`UpscaleOwnRuntime` 的**数据契约**（本分区）· 构造/装配（`:setup`）·
// 逐帧状态与录制（`:record`）。三块共享同一个 runtime 类型与附件槽表，必须有一个能被
// 兄弟分区 import 的落点；匿名 namespace 跨不了分区。本分区只放结构体与声明，不写
// GPU 调用，失效形态 = 字段/接口定义错（编译期直接红）。

namespace Knodax {

/**
 * 一枚自家图属附件的运行时槽表（构造期 ensure 后取号；槽号跨 resize 复用）。
 */
struct UpscaleOwnAttachmentSlot {
	std::string name;                         ///< 图附件名（= RT 缓存 key）
	int32_t binding = 0;                      ///< UpscaleBinding 数值
	vk::Format format = vk::Format::eUndefined;  ///< 实际图像格式（清值路径判据）
	std::optional<uint32_t> sampled;          ///< SAMPLED_IMAGE 堆槽
	std::optional<uint32_t> storage;          ///< STORAGE_IMAGE 堆槽（单 storage 档）
	/// SPD_MIPS 的逐 mip STORAGE 槽（每 mip 一枚；其他附件留空）
	std::array<std::optional<uint32_t>, kUpscaleOwnSpdMipLevels> spdMips;
};

/**
 * 自家上采样运行时（8 条 pass 共享：状态机 / 常量 / 槽表 / shader object）。
 *
 * 状态机本体 = `upscale_params`；本类只负责把 `FrameDrawList` 标量喂进去、按 plan 的
 * 附件名/槽表绑 shader、在 owning pass dispatch 前发清命令与自屏障。
 */
struct UpscaleOwnRuntime {
	DeviceContext* device = nullptr;
	Resources* resources = nullptr;
	RenderTargetCache* rtCache = nullptr;
	bool temporal = false;        ///< 时域累积开关（false = 每帧 reset 的纯空间）
	bool colorBaseSpace = false;  ///< 色输入已在基空间（内容位移申报 0）
	vk::Extent2D renderExtent{};
	vk::Extent2D upscaleExtent{};

	std::array<UpscaleOwnAttachmentSlot, 23> attachments{};  ///< 23 枚图属附件槽表
	std::array<int16_t, 64> bindingToIndex{};                ///< UpscaleBinding 数值 → 槽表下标
	uint32_t colorSlot = 0;       ///< 色输入 SAMPLED 槽（图事实链头）
	uint32_t velocitySlot = 0;    ///< 速度场 SAMPLED 槽
	uint32_t depthSlot = 0;       ///< 主深度 SAMPLED 槽
	uint32_t defaultExposureSlot = 0;   ///< 1×1 缺省曝光 SAMPLED 槽（rg32_sfloat {0,0}）
	uint32_t defaultReactivitySlot = 0; ///< 1×1 缺省反应性/透明度 SAMPLED 槽（r8_unorm 0）
	uint32_t linearClampSamplerSlot = 0;  ///< sampler heap 槽：线性 + clamp（vendor s_LinearClamp）
	uint32_t samplerDescriptorSize = 0;   ///< sampler heap 描述符尺寸（字节；:shaders 用）

	/// 阶段 3B-1：可训练参数缓冲（`UpscaleTrainableParams`，host-visible 映射 + STORAGE 描述符）。
	/// 本刀唯一写者 = 交付/配置热重载同步（`syncTrainableParams`，`fsr.tunables` 活值同值写）；
	/// 训练优化器写者下一刀。训练中热重载不得静默覆盖训练参数（需显式重置才写，写者互斥口径）；
	/// 非法热重载档在解析期被拒 → 活值不变 → 这里逐位比较相等即零操作（保留旧值）。
	VmaBuffer trainableParamsBuffer{};
	uint32_t trainableParamsSlot = 0;     ///< resource heap 槽（3 个消费 pass 烘焙绑定用）
	/// sampler create info 存成员（spec 允许驱动延迟解释，生命周期必须覆盖运行期）
	vk::SamplerCreateInfo linearClampSamplerInfo{};

	/// [pass][parity]：ping-pong 绑定槽按奇偶各烘一套 shader object
	std::array<std::array<std::optional<vk::raii::ShaderEXT>, 2>, kUpscalePassCount> shaders{};

	UpscaleTunables tunables{};  ///< 可训练参数组（默认 = vendor 基线；每帧随常量块 snapshot）
	/// 阶段 5：fsr 块五枚运行期旋钮活值载体（与 registry.ctx 同一 shared_ptr）。每帧 build
	/// 前同步进 `tunables`/`ctx.tunables` ⟹ 热重载改它下一帧即生效；与 `/state` 同一份。
	std::shared_ptr<FsrTunablesLive> fsrTunablesLive;
	/// 阶段 3B-2b-1：本帧 ping-pong 相位共享（与训练反向段同一份；nullptr = 门关/测试缺省）
	std::shared_ptr<UpscaleFrameParityState> frameParity;
	/// 阶段 3B-2b-4：dev-only host 优化器共享上下文（nullptr = 优化器关 = 写者仍是
	/// `fsr.tunables` 活值同步，交付路径逐位不变；非空 = 优化器接管参数写者，训练中
	/// `fsr.tunables` 热重载不静默覆盖）
	std::shared_ptr<UpscaleOptimizerState> optimizer;
	UpscaleContext ctx{};        ///< 常量/相位状态机（upscale_params）
	UpscaleFrame frame{};        ///< 当前帧常量/相位/组数快照
	bool frameValid = false;     ///< frame 是否已有本帧快照
	bool frameBuilt = false;     ///< 本帧是否已推进过状态机
	uint32_t builtFrameId = 0;   ///< 已建帧的引擎帧号
	bool frameFirstExecution = false;  ///< 本帧是否上下文首帧（firstExecutionClear 条件）
	bool dispatchedOnce = false;       ///< 是否 dispatch 过（首帧 reset 判据）
	std::optional<int64_t> lastDispatchNs;  ///< 上次 dispatch 单调时钟 ns（frameTimeDelta 口径）

	/** 本帧标量（`setFrameContext` 拷入；引用只在当次 record 期间有效）。 */
	struct PendingInputs {
		bool valid = false;
		uint32_t frameId = 0;
		float nearPlane = 0.05f;
		float farPlane = 1000.0f;
		float fovVertical = 1.0f;
		float jitterPx[2]{0.0f, 0.0f};
		float exposure = 1.0f;
		uint32_t historyEvents = 0u;  ///< HistoryEvents 位集（taa_jitter 口径）
	};
	PendingInputs pending;

	/**
	 * 构造：ensure 23 枚附件 + 建 16 个 shader object + 初始化 1×1 缺省资源（定义在 :setup）。
	 * @param device        设备层
	 * @param resources     资源层（descriptor heap / 深度采样槽）
	 * @param rtCache       RT 缓存（23 附件图属 RT 托管者）
	 * @param renderExtent  首建渲染分辨率
	 * @param upscaleExtent 首建上屏分辨率
	 * @param colorName     图里链头色输入附件名
	 * @param velocityName  图里速度场附件名
	 * @param colorBaseSpace 色输入是否已在基空间（内容位移申报 0）
	 * @param temporal      时域累积开关（false = 每帧 reset 的纯空间）
	 * @param fsrTunablesLive 阶段 5：fsr 块六枚运行期旋钮活值载体（构造初值 + 每帧同步源；
	 *                        nullptr = 回落 `FsrTuning{}` 默认）
	 * @param frameParity     阶段 3B-2b-1：本帧相位共享（训练反向段读同一份）
	 * @param optimizer       阶段 3B-2b-4：host 优化器共享上下文（nullptr = 优化器关）
	 */
	UpscaleOwnRuntime(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, std::string colorName,
		std::string velocityName, bool colorBaseSpace, bool temporal,
		std::shared_ptr<FsrTunablesLive> fsrTunablesLive = nullptr,
		std::shared_ptr<UpscaleFrameParityState> frameParity = nullptr,
		std::shared_ptr<UpscaleOptimizerState> optimizer = nullptr);

	/**
	 * 注入本帧标量（8 条 pass 各自调一次；同帧值相同，拷贝幂等）。
	 * @param list 本帧绘制列表（引用只在本次 record 期间有效，立刻拷标量）
	 */
	void setFrameContext(const FrameDrawList& list);

	/**
	 * 帧首：extent 变化 → 重建常量上下文（等价 vendor 重建 context，历史全丢）。
	 * @param render  本帧渲染网格
	 * @param upscale 本帧上屏 extent
	 */
	void preFrame(vk::Extent2D render, vk::Extent2D upscale);

	/**
	 * 阶段 3B-1：把 `UpscaleTunables` 同值写入 GPU 参数缓冲（交付/配置热重载写者）。
	 *
	 * 映射 = `upscaleTrainableParamsFromTunables`（5 旋钮 + 主机 `upscaleRcasConfig` 的
	 * `rcasConfig`；与 `upscaleBuildFrame` 逐位恒等）。逐位未变 = 零操作（不 wait/flush）；
	 * 变更时先 `waitIdle` 再覆写并 flush（frames-in-flight 下单份缓冲安全；训练优化器写者
	 * 下一刀再换帧槽/双缓冲）。写者互斥：训练优化器写者下一刀接入，训练中本热重载写者
	 * 不静默覆盖参数（仅显式重置可写）；本刀只交付/配置写者。
	 * 本方法定义在 `:setup`，调用方不需要额外 import。
	 * @param tunables 本帧可训练参数组
	 */
	void syncTrainableParams(const UpscaleTunables& tunables);

	/**
	 * 录一条 pass（`:record` 定义）：清值 + 自屏障 + push + dispatch。
	 * @param pass         本节点体负责的 pass
	 * @param cmd          本帧命令缓冲
	 * @param renderExtent 本帧渲染网格（仅归因旁证；常量取 preFrame 缓存的 extent）
	 */
	void recordPass(UpscalePass pass, vk::raii::CommandBuffer& cmd, vk::Extent2D renderExtent);
};

/**
 * 阶段 3B-2b-4：优化器是否接管参数写者（`rt.optimizer` 存在且策略非 none）。
 * 判据单源：`syncTunablesFromLive` / `preFrame` 的 live apply 门与 `buildFrameIfNeeded`
 * 的步进门都吃这一条。
 * @param rt 自家上采样运行时
 * @return true = 优化器接管（跳过 `FsrTunablesLive` → `tunables` 覆盖，步进由优化器写）
 */
export inline bool upscaleOwnOptimizerOwnsParams(const UpscaleOwnRuntime& rt) {
	return rt.optimizer != nullptr && rt.optimizer->kind != TrainingOptimizerKind::none;
}

/**
 * 阶段 3B-2b-4：读上一帧 `training_dparams` 并换算成语义梯度（定义在 `:setup` 分区）。
 *
 * 调用方先 `waitIdle`；本函数 invalidate 梯度映射 → 36B 读回 + 当前参数缓冲 36B →
 * `upscaleTrainableParamSemanticGrads`（sharpness 链式因子取缓冲真实消费位）→ 6 语义
 * 梯度固定序数组。`upscaleTrainableParamSemanticGrads` 住 `upscale_trainable_params`
 * 已由 `:setup` import（不在 `:optimizer` 重新拉依赖，守 import 闭包预算）。
 * @param rt  自家上采样运行时（`optimizer` 已挂梯度源 + 参数缓冲映射）
 * @param out 出参：6 个语义梯度
 * @return true = 失效/读回/语义换算成功；false = 梯度源未挂接或失效失败
 */
export bool upscaleOwnReadSemanticGrads(UpscaleOwnRuntime& rt,
	UpscaleOptimizerParamValues& out);

/**
 * 阶段 3B-2b-4：帧边界 host 优化器一步（定义在 `:optimizer` 分区）。
 *
 * 由 `buildFrameIfNeeded` 在 `syncTunablesFromLive` 之前调用（每帧一次；首帧无前序 GPU
 * 梯度 ⟹ 只置 pending 标记不步进）：等 GPU idle → invalidate `training_dparams` 映射 →
 * 读 36B 梯度 + 当前参数缓冲 → `upscaleTrainableParamSemanticGrads` → 策略步进 + 域 clamp
 * → 更新 `rt.tunables` → 原子写候选参数文件；参数缓冲写入由随后的 `syncTrainableParams`
 * 单源完成（`steps` 达上限后整段早退：零等待/零写入/零文件 IO）。
 * @param rt 自家上采样运行时（`optimizer` 非空且已挂梯度源）
 * @throw std::runtime_error 优化器启用但梯度源未挂接/失效失败/候选文件写失败
 */
export void upscaleOwnOptimizerStep(UpscaleOwnRuntime& rt);

/**
 * 绑定 id → 23 附件槽表下标（越界/未登记 = -1）。
 * @param rt      运行时（槽表）
 * @param binding `UpscaleBinding` 数值
 * @return 槽表下标；-1 = 越界或未登记
 */
export inline int16_t upscaleOwnBindingIndex(const UpscaleOwnRuntime& rt, int32_t binding) {
	if (binding < 0 || static_cast<size_t>(binding) >= rt.bindingToIndex.size())
		return -1;
	return rt.bindingToIndex[static_cast<size_t>(binding)];
}

/**
 * 一条待烘映射（binding 变量名 + heap 槽号）——`:bindings` 产出、`:shaders` 消费。
 * 不直接带 `HeapSlot`：让解析面（:bindings）不 import shader 工厂，守住 import 闭包预算。
 */
export struct UpscaleBindingEntry {
	std::string_view name;  ///< shader 里的 binding 变量名
	uint32_t slot = 0;      ///< resource heap 槽号
};

/**
 * 解析一条 pass / 一个相位下的全部 binding 槽（契约见 :bindings 定义）。
 * @param rt        运行时（槽表/外部输入槽）
 * @param passIndex 0..7
 * @param oddFrame  true = 奇相位
 * @return 按生成物接口表顺序的 (binding 名, 槽) 列表；缺槽/漂移 = throw
 */
export std::vector<UpscaleBindingEntry> buildBindingEntries(const UpscaleOwnRuntime& rt,
	size_t passIndex, bool oddFrame);

/**
 * 解析一条 pass 的 sampler 绑定（`SamplerState` 行，slot = 共享线性 clamp sampler 槽）。
 * @param rt        运行时（`linearClampSamplerSlot`）
 * @param passIndex 0..7
 * @return 按生成物接口表顺序的 (binding 名, sampler 槽) 列表；无 sampler 行 = 空
 */
export std::vector<UpscaleBindingEntry> buildSamplerEntries(const UpscaleOwnRuntime& rt,
	size_t passIndex);

/**
 * @param passIndex 0..7
 * @return 该 pass 的 shader 源文件名（单源 = `upscale_tables`）
 */
export std::string_view upscaleOwnPassShaderFile(size_t passIndex);

/**
 * @param passIndex 0..7
 * @return 该 pass 的 state 名（单源 = `upscale_tables` / `pass_vocabulary`）
 */
export std::string_view upscaleOwnPassStateName(size_t passIndex);

/**
 * 预热 16 个 shader object（8 pass × 奇偶相位；定义在 :shaders）。
 * @param rt 运行时（填 `shaders` 槽位）
 */
export void buildAllShaders(UpscaleOwnRuntime& rt);

/**
 * 一条自家上采样 compute pass 的 `ComputePassBody` 适配器（共享 runtime，ownsDispatch=true）。
 */
class UpscaleOwnPassBody final : public ComputePassBody {
public:
	/**
	 * @param runtime 8 条 pass 共享的运行时
	 * @param pass    本节点体负责的 pass
	 */
	UpscaleOwnPassBody(std::shared_ptr<UpscaleOwnRuntime> runtime, UpscalePass pass)
		: runtime(std::move(runtime)), pass(pass) {}

	/** @return true（物主自定组数并录 dispatch；bodyOwned 契约） */
	bool ownsDispatch() const override { return true; }

	/**
	 * 注入本帧标量（转发共享 runtime；同帧 8 次幂等）。
	 * @param list 本帧绘制列表
	 */
	void setFrameContext(const FrameDrawList& list) override { runtime->setFrameContext(list); }

	/**
	 * 帧首 extent 变化重建（转发共享 runtime；幂等）。
	 * @param render  本帧渲染网格
	 * @param upscale 本帧上屏 extent
	 */
	void preFrame(vk::Extent2D render, vk::Extent2D upscale) override {
		runtime->preFrame(render, upscale);
	}

	/**
	 * 录本 pass（清值 + 自屏障 + push + dispatch；转发共享 runtime）。
	 * @param cmd          本帧命令缓冲
	 * @param pass         编译 pass 计划（不读）
	 * @param groups       bodyOwned 占位（不使用）
	 * @param sizeExtent   不使用
	 * @param renderExtent 本帧渲染网格
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
		const std::array<uint32_t, 3>& /*groups*/, vk::Extent2D /*sizeExtent*/,
		vk::Extent2D renderExtent) override {
		runtime->recordPass(pass, cmd, renderExtent);
	}

private:
	std::shared_ptr<UpscaleOwnRuntime> runtime;
	UpscalePass pass;
};

}  // namespace Knodax
