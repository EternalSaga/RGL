module;
// 本模块无 GMF 头：Vulkan 类型全部经 `import rlvk;` 来（AGENTS §代码规范「rlstd / rlvk 优先」）。
export module ddgi_passes;

/**
 * ddgi_passes —— DDGI 三条 compute pass 的**节点体**（渲染图 compute pass 档，rlframe）。
 *
 * ## 与 `rtgi_realtime` 的分工（为什么是两个模块而不是往那个文件里加三个类）
 *
 * 两者实现同一个接口（`ComputePassBody`）、共用同一批「借来的槽号」纪律与同一条析构序红线，
 * 但它们是**两条不同的链**，失效形态不同轴：
 *  · `rtgi_realtime` 的失效 = 屏幕空间重投影/历史有效性（拖影、鬼影、首帧读未初始化历史）；
 *  · 本模块的失效 = 世界空间探针定位与图集铺法（GI 整体平移、相邻探针 tile 互相污染、
 *    border 读到隔壁探针）。
 * 而 `rtgi_realtime.cppm` 实测 426 行 / `_impl` 561 行，已经住到接口与实现两个 unit；
 * 再塞三个类进去 = 两条链的六条生命周期注释挤进同一份文件头，谁改了哪条要回头对。
 * 拆的判据 = **职责边界（哪条链）**，不是「哪个文件有空位」。先例 = `rtgi_bake` 与
 * `rtgi_surface_bake` 当年为此拆开的同一条理由。
 *
 * ## 三条 pass 各自是什么（规格 = docs/ddgi_plan.md §4）
 *
 *  · `DdgiTrace`           一线程 = (探针, 射线)，`RayQuery` 追**烘焙持有的那枚 TLAS**；
 *  · `DdgiBlendIrradiance` 一组 = 一枚探针的 8×8 tile，余弦累加 + hysteresis + border 复制；
 *  · `DdgiBlendDistance`   一组 = 一枚探针的 16×16 tile，两个矩 + hysteresis + border 复制。
 *
 * ## 资源全部是**借来的槽号**，本模块零自有 GPU 资源（逐字同 `RtgiRealtime`）
 *
 *  · TLAS / 颜色表 / 两张天空表 = `RtgiBake::traceSlots()` 引用（另建一份 = 第二个真相源，
 *    且逐帧 refit 打进的是烘焙那枚描述符背后的句柄）；
 *  · 五张图（ray_data / irradiance(+hist) / distance(+hist)）= `RenderTargetCache` 按名持有，
 *    规格唯一落点 = `render_graph:rtslot` 的 `ensureDdgi*`；
 *  · 探针数据 = `Resources::ensureDdgiProbeSlot`（消费者与三条 pass 共用同一枚槽）；
 *  · scene header / rtgiParams = `SceneDataService` 的子范围槽。
 * ⟹ 三个类的析构各只做一件事：毁掉自己的 shader object。
 *
 * ## 生命周期红线（AGENTS §生命周期红线）
 *
 * `DdgiTrace` 持 `RtgiBake&` 并把烘焙的槽号烘进了 shader object（创建后不可改）⟹
 * **本对象必须先于 `RtgiBake` 析构**。装配层的保证与 rtgi 那条完全相同：节点体由
 * `ComputeRegistry` 持有，注册表是 `RenderBackEnd` 的成员，而 `backEnd` 声明在 `rtgiBake`
 * 之后 ⟹ 逆序析构先毁后端。另两个类不引用烘焙（不碰 TLAS），无这条红线。
 *
 * ## 门关 = 构造首行早退
 *
 * `enabled = false`（出厂 `gi_source = "sh9"`）时构造函数**一个 Vulkan 调用都不发**：不 ensure、
 * 不领槽、不建 shader object、不打日志。出厂锚逐位不变由这条构造性保证，不是「建了但旁路」。
 * （消费者 binding 53/54/55 的占位描述符是另一回事，那是恒绑定纪律，见
 * `wireDdgiConsume` 与 `ensureDdgiStorageSlot` 的关档分支。）
 */

import rlstd;
import rlvk;
import vk_device;            // DeviceContext（raii device）
import vk_resources;         // Resources（descriptor heap 尺寸 + compute 访问日志）
import render_target_cache;  // RenderTargetCache（五张图的 ensure 与槽查询）
import scene_data;           // SceneDataService::rtgiSlot（scene.slang 的 binding 35）
import rtgi_bake;             // RtgiBake::traceSlots（TLAS / 颜色表 / 天空表三枚借来的槽）
import render_graph;        // kDdgi* 契约常量 + RtgiStorageTarget / RtgiHistoryTarget
import ddgi_volume;         // DdgiVolumeDesc（尺寸/参数唯一来源）+ 调参常量
import compute_registry;    // ComputePassBody（本模块三个类实现的接口）
import compute_push_types_generated;  // DdgiTracePush / DdgiBlendIrradiancePush / DdgiBlendDistancePush

namespace RGL {

/**
 * `ddgi_trace` 的节点体：启动期烘一枚 heap 映射的 compute shader object，逐帧录一次 dispatch。
 *
 * ## M1-C 起它也是**历史图集的读者**（递归项）
 *
 * 命中着色要读**上一帧**的辐照度/距离图集，所以本类从「不读任何图属附件」变成「读两张 history」：
 *  ① 构造期多收两个 `RtgiHistoryTarget`（采样槽），`record` 每帧读它们的 generation 判换代；
 *  ② 与 `DdgiBlendIrradiance` **同一条**历史判据（`frameIndex > 0` 且 generation 未变），
 *     两条 pass 各自算各自的 `historyValid` 而不是共用一个数——它们的 `frameIndex` 是
 *     **两个独立计数**（各自 `record` 自增），合成一份就得让 trace 知道 blend 走到第几帧，
 *     那是把两条 pass 的时序耦合起来（今天同帧同值，明天 blend 被跳过一次就分家）。
 * 历史换代那一帧递归项按 0：新图内容未定义，读进来的垃圾会被 hysteresis 以 0.97 的权重
 * 留在图集里 ~33 帧（"暗一帧"变"暗一秒"）。
 */
export class DdgiTrace final : public ComputePassBody {
public:
	/**
	 * @param device      设备层（raii device）
	 * @param resources   资源层（descriptor heap 尺寸 + compute 访问日志）
	 * @param bake        烘焙（🔴 只读它的 `traceSlots()`；本对象必须先于它析构，见文件头红线）
	 * @param rtCache     RT 缓存（`record` 每帧读两张 hist 的 generation）
	 * @param sceneData   scene data 服务（binding 35 = rtgiParams、binding 24 = 灯数组子范围槽）
	 * @param rayDataSlot `ddgi_ray_data` 的 **STORAGE_IMAGE** 堆槽（本 pass 写）
	 * @param probeSlot   探针数据 buffer 的堆槽（M1-C 起**真的读**：递归项的采样核心要探针状态/偏移）
	 * @param irrHistTarget `ddgi_irradiance_hist` 的采样槽 + 构造期 generation（递归项的辐照度）
	 * @param distHistTarget `ddgi_distance_hist` 的采样槽 + 构造期 generation（切比雪夫可见性）
	 * @param volume      体积描述（probeCount 进 push 的越界守卫；尺寸不进 push——
	 *                    探针位置由 shader 从 scene data 现算，见 `ddgi_trace.comp.slang` 绑定面那条）
	 * @param enabled     门位（= 图事实 `ddgiDecorated`）。false = 首行早退，零分配
	 * @throw std::runtime_error 门开时：`traceSlots()` 无值、`makeMappedCompute` 三类构造期抛
	 */
	DdgiTrace(DeviceContext& device, Resources& resources, RtgiBake& bake,
		RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t rayDataSlot,
		uint32_t probeSlot, const RtgiHistoryTarget& irrHistTarget,
		const RtgiHistoryTarget& distHistTarget, const DdgiVolumeDesc& volume, bool enabled);

	/**
	 * 录一次 dispatch。
	 * 🔴 不重绑 descriptor heap（逐字同 `RtgiRealtime::record` 那条：compute 分支与 blit 分支同形，
	 * 中间没有把 CB 切回 classic descriptor 模式的命令）。
	 * @param groups 逐轴组数（口径 = `computeDispatchGroups`，节点体不再算一遍）
	 * @param sizeExtent 本帧 `ddgi_ray_data` 的 extent（= (raysPerProbe, probeCount)，固定不变，
	 *                   但仍逐帧取执行器给的——两个真相源是本项目最典型的漂移形态）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** RT 缓存（每帧读两张 hist 的 generation 判历史是否换代）。 */
	RenderTargetCache& rtCache;
	/** 探针总数（push 的越界守卫；= volume.probeCount，构造期落成员避免每帧解引用。 */
	uint32_t probeCount = 0;
	/** 实例几何表长度（push 的法向解算越界守卫；= traceSlots()->instanceCount）。 */
	uint32_t instanceCount = 0;
	/** 定向光阴影射线远界 = 体积体对角线（构造期由体积描述算一次；shader 里不写死）。 */
	float shadowTMaxDir = 0.0f;
	/** 射线数据图当前 extent（守卫尺寸，逐帧取执行器给的）。 */
	vk::Extent2D rayExtent{};
	/** 帧号（自持计数，理由逐字同 `RtgiRealtime::frameIndex`：不读 Renderer 的帧号 ⟹ 零外部依赖）。 */
	uint32_t frameIndex = 0;
	/** 上一次看到的两张 hist generation。辐照度与距离两张图**各自记**：它们是两次 ensure 拿到的
	 *  两个附件，任何一条重建路径只重建其中一张时，共用一个读数会漏判换代（历史里留着上一代
	 *  的字节，而 hysteresis 会把它按 0.97 的权重留住 ~33 帧）。 */
	uint64_t irrHistGeneration = 0;
	uint64_t distHistGeneration = 0;
	/** ddgi_trace.comp 的 compute shader object（raii 无默认构造 ⟹ optional；门关 = 空）。 */
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `ddgi_blend_irradiance` 的节点体：一组 = 一枚探针的 8×8 tile。
 *
 * ## 历史有效性（本类唯一的"聪明"）
 *
 * hysteresis 要读上一帧的图集，而本机对 RGBA16F 不报 `GENERAL_READ`（逐条实测与替代形态
 * → `ddgi_blend_irradiance.comp.slang` 文件头那条 🔴）⟹ 历史是图属 `history` 附件，
 * 帧末 `ddgi_commit_irradiance` 提交。两条判据任一不满足本帧就**完全取当前帧**：
 *  ① `frameIndex > 0`：第一帧没有上一帧；
 *  ② `ddgi_irradiance_hist` 的 generation 没变：resize 之外还有别的重建路径，而 generation 是
 *     那条路径唯一的公共后果（逐字同 `RtgiTemporal` 那条，先例 = `Renderer::rtGenerations`）。
 * 与 rtgi 的时域不同：这里**不需要**逐像素遮挡判据——历史住在世界空间的探针图集里，
 * 相机移动不改它（这正是 DDGI 换存储位置买到的东西，→ docs/ddgi_plan.md §0）。
 */
export class DdgiBlendIrradiance final : public ComputePassBody {
public:
	/**
	 * @param device      设备层
	 * @param resources   资源层（heap 尺寸 + compute 访问日志）
	 * @param rtCache     RT 缓存（`record` 每帧读 hist 的 generation）
	 * @param sceneData   scene data 服务（binding 35）
	 * @param rayDataSlot `ddgi_ray_data` 的 **SAMPLED_IMAGE** 槽（trace 刚写，本 pass 读）
	 * @param probeSlot   探针数据槽（与 trace 同一枚）
	 * @param outSlot     `ddgi_irradiance` 的 **STORAGE_IMAGE** 槽（本 pass 写）
	 * @param histTarget  `ddgi_irradiance_hist` 的采样槽 + 构造期 generation
	 * @param volume      体积描述（图集尺寸进 push 的守卫）
	 * @param enabled     门位
	 */
	DdgiBlendIrradiance(DeviceContext& device, Resources& resources,
		RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t rayDataSlot,
		uint32_t probeSlot, uint32_t outSlot, const RtgiHistoryTarget& histTarget,
		const DdgiVolumeDesc& volume, bool enabled);

	/**
	 * 录一次 dispatch（同 `DdgiTrace::record`：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * @param cmd        本帧命令缓冲（录制期）
	 * @param pass       编译 pass 计划（本实现不读它）
	 * @param groups     逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧 `ddgi_irradiance` 的 extent（图集尺寸，进 push 的越界守卫）
	 * @param renderExtent 本帧渲染网格（本 pass 不读——DDGI 与屏幕分辨率无关）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	/** RT 缓存（每帧读 hist generation 判历史是否换代）。 */
	RenderTargetCache& rtCache;
	/** 图集尺寸（守卫尺寸，逐帧从执行器给的 sizeExtent 更新）。 */
	vk::Extent2D atlasExtent{};
	/** 探针总数（push 的 tile 上界守卫；= volume.probeCount，构造期落成员）。 */
	uint32_t probeCount = 0;
	uint32_t frameIndex = 0;
	/** 上一次看到的 hist generation（首帧 = 构造期 ensure 拿到的那一份）。 */
	uint64_t histGeneration = 0;
	std::optional<vk::raii::ShaderEXT> shader;
};

/**
 * `ddgi_blend_distance` 的节点体：一组 = 一枚探针的 16×16 tile。
 *
 * 与 `DdgiBlendIrradiance` 同一条历史判据、同一条借槽纪律、同一条早退红线，只差三处算法参数
 * （权重指数 / 距离截断 / 不跳过固定射线）——那三处住在 shader 与 push 里，不在这里。
 * 为什么不是一个类带个枚举：两条 pass 两个 state 名 = 注册表两个条目（「图里有 pass 而表里
 * 无条目 = 执行器构造期 throw」这条核对按名查），而一个对象实现不了两条注册；两套 push 类型
 * 也不同（字段集不一样，硬并 = 一份结构里住两种语义）。
 */
export class DdgiBlendDistance final : public ComputePassBody {
public:
	/**
	 * @param device      设备层
	 * @param resources   资源层（heap 尺寸 + compute 访问日志）
	 * @param rtCache     RT 缓存（`record` 每帧读 hist 的 generation）
	 * @param sceneData   scene data 服务（binding 35）
	 * @param rayDataSlot `ddgi_ray_data` 的 **SAMPLED_IMAGE** 槽（trace 刚写，本 pass 读）
	 * @param probeSlot   探针数据槽（与 trace 同一枚）
	 * @param outSlot     `ddgi_distance` 的 **STORAGE_IMAGE** 槽（本 pass 写）
	 * @param histTarget  `ddgi_distance_hist` 的采样槽 + 构造期 generation
	 * @param volume      体积描述（图集尺寸与距离截断上限进 push）
	 * @param enabled     门位
	 */
	DdgiBlendDistance(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		SceneDataService& sceneData, uint32_t rayDataSlot, uint32_t probeSlot, uint32_t outSlot,
		const RtgiHistoryTarget& histTarget, const DdgiVolumeDesc& volume, bool enabled);

	/**
	 * 录一次 dispatch（同另两个类：不重绑 descriptor heap、尺寸逐帧取执行器给的）。
	 * @param cmd        本帧命令缓冲（录制期）
	 * @param pass       编译 pass 计划（本实现不读它）
	 * @param groups     逐轴组数（口径 = `computeDispatchGroups`）
	 * @param sizeExtent 本帧 `ddgi_distance` 的 extent（图集尺寸，进 push 的越界守卫）
	 * @param renderExtent 本帧渲染网格（本 pass 不读——DDGI 与屏幕分辨率无关）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	RenderTargetCache& rtCache;
	vk::Extent2D atlasExtent{};
	/** 探针总数（push 的 tile 上界守卫；= volume.probeCount，构造期落成员）。 */
	uint32_t probeCount = 0;
	/** 距离截断上限 = `|spacing|₂ × 1.5`（构造期由体积描述算一次；shader 里不写死）。 */
	float maxRayDistance = 0.0f;
	uint32_t frameIndex = 0;
	uint64_t histGeneration = 0;
	std::optional<vk::raii::ShaderEXT> shader;
};

}  // namespace RGL
