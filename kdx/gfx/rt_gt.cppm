module;
// GMF 只放第三方头（STL 走 import kdxstd，Vulkan 类型一个都不出现在本接口里——先例 rtgi_probe.cppm:2）。
// 唯一例外是 `run` 的入参 `RtAssembly&`：它不是 Vulkan 类型，而是"追哪枚 TLAS"这件事的唯一出处
// （句柄/尺寸/实例数都从它现取，见下面 `RtGtInput` 为什么刻意不含这三样）。
#include <glm/glm.hpp>  // glm::dvec3（相机眼点/注视点，与探针同源）
export module rt_gt;

import kdxstd;
import vk_device;
import vk_resources;
import vkerror;
import rt_assembly;  // RtAssembly（TLAS 句柄/实例数的单一出处）
import rtgi_bake;    // RtgiGridParams（探针网格参数的唯一出处：与烘焙同一份配置/同一份格点函数）
export import rtgi_probe_grid_types_generated;  // RtgiProbeGridCell（天空/命中面两项的落盘与相加载体）/ RtgiProbeGridColor（逐像素 direct 的实例颜色表）
export import rt_gt_sky_types_generated;  // RtGtSkySample / RtGtDirection（逐像素 direct 的表输入，与天空/命中面同一份契约）
export import rt_gt_pixel_math;  // GtPixelInput / GtPixelStats / 像素 direct 的纯算术（接口以它们作参数）
export import rt_gt_probe_math;  // GtProbeStats / 同探针 direct 的落盘头与编码（接口以它们作参数）
// 🔴 **射线与命中事实的契约一律复用 rtgi_probe，不另造第二份**：本模块的全部判据价值来自
// "同一批射线、同一份命中契约、两条派发路径"，而"同一批"必须是**调同一份函数**造出来的
// （`probeRayBasis` + `probeRayAt`），不是"两份实现看起来一样"。`export import` 的理由同
// rtgi_probe.cppm:12——接口直接以这些类型作参数，消费者不必再单独 import 一遍。
export import rtgi_probe;

/**
 * rt_gt —— GT 离线参考路径追踪的**刀 6-A**：Vulkan **ray tracing pipeline** 的骨架 + 启动期
 * 一次性追一批主射线 + 把命中事实落盘（kdxgfx）。
 *
 * ## 它证明什么（探针证明不了的那一半）
 *
 * 刀 4 的 `RtgiProbe` 已经证明"引擎能追中 TLAS"，但它走的是 compute 里的 `ray_query`
 * （`TraceRayInline`）。GT 若也用 ray_query，**「原语本身有 bug」这一整类错误对拍是看不见的**：
 * 两侧同错、差值恒零、判据永远绿。`docs/rtgi_gt_参考路径追踪.md` §4 把"必须独立实现"的清单里
 * 就有派发机制这一项，而 pipeline（raygen / closest-hit / miss）与 query 在驱动里是**两条不同的
 * 代码路径**。本模块把那条路径接通，并让它吃**同一批射线**、写**同一份命中契约**——于是
 * `rt_gt_hits.bin` 与 `rtgi_probe_hits.bin` 可以逐字节对拍（现成判据 `imgqa rtgi-hits` 原样吃）。
 *
 * ## 本刀的射程边界（严格一刀，不加戏）
 *
 * **单次弹射都不做**：raygen 发一条主射线、把命中事实原样落盘。不做 SH 求积、不做弹射、不做
 * 材质/纹理、不进渲染图、不加任何 G-buffer 契约。先让"同一批射线、两条派发路径打的命中逐位一致"
 * 这件事红或绿，再往上叠传输模型——否则红了分不清是派发错还是传输模型错。
 *
 * ## 🔴 决策 1：绑定模型用**经典** `VkDescriptorSetLayout` + `VkPipelineLayout` + `VkDescriptorSet`
 *
 * 本仓资源**全**走 `writeResourceDescriptorsEXT` + heap slot（shader object 路线），本模块是
 * **引擎自己代码里第一处**经典描述符集。为什么只有 GT 这一条路用经典绑定：
 *
 * 1. `vkCreateRayTracingPipelinesKHR` 的 `layout` 是**必填成员**（不像 shader object 那样可以
 *    没有管线布局）。而"descriptor heap + RT pipeline"这个组合在本 SDK/驱动上是**未验证的推测**
 *    ——`VK_EXT_descriptor_heap` 的映射通路是给 shader object 设计的，把它接到 pipeline 的
 *    `VkPipelineLayout` 上没有任何先例、也没有任何文档说它成立。押上去的失败模式不是崩，是
 *    "描述符读出来是 0，射线全 miss，画面外一切正常"——本项目最贵的那类静默错。
 * 2. 经典描述符集与本仓 heap 模型**共存已有在库先例**：FSR vendor 的 VK 后端就走
 *    `vkCmdBindDescriptorSets`（`vkrenderer.cppm` 的 `bindDescriptorHeaps` 注释 +
 *    `vkrenderer_passrec.cppm` 同处："会把 CB 切进 classic 模式并**作废** shader object 状态"）。
 * 3. 🔴 那条"作废"交互在本刀**不存在**，前提是 GT 用**自己独立的命令缓冲**（照探针/BLAS 装配
 *    那条启动期一次性通路，`submitCmdBufferAndWait` + waitIdle）。它不与渲染图共享 CB，所以
 *    "classic 模式作废 heap 绑定"这件事没有作用对象。**刀 6-B 若把 GT 挪进渲染图的 CB 里，
 *    这条前提就没了**，那时必须照 FSR 的做法在 GT 之后重绑 heap——这是本决策留给下一刀的唯一
 *    债务，写在这里而不是等它踩。
 *
 * 代价（写清楚，别当成免费的）：新建 4 样东西——`VkDescriptorSetLayout`（set 0：binding 0 =
 * `eAccelerationStructureKHR`、1 = `eStorageBuffer` 只读、2 = `eStorageBuffer` 读写）、
 * `VkPipelineLayout`（1 枚 set layout + 一段覆盖 `RtGtTracePush` 的 push constant range）、
 * `VkDescriptorPool`、1 枚 `VkDescriptorSet`。binding **号**不手抄：由 `rt_gt_bindings_generated`
 * （构建期 Slang 反射，`STAGE=raygeneration` 那条管线）填进 layout（AGENTS 哲学第 1/2 条：
 * 单一来源不承重，**访问路径消费那个来源**才承重）。
 *
 * ## 🔴 决策 2：SBT 用三段各自一枚独立 buffer，每段 region offset 恒 0、每段只 1 条记录
 *
 * `vkCmdTraceRaysKHR` 要求每个 region 的 offset 是 `shaderGroupBaseAlignment` 的倍数、每个 stride
 * 是 `shaderGroupHandleSize` 的倍数且 ≤ `maxShaderGroupStride`。三段合一枚 buffer 要算 region
 * 偏移的对齐（三个数互相牵连，错一位是静默的）；三段各一枚 ⟹ **offset 恒 0，零对齐算术**。
 * GT 是启动期一次性的离线通路，多两枚小 buffer（各一枚 group handle，百字节量级）换"写不出对齐
 * 错误"，是划算的。callable 段 `size = 0`（本刀无 callable）。
 * 对齐数**每次现查**（`DeviceContext::queryRtPipelineProperties()`），一个都不写死——RADV / NV /
 * ANV 三驱动是既定支持面，抄数字换驱动即崩。
 *
 * ## 门关态零 Vulkan 调用（红线，照 rtgi_probe.cppm:60 那条纪律）
 *
 * 构造只存引用与门位；buffer、描述符、pipeline、SBT、命令缓冲**全部惰性**到 `run()` 才创建。
 * 🔴 门必须在**创建期**：门关时装配层根本不构造本类、也不调 `run()`（不建 pipeline、不分配、
 * 不 trace），不是运行时旁路——运行时分支挡不住 shader 的浮点重排（`ssrEnabled` 同族理由）。
 * 判据 = 门关态冒烟日志里**没有** `rtgt:` 那行，且三枚出厂截图锚逐位不变。
 *
 * ## 生命周期红线（AGENTS §生命周期红线）
 *
 * 本类持有 6 块 VmaBuffer（rays / hits / staging / 三枚 SBT）+ 6 枚 raii 对象（set layout /
 * descriptor pool / shader module / pipeline layout / pipeline / descriptor set）。装配层必须把
 * 它声明在 `DeviceContext` / `Resources` **之后**、与 `rtAssembly` 同作用域——放进更内层的局部块
 * = 块尾析构 = GPU 侧引用已释放的 VA。析构次序（描述符集先于它的 pool 与 layout、全部先于
 * allocator/device）由实现分区 `Impl` 的**成员声明顺序**承载，不是随手排的。
 */

namespace Knodax {

/**
 * 一次 GT 运行的全部输入（全纯类型，零 Vulkan 句柄——接口 unit 因此不 import kdxvk）。
 *
 * 🔴 **刻意不含 TLAS 句柄 / 尺寸 / 实例数**：这三样从 `run` 的第二个入参（那枚真的建好了的
 * `RtAssembly`）现取。把它们放进输入结构 = 允许调用方**抄一份**，而抄来的那份可以与 TLAS
 * 本体静默不一致（探针那边 `RtgiProbeInput` 收地址是因为 heap 描述符吃的就是地址，本模块吃的是
 * 句柄，形态不同、结论也不同）。
 *
 * 相机三件（eye / target / fovRadians）与 `tMax` 的取法与 `runRtgiProbe` **逐字同源**——两条
 * 派发路径的射线必须一模一样，否则对拍比的不是派发路径。
 */
export struct RtGtInput {
	/** 相机眼点（**RT 原点空间**：装配层用 `toRelative(Camera::position, rtOrigin)` 算好；见探针类注释）。 */
	glm::dvec3 eye{0.0, 0.0, 0.0};
	/** 相机注视点（**RT 原点空间**；forward = normalize(target − eye)）。 */
	glm::dvec3 target{0.0, 0.0, 0.0};
	/** 竖向视场角（弧度，= `Camera::fov`）。 */
	float fovRadians = 0.0f;
	/** 射线远界（= `Camera::farPlane`，米）。与探针的 `RtgiProbeInput::tMax` 同一个值。 */
	float tMax = 0.0f;
	/**
	 * 网格宽高（默认 = 探针那对固定常数 `kProbeWidth` × `kProbeHeight`）。
	 * 🔴 默认值**必须**是探针那对常数：闭式判据要两侧吃同一个网格，改这里 = 换一批射线 =
	 * 两份 hits.bin 逐字节比不了（对拍当场失效，而且失效方式是"两边都算完了、数字不一样"）。
	 */
	uint32_t width = kProbeWidth;
	uint32_t height = kProbeHeight;
	/**
	 * **RT 原点**（= `RtAssembly::rtOrigin()`）：eye/target 与 TLAS 住这个空间，唯一用途是
	 * 落盘边界把射线原点加回**绝对空间**（`rt_gt_rays.bin` 的坐标契约与探针/烘焙一致）。
	 * 🔴 不进 GPU 计算路径（那侧吃相对 eye/target）。
	 */
	glm::dvec3 rtOrigin{0.0, 0.0, 0.0};
};

/**
 * 启动期一次性 RT pipeline 追射线（GT 参考路径追踪刀 6-A）。门关 = 装配层根本不构造/不调用
 * （零分配零 pipeline 零命令）。
 *
 * 用法（装配层）：门开、`buildTlas` 之后，构造本类（只存引用）→ `run(input, rtAssembly)`
 * （自带一次 submit + waitIdle + 落盘 + 汇总日志）。析构只做销毁。
 */
export class RtGt {
   public:
	/**
	 * 只存引用与门位，**不碰设备**（门关态零 Vulkan 调用的落点）。
	 * @param device 设备层（raii device、图形队列与命令池经它取；门位 `rtPipelineEnabled()`）
	 * @param resources 资源层（VMA 分配器经它取；本模块**不领** heap 槽——决策 1 走经典描述符）
	 */
	RtGt(Knodax::DeviceContext& device, Knodax::Resources& resources);
	/** 销毁 pipeline / 描述符 / buffer（顺序由 `Impl` 成员声明序承载，见类注释的生命周期红线）。 */
	~RtGt();

	/** 禁拷贝：持有独占 GPU buffer 与一整套 raii 管线对象，两份副本 = 双重释放。 */
	RtGt(const RtGt&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtGt& operator=(const RtGt&) = delete;

	/**
	 * 跑一次：CPU 生成射线（**与探针同一份纯函数**）→ 上传 → 建 SBT/描述符/pipeline →
	 * `vkCmdTraceRaysKHR` → 读回 → 统计 + 闭式核对 → 落两份 bin → 打汇总行。
	 * @param input 相机 + 网格（见 `RtGtInput`）
	 * @param tlas 已 `buildTlas` 的装配表（读 TLAS 句柄与实例数；句柄为空直接拒）
	 * @return 成功 = 已落盘并打完汇总；Error = 门关 / TLAS 未建 / 分配或提交失败
	 */
	[[nodiscard]] std::expected<void, Error> run(const RtGtInput& input, const RtAssembly& tlas);

	/**
	 * 上一次 `run` 的命中数（判据/诊断读；未跑 = 0）。
	 * @return 命中像素数
	 */
	[[nodiscard]] uint32_t hitCount() const;

   private:
	/** 全部成员（buffer、raii 管线对象、统计）住实现分区（接口 unit 不含 Vulkan 类型）。 */
	struct Impl;
	/** 实现分区容器（不完整类型 + 出线构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

/**
 * GT 探针天空项（刀 6-B）的一次运行输入。全纯类型，零 Vulkan 句柄。
 *
 * 这一刀只算**天空项**：每枚探针输出一份 SH9 radiance 投影 `c_l(p) = ∫_{可见天空} L·Y_l dω`，
 * 含几何遮挡、不含任何面间弹射。它与烘焙的 cell **同布局**（复用 `RtgiProbeGridCell`），
 * 于是"烘焙漏掉的天空能量"第一次有了一份独立算法的读数（债-172）。
 */
export struct RtGtSkyInput {
	/**
	 * 探针网格（= `RuntimeConfig::rtgiGrid*` 装配出来的同一份参数）。
	 * 🔴 探针坐标由 `rtgi_bake::gridProbePositions` 现算——与烘焙**同一份纯函数**；GT 不另存
	 * 一份坐标，也不接受外部传入的坐标数组（第二来源）。
	 */
	RtgiGridParams params;
	/**
	 * 环境 HDR 路径（等距柱状 Radiance .hdr，CWD 相对）。
	 * 🔴 GT **自己解码**、不读引擎的 cubemap：cubemap 是 `packHalf2x16` 前钳到 60000 的产物，
	 * 而天空参考求积必须吃未钳的原图（`tools/rtgi_sky_ref.py` 文件头第 ③ 条：钳制会造出
	 * 5.157% 的假残差）。同一份文件 + 同一个 decodeHdr = 同一份 radiance，不是第二来源。
	 */
	std::string hdrPath;
	/** 每探针样本数 R（= 采样表长度）。GT 一期取烘焙高档同值（`raysPerProbe × kGridRayMultiplier`）。 */
	uint32_t samplesPerProbe = 0;
	/** 射线远界（= `Camera::farPlane`，米；与探针/烘焙同源）。 */
	float tMax = 0.0f;
	/**
	 * **RT 原点**（= `RtAssembly::rtOrigin()`）：`params`/射线住这个空间，唯一用途是落盘边界
	 * 把探针坐标加回**绝对空间**（`rt_gt_sky_probes.bin` 与 `rtgi_grid_probes.bin` 同布局、
	 * 同契约，闭式侧按绝对几何对账）。🔴 不进 GPU 计算路径。
	 */
	glm::dvec3 rtOrigin{0.0, 0.0, 0.0};
};

/**
 * GT 探针天空项：启动期一次性（门 = `rtgi.reference`，装配层门关根本不构造本类）。
 *
 * ## 它交什么
 * 三份 bin（`writeIfChanged`，内容不变不重写）：
 *  · `rt_gt_sky_probes.bin` = 探针数 × 3×float32（与 `rtgi_grid_probes.bin` 同布局）；
 *  · `rt_gt_sky_cells.bin` = 探针数 × `RtgiProbeGridCell`（108B，**含几何遮挡**的天空 SH9）；
 *  · `rt_gt_sky_cells_unocc.bin` = 同上但**射线全部 miss**（自证臂；GT 自己的无遮挡积分解）。
 *
 * ## 两条内置自证（每次运行都跑，不是一次性脚本）
 * ① GPU 全 miss 臂 vs CPU 对**同一张采样表**的累加（`env_sh::skySamplesToSH9`）——只允许
 *    浮点舍入级差异；它响了 = 上传/索引/SH 基/写格接错。
 * ② 遮挡后 c0 / 无遮挡 c0 的逐探针比值必须落在 [0,1]：上界越界 = 权重或"命中当天空"；
 *    全等于 1 = TLAS 没接上或射线全被当 miss。
 *
 * ## 与实时侧的关系
 * **零消费者**：输出只落盘 + 打一行汇总，不进渲染图、不写着色器可见的资源（与烘焙同一条
 * "缓存先有、接线后做"的纪律）。因此门开/门关的出图必须逐位相同。
 */
export class RtGtSky {
   public:
	/**
	 * 只存引用与门位，**不碰设备**（门关态零 Vulkan 调用的落点，同 RtGt）。
	 * @param device 设备层（raii device、图形队列与命令池经它取；门位 `rtPipelineEnabled()`）
	 * @param resources 资源层（VMA 分配器经它取；本类不领 heap 槽——经典描述符集）
	 */
	RtGtSky(Knodax::DeviceContext& device, Knodax::Resources& resources);
	/** 销毁 pipeline / 描述符 / buffer（顺序由 `Impl` 成员声明序承载，同 RtGt 的生命周期红线）。 */
	~RtGtSky();

	/** 禁拷贝：持有独占 GPU buffer 与一整套 raii 管线对象，两份副本 = 双重释放。 */
	RtGtSky(const RtGtSky&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtGtSky& operator=(const RtGtSky&) = delete;

	/**
	 * 跑一次：解码 env → 确定性分层逆 CDF 采样 → 探针坐标 → 两次 dispatch（真实遮挡 + 全 miss
	 * 自证）→ 读回 → 自洽统计 → 落三份 bin → 打汇总行。
	 * @param input 网格 / HDR / 样本数 / 远界（见 `RtGtSkyInput`）
	 * @param tlas 已 `buildTlas` 的装配表（读 TLAS 句柄；空句柄直接拒）
	 * @return 成功 = 已落盘并打完汇总；Error = 门关 / TLAS 未建 / env 解码失败 / 分配或提交失败
	 */
	[[nodiscard]] std::expected<void, Error> run(const RtGtSkyInput& input, const RtAssembly& tlas);

	/**
	 * 上一次 `run` 的探针数（判据/诊断读；未跑 = 0）。
	 * @return 探针数
	 */
	[[nodiscard]] uint32_t probeCount() const;

	/**
	 * 上一次 `run` 的**含遮挡天空 cell**（逐探针，与落盘 `rt_gt_sky_cells.bin` 同值）。
	 * 命中面项把两块相加后落 `rt_gt_cells.bin`（积分线性）；未跑 = 空 span。
	 * @return 逐探针 cell 的只读视图（生命周期 = 本对象）
	 */
	[[nodiscard]] std::span<const RtgiProbeGridCell> cells() const;

	/**
	 * 上一次 `run` 用的**天空采样表**（GPU 记录，与上传给 shader 的那份同序同值）。
	 * 逐像素 direct pass 直接吃它——重算一遍会让两条通路用的采样表有分家的可能，而它正是
	 * "两组方向不混"这条判据的载体。未跑 = 空 span。
	 * @return 采样表的只读视图（生命周期 = 本对象）
	 */
	[[nodiscard]] std::span<const RtGtSkySample> sampleTable() const;

	/**
	 * 上一次 `run` 用的**探针坐标 GPU 记录**（RT 原点空间，与上传给 shader 的那份同序同值）。
	 * 同探针 direct pass 直接吃它——"与 GT SH9 pass 同一批 `gridProbePositions`" 的兑现方式 =
	 * 消费天空项**真正用过的那份记录**，而不是拿参数再算一遍（第二来源）。未跑 = 空 span。
	 * @return 探针坐标的只读视图（生命周期 = 本对象）
	 */
	[[nodiscard]] std::span<const RtGtSkyProbe> probeRecords() const;

   private:
	/** 全部成员（buffer、raii 管线对象、统计）住实现分区（接口 unit 不含 Vulkan 类型）。 */
	struct Impl;
	/** 实现分区容器（不完整类型 + 出线构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

/**
 * GT 命中面项（刀 6-C）的一次运行输入。全纯类型，零 Vulkan 句柄。
 *
 * 这一项算的是**单次弹射**：探针 → 命中面（常数辐亮度 = baseColor），与烘焙「常数发射面」
 * 模型同义、与天空项**分开采样**（天空 pdf ∝ 天空亮度，纯黑方向密度为 0，混用会把那些方向
 * 上的面系统性漏掉）。总传输 = 本项 + `RtGtSky` 的天空项（积分线性）。
 */
export struct RtGtBounceInput {
	/** 探针网格（与天空项/烘焙同一份参数；坐标由 `rtgi_bake::gridProbePositions` 现算）。 */
	RtgiGridParams params;
	/**
	 * 实例颜色表（**线性域** baseColor，下标 = TLAS 实例数组下标 = objectSlot）。
	 * 装配层从 `view<MeshRef, MaterialRef>` → `AssetTable::getMaterial` 取，与烘焙/闭式侧同一来源。
	 */
	std::vector<glm::vec3> instanceColors;
	/** 每探针均匀方向数 R（GT 一期取烘焙高档同值 `raysPerProbe × kGridRayMultiplier`）。 */
	uint32_t samplesPerProbe = 0;
	/** 射线远界（= `Camera::farPlane`，米）。 */
	float tMax = 0.0f;
};

/**
 * GT 命中面项：启动期一次性（门 = `rtgi.reference`，装配层门关根本不构造本类）。
 *
 * ## 它交什么
 * · `rt_gt_bounce_cells.bin` = 探针数 × `RtgiProbeGridCell`（108B，**命中面**单次弹射）；
 * · `rt_gt_bounce_hits.bin` = 探针数 × R × uint32（0 = miss，k+1 = 实例 k；CPU 重放输入）；
 * · `rt_gt_cells.bin` = 上面 + 调用方传入的天空 cell（**GT 一期总传输**）。
 *
 * ## 与烘焙的关系
 * 方向表（golden 序列）、颜色表、`4π/R` 归一化与烘焙高档逐字同义 ⟹ 本项的 cell 应与
 * `rtgi_grid_cells_r{R}.bin` 一致到浮点求和级。那条对照在 `run` 里直接读烘焙产物做**诊断**
 * （不参与本项计算）；烘焙那份已由 `imgqa rtgi-grid` 的精确闭式验过 l=0/l=1。
 */
export class RtGtBounce {
   public:
	/**
	 * 只存引用与门位，**不碰设备**（门关态零 Vulkan 调用的落点，同 RtGt / RtGtSky）。
	 * @param device 设备层（raii device、图形队列与命令池、门位）
	 * @param resources 资源层（VMA 分配器）
	 */
	RtGtBounce(Knodax::DeviceContext& device, Knodax::Resources& resources);
	/** 销毁 pipeline / 描述符 / buffer（顺序由 `Impl` 成员声明序承载）。 */
	~RtGtBounce();

	/** 禁拷贝：持有独占 GPU buffer 与一整套 raii 管线对象。 */
	RtGtBounce(const RtGtBounce&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtGtBounce& operator=(const RtGtBounce&) = delete;

	/**
	 * 跑一次：生成 golden 方向表 + 探针坐标 + 颜色表 → 上传 → `vkCmdTraceRaysKHR` → 读回 →
	 * CPU 重放 → 与烘焙高档对照 →（给了天空 cell 时）相加落 `rt_gt_cells.bin` → 打汇总行。
	 * @param input 网格 / 颜色表 / R / 远界
	 * @param tlas 已 `buildTlas` 的装配表
	 * @param skyCells 天空项的含遮挡 cell（与探针同序）；空 = 只落本项，不落总传输
	 * @return 成功 = 已落盘并打完汇总；Error = 门关 / TLAS 未建 / 网格或颜色表非法 / 分配或提交失败
	 */
	[[nodiscard]] std::expected<void, Error> run(const RtGtBounceInput& input,
		const RtAssembly& tlas, std::span<const RtgiProbeGridCell> skyCells);

	/**
	 * 上一次 `run` 的探针数（判据/诊断读；未跑 = 0）。
	 * @return 探针数
	 */
	[[nodiscard]] uint32_t probeCount() const;

   private:
	/** 全部成员（buffer、raii 管线对象、统计）住实现分区。 */
	struct Impl;
	/** 实现分区容器（不完整类型 + 出线构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

/**
 * GT **逐像素直接辐照度**（RPC `/gt-direct` 触发；门 = `rtgi.reference`，装配层门关根本不构造）。
 *
 * ## 它算什么
 * 对每个像素 `(P_rt, N)` 直接积（不经 SH9）：
 * ```
 * E = Σ_i sky: miss ? contrib_i·max(0,N·d_i) : 0
 *   + Σ_j golden: hit ? (4π/R)·ρ(slot_j)·max(0,N·d_j) : 0
 * ```
 * `P_rt` = 像素绝对位置 − `RtAssembly::rtOrigin()`（RT 原点空间）；`N` = 世界单位法线。
 * 天空表与 golden 表**复用** `RtGtSky` / `RtGtBounce` 的同一份数据（不重算，避免分家）。
 *
 * ## 生命周期
 * 由 `runRtGt` 在启动期构造并 `prepare` 一次（上传表 + 建 pipeline/SBT），覆盖整个渲染循环。
 * 像素/输出 buffer 按**首次 run 的像素数**惰性分配；像素数变化时重建并重写描述符（可重跑）。
 * 退出时由 `main` 作用域析构；`GtDirectService` 只持非拥有指针，见其注释。
 */
export class RtGtPixel {
   public:
	/**
	 * 只存引用与门位，不碰设备（门关态零 Vulkan 调用的落点，同 RtGt / RtGtSky / RtGtBounce）。
	 * @param device 设备层
	 * @param resources 资源层
	 */
	RtGtPixel(Knodax::DeviceContext& device, Knodax::Resources& resources);
	/** 销毁 pipeline / 描述符 / buffer（顺序由 `Impl` 成员声明序承载）。 */
	~RtGtPixel();

	/** 禁拷贝：持有独占 GPU buffer 与一整套 raii 管线对象。 */
	RtGtPixel(const RtGtPixel&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtGtPixel& operator=(const RtGtPixel&) = delete;

	/**
	 * 装配一次：上传天空表/方向表/颜色表 → 建 RT pipeline / 描述符 / SBT。只能调一次。
	 * @param skySamples 天空采样表（= `RtGtSky::sampleTable()`，同一份数据）
	 * @param dirs 均匀 golden 方向表（与命中面项同序）
	 * @param colors 实例颜色表（下标 = TLAS 实例数组下标）
	 * @param tlas 已 `buildTlas` 的装配表（句柄存下，供后续每次 run 写描述符）
	 * @return 成功 = 可接受 `run`；Error = 门关 / 表为空 / 管线或分配失败
	 */
	[[nodiscard]] std::expected<void, Error> prepare(std::span<const RtGtSkySample> skySamples,
		std::span<const RtGtDirection> dirs, std::span<const RtgiProbeGridColor> colors,
		const RtAssembly& tlas);

	/**
	 * 跑一次：上传像素位置/法线 → `vkCmdTraceRaysKHR`（width=pixelCount,height=1,depth=1）→
	 * 读回 → 落 `gt_pixel_direct/rt_gt_pixel_direct.bin` → 返回统计。
	 * @param input 像素输入（RT 原点空间位置 + 世界法线；见 `GtPixelInput`）
	 * @return 统计（像素数 / 有限性 / 亮度区间 / 耗时 / 文件路径）；Error = 未 prepare / 输入非法 / 提交失败
	 */
	[[nodiscard]] std::expected<GtPixelStats, Error> run(const GtPixelInput& input);

	/**
	 * 🔴 debug-only（门 `rtgi.direct_gt`）：把**上一次 `run` 的 out buffer**（16B/像素）拷进
	 * direct-GT 屏幕纹理（`Resources` 持有，light.frag binding 47 的采样源）。`/gt-direct`
	 * 成功后由 RPC 在**帧边界**调用（渲染线程，自录 CB + submit+wait）。
	 *
	 * 纹理**未创建**（非 deferred 装配 = binding 47 根本没有消费者）⟹ 返回 `false` 而不是
	 * Error——「没接线」与「拷坏了」是两种失效，后者必须出声（Error），前者回包如实回显。
	 * @return true = 已拷进纹理；false = 纹理不存在（无消费者）；Error = 未 run / 尺寸不符 / 拷贝失败
	 */
	[[nodiscard]] std::expected<bool, Error> installDirectGt();

   private:
	/** 全部成员（buffer、raii 管线对象、统计）住实现分区。 */
	struct Impl;
	/** 实现分区容器（不完整类型 + 出线构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

/**
 * GT **同探针直接辐照度**（启动期一次性；门 = `rtgi.reference`，装配层门关根本不构造）的一次输入。
 * 全纯类型，零 Vulkan 句柄。
 *
 * 四张表全部**复用**上游 pass 已经用过的数据（不重算 ⟹ 不会分家）：探针坐标 = `RtGtSky` 真正
 * 上传过的那份记录（RT 原点空间）；天空表 = `RtGtSky::sampleTable()`；golden 方向表与颜色表 =
 * 逐像素 direct `prepare` 吃的同一份打包结果。10 条法向**不在输入里**——实现分区直接 import
 * `rtgi_l1_normals` 填 `g_normals`（数值与顺序的唯一出处；从输入传 = 允许调用方抄一份）。
 */
export struct RtGtProbeInput {
	std::span<const RtGtSkyProbe> probes;    ///< 探针坐标（RT 原点空间；= RtGtSky::probeRecords() 或表面探针内存表）
	std::span<const RtGtSkySample> skySamples;  ///< 天空采样表（= RtGtSky::sampleTable()）
	std::span<const RtGtDirection> dirs;     ///< 均匀 golden 方向表（与命中面项同序）
	std::span<const RtgiProbeGridColor> colors;  ///< 实例颜色表（下标 = TLAS 实例数组下标）
	float tMax = 0.0f;                       ///< 射线远界（= `Camera::farPlane`，米）
	/**
	 * 探针集来源（输入来源开关，= `GtProbeSource`）：只决定**落盘文件名**（`probes` 才是坐标的
	 * 出处）。默认 `Volume` = 既有判据的输入逐字节不变；表面集由装配层在
	 * `rtgi.reference && rtgi.surface_probes` 都开时传 `Surface`（落 `rt_gt_probe_direct_surface.bin`，
	 * 不覆盖体探针那份）。
	 */
	GtProbeSource source = GtProbeSource::Volume;
};

/**
 * GT **同探针直接辐照度**（启动期一次性，与三条探针 GT 同一段 `runRtGt`；门关 = 不构造）。
 *
 * ## 它算什么
 * 对每枚探针 × 10 条共享固定法向（`rtgi_l1_normals`），沿同两条采样表直接积（不经 SH9）：
 * ```
 * E_sky    = Σ_i sky: miss ? contrib_i·max(0,N·d_i) : 0
 * E_bounce = Σ_j golden: hit ? (4π/R)·ρ(slot_j)·max(0,N·d_j) : 0
 * ```
 * 落盘 `gtProbeOutputFile(source)`（magic `KDXGTP1`，payload = probeCount×10×6 float，
 * (probe, normal) 主序；**normals 不落盘**——工具从共享模块拿同一份，顺序由对序决定）。
 * 两份落盘 = 同一把尺子的两次测量：`Volume`（体探针，既有判据输入）与 `Surface`（表面探针集，
 * 「表面位置上的纯 SH9 截断」的输入；装配层 `runRtGtProbeSurface` 在双门开时另起一次 run）。
 *
 * ## 它证明什么（与逐像素 direct 的分工）
 * 逐像素 representation 在**像素位置**比 SH9 vs direct，bistro 的读数混着探针**垂直放置**
 * （网格 y≤1.16、立面 clamp）。本 pass 把位置挪回探针自己 ⟹ 工具侧同探针比较剩下的就是
 * **纯 SH9 截断**（同位置、同采样表、同 TLAS；判据消费者 = `tools/imgqa/gi_gt_probe_direct.cpp`）。
 *
 * ## 生命周期
 * 启动期一次性（`initialized` 第二次 run 直接拒，同 RtGtSky/RtGtBounce）；无 RPC、无渲染循环
 * 消费者 ⟹ 装配层可以把它放在 `runRtGt` 的**局部** optional（GPU 工作在 `run` 内 submit+wait
 * 完成、文件已落盘，析构只销毁设备对象）。2048 探针 × 10 法向 × 2048 方向 ≈ 42M 条射线，
 * 单 dispatch 实测远低于 amdgpu 2 s 看门狗（逐像素版 64k px ≈ 134M 条 ≈ 0.15 s 的 1/3），
 * 不分块；坏形态守卫 = 汇总行的非有限/负值/全零计数。
 */
export class RtGtProbe {
   public:
	/**
	 * 只存引用与门位，不碰设备（门关态零 Vulkan 调用的落点，同 RtGt / RtGtSky / RtGtBounce）。
	 * @param device 设备层
	 * @param resources 资源层
	 */
	RtGtProbe(Knodax::DeviceContext& device, Knodax::Resources& resources);
	/** 销毁 pipeline / 描述符 / buffer（顺序由 `Impl` 成员声明序承载）。 */
	~RtGtProbe();

	/** 禁拷贝：持有独占 GPU buffer 与一整套 raii 管线对象。 */
	RtGtProbe(const RtGtProbe&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtGtProbe& operator=(const RtGtProbe&) = delete;

	/**
	 * 跑一次：装配（表上传 + pipeline + SBT）→ `vkCmdTraceRaysKHR`（pairCount = probes×10）→
	 * 读回 → 统计 + 落 `rt_gt_probe_direct.bin` → 打汇总行。
	 * @param input 四张表 + 远界（见 `RtGtProbeInput`）
	 * @param tlas 已 `buildTlas` 的装配表（句柄为空直接拒）
	 * @return 统计（对数 / 有限性 / 亮度区间 / 耗时 / 文件路径）；Error = 门关 / 二次 run / 输入非法 / 提交失败
	 */
	[[nodiscard]] std::expected<GtProbeStats, Error> run(const RtGtProbeInput& input,
		const RtAssembly& tlas);

	/**
	 * 上一次 `run` 的对数（判据/诊断读；未跑 = 0）。
	 * @return probeCount×normalCount
	 */
	[[nodiscard]] uint32_t pairCount() const;

   private:
	/** 全部成员（buffer、raii 管线对象）住实现分区（接口 unit 不含 Vulkan 类型）。 */
	struct Impl;
	/** 实现分区容器（不完整类型 + 出线构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

/**
 * `/gt-direct` 的 registry 服务（只读、**非拥有**指针）。
 *
 * ## 生命周期（🔴 别留悬空）
 * 由 `runRtGt` 在 `rtGtPixel` emplace 之后写入 registry ctx（`available = true`）。指针指向
 * `main` 作用域的 `std::optional<RtGtPixel>`；RPC 只在渲染循环内（帧边界 tick）解引用它。
 * 声明序：`registry` 先于 `rtGtPixel` 声明 ⟹ 退出时 registry 后销毁，服务里的指针在
 * **渲染循环结束后**才变成悬空；那时场景 RPC provider 已注销并析构，不再有 tick，
 * 且本服务析构是平凡的（不 dereference）⟹ 不构成 UAF。门关态服务根本不被 emplace。
 */
export struct GtDirectService {
	RtGtPixel* pixel = nullptr;      ///< 非拥有指针（生命周期 = main 的 optional）
	glm::dvec3 rtOrigin{0.0};        ///< GT 的 RT 原点（绝对层；像素位置换算用）
	bool available = false;          ///< false = 门关 / 未装配（RPC 据此回 400）
};

}  // namespace Knodax
