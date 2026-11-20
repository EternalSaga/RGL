module;
// 本模块无 GMF 头：Vulkan 类型全部经 `import rlvk;` 来（AGENTS §代码规范「rlstd / rlvk 优先」），
// 一个 #include 都不需要。
export module rtgi_wet_spec_filter;

/**
 * rtgi_wet_spec_filter —— P4a **能力组** `rtgi.denoise.wet_spec_filter` 的节点体（rlframe）。
 *
 * ## 为什么是一条独立模块（判据 = 门与失效形态，不是"文件有余量"）
 *
 * `rtgi_nrd` 那个模块的六条节点体全部住在同一个合取 `restir && nrd_shape` 之下，门关上它们
 * **一起**不在图里。本节点体多一条自己的门（`… && rtgi.nrd_split_tail && wet_spec_filter`）：
 *   · 它的**注册条件**与那六条不同（装配层要按另一条合取决定，少注册会被 `Renderer` 构造期
 *     的"图里有 pass 而 ComputeRegistry 无条目"当场点名）；
 *   · 它的**失效形态**也不同轴——那六条的错法是"图边指 A 而描述符指 B"（同一条链内换名换错），
 *     本条的错法是"权重那张图与 spec 那张图不是同一批格子"（两张图、两个写者、一条 lerp）；
 *   · 它带自己的失败前缀 `"rtgi wet_spec_filter: "`，与 `"rtgi nrd_shape: "` /
 *     `"rtgi nrd_external: "` 各带一条同一条纪律（每条门一条前缀，排查看板能按门筛。
 *     `rtgi_realtime_detail.cppm` 那条"共用前缀为一网打尽"的理由在这里不成立：本门不是同一条
 *     失败域，把它并进 `"rtgi nrd_shape"` 反而会让"能力组挂了"被读成"整条尾挂了"）。
 * 先例 = `rtgi_nrd_external`（同一条尾上的另一种形态，同样是独立模块 + 独立前缀 + 接口/实现两 unit）。
 *
 * ## 它只负责接线，不负责判式
 *
 * 权重怎么算（阈值 0.20/0.45、smoothstep）住在 `rgl/shaders/rtgi_nrd_shape.slang::nrdWetSpecWeight`；
 * 邻居权重怎么算住在 `rgl/shaders/rtgi_atrous_kernel.slang`（与 à-trous **同一个函数**）。
 * 本模块只做三件事：按名领三枚堆槽（读两张、写一张）、烘 5 条 binding mapping、每帧填那五格
 * push。在这里判一次"哪些像素算湿"= 给同一个算法开第二份真相（本仓反复登记的那类病）。
 */

import rlstd;
import rlvk;
import vk_device;            // DeviceContext（raii device）
import vk_resources;         // Resources（descriptor heap 尺寸 + compute 访问日志）
import render_target_cache;  // RenderTargetCache（三枚槽的按名 ensure 入口）
import render_graph;         // kRtgiDiffuseSpec* / kRtgiWetWeightName + resolvedRtExtent
                             // + ensureRtgiAtrousSlot（规格的唯一薄壳）+ RgPassPlan
import compute_registry;     // ComputePassBody（本模块那个类实现的接口）

namespace RGL {

/**
 * `rtgi_wet_spec_filter` 的节点体：读 `rtgi_diffuse_spec`（spec 三轮 à-trous 的输出）+
 * `rtgi_wet_weight`（pack 写的 `.x` = 近/中景空间滤波强度、`.y` = 全距离火点强度），写
 * `rtgi_diffuse_spec_wet`（= 开档时 unpack 的 specular 输入）。
 *
 * P4b（2026-11-19）：本类只多**一格 push**（`firefly`）。图形态（附件/pass/绑定）与 P4a 逐字
 * 相同 ⟹ 图侧的装饰器、`test_render_graph` 的计数、`test_compute_bindings` 的 13 键**都不动**；
 * 改的只有 shader 里那两条分支。这是刻意的最小面：火点抑制的消融读数要求"只差一个 bit"。
 *
 * 三张图**同规格**（signal 档 rgba16f + 半分辨率 + storage/采样双 view），全部走
 * `ensureRtgiAtrousSlot`（与 pack 那几张、à-trous 那三张同一个薄壳）——新开一条 ensure =
 * 第二份规格，而规格漂了不报错，只是每帧重建 + generation 每帧变。
 *
 * 🔴 三张必须**全领到**：少一张 = 那条通道指到别的图的槽，画面照动、compile 照过、VVL 照静默
 *   （本链上登记过两次的同一形态，先例 = `rtgi_nrd_impl.cppm` 里 pack ② 那段）。
 * ⚠ 本类**不判门**：合取由装配层折好传进来（与图侧挂边吃同一个值）。门关时调用方根本不构造
 *   本类 = 零分配、零 shader object（图里也没有那条 pass）。
 */
export class RtgiWetSpecFilter final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（三张 signal 档图的按名 ensure）
	 * @param depthSlot    主深度图的 SAMPLED_IMAGE 堆槽（与 à-trous / pack 同一份，本类不 ensure）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（oct 法向，边停止用）
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸——
	 *                     传两个尺寸 = 两个真相源，缩放公式就有两份）
	 * @param step         抽头步长（配置 `rtgi.denoise.wet_spec_step`，出厂 4）。
	 *                     🔴 **构造期定一次**、逐帧原样进 push：它与 `wet_spec_filter` 同族
	 *                     （都是结构档，不热载）。热套它会出现"能力组关着而日志回声一个没人读的数"。
	 * @param firefly      火点抑制门位（配置 `rtgi.denoise.wet_spec_firefly`，出厂 false = 关）。
	 *                     🔴 与 `step` 同族（结构档、构造期定一次、逐帧原样进 push），但它**不改图
	 *                     形态**：附件与 pass 一条都不多，只改 shader 读不读 `rtgi_wet_weight.y`。
	 *                     蕴含 `wet_spec_filter`（拒启动判点 = `main_graph.cppm::
	 *                     requireWetSpecFilterRelations`），所以这里收到 true 时本类必然已在图里。
	 * @param enabled      门位（= 图事实：装饰器按合取插了这条 pass）。false = 首行早退，零分配
	 * @throw std::runtime_error 任一张图 ensure 失败、或 `makeMappedCompute` 的三类构造期抛
	 */
	/**
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（装配层领，本类不 ensure）。
	 *        2026-11-19 噪点批：本 pass 读**中心格**的 `.g`（perceptual roughness）喂给共享核的
	 *        法向门 σ_eff = σ_n + r⁴（与三轮 à-trous **同一个函数**，推导 →
	 *        `rtgi_atrous_kernel.slang::rtgiNormalEdgeSigma`）。
	 *        🔴 本类**没有**门位（à-trous / upsample 各按臂选一枚编译产物，见
	 *        `rtgi_realtime_denoise.cppm::atrousSpvPath`；这里连那种档都不需要）：
	 *        这条 pass 只存在于交付臂（图侧门 = 合取 `splitTail && rtgi.denoise.wet_spec_filter`），
	 *        门关 / legacy 两档里它根本不在图里 ⟹ 没有档需要逐位保护，凭空多一枚只会恒 1 的位
	 *        = 多一个可错的自由度。
	 */
	RtgiWetSpecFilter(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		uint32_t depthSlot, uint32_t normalSlot, uint32_t metalroughSlot,
		vk::Extent2D renderExtent, uint32_t step,
		bool firefly, bool enabled);

	/**
	 * 录一次 dispatch（逐字同 `RtgiNrdUnpack::record`：不重绑 descriptor heap、尺寸逐帧取
	 * 执行器给的——构造期缓存在 resize 后就是第二个真相源）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = `rtgi_diffuse_spec_wet`）
	 * @param renderExtent 本帧渲染网格（进 push 的 fullW/fullH = 半→全纹素换算）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** rtgi_wet_spec_filter.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** 抽头步长（构造期定，见 ctor 那条 @param step；逐帧原样进 push）。 */
	uint32_t step = 4u;
	/** 火点抑制门位（构造期定，见 ctor 那条 @param firefly；逐帧原样进 push 的第 6 格）。 */
	bool firefly = false;
};

}  // namespace RGL
