module;
// 本模块无 GMF 头：Vulkan 类型全部经 `import rlvk;` 来（rlvk 是项目纪律里唯一的 Vulkan 入口，
// 见 AGENTS §代码规范「rlstd / rlvk 优先」），一个 #include 都不需要。
export module rtgi_realtime;

/**
 * rtgi_realtime —— 实时 RTGI 链的 **trace pass 节点体**（渲染图 compute pass 档第三刀，rlframe）。
 *
 * ## 本刀只回答一个问题：半分辨率 1 spp 的 trace 一帧多少毫秒
 *
 * 设计出处 = `docs/rtgi_realtime_plan.md` §6 刀 2（吞吐 spike）+ §0.5（为什么必须先测吞吐：
 * 烘焙的 4–8 M ray/s 是「少量线程 × 每线程 1024 条串行射线」，实时是「每像素一个线程 × 1–2 条」，
 * 并行度差几个量级，**不能外推**）+ §5（预算门槛：`rtgi_trace` ≤ 1.5 ms，超了先降分辨率）。
 *
 * 🔴 **消费者 = light / transparent 的 GI 项**（实时单帧消费这一刀起）：门 `rtgi.realtime` 开
 * ⟹ `rtgi.slang::rtgiIrradiance` 采 `rtgi_signal` 并乘 π。门关（出厂默认）= 图里没有这条 pass
 * ⟹ 交付画面与本模块在场与否**无关**（四枚截图锚逐位不变）。本模块的交付物 = 启动日志那一行 +
 * profiler 里 `rtgi_trace` 的逐 pass GPU 时间（pass 循环已对每个 pass 打
 * `gpuProfilerBegin/End(pass.name)`，§3.7 —— 这正是"图内 compute"相对"图外 sandwich"买到的东西：
 * 不用另建仪器）。
 *
 * 🔴 **输出的归一化契约**：本 pass 写的是**辐亮度 L**，π 的唯一乘处在消费者（`rtgi.slang`）。
 * 本模块永远不许出现 π。理由与判据 → `rtgi_trace.comp.slang` 文件头那条 ⚠。
 *
 * ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
 *
 * 渲染图 compute pass 档把一件事切成两半：**图**管节点的位置/附件/布局转换/校验
 * （`render_graph:compute` 的预检 + `planBarrier` + 执行器的 compute 分支），**模块**管节点体
 * （绑 shader object、填 push、发 dispatch）。本模块是后者。它的失效形态是"dispatch 参数/描述符
 * 绑定/push 布局错"（现场 = VVL 报描述符类型不符、或画面内容不对），与图的失效形态
 * （barrier 链错、布局漏转）不同轴，也不与 `ComputeRegistry` 的失效形态（名字查不到条目）同轴。
 * 先例 = 每个图外 compute 消费者各一个模块（`izb_shadow` / `evssm_shadow` / `gpu_cull` /
 * `meshlet_cull_service`），本模块是**第一个图内**的，形态同构、注册表不同。
 *
 * ## 资源全部是**借来的槽号**，本模块零自有 GPU 资源
 *
 * 七枚输入/输出槽里没有一枚是本模块申请的：
 *  - `rtgi_signal` 的 storage 槽 = `RenderTargetCache` 按名持有（跨 resize 复用同号）；
 *  - TLAS / 颜色表 / 天空两张表 = `RtgiBake` 启动期烘焙持有的那三枚槽，经 `traceSlots()`
 *    **引用**（另建一份描述符 = 第二个真相源，AGENTS 哲学第 1 条；理由全文在那边）；
 *  - depth / gbuffer_normal 的采样槽 = 装配层给的（与 ao / velocity / ssr 复用同一份深度采样槽，
 *    自己算偏移是 `vkresources.cppm` 记过的事故先例）；
 *  - scene header = `SceneDataService::headerSlot()`。
 * ⟹ 本模块的析构只做一件事：毁掉那枚 shader object。这也是它的生命周期契约只有一条的原因
 * （见下）。
 *
 * ## 生命周期红线（AGENTS §生命周期红线）
 *
 * 本类持 `RtgiBake&` 与 `RenderTargetCache&`，并把烘焙的槽号烘进了 shader object（创建后不可改，
 * `vkCreateShadersEXT` 的语义）。⟹ **本对象必须先于 `RtgiBake` 析构**。装配层的保证 =
 * 节点体由 `ComputeRegistry` 持有，而注册表是 `RenderBackEnd` 的成员、`backEnd` 声明在
 * `rtgiBake` **之后** ⟹ 逆序析构正好是"先毁后端（含注册表与节点体）、再毁烘焙"。
 *
 * ## 门关 = 构造首行早退
 *
 * `enabled = false`（出厂默认）时本构造函数**一个 Vulkan 调用都不发**：不 ensure RT、不领槽、
 * 不建 shader object、不打日志。出厂四枚截图锚逐位不变由这条构造性保证（不是"建了但旁路"）。
 */

import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;            // DeviceContext（raii device + descriptor heap 尺寸经它取）
import vk_resources;         // Resources（descriptor heap 尺寸 + compute 访问日志）
import render_target_cache;  // RenderTargetCache + RtAttachmentSpec（rtgi_signal 的规格入口）
import render_graph;         // kRtgiSignal* / kRtgiTracePassName 契约常量 + resolvedRtExtent
import scene_data;           // SceneDataService::headerSlot（scene.slang 的 binding 22）
import rtgi_bake;            // RtgiBake::traceSlots（TLAS / 颜色表 / 天空表三枚借来的槽）
import env_sh;               // kSkyTableBaseFaces / kSkyTableCellsPerBase（天空表形状唯一来源）
import shader;               // makeMappedCompute + HeapSlot
import compute_registry;     // ComputePassBody（本类实现的接口）
import compute_push_types_generated;  // RtgiTracePush（反射生成物，布局有出处）
import runtime_config;        // RtgiDenoiseTuning（`rtgi.denoise` 九枚可热载调参的载体：à-trous 的
                              // σ_l 系数**只从它取**，本层不留第二份默认值）

namespace RGL {

/**
 * `rtgi_trace` 的节点体：启动期烘一枚 heap 映射的 compute shader object，逐帧录一次 dispatch。
 *
 * 实现 `ComputePassBody` ⟹ 由 `ComputeRegistry` 按 state 名持有与查找，执行器在 pass 循环的
 * compute 分支调 `record`。
 */
export class RtgiRealtime final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（`rtgi_signal` 的 ensure 与 storage 槽查询）
	 * @param sceneData    scene data 服务（binding 22 的头区子范围槽）
	 * @param bake         烘焙（🔴 只读它的 `traceSlots()`；本对象必须先于它析构，见文件头红线）
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与 ao/velocity/taa/ssr 同一份）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸——
	 *                     传两个尺寸 = 两个真相源，缩放公式就有两份）
	 * @param enabled      门位（= `RuntimeConfig::rtgiRealtime`）。false = 首行早退，零分配
	 * @throw std::runtime_error 门开时：`traceSlots()` 无值（烘焙没跑/失败）、RT ensure 失败、
	 *                           storage 槽不存在、`makeMappedCompute` 的三类构造期抛
	 *                           （SPV 缺失 / binding 名解析失败 / 未申报的 compute hazard）
	 */
	RtgiRealtime(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, RtgiBake& bake, uint32_t depthSlot, uint32_t normalSlot,
		vk::Extent2D renderExtent, bool enabled);

	/**
	 * 录一次 dispatch（执行器在 pass 循环的 compute 分支调，图属附件的 barrier 已在此之前发射）。
	 *
	 * 🔴 **不重绑 descriptor heap**：`recordFixedDataPath` 已在 pass 循环之前 `bindDescriptorHeaps`，
	 * 而 compute 分支与 blit 分支同形（录完即 continue，不进 `beginRendering`），中间没有任何会
	 * 把 CB 切回 classic descriptor 模式的命令（FSR 那条 `vkCmdBindDescriptorSets` 才会，它的
	 * 重绑挂在 tonemap 之前）。实测若需要重绑，改这里要写明理由（坑 9 的原文在
	 * `Renderer::bindDescriptorHeaps` 注释里）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它——dispatch 尺寸已由执行器按 sizeFrom 算进
	 *                `groups`，push 里没有第二处需要图信息的东西）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`，节点体**不**再算一遍）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** rtgi_signal 的 storage image 堆槽（`record` 不需要它，只给启动日志的读数）。 */
	uint32_t outSlot = 0;	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH：shader 侧算 uv 与半→全纹素换算）。 */
	vk::Extent2D fullExtent{};
	/**
	 * 样本序号（进 push 的 frameIndex）。
	 *
	 * 🔴 **本模块自持计数，不读 `Renderer` 的帧号**：RtgiRealtime 只被 `record` 摸到，而
	 * `record` 每帧恰调一次（一条图 pass 一帧一次）。用外部帧号会引入一条对 Renderer 的依赖边
	 * （本模块在 rlframe 但目标是"只认图与烘焙"），而代价只是"重启后序列从 0 重来"——那正是
	 * 逐位确定性想要的（同输入同输出，两次启动逐位同，`just regress` 的口径）。
	 */
	uint32_t frameIndex = 0;
	/** rtgi_trace.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `rtgi_trace` 与 `restir_init` 的射线远界**占位值**（米）。
 *
 * 🔴 这不是一个调定值，是一个待还的债：正确来源是场景包围半径（`SceneBounds.radius` —— SSR 的
 * `maxDistance` 就是它导出的，见 `scene_data.cppm` 的 kSceneDataSsrParams 区）或配置键。
 * 写死一个"足够大"的数在本刀无害（远界只影响追空射线的遍历深度；bistro 的 87% miss 是"朝天"
 * 而不是"穿场景"），但它有两个已知后果，接消费者之前必须处理：
 *  ① 大场景里 tMax < 真实可见距离时漏掉近处几何（GI 偏暗且无声）；
 *  ② 小场景里白遍历（本场景 scale=0.01，1000 米意味着几乎所有 miss 射线都遍历完整条 BVH）。
 * 第 ② 条**会污染本刀的读数**（毫秒数偏高），所以报告里必须带上它——宁可读数偏保守，
 * 不要拿一个"看起来更快"的数去定预算。
 *
 * ## 为什么从 `rtgi_realtime:impl` 的匿名 namespace 提出来（现在是导出常量）
 *
 * ReSTIR 臂（门 `rtgi.restir`）的 `restir_init` 要**同一个数**。它今天不是"运行期一致性"问题
 * （两条臂不同时在场，`decorateRtgiTraceOrThrow` 拒掉了那种组合），而是**A/B 可归因性**问题：
 * 两个模块各写一份 `1000.0f`，将来一侧改成场景包围半径，「ReSTIR vs trace」的读数差里就混进
 * 「远界也换了」这一项 —— 而 miss 射线的远界直接决定天空候选的 `position`（第 2 段的
 * Jacobian 要吃它）。一个常量两个消费者 = 单一真相源，先例 = `kRtgiSignalScale` 那族。
 */
export inline constexpr float kRtgiTraceTMaxPlaceholder = 1000.0f;

/**
 * `rtgi_skynee` 的节点体（门 `rtgi.sky_nee`，天空亮格显式采样）：读 trace 本帧写的 `rtgi_signal`
 * + depth/normal，对启动期挑出的那一格天空发**一根确定性阴影射线**，写 `rtgi_signal_nee`。
 *
 * ## 为什么它与 `RtgiRealtime` 同模块、但不是同一个类
 *
 * 两者共用同一批纪律（借来的槽号、门关首行早退、"必须先于 `RtgiBake` 析构"这条红线——本类也借
 * 烘焙那枚 TLAS），但它们是**两条 pass**、两套 push、两种失效形态：trace 错 = 余弦采样/命中着色
 * 错（画面内容错），本类错 = **能量记账**错（π 乘没乘、立体角用哪个、A 格双计还是漏计），
 * 后者现场是"整体偏亮/偏暗一个常数"而画面照样动，与前者没有共同的排查路径。
 * 合成一个类要同时实现两条 record（违反 `ComputePassBody` 的一条注册一条 pass），
 * 或把两套 shader object 塞进一份状态——同 `RtgiTemporal` 那条"frameIndex 到底是谁的"的理由。
 *
 * ## 它比链上其余节点多一样东西：烘焙的启动期判据
 *
 * 其余节点体的输入全是「图附件 + 每帧常量」，本类还要 A 格的**方向/辐亮度/立体角**——它们不是
 * 每帧量，是启动期扫一遍天空表算出来的（`rtgi_bake:sky::buildSkyNeePartition`）。唯一来路 =
 * `RtgiBake::traceSlots()->skyNee`（🔴 与 trace 换绑 B-only 表吃的是**同一个** optional，两处各判
 * 一次就有「trace 少算了 A 而 NEE 没补回」那种漏计形态）。
 * 门开但判据说「无集中亮源」时本 pass 仍在图里（图在烘焙**之前**就编好了，编译期不可能知道这个
 * 结论），但 push 的 `sunEnabled = 0` ⟹ 输出 = `rtgi_signal` 的逐字节拷贝，能量与门关逐位同。
 */
export class RtgiSkyNee final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（`rtgi_signal` 的采样槽 + `rtgi_signal_nee` 的 storage 槽）
	 * @param sceneData    scene data 服务（binding 22 头区，`worldFromDepth` 吃它的 skyInvVP）
	 * @param bake         烘焙（🔴 只读 `traceSlots()`：TLAS 槽 + 天空亮格判据；本对象必须先于它
	 *                     析构，逐字同 `RtgiRealtime` 那条红线）
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与 trace/temporal 同一份）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（与 trace 同一份）
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
	 * @param enabled      门位（= 图事实 `rtgiTraceDecorated` **且** 配置 `rtgi.sky_nee`）。
	 *                     false = 首行早退，零分配
	 * @throw std::runtime_error 门开时：`traceSlots()` 无值、RT ensure 失败、输出无 storage 槽、
	 *                           `makeMappedCompute` 的三类构造期抛
	 */
	RtgiSkyNee(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, RtgiBake& bake, uint32_t depthSlot, uint32_t normalSlot,
		vk::Extent2D renderExtent, bool enabled);

	/**
	 * 录一次 dispatch（同链上其余类：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = `rtgi_signal_nee`）
	 * @param renderExtent 本帧渲染网格（全分辨率；push 里 fullW/fullH 与半→全纹素换算的基准）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH：半→全纹素换算，与 trace 同口径）。 */
	vk::Extent2D fullExtent{};
	/**
	 * A 格的启动期判据快照（构造期从 `traceSlots()->skyNee` 拷一份）。
	 * 🔴 为什么存副本而不是 `record` 里现取 `bake.traceSlots()`：后者返回 `std::optional` 且要
	 * 解引用烘焙引用，而本类的生命周期契约（先于 `RtgiBake` 析构）已经保证了构造期那一刻的值就是
	 * 全生命周期唯一的值——存副本让 `record` 不依赖烘焙存活，把「生命周期」这条红线从每帧路径上
	 * 摘掉（temporal 那侧连烘焙都不引用，同一个方向）。
	 */
	RtgiSkyNeeSelection skyNee;
	/** 射线远界（构造期取，与 trace 的 push.tMax 同一个常量——两个数不同 = 遮挡判据与采样不同深度）。 */
	float tMax = 0.0f;
	/**
	 * A 格 → push 标量的载荷（构造期由 `skyNeeSunPayload(skyNee)` 填一次）。
	 * 🔴 与 `RtgiRestirResolve::sun` 吃**同一个函数**：A 格进 shader 的三件事（哪一格、
	 * radiance 不预乘 Ω、enabled 取 `selection.enabled`）只准有一份实现。
	 */
	RtgiSkyNeeSunPayload sun{};
	/** rtgi_skynee.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `rtgi_temporal` 的节点体：把 trace 的本帧 L 与上一帧的累积结果做指数混合，写 `rtgi_accum`。
 *
 * ## 为什么它与 `RtgiRealtime` 同模块、但不是同一个类
 *
 * 两者实现同一个接口（`ComputePassBody`）、共用同一批"借来的槽号"纪律与同一条生命周期红线，
 * 但它们是**两条 pass**，各自的失效形态不同轴：trace 错 = 射线/方向/命中着色错（画面内容错），
 * temporal 错 = 重投影/历史有效性错（拖影、鬼影、首帧读未初始化历史）。合成一个类去
 * "实现两个 record" 要么违反接口（一个对象两条 pass），要么把两套 push 与两套 shader object
 * 塞进一份状态里（`frameIndex` 到底是谁的？）。同模块的理由 = 上面那三条纪律（借槽、早退、
 * 析构序）逐字共用一份文件头，拆成两个模块只会把它们抄两遍。
 *
 * ## 历史有效性（本类的全部"聪明"都在这三条）
 *
 * `historyValid` 进 push 的三个判据，任一不满足本帧就**完全取当前帧**（α = 1，与"不累积"逐位
 * 相同 ⟹ 首帧/resize/遮挡三态都不需要 shader 侧的额外分支）：
 *  ① `frameIndex > 0`：第一帧没有上一帧；
 *  ② `rtgi_hist` **与 `rtgi_hist2`** 的 generation 都没变：`RenderTargetCache` 在 extent 漂移时
 *     原地换图并 `generation+1`（新图内容未定义），跨 resize 复用槽号但**不复用内容**——槽号稳定
 *     骗过了描述符，只有 generation 说真话。先例 = `Renderer::rtGenerations` 那条"布局表必须跟着
 *     generation 失配才重置"的教训（批 12.6 T4 的 TAA 历史恒黑就是没跟）。去噪第一刀起本判据
 *     **同时覆盖两条历史**（两图同缩放同换代路径 ⟹ 同一个 `historyValid`，两条递推不会一新一旧；
 *     任一枚换代都算换代）；
 *  ③ shader 侧的逐像素遮挡校验（当前世界点投到上一帧的期望深度 vs 实际上一帧深度，
 *     按世界距离相对差比；见 `rtgi_temporal.comp.slang` 的 kRelDepthTol）。
 * 🔴 ②**不覆盖跳切**：传送相机不改 generation、也不改历史图内容 ⟹ 跳切后仍会拿旧 GI 累积若干
 *    帧，靠 ③ 的深度判据逐像素拒绝（拒绝率取决于新旧视锥的重叠）。本刀不修，读数见任务报告。
 *
 * 与 `RtgiRealtime` 同红的红线：本对象也持 `RtgiBake&`？——**不持**，temporal 不碰 TLAS/颜色表/
 * 天空表（那是 trace 的活），它只要 RT 缓存的五张图（signal / hist / accum / accum2 / hist2）
 * + scene data 的两枚子范围槽。
 */
export class RtgiTemporal final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（signal / hist / accum 三张图的 ensure 与槽查询，
	 *                     以及 `record` 每帧要读的 `rtgi_hist` generation）
	 * @param sceneData    scene data 服务（binding 22 头区 + **binding 30 TAA 区**——重投影要
	 *                     上一帧的 proj·view，与 taa.frag 吃同一份，不另算第二遍）
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与 trace / ao / taa 复用同一份）
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
	 * @param enabled      门位（= 图事实 `rtgiTraceDecorated`）。false = 首行早退，零分配
	 * @param skyNee       门 `rtgi.sky_nee`：true = `g_signal` 绑 `rtgi_signal_nee`（trace 的 L 加上
	 *                     天空亮格那一项），false = 绑 `rtgi_signal`（出厂态，逐字不变）。
	 *                     🔴 这个决定**图侧已经做过一次**（`decorateRtgiTracePass` 按同一个 bool 选
	 *                     temporal 的输入附件名），本参数只是让节点体绑的槽与图声明的那条边**指同一
	 *                     张图**——两处必须同源，装配层用同一个变量传（一边换一边没换 = 描述符指向
	 *                     一张图而 barrier 布局按另一张图转，VVL 报布局不符）。
	 * @throw std::runtime_error 门开时：RT ensure 失败、accum 无 storage 槽、hist 无采样槽、
	 *                           `makeMappedCompute` 的三类构造期抛
	 */
	RtgiTemporal(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t depthSlot, vk::Extent2D renderExtent, bool enabled,
		bool skyNee);

	/**
	 * 录一次 dispatch（同 `RtgiRealtime::record`：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧 `rtgi_accum` 的 extent（半分辨率）
	 * @param renderExtent 本帧渲染网格（全分辨率）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** RT 缓存（`record` 每帧读 `rtgi_hist` / `rtgi_hist2` 的 generation 判历史是否换代）。 */
	RenderTargetCache& rtCache;
	/** rtgi_accum 的 storage image 堆槽（`record` 不需要它，只给启动日志的读数）。 */
	uint32_t accumSlot = 0;
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH：shader 侧算 uv 与半→全纹素换算）。 */
	vk::Extent2D fullExtent{};
	/**
	 * 帧号（进 push 的 frameIndex）。与 `RtgiRealtime::frameIndex` 同一条理由自持计数
	 * （不读 Renderer 的帧号 ⟹ 零外部依赖 + 两次启动逐位同）。本类的用法只有两处：
	 * 首帧判据（`frameIndex > 0`）与启动/调试读数，**不参与混合权重**（权重来自历史长度）。
	 */
	uint32_t frameIndex = 0;
	/**
	 * 上一次看到的 `rtgi_hist` / `rtgi_hist2` generation（首帧 = 构造期 ensure 拿到的那一份）。
	 * 任一与 `record` 里现读的不相等 ⟹ 历史图刚被重建（resize），本帧**两条**历史都不可用
	 * （同一个 `historyValid` 判据同时覆盖两图，见类头 ②；两图同生同死是这条合并的前提，
	 * 若将来只有一张走换代路径，这里必须拆回两个成员）。
	 */
	uint64_t histGeneration = 0;
	uint64_t hist2Generation = 0;
	/** rtgi_temporal.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `rtgi_history_fix` 的节点体（探针先验，§6 刀 6 后半）：把 temporal 的低置信度像素用
 * **世界空间探针场**（9 张 SH9 3D 图，E）换算成 L 补一个初值，其余像素逐字节拷贝。
 *
 * ## 为什么是独立类 / 独立 pass（SRP）
 *
 * 时域滤波器只管屏幕空间、L；探针场是世界空间、E。塞进 `RtgiTemporal` 会让它同时依赖探针场
 * 的绑定面与 E→L 换算，拖影无法归因。本类只做一件事：读 `rtgi_accum`/`rtgi_accum2` +
 * depth/normal + 探针场，写 `rtgi_fixed`/`rtgi_fixed2`。E→L 的唯一换算点在这里
 * （`rtgi_units::toRadiance`），temporal 仍然只写 L。
 *
 * ## 静态**几乎**不变（实测）
 *
 * 置信度 = `rtgi_accum.a`（历史长度）：len ≥ trustLen（默认 4）⟹ 本 pass 逐字节拷贝。
 * 原以为静态收敛态所有表面像素 len ≫ 4，实测仍有约 6.6% 的 jitter 边缘像素 len 低（深度遮挡
 * 校验拒绝），先验在这些像素上生效，但对 GT 的差只有 0.0006 LSB（无可测影响）；门关四锚不变。
 *
 * ## 资源
 *
 * 探针场 9 张 3D 图 = `Resources::ensureRtgiGridSlots()`（与成片 GI 共用同一批槽）；
 * 共享 sampler **不映射**（compute shader object 只能映射 resource heap；本 pass 用手动三线性）。
 * 其余全是借来的槽号（accum/accum2 采样槽、depth/normal 采样槽、fixed/fixed2 的 storage 槽）。
 */
export class RtgiHistoryFix final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（探针场 9 枚槽 + descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（accum/accum2 采样槽、fixed/fixed2 的 ensure/槽）
	 * @param sceneData    scene data 服务（binding 22 头区 + binding 35 网格参数）
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与 trace/temporal 同一份）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（与 trace 同一份）
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
	 * @param enabled      门位（= 图事实 `rtgiTraceDecorated`）。false = 首行早退，零分配
	 * @param enablePrior  探针先验门（`rtgi.history_fix`）：false = 本 pass 逐字节拷贝
	 * @throw std::runtime_error 门开时：RT ensure 失败、探针场槽领取失败、
	 *                           `makeMappedCompute` 的三类构造期抛
	 */
	RtgiHistoryFix(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t depthSlot, uint32_t normalSlot,
		vk::Extent2D renderExtent, bool enabled, bool enablePrior);

	/**
	 * 录一次 dispatch（同链上其余类：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = fixed）
	 * @param renderExtent 本帧渲染网格（全分辨率）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH：半→全纹素换算与 uv 归一化）。 */
	vk::Extent2D fullExtent{};
	/** 探针先验门（`rtgi.history_fix`；false = 本 pass 逐字节拷贝，A/B 对照臂）。 */
	bool enablePrior = true;
	/** rtgi_history_fix.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `rtgi_atrous0/1/2` 的节点体（去噪第一刀）：把上一轮的颜色按时域矩的方差做边缘停止、
 * 空间 à-trous 滤波一轮，写下一轮中间图（第 3 轮写稳定名 `rtgi_diffuse`）。
 *
 * ## 为什么一个类、三个实例（而不是三个类或一个带三条 pass 的对象）
 *
 * 三轮是**同一个算法**（同一份 SPV）在链上三个位置的三次调用，差别只有 push.step（1/2/4）与
 * 输入输出接哪一格——后者是**数据**（构造期的 round 参数），不是三种形态。三条 pass 三个
 * state 名 = `ComputeRegistry` 三个条目（「图里有 pass 而表里无条目 = 执行器构造期 throw」
 * 这条核对按名查，并成一条 state 就绕过它）；一个对象实现不了三条注册（`add` 按名一条一体）。
 * 失效形态三轮同轴（接错线 / step 错 / 边缘停止读错矩），所以住同一个类。
 *
 * ## 纯逐帧 ⟹ 本类没有帧号、没有 generation、没有历史判据
 *
 * 输入全是**本帧**刚写的图（accum / accum2 / 上一轮输出）——时域递归的确定性负担（`RtgiTemporal`
 * 类头那三条历史判据）在这里一条都不存在；跨帧一致性全部由上游 temporal 负责，本类是它的
 * 消费者。这也是 à-trous 不需要 history/commit 附件的原因（装饰器侧同一条理由）。
 *
 * 资源全部是**借来的槽号**（与 `RtgiRealtime`/`RtgiTemporal` 同一条纪律）：五张 RTGI 图经
 * `ensureRtgi*Slot` 取号（规格唯一落点在 render_graph:rtslot），depth / gbuffer_normal 采样槽
 * 由装配层给（与 trace 同一份）。零自有 GPU 资源 ⟹ 析构只毁 shader object；不引用 `RtgiBake`
 * （不碰 TLAS），无「先于烘焙析构」红线。门关 = 构造首行早退（零分配、零日志）。
 */
export class RtgiAtrous final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（accum / accum2 / A / B / diffuse 的 ensure 与槽查询）
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与 trace / temporal 同一份）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（与 trace 同一份）
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算）
	 * @param round        轮次 0/1/2（step = 1 << round；接线表见实现）
	 * @param enabled      门位（= 图事实 `rtgiTraceDecorated`）。false = 首行早退，零分配
	 * @param nrdShape     门 `rtgi.nrd_shape`（与 `restir` 的合取由调用方折好，见 `main_gi` 那条）。
	 *                     它**一次决定三枚输入槽**（同生同死，不许拆开各判）：
	 *                      · `g_m1` = `rtgi_nrd_accum`（temporal 的一阶矩输出）/ 关 = `rtgi_fixed`；
	 *                      · `g_m2` = `rtgi_nrd_accum2`（temporal 的二阶矩输出，第三刀起）/
	 *                        关 = `rtgi_fixed2`；
	 *                      · `g_prev` 只在 round 0 随它变（= `rtgi_nrd_accum`）/ 关 = `rtgi_fixed`，
	 *                        round 1/2 恒是上一轮输出。理由：shader 用 m1 算中心亮度、用 prev 取
	 *                        中心/邻居颜色，中心 tap 的亮度项在 `m1 == prev` 时恒为 1；只换 m1
	 *                        不换 prev 会让中心 tap 被一个本不该存在的亮度差压掉（实测 p50 58.5→33.4）。
	 *                     🔴 m1 与 m2 **必须一起换**：à-trous 算的是 `var = max(0, m2 − m1²)`，
	 *                     两条矩来自不同口径（一条累积、一条瞬时）就是第三刀要修的病（门开白墙
	 *                     逐像素 p99 0.789→1.598）。
	 *                     🔴 2026-11-16 起它还**多决定一件事**：σ_l 的 K 档位（同一个 bool 传给
	 *                     `atrousLumaSigmaCalibrated`）。这不是顺手——σ_l 吃的正是上面那枚 var，
	 *                     "var 的口径变了 ⟹ 那把尺子的标定跟着变"是同一条事实的两半，两处各判一次
	 *                     迟早判得不一样（一轮吃 0.25、一轮吃 1.0 = 尺度在轮次间漂移，画面上只是
	 *                     "某些轮糊一点"，最难归因那一类）。
	 *                     🔴 这三个决定**图侧已经各做过一次**（`appendRtgiDenoiseTail` 按同一个
	 *                     bool 选三条输入附件名），本参数只是让节点体绑的槽与图声明的那几条边
	 *                     **指同一张图**——两处必须同源（一边换一边没换 = 描述符指一张图而 barrier
	 *                     布局按另一张图转，VVL 报布局不符）。
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（= `(*gbSlots)[3]`，
	 *        契约表序；与 `RtgiRestirInit` 那族吃的是**同一枚**槽，装配层领，本类不 ensure）。
	 *        2026-11-19 噪点批：交付态的编译产物读**中心格**的 `.g`（perceptual roughness）喂给
	 *        共享核的法向门 σ_eff = σ_n + r⁴（推导 → `rtgi_atrous_kernel.slang::rtgiNormalEdgeSigma`）。
	 *        🔴 **只有交付臂烘这条 mapping**（2026-11-20 B′）：门关 / legacy 两档吃的 SPV 里连
	 *        binding 7 都没有（OFF 态编译单元），所以那一臂的 mapping 表少一条——与 `g_len`
	 *        （门关图里没有、但 SPV 声明了 ⟹ 必须别名）方向相反，别照搬那条手法。
	 * @param splitTail 装配层折好的**分通道档合取**（`main_gi.cppm` 那枚 `splitTailArm`）：本类
	 *        只用它选**哪一枚编译产物**（唯一决定点
	 *        `rtgi_realtime_denoise.cppm::atrousNormalRoughAware` + `atrousSpvPath`）。
	 *        🔴 **不是一枚 push 位**：2026-11-19 第一版就是走 push 位，门关 / legacy 两枚逐位锚
	 *        各漂 38 / 43 个像素（σ 从编译期常量变运行时值 ⟹ `/(2σ²)` 折不成倒数），运行时门
	 *        挡不住浮点重排（同 `light.frag` 的 IZB_CONSUME 教训）⟹ 改成按臂出变体。
	 *        🔴 它与上面的 `nrdShape` **不是一件事**，也不许并成一个：`nrdShape` 管"读哪三张图 +
	 *        σ_l 吃不吃 1/√A"（门关臂也在跑三轮滤波，那两件事按 nrdShape 分），本位管"法向 σ
	 *        吃不吃粗糙度"（本批只允许交付臂变）。自变量搞错 = 门关臂换核 = 锚 `93be0118` 红。
	 *        ⚠ 与 `specPath` 也不同源：那枚是身份位（这一路是 diffuse 还是 spec），本枚是档位
	 *        （这一档吃哪枚产物）；两路 à-trous **同一个变体**（同一臂内两路仍共用同一枚 SPV，
	 *        P2a 那条"两路不许有核之差"的约束没动，理由逐字同 `kRtgiAtrousStagesSpec` 的 step 判据）。
	 * @param denoiseLive  降噪尾可调常数的**活值**载体（配置 `rtgi.denoise`，热载可改）。本类
	 *                     **只吃 `sigmaLuma` 一枚**（σ_l 的亮度系数 K → push 的 `sigmaLumaK`）：
	 *                     它**不随 `nrdShape` 分档**
	 *                     （两档共乘同一个 K，门开档只是再乘一个逐像素尺度），所以它不是上面那个
	 *                     bool 的第四个决定——把它写成 `nrdShape ? … : …` 就是给同一物理量开两档。
	 *                     🔴 本类不校验值域、不写默认值（判点在解析期 → `RtgiDenoiseTuning` 声明处）。
	 *                     ⚠ 本参数**出厂档也生效**（门关的三轮 à-trous 照样吃它）⟹ 它的默认值改动
	 *                     会动三枚门关逐位锚，这与 `nrdShape` 那三枚决定的边界完全不同。
	 *                     🔴 为什么是 shared_ptr 而不是值（2026-11-17 热载这一刀）：本类构造期恰好
	 *                     有**三**个实例（三轮 à-trous），拷值 = 三份冻结副本 ⟹ 热载无处可写；
	 *                     载体与"帧边界换值不需要锁"的理由 → `RtgiDenoiseLive` 声明处。
	 *                     nullptr = 装配层漏接，构造期当场点名（与 `RtgiNrdTemporal` 同一条）。
	 * @throw std::runtime_error 门开时：RT ensure 失败、输出无 storage 槽、round 越界、
	 *                           `makeMappedCompute` 的三类构造期抛
	 * @param specPath P2a 第 2 步：true = 本实例是 **specular 那一路**的那一轮（门
	 *        `rtgi.nrd_split_tail`，只在门开时为真）。它**只换名字**：接线表从
	 *        `kRtgiAtrousStages` 换成 `kRtgiAtrousStagesSpec`（pass/state 名与本轮输出、上一轮
	 *        输出都是 `_spec` 那一族），`g_m1`/`g_m2`/`g_len` 从
	 *        `render_graph.cppm::rtgiNrdSignalNames(true)` 取（与装饰器挂的那三条边同源）。
	 *        🔴 **step / workgroup / guides（depth+normal）/ σ_l 尺度档 / copyOnly 一律不变**：
	 *        两路共用同一份 SPV 与同一个核形状，这是"两路对撞"能归因到**信号**而不是归因到
	 *        滤波器的前提（复制第二份 shader 或给 spec 路单开一档 step = 同一批读数里掺两件事）。
	 *        ⚠ 两路的差异里**没有**一处进数值（P2b，2026-11-18 起）：P2a 那一档 spec 那一路的
	 *        `len` 恒 1（它的 temporal 没有历史），σ_l 的 `1/√A` 尺度因此取到最大 = 那一路更敢糊；
	 *        现在两条链各有四张跨帧历史 ⟹ 同一个 texel 在两路里的 `A` 同分布。残留的不对称
	 *        只剩**信号本身**（spec 是 demod 后除过 F0 的量，方差也按各自的域算）。
	 */
	RtgiAtrous(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		uint32_t depthSlot, uint32_t normalSlot, uint32_t metalroughSlot,
		vk::Extent2D renderExtent, uint32_t round,
		bool enabled, bool nrdShape, std::shared_ptr<RtgiDenoiseLive> denoiseLive,
		bool specPath, bool splitTail);

	/**
	 * 录一次 dispatch（同 `RtgiTemporal::record`：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * 🔴 **每帧现取活值**（`denoise->value.sigmaLuma`，2026-11-17 热载这一刀）：三轮共用同一个
	 * 载体实例 ⟹ 换值当帧三轮同档，不会"第一轮新、第三轮旧"。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它——round 在构造期已定，step 不再问图）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧**自己输出**的 extent（半分辨率；sizeFrom = 本轮输出）
	 * @param renderExtent 本帧渲染网格（全分辨率）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 轮次 0/1/2（构造期参数；step 从接线表取，见下面那枚）。 */
	uint32_t round = 0;
	/**
	 * 本轮步长（1/2/4），构造期从**选中的那张接线表**取（`rtgiAtrousStages(specPath)[round].step`）。
	 * 🔴 不在 `record` 里现取：那张表按档分两张，`record` 手上只有 `round` 一个数；把"选哪张表"
	 *    的判点从构造期挪到每帧 = 多一处可能选错表的地方（两路 step 不同的现场就是两路核不同）。
	 *    编译期另有判据钉住"两表逐轮 step 相同"（`render_graph.cppm` 的
	 *    `rtgiAtrousSpecTablesWellFormed`），所以这枚成员只是取值的搬运，不是第二份决定。
	 */
	uint32_t step = 1u;
	/**
	 * P2a 第 2 步：本实例是哪一路（true = specular）。构造期定，**不进 push**（两路共用同一份
	 * SPV、同一次 dispatch 形态，档只体现在"领哪批槽"上）。与图侧 `rtgiAtrousPassDesc` 用的
	 * `kRtgiAtrousStagesSpec` 同源（装配层把同一个 bool 传两边）。
	 */
	bool specPath = false;
	/**
	 * 输出 `.a` 写什么（0 = 常数 1.0；1 = 透传中心格 `g_m1.a` = 本帧 viewZ），**构造期**由
	 * `atrousOutCarriesViewZ(round, nrdShape)` 定一次、`record` 只抄进 push。
	 * 🔴 它是"第 0 轮的输出 = 下一帧 temporal 的颜色历史"这条跨文件事实在节点体这一侧的半边
	 * （另半边 = 装饰器按 `kRtgiNrdRecursionRound` 挂那条 commit 的源边），理由与判据全文
	 * 在 `rtgi_realtime_denoise.cppm` 那枚 constexpr 决定点的注释里。
	 */
	uint32_t outAlphaViewZ = 0u;
	/**
	 * M3 缩核（2026-11-16）：本轮是否退化成逐字节拷贝（1 = 拷贝，0 = 正常 5×5 滤波）。
	 * 与 `outAlphaViewZ` 同一条纪律：**构造期**由 `atrousRoundIsCopyOnly(round, nrdShape)`
	 * 定一次，`record` 只抄进 push —— 决定点只有一处，且 legacy 尾恒 0（出厂档逐位不变的
	 * 根据在那条函数的第一行，不在这里）。理由全文 = `rtgi_atrous.comp.slang` 的 `copyOnly`。
	 */
	uint32_t copyOnly = 0u;
	/**
	 * 亮度边缘停止项 σ_l 的**尺度档**（0 = 尺度恒 1.0 且**不读** `g_len`（legacy 尾/出厂档）；
	 * 1 = 尺度 = 逐像素 `1/√max(A,1)`，A = `g_len.r`（nrd 尾））。
	 * 与上面两枚同一条纪律：**构造期**由 `atrousLumaSigmaCalibrated(nrdShape)` 定一次、`record`
	 * 只抄进 push——决定点只有一处，而"legacy 尾与出厂档尺度恒 1.0"这条逐位不变的前提在那条函数的
	 * **第一行**，不在这里。
	 * ⚠ 2026-11-16 之前这枚位选的是**两个全局 K**（1.0 / 0.25）；0.25 已被逐像素 `1/√A` 取代并
	 *   删除（同一个物理量不许留两份真相），所以本位现在只选"吃不吃那张 len 图"，而 K 本身住在
	 *   下面的 `denoise.sigmaLuma`（配置）。尺度为什么是 `1/√A` 的推导 →
	 *   `rtgi_atrous.comp.slang` 文件头「亮度 × 方差」那节 + `docs/nrd_shape_plan.md` §6.1.0.18。
	 */
	uint32_t lumaSigmaCalibrated = 0u;
	/**
	 * 降噪尾九枚调参的**活值**载体（配置 `rtgi.denoise`；本类**只读 `sigmaLuma`**）。
	 * 🔴 **构造期不拷值**（2026-11-17 之前拷的是一份 `RtgiDenoiseTuning`，三轮各一份 = 三份冻结
	 *    副本）：只持 shared_ptr ⟹ 权威值只有一份，住在 `registry.ctx()`，`record()` 每帧现取。
	 * 🔴 它与上面那枚 `lumaSigmaCalibrated` 是**两条不同**的决定链：那枚是"按门选尺度档"（有决定点
	 *    `atrousLumaSigmaCalibrated`），本枚是"配置给哪个数就用哪个数"（**没有**决定点，填 push
	 *    那一行就是它的全部逻辑）。两种形态别混：给一枚调参凭空加一个决定点（比如"门关就回落到
	 *    1.0"）= 配置里写了而引擎不认，正是本刀要消灭的那个病。
	 * ⚠ 值域判点在解析期，本类不校验、不写默认数 → `RtgiDenoiseTuning` 声明处。
	 */
	std::shared_ptr<RtgiDenoiseLive> denoise;
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH：半→全纹素换算，与 trace/temporal 同口径）。 */
	vk::Extent2D fullExtent{};
	/** rtgi_atrous.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `rtgi_upsample` 的节点体（全分辨率联合双边上采样，§6 刀 7）：把半分辨率 `rtgi_diffuse`
 * 按深度/法向引导铺到全分辨率 `rtgi_diffuse_full`（消费者 binding 52）。
 *
 * ## 为什么单独一个类而不是并进 `RtgiAtrous`
 *
 * 两者的失效形态不同轴：à-trous 错 = 滤波核/方差/边缘停止错（图糊或噪），upsample 错 =
 * **坐标映射**错（GI 相对表面平移半像素、或边缘把前景/背景的 GI 混在一起）。后者是唯一直接
 * 决定"半分辨率链的样本落在哪个全像素上"的节点，而它的输入输出也完全换了一套（diffuse →
 * diffuse_full，且 sizeFrom 是全分辨率）。合成一个类就得把两套 push、两套 shader object 与
 * 两种 extent 塞进一份状态里。
 *
 * ## 对齐契约 = 与 trace 同一个存储坐标系（0.5 像素偏移的修法）
 *
 * 信号 texel `i` 的样本实际位于渲染像素 `i * downscale`（生产侧的 `gpix = rtgiSignalFullPix(tid)`，
 * 同一个数从 `kRtgiSignalScale` 派生）。本节点把
 * `downscale` 从 `kRtgiSignalScale` 现算进 push，shader 在**样本自己的坐标系**里做 tent +
 * 深度/法向联合双边——不是把半分辨率图当"块中心"再套纹理中心公式（那条正是上一代消费者
 * 偏半像素的原因）。
 *
 * ## 纯逐帧 ⟹ 无帧号 / 无 generation / 无历史附件
 *
 * 与 `RtgiAtrous` 同一条：输入全是本帧刚写的图，跨帧一致性由上游 temporal 负责。资源全是
 * **借来的槽号**（`rtgi_diffuse` 采样槽 + depth/normal 采样槽 + `rtgi_diffuse_full` 的
 * storage 槽），零自有 GPU 资源；不引用 `RtgiBake`，无「先于烘焙析构」红线。
 * 门关 = 构造首行早退（零分配、零日志）。
 */
export class RtgiUpsample final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（`rtgi_diffuse` 采样槽 + `rtgi_diffuse_full` 的 ensure/槽查询）
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与 trace/temporal/à-trous 同一份）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（与 trace/à-trous 同一份）
	 * @param renderExtent **渲染**网格（= 全分辨率输出尺寸，本 pass 不再 scale）
	 * @param enabled      门位（= 图事实 `rtgiTraceDecorated`）。false = 首行早退，零分配
	 * @param nrdShape     门 `rtgi.nrd_shape`（与 `restir` 的合取由调用方折好）：true = `g_diffuse`
	 *                     绑 `rtgi_nrd_diffuse`（unpack 刚抄出来的那张），false = 绑 `rtgi_diffuse`
	 *                     （出厂态，逐字不变）。🔴 与图侧 `appendRtgiDenoiseTail` 给本 pass 挂的那条
	 *                     输入边**同一个 bool**，理由逐字同 `RtgiAtrous` 那条（两条独立的路各写一份
	 *                     迟早漂）。输出 `rtgi_diffuse_full` **不随它变**（消费者 binding 52 指它）。
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（= `(*gbSlots)[3]`，装配层
	 *        领，本类不 ensure）。2026-11-19 噪点批：交付态的编译产物读**查询像素自己**的 `.g` 喂
	 *        法向门 σ_eff = σ_n + r⁴。🔴 **只有交付臂烘这条 mapping**（2026-11-20 B′）：OFF 态那枚
	 *        产物里没有 binding 4。图侧那条读边**恒发**（附件在每一档的图里都在）。
	 * @param splitTail 装配层折好的分通道档合取，与三轮 à-trous 吃的是**同一个局部量**：本类只用
	 *        它选**哪一枚编译产物**（决定点 `upsampleNormalRoughAware` + `upsampleSpvPath`）。
	 *        🔴 **不是一枚 push 位**（2026-11-19 第一版是，两枚逐位锚各漂 38 / 43 个像素；理由与
	 *        先例 → `rtgi_realtime_denoise.cppm::atrousNormalRoughAware` 那条，不重述）。
	 *        🔴 两路不同源的现场 = 上采样与 à-trous 的边缘停止强度分叉，交付读数里那部分差会被
	 *        归因到"核"（与两路 à-trous 不许有不同 step 同一条理由）；而门关/legacy 两档必须逐位
	 *        不变（`93be0118` / `7dc038e7` 两枚锚，**legacy 那一枚只吃本 pass 这一条**）。
	 * @throw std::runtime_error 门开时：RT ensure 失败、输出无 storage 槽、
	 *                           `makeMappedCompute` 的三类构造期抛
	 */
	RtgiUpsample(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		uint32_t depthSlot, uint32_t normalSlot, uint32_t metalroughSlot,
		vk::Extent2D renderExtent, bool enabled,
		bool nrdShape, bool splitTail);

	/**
	 * 录一次 dispatch（同链上另三个类：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（本实现不读它）
	 * @param groups  逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧输出的 extent（`rtgi_diffuse_full` = 全分辨率）
	 * @param renderExtent 本帧渲染网格（全分辨率；与 sizeExtent 同值，两条读数分开是为了与
	 *                     链上其余节点同样的"守卫尺寸 vs 渲染尺寸"区分）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** 全分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D fullExtent{};
	/** 半分辨率输入尺寸（push 里 halfW/halfH：邻居钳边；构造期与逐帧都从同一口径算）。 */
	vk::Extent2D halfExtent{};
	/** rtgi_upsample.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

}  // namespace RGL
