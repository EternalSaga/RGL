export module rt_assembly;

import rlstd;
import vk_device;
import vk_resources;
import vkerror;

/**
 * rt_assembly —— 启动期为每个网格资产建一枚 BLAS 的装配表（RTGI 批 1 刀 5b，rlgfx）
 *
 * ## 本模块存在的唯一理由：把"扩展启了"与"特性链了"焊成一次真实调用
 *
 * `docs/rtgi批1_加速结构装配.md` §6b 登记过一条**冒烟和单元测试都抓不到**的分叉（M3）：设备创建期
 * 三条 RT 扩展照 push、而 `accelerationStructure` 的特性结构没链进 pNext 时，`vkCreateDevice` 零
 * 报错（VVL 没有"pNext 缺 feature 结构"这条检查，实测 RADV 直接把特性当 FALSE），导出面上也没有
 * "本 device 启用了哪些特性结构"的可查路径。案发点是第一次真正调 AS 构建入口
 * （`VUID-vkCmdBuildAccelerationStructuresKHR-accelerationStructure-08923`，出处
 * `Vulkan-Docs/chapters/accelstructures.adoc`），离改坏的那一行已经隔了一个模块。
 *
 * ⟹ 本模块就是那次"真实调用"：**门开态必须真的建出加速结构来，建不出来就红**。这是 AGENTS 哲学
 * 第 1 条的正面对偶——单一来源不承重，"访问路径必须消费那个来源"才承重。
 *
 * ## 目前没有任何 shader 消费这些 BLAS（刻意，不是漏）
 *
 * 第一个消费者是批 2 的 ray query pass，届时才需要 TLAS 与实例数组。本批"数据在 GPU 里躺着"就是
 * 全部交付（与 ★1-a0 的 `meshlet_geometry` 同一交付形态）。所以：本模块**不**建 TLAS、**不**写
 * descriptor heap 槽、**不**加 shader/dispatch——加了就是没有消费者的预留。
 *
 * ## 为什么是一次 submit，而不是一千五百九十一次
 *
 * 默认场景有 1591 个网格资产。`buildBlas` 只**录制**（查询尺寸 + 分配 + `cmdBuild` + barrier），
 * 提交与等待集中在 `submitBuilds()`：一块命令缓冲、一次 submit、一次 waitIdle。逐条提交的代价不是
 * "慢一点"而是 1591 次队列往返 + 1591 个 fence，且会把启动期一次性工作变成帧循环前的主要耗时项。
 *
 * 🔴 也因此 `submitBuilds()` 是**必需**的：只调 `buildBlas` 而从不提交 = 录好的命令永远不会变成
 * 加速结构，而 count() 看着是对的。这条"恒真的成功"由析构函数兜底出声（见实现分区）。
 *
 * ## scratch 只有一块，且按需增长
 *
 * 本机实测 2 三角形的 BLAS 就要 `scratch = 65848B`（§2 的 Q1 读数），而 scratch 是**每次构建**要的、
 * 不是每 AS 常驻 ⟹ 逐次分配 = 上百 MB 的无谓显存。本模块持有一块唯一的 scratch，按几何需求成倍
 * 增长；两次构建之间插 barrier 保护它的写-写复用（`accelstructures.adoc` 的
 * [[acceleration-structure-scratch]]：scratch 访问须用 `ACCELERATION_STRUCTURE_BUILD` 阶段 +
 * `READ|WRITE` 访问同步）。
 *
 * ## 门关态零 Vulkan 调用
 *
 * 构造只存引用与门位；命令缓冲、scratch、backing buffer 全部**惰性**到第一次 `buildBlas` 才创建。
 * ⟹ 门关（默认）时本模块对设备形态的贡献严格为 0，出厂态截图锚逐位不变。
 *
 * ## 生命周期红线（AGENTS §生命周期红线）
 *
 * 本类持有 AS 句柄与其 backing `VmaBuffer`（析构即 `vkDestroyAccelerationStructureKHR` +
 * `vmaDestroyBuffer`）。装配层必须把它声明在 `DeviceContext` **之后**、且与 `meshletGeometry` 同
 * 作用域——放进更内层的局部块 = 块尾析构 = 之后 GPU 侧引用已释放的 VA。析构顺序（AS 先于其 backing
 * buffer、两者先于 allocator 与 device）由实现分区 `Impl` 的成员声明顺序承载，不是靠调用顺序。
 */

namespace RGL {

/**
 * 一枚 BLAS 的几何输入。刻意不含任何 Vulkan 类型：接口 unit 不因此拖进 vk 头。
 *
 * 顶点格式不在本结构里——它是**引擎顶点布局的事实**而非每次调用的参数：`ModelVertex`（48B）与
 * `RGL::Vertex`（24B）的 position 都在偏移 0、都是 `float3`，所以实现分区对两种几何一律用
 * `R32G32B32_SFLOAT`。把它做成字段等于给调用方一个"能填错"的口子。
 */
export struct BlasInput {
	/** 顶点数据设备地址（= 所在拼接块的 BDA + 本 primitive 的块内字节偏移，见 main 的调用点）。 */
	uint64_t vertexAddress;
	/** 顶点个数（去索引 = 3×三角形数；带索引 = 不同顶点数）。 */
	uint32_t vertexCount;
	/** 单个顶点的字节步长（= 顶点类型 sizeof；Vulkan 从每个 stride 里只取前 12B 当 position）。 */
	uint32_t vertexStride;
	/** 索引数据设备地址；0 = 去索引展开（模型路），非 0 = 带索引（内建几何）。 */
	uint64_t indexAddress;
	/** 索引元素个数（带索引时 = 3×三角形数；去索引时忽略）。 */
	uint32_t indexCount;
	/**
	 * 日志与失败消息里的资产身份，必须静态存活（本字段是 string_view）。
	 *
	 * ⚠ 它**不进** VMA 逐分配台账：那条台账存的是 `const char*` 裸指针（债-31 要求静态字面量），
	 * 而逐资产的 label 在调用方是拼出来的（不保证 NUL 结尾、也不保证活到析构）。背身 buffer 与
	 * scratch 因此在台账里各用一枚固定字面量（`rt_assembly/blas_backing` / `rt_assembly/scratch`），
	 * 与 `model_importer/vertex_index` 那种"一块 buffer 一个名字"的先例同形。
	 */
	std::string_view label;
};

/**
 * 启动期加速结构装配表。门开才有条目；门关 = 空容器、零 Vulkan 调用。
 *
 * 用法（装配层，顺序固定）：构造 → 逐资产 `buildBlas`（只录制）→ `submitBuilds()`（提交 + 等待 +
 * 汇总日志）。析构只做销毁。
 */
export class RtAssembly {
   public:
	/**
	 * 只存引用与门位，**不碰设备**（门关态零 Vulkan 调用的落点）。
	 * @param device 设备层（门位 `rtgiEnabled()`、raii device、图形队列与命令池都经它取）
	 * @param resources 资源层（VMA 分配器经它取；backing/scratch 都走引擎那条分配路）
	 */
	RtAssembly(RGL::DeviceContext& device, RGL::Resources& resources);
	/** 销毁全部 AS 句柄与 buffer；若录了构建却从未提交则打 ERROR（见类注释那条"恒真的成功"）。 */
	~RtAssembly();

	/** 禁拷贝：持有 AS 句柄与独占 GPU buffer，两份副本 = 双重释放。 */
	RtAssembly(const RtAssembly&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtAssembly& operator=(const RtAssembly&) = delete;

	/**
	 * 给一个网格资产建一枚 BLAS（**只录制**，不提交；提交在 `submitBuilds()`）。
	 *
	 * 失败返回 Error（不抛——启动期调用方要能给出可归因消息）。尺寸查询/句柄创建这类 raii 入口的
	 * 异常在本函数边界统一转成 Error，调用方因此只需要处理一条通道。
	 * @param input 几何输入（地址都是设备地址，调用方保证其有效性；本函数只校验可校验的部分）
	 * @return 成功 = 已录进本表；Error = 门关时调用 / 输入不合法 / 分配或句柄创建失败
	 */
	[[nodiscard]] std::expected<void, Error> buildBlas(const BlasInput& input);

	/**
	 * 结束录制：补最后一条可见性 barrier → `end()` → 一次 submit + 一次 wait → 打汇总 INFO 行。
	 *
	 * 最后一条 barrier 的 dst 阶段是 `COMPUTE_SHADER` 而**不是** `RAY_TRACING_SHADER_BIT_KHR`
	 * （`VUID-VkMemoryBarrier2-dstStageMask-07946` 要 `rayTracingPipeline` 特性，本路线只开 ray
	 * **query**，而 ray query 在执行它的那个 shader 里跑）。
	 * @return 成功 = 全部 BLAS 已在设备上构建完成；Error = 命令收尾/提交/等待失败（可归因消息）
	 */
	[[nodiscard]] std::expected<void, Error> submitBuilds();

	/**
	 * 已建出的 BLAS 数（= 门开时的网格资产数；门关 = 0）。
	 *
	 * ⚠ 本数是**录制**条数：`submitBuilds()` 之前，GPU 上还没有这些加速结构。
	 * @return 条目数
	 */
	[[nodiscard]] uint32_t count() const;

   private:
	/**
	 * 全部成员（AS 句柄、backing/scratch buffer、命令缓冲、字节账）住实现分区。
	 *
	 * 🔴 这是**接口瘦身的缝**，不是风格偏好：接口 unit 因此不 import `rlvk` / `VmaRaii`，importer
	 * （只有 main 装配层）的 BMI 里不出现任何 Vulkan 类型与 VmaBuffer。
	 */
	struct Impl;
	/** 实现分区的成员容器（不完整类型 + 出线的构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

}  // namespace RGL
