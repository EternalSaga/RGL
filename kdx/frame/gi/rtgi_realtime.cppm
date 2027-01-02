module;
// 本模块无 GMF 头：Vulkan 类型全部经 `import kdxvk;` 来（kdxvk 是项目纪律里唯一的 Vulkan 入口，
// 见 AGENTS §代码规范「kdxstd / kdxvk 优先」），一个 #include 都不需要。
export module rtgi_realtime;

/**
 * rtgi_realtime —— 实时 RTGI 链的**共享去噪尾**节点体（à-trous ×3 + 全分辨率上采样，kdxframe）
 * 与 ReSTIR 生产段共用的射线远界常量。
 *
 * ## 本模块在退役后的职责（2026-12-08：legacy `restir=false` 生产段退役）
 *
 * 动态 GI 的生产段只剩 ReSTIR 一条（`rtgi_restir`），本模块只留它下游的共享尾：
 * `RtgiAtrous` ×3 实例 → `RtgiUpsample` → 消费者 binding 52。四条 legacy 节点体
 * （trace / skynee / temporal / history_fix）与其实现分区已删除；`kRtgiTraceTMaxPlaceholder`
 * 留下来是因为 ReSTIR 的 `restir_init` 仍吃同一个远界（单一真相源，见那条常量的注释）。
 *
 * ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
 *
 * 渲染图 compute pass 档把一件事切成两半：**图**管节点的位置/附件/布局转换/校验
 * （`render_graph:compute` 的预检 + `planBarrier` + 执行器的 compute 分支），**模块**管节点体
 * （绑 shader object、填 push、发 dispatch）。本模块是后者。它的失效形态是"dispatch 参数/描述符
 * 绑定/push 布局错"（现场 = VVL 报描述符类型不符、或画面内容不对），与图的失效形态
 * （barrier 链错、布局漏转）不同轴，也不与 `ComputeRegistry` 的失效形态（名字查不到条目）同轴。
 *
 * ## 资源全部是**借来的槽号**，本模块零自有 GPU 资源
 *
 * 五张 RTGI 图经 `ensureRtgi*Slot` 取号（规格唯一落点在 render_graph:rtslot），depth /
 * gbuffer_normal / gbuffer_metalrough 采样槽由装配层给。零自有 GPU 资源 ⟹ 析构只毁 shader
 * object；不引用 `RtgiBake`（不碰 TLAS），无「先于烘焙析构」红线。门关 = 构造首行早退
 * （零分配、零日志）。
 */

import kdxstd;
import kdxvk;
import vk_device;            // DeviceContext（raii device）
import vk_resources;         // Resources（descriptor heap 尺寸 + compute 访问日志）
import render_target_cache;  // RenderTargetCache（半分辨率链的 RT 槽来源）
import render_graph;         // RgPassPlan + kRtgi* 契约常量（注释引用）
import runtime_config;       // RtgiDenoiseTuning（`rtgi.denoise` 九枚可热载调参的载体：
                             // à-trous 的 σ_l 系数**只从它取**，本层不留第二份默认值）
import compute_registry;     // ComputePassBody（本模块各实现的接口）

namespace Knodax {

/**
 * `restir_init` 的射线远界**占位值**（米）。
 *
 * 🔴 这不是一个调定值，是一个待还的债：正确来源是场景包围半径（`SceneBounds.radius` —— SSR 的
 * `maxDistance` 就是它导出的，见 `scene_data.cppm` 的 kSceneDataSsrParams 区）或配置键。
 * 写死一个"足够大"的数在今天无害（远界只影响追空射线的遍历深度；bistro 的 87% miss 是"朝天"
 * 而不是"穿场景"），但它有两个已知后果：
 *  ① 大场景里 tMax < 真实可见距离时漏掉近处几何（GI 偏暗且无声）；
 *  ② 小场景里白遍历（本场景 scale=0.01，1000 米意味着几乎所有 miss 射线都遍历完整条 BVH）。
 *
 * ## 为什么住在 rtgi_realtime（而不是某个生产段模块内部）
 *
 * `restir_init` 是它今天的唯一消费者；先前 legacy 的 `rtgi_trace` / `rtgi_skynee` 也吃同一个数。
 * 两条生产路径共用一个常量 = 单一真相源：各写一份 `1000.0f`，将来一侧改成场景包围半径，
 * A/B 读数差里就混进「远界也换了」这一项 —— 而 miss 射线的远界直接决定天空候选的 `position`
 * （第 2 段的 Jacobian 要吃它）。先例 = `kRtgiSignalScale` 那族。
 */
export inline constexpr float kRtgiTraceTMaxPlaceholder = 1000.0f;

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
 * 输入全是**本帧**刚写的图（生产者是 ReSTIR resolve 或去噪尾）——时域递归的确定性负担在这里
 * 一条都不存在；跨帧一致性全部由上游 ReSTIR temporal 负责，本类是它的消费者。这也是 à-trous
 * 不需要 history/commit 附件的原因（装饰器侧同一条理由）。
 */
export class RtgiAtrous final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param rtCache      RT 缓存（A / B / diffuse 的 ensure 与槽查询）
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与 ao / velocity / ssr 复用同一份）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（= `(*gbSlots)[3]`，
	 *        契约表序；与 `RtgiRestirInit` 那族吃的是**同一枚**槽，装配层领，本类不 ensure）。
	 *        2026-11-19 噪点批：交付态的编译产物读**中心格**的 `.g`（perceptual roughness）喂给
	 *        共享核的法向门 σ_eff = σ_n + r⁴（推导 → `rtgi_atrous_kernel.slang::rtgiNormalEdgeSigma`）。
	 *        🔴 **只有交付臂烘这条 mapping**（2026-11-20 B′）：门关档吃的 SPV 里连 binding 7
	 *        都没有（OFF 态编译单元），所以那一臂的 mapping 表少一条——与 `g_len`
	 *        （门关图里没有、但 SPV 声明了 ⟹ 必须别名）方向相反，别照搬那条手法。
	 * @param renderExtent **渲染**网格（半分辨率由 `resolvedRtExtent` 现算，不传半尺寸——
	 *                     传两个尺寸 = 两个真相源，缩放公式就有两份）
	 * @param round        轮次 0/1/2（step = 1 << round；接线表见实现）
	 * @param enabled      门位（= 图事实 `rtgiTraceDecorated`）。false = 首行早退，零分配
	 * @param denoiseShape     门 `rtgi.denoise_shape`（denoiseTail）：它**一次决定三枚输入槽**（同生同死，
	 *                     不许拆开各判）：
	 *                      · `g_m1` = `rtgi_denoise_accum`（temporal 的一阶矩输出）/ 关 = `rtgi_fixed`；
	 *                      · `g_m2` = `rtgi_denoise_accum2`（temporal 的二阶矩输出）/ 关 = `rtgi_fixed2`；
	 *                      · `g_prev` 只在 round 0 随它变（= `rtgi_denoise_accum`）/ 关 = `rtgi_fixed`，
	 *                        round 1/2 恒是上一轮输出。理由：shader 用 m1 算中心亮度、用 prev 取
	 *                        中心/邻居颜色，中心 tap 的亮度项在 `m1 == prev` 时恒为 1；只换 m1
	 *                        不换 prev 会让中心 tap 被一个本不该存在的亮度差压掉（实测 p50 58.5→33.4）。
	 *                     🔴 m1 与 m2 **必须一起换**：à-trous 算的是 `var = max(0, m2 − m1²)`，
	 *                     两条矩来自不同口径（一条累积、一条瞬时）就是白墙逐像素 p99 0.789→1.598。
	 *                     🔴 2026-11-16 起它还**多决定一件事**：σ_l 的 K 档位（同一个 bool 传给
	 *                     `atrousLumaSigmaCalibrated`）。这不是顺手——σ_l 吃的正是上面那枚 var，
	 *                     "var 的口径变了 ⟹ 那把尺子的标定跟着变"是同一条事实的两半，两处各判一次
	 *                     迟早判得不一样（一轮吃 0.25、一轮吃 1.0 = 尺度在轮次间漂移，画面上只是
	 *                     "某些轮糊一点"，最难归因那一类）。
	 *                     🔴 这三个决定**图侧已经各做过一次**（`appendRtgiDenoiseTail` 按同一个
	 *                     bool 选三条输入附件名），本参数只是让节点体绑的槽与图声明的那几条边
	 *                     **指同一张图**——两处必须同源（一边换一边没换 = 描述符指一张图而 barrier
	 *                     布局按另一张图转，VVL 报布局不符）。
	 * @param denoiseLive  降噪尾可调常数的**活值**载体（配置 `rtgi.denoise`，热载可改）。本类
	 *                     **只吃 `sigmaLuma` 一枚**（σ_l 的亮度系数 K → push 的 `sigmaLumaK`）：
	 *                     它**不随 `denoiseShape` 分档**（两档共乘同一个 K，门开档只是再乘一个逐像素
	 *                     尺度），所以它不是上面那个 bool 的第四个决定。
	 *                     🔴 本类不校验值域、不写默认值（判点在解析期 → `RtgiDenoiseTuning` 声明处）。
	 *                     🔴 为什么是 shared_ptr 而不是值（2026-11-17 热载这一刀）：本类构造期恰好
	 *                     有**三**个实例（三轮 à-trous），拷值 = 三份冻结副本 ⟹ 热载无处可写；
	 *                     载体与"帧边界换值不需要锁"的理由 → `RtgiDenoiseLive` 声明处。
	 *                     nullptr = 装配层漏接，构造期当场点名（与 `RtgiDenoiseTemporal` 同一条）。
	 * @param splitTail 装配层折好的**分通道档合取**：本类只用它选**哪一枚编译产物**（唯一决定点
	 *        `rtgi_realtime_denoise.cppm::atrousNormalRoughAware` + `atrousSpvPath`）。
	 *        🔴 **不是一枚 push 位**：2026-11-19 第一版就是走 push 位，两枚逐位锚各漂
	 *        38 / 43 个像素（σ 从编译期常量变运行时值 ⟹ `/(2σ²)` 折不成倒数），运行时门
	 *        挡不住浮点重排（同 `light.frag` 的 IZB_CONSUME 教训）⟹ 改成按臂出变体。
	 *        🔴 它与上面的 `denoiseShape` **不是一件事**，也不许并成一个：`denoiseShape` 管"读哪三张图 +
	 *        σ_l 吃不吃 1/√A"（门关臂也在跑三轮滤波，那两件事按 denoiseShape 分），本位管"法向 σ
	 *        吃不吃粗糙度"（本批只允许交付臂变）。自变量搞错 = 门关臂换核 = 锚 `93be0118` 红。
	 * @throw std::runtime_error 门开时：RT ensure 失败、输出无 storage 槽、round 越界、
	 *                           `makeMappedCompute` 的三类构造期抛
	 */
	RtgiAtrous(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		uint32_t depthSlot, uint32_t normalSlot, uint32_t metalroughSlot,
		vk::Extent2D renderExtent, uint32_t round,
		bool enabled, bool denoiseShape, std::shared_ptr<RtgiDenoiseLive> denoiseLive,
		bool splitTail);

	/**
	 * 录一次 dispatch（不重绑 descriptor heap、尺寸逐帧取执行器给的）。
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
	 * 本轮步长（1/2/4），构造期从接线表取（`rtgiAtrousStages()[round].step`）。
	 * 🔴 不在 `record` 里现取：`record` 手上只有 `round` 一个数，把"查表"挪到每帧 = 多一处
	 *    可能取错的地方。债-204 起只有一条表，这枚成员纯粹是取值的搬运。
	 */
	uint32_t step = 1u;
	/**
	 * 输出 `.a` 写什么（0 = 常数 1.0；1 = 透传中心格 `g_m1.a` = 本帧 viewZ），**构造期**由
	 * `atrousOutCarriesViewZ(round, denoiseShape)` 定一次、`record` 只抄进 push。
	 * 🔴 它是"第 0 轮的输出 = 下一帧 temporal 的颜色历史"这条跨文件事实在节点体这一侧的半边
	 * （另半边 = 装饰器按 `kRtgiDenoiseRecursionRound` 挂那条 commit 的源边），理由与判据全文
	 * 在 `rtgi_realtime_denoise.cppm` 那枚 constexpr 决定点的注释里。
	 */
	uint32_t outAlphaViewZ = 0u;
	/**
	 * M3 缩核（2026-11-16）：本轮是否退化成逐字节拷贝（1 = 拷贝，0 = 正常 5×5 滤波）。
	 * 与 `outAlphaViewZ` 同一条纪律：**构造期**由 `atrousRoundIsCopyOnly(round, denoiseShape)`
	 * 定一次，`record` 只抄进 push —— 决定点只有一处，且门关档恒 0（出厂档逐位不变的
	 * 根据在那条函数的第一行，不在这里）。理由全文 = `rtgi_atrous.comp.slang` 的 `copyOnly`。
	 */
	uint32_t copyOnly = 0u;
	/**
	 * 亮度边缘停止项 σ_l 的**尺度档**（0 = 尺度恒 1.0 且**不读** `g_len`（门关档）；
	 * 1 = 尺度 = 逐像素 `1/√max(A,1)`，A = `g_len.r`（denoise 尾））。
	 * 与上面两枚同一条纪律：**构造期**由 `atrousLumaSigmaCalibrated(denoiseShape)` 定一次、`record`
	 * 只抄进 push——决定点只有一处，而"门关档尺度恒 1.0"这条逐位不变的前提在那条函数的
	 * **第一行**，不在这里。
	 * ⚠ 2026-11-16 之前这枚位选的是**两个全局 K**（1.0 / 0.25）；0.25 已被逐像素 `1/√A` 取代并
	 *   删除（同一个物理量不许留两份真相），所以本位现在只选"吃不吃那张 len 图"，而 K 本身住在
	 *   下面的 `denoise.sigmaLuma`（配置）。尺度为什么是 `1/√A` 的推导 →
	 *   `rtgi_atrous.comp.slang` 文件头「亮度 × 方差」那节 + `git:docs/denoise_shape_plan.md` §6.1.0.18。
	 */
	uint32_t lumaSigmaCalibrated = 0u;
	/**
	 * 降噪尾九枚调参的**活值**载体（配置 `rtgi.denoise`；本类**只读 `sigmaLuma`**）。
	 * 🔴 **构造期不拷值**（2026-11-17 之前拷的是一份 `RtgiDenoiseTuning`，三轮各一份 = 三份冻结
	 *    副本）：只持 shared_ptr ⟹ 权威值只有一份，住在 `registry.ctx()`，`record()` 每帧现取。
	 */
	std::shared_ptr<RtgiDenoiseLive> denoise;
	/** 半分辨率输出尺寸（= dispatch 覆盖的像素数，进 push 的越界守卫）。 */
	vk::Extent2D halfExtent{};
	/** 渲染网格（push 里 fullW/fullH：半→全纹素换算）。 */
	vk::Extent2D fullExtent{};
	/** rtgi_atrous.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `rtgi_upsample` 的节点体（全分辨率联合双边上采样）：把半分辨率 `rtgi_diffuse`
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
 * ## 对齐契约 = 与生产段同一个存储坐标系（0.5 像素偏移的修法）
 *
 * 信号 texel `i` 的样本实际位于渲染像素 `i * downscale`（生产侧的 `gpix = rtgiSignalFullPix(tid)`，
 * 同一个数从 `kRtgiSignalScale` 派生）。本节点把
 * `downscale` 从 `kRtgiSignalScale` 现算进 push，shader 在**样本自己的坐标系**里做 tent +
 * 深度/法向联合双边——不是把半分辨率图当"块中心"再套纹理中心公式（那条正是上一代消费者
 * 偏半像素的原因）。
 *
 * ## 纯逐帧 ⟹ 无帧号 / 无 generation / 无历史附件
 *
 * 与 `RtgiAtrous` 同一条：输入全是本帧刚写的图，跨帧一致性由上游负责。资源全是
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
	 * @param depthSlot    主深度图的 **SAMPLED_IMAGE** 堆槽（与 ao/velocity/taa/ssr 同一份）
	 * @param normalSlot   `gbuffer_normal` 的 SAMPLED_IMAGE 堆槽（与 ao/velocity/taa/ssr 同一份）
	 * @param metalroughSlot `gbuffer_metalrough` 的 SAMPLED_IMAGE 堆槽（= `(*gbSlots)[3]`，装配层
	 *        领，本类不 ensure）。2026-11-19 噪点批：交付态的编译产物读**查询像素自己**的 `.g` 喂
	 *        法向门 σ_eff = σ_n + r⁴。🔴 **只有交付臂烘这条 mapping**（2026-11-20 B′）：OFF 态那枚
	 *        产物里没有 binding 4。图侧那条读边**恒发**（附件在每一档的图里都在）。
	 * @param renderExtent **渲染**网格（= 全分辨率输出尺寸，本 pass 不再 scale）
	 * @param enabled      门位（= 图事实 `rtgiTraceDecorated`）。false = 首行早退，零分配
	 * @param denoiseShape     门 `rtgi.denoise_shape`：true = `g_diffuse` 绑 `rtgi_denoise_diffuse`（unpack 刚
	 *                     抄出来的那张），false = 绑 `rtgi_diffuse`（门关档，逐字不变）。🔴 与图侧
	 *                     `appendRtgiDenoiseTail` 给本 pass 挂的那条输入边**同一个 bool**，理由
	 *                     逐字同 `RtgiAtrous` 那条（两条独立的路各写一份迟早漂）。输出
	 *                     `rtgi_diffuse_full` **不随它变**（消费者 binding 52 指它）。
	 * @param splitTail 装配层折好的分通道档合取，与三轮 à-trous 吃的是**同一个局部量**：本类只用
	 *        它选**哪一枚编译产物**（决定点 `upsampleNormalRoughAware` + `upsampleSpvPath`）。
	 *        🔴 **不是一枚 push 位**（2026-11-19 第一版是，两枚逐位锚各漂 38 / 43 个像素；理由与
	 *        先例 → `rtgi_realtime_denoise.cppm::atrousNormalRoughAware` 那条，不重述）。
	 * @throw std::runtime_error 门开时：RT ensure 失败、输出无 storage 槽、
	 *                           `makeMappedCompute` 的三类构造期抛
	 */
	RtgiUpsample(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		uint32_t depthSlot, uint32_t normalSlot, uint32_t metalroughSlot,
		vk::Extent2D renderExtent, bool enabled,
		bool denoiseShape, bool splitTail);

	/**
	 * 录一次 dispatch（同链上其余类：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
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

}  // namespace Knodax
