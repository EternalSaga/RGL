module;
// GMF 只放第三方头（STL 走 import rlstd）。
// 🔴 **本接口此前零 Vulkan 类型，GT 刀 6-A 起有一枚**（`tlasHandle()` 的返回类型）——理由与
// 代价核算写在该声明处，别照着本行"零 vk 类型"的旧说法再往下推；`Impl` 的 pImpl 缝照旧成立
// （buffer / 命令缓冲 / scratch 仍然只在实现分区，接口里只剩这一枚句柄）。
// glm 先例 = render_list.cppm（成员就是 std::vector<glm::mat4>）；fmt 先例 = utils.cppm。
#include <glm/glm.hpp>  // glm::mat4 / glm::dmat4（TLAS 实例的世界变换）
#include <fmt/format.h>  // 纯函数失败消息拼装（placeTlasInstances 的可归因错误串）
export module rt_assembly;

import rlstd;
import rlvk;  // GT 刀 6-A：`tlasHandle()` 的返回类型（见其声明处——本接口此前零 vk 类型）
import vk_device;
import vk_resources;
import vkerror;
import coordinate_rebase;  // 实例世界矩阵的「绝对 → RT 原点空间」换算（全仓唯一那条减法）

/**
 * rt_assembly —— 启动期为每个网格资产建一枚 BLAS、并把它们接成一枚 TLAS 的装配表
 * （RTGI 批 1 刀 5b + 批 2 刀 3，rlgfx）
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
 * ## 目前没有任何 shader 消费这些加速结构（刻意，不是漏）
 *
 * 批 1 交付的是"数据在 GPU 里躺着"的孤立 BLAS；批 2 刀 3 把它们接成一枚**可追的 TLAS**（`traceRayEXT`
 * 的入参是 TLAS 句柄，BLAS 只能作为实例数组里的 `accelerationStructureReference` 被引用）。但**射线
 * 本身还没有**：第一个消费者是刀 4 的 ray query compute pass。所以本模块**不**建 descriptor heap 槽、
 * **不**写 shader、**不** dispatch、**不**做每帧 refit（拍板 ⑥）——加了就是没有消费者的预留。
 *
 * ## TLAS 为什么与 BLAS 同生共死在同一个类里（批 2 刀 3 的结构决定）
 *
 * TLAS 实例数组里存的是 BLAS 的**设备地址**。若把两者拆成两个类分开持有，"BLAS 还活着吗"就变成一条
 * 人肉析构次序契约（先毁 BLAS 后毁 TLAS = TLAS 里全是悬空地址，而它不报错、只在被追时读垃圾）。
 * 同一个类 ⟹ 成员声明顺序就是那条契约的机器表达（见实现分区 `Impl`）。
 *
 * ### 决定 A：实例数组下标 = `objectSlot`（稠密无洞）
 *
 * ray query 提交命中后 `CommittedInstanceIndex()` 返回的是**实例数组下标**，**不是**
 * `instanceCustomIndex`（`docs/rtgi批1_加速结构装配.md` §2 Q3 的分辨器读数）。而 `objectSlot` 由
 * `NextObjectSlot` 单调领取 ⟹ 天然稠密 `0..M-1`。把数组按 slot 排布，刀 4 的着色器就能拿
 * `instanceIndex` 直接当 `objectIndex` 查 `ObjectDraw` / 材质表，**不需要任何反查表**。
 * 排布这件事住在纯函数 `placeTlasInstances` 里（判据 = tests/test_rtgi_tlas，无设备、`just test` 跑）。
 *
 * ### `instanceCustomIndex` 恒 0，**故意不填 objectSlot**
 *
 * 两者同值 ⟹ "误读 customIndex" 这类错在刀 4 的判据上**永远看不出来**（Q3 那条分辨器正是靠两者不同
 * 才成立）。命中索引的唯一契约 = 数组下标。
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
	 * 资产表下标（= `MeshRef.asset`）。批 1 不需要它（BLAS 之间互不引用），批 2 刀 3 起**必需**：
	 * TLAS 实例按 `assetId` 反查这枚 BLAS 的设备地址（`blasDeviceAddresses()` 的数组下标就是它）。
	 * 🔴 由调用方逐资产给，而不是"按 `buildBlas` 的调用顺序隐含排布"——顺序排布在调用点改了之后
	 * 不会有任何编译错误，只会让 TLAS 把 A 网格挂到 B 实例上（读起来仍是"合法的几何"）。
	 */
	uint32_t assetId;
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
 * 一枚 TLAS 实例的**输入**描述（装配层喂给 `buildTlas`；批 2 刀 3）。
 *
 * 刻意不含任何 Vulkan 类型，也**不含 BLAS 地址**——地址由 `assetId` 经本类的地址表查出，
 * 调用方因此拿不到"把地址填错一位"这个口子（同 `BlasInput` 不携带顶点格式的理由）。
 *
 * 🔴 `world` 仍是**绝对空间**的 `Transform::absolute`：减 RT 原点那一步由 `buildTlas` 在内部
 * 做（原点也是它要的入参），调用方**不许**先自己减——否则第二个调用点会发明第二种"相对化"
 * 次序（先减后收窄 / 先收窄后减只差一次舍入，而 RI 判据看不到那个差）。
 */
export struct TlasInstanceDesc {
	/** = `MeshRef.objectSlot`：🔴 **实例数组下标**（决定 A；刀 4 拿它当 objectIndex 查表）。 */
	uint32_t objectSlot = 0;
	/** = `MeshRef.asset`：选哪枚 BLAS（= `blasDeviceAddresses()` 的数组下标）。 */
	uint32_t assetId = 0;
	/**
	 * 世界矩阵 = `Transform::absolute`（绝对层 double = 唯一被写的那份世界矩阵）。
	 * 取 double 而不是 float：减 RT 原点 + 收窄只发生在 `placeTlasInstances` 一处（且被单测钉住），
	 * 而"谁负责收窄"若散在调用点，第二个消费者出现时就会有两种答案。⚠ 它与光栅每帧那份的对账
	 * 红线 → 类注释决定 B。
	 */
	glm::dmat4 world{1.0};
};

/** 按 `objectSlot` 排布好的一枚实例（`placeTlasInstances` 的产物；🔴 数组下标就是 objectSlot）。 */
export struct TlasPlacedInstance {
	/**
	 * 已收窄成 float 的世界矩阵，**坐标空间 = `buildTlas` 传入的 RT 原点空间**
	 * （= `toRelative(absolute, rtOrigin)`，平移列减过 `rtOrigin`）。
	 * TLAS 实例变换只有 float 这一档，double 版不存在。
	 */
	glm::mat4 world{1.0f};
	/**
	 * 该资产的 BLAS 设备地址。0 = **本槽还没填**（内部哨兵：合法地址恒非 0，
	 * `VUID-…-pInfos-12281` 允许引用为 0，但那是"空实例"的写法，不是本函数的漏填形态）。
	 */
	uint64_t blasAddress = 0;
};

/**
 * 3×4 **行主序**变换（48B）= `vk::TransformMatrixKHR::matrix` 那个成员的**构造入参类型**
 * （hpp 里成员本体是 `ArrayWrapper2D<float,3,4>`，而它有一个非 explicit 的构造函数正是从本类型来的
 * ⟹ 本类型不是第二个布局真相源，而是那个成员的赋值接口）。
 */
export using TlasRowMajor3x4 = std::array<std::array<float, 4>, 3>;

/**
 * `VkAccelerationStructureInstanceKHR::instanceCustomIndex` 的取值：**恒 0**。
 *
 * 🔴 故意**不**填 `objectSlot`。两者同值 ⟹ "误读 customIndex" 这类错在刀 4 的判据上永远看不出来
 * （`docs/rtgi批1_加速结构装配.md` §2 Q3 那条分辨器正是靠两者不同才成立）。命中索引的唯一契约 =
 * 数组下标（决定 A）。判据 = tests/test_rtgi_tlas「四枚实例常量」那条（改值即红）。
 */
export constexpr uint32_t kTlasInstanceCustomIndex = 0u;

/**
 * 实例的可见性掩码：**全 1** = 任何射线过滤掩码都命中。
 *
 * 0 是"默认全剔"的物理形态——射线照发、一条不中，而画面照样是满的（刀 4 之前连这个都看不见）。
 * 射线侧的过滤层真要建，也从射线 `rayMask` 那侧建，不靠把实例掩码清零来"隐藏"几何。
 */
export constexpr uint32_t kTlasInstanceMask = 0xFFu;

/**
 * 实例的 SBT 记录偏移：**恒 0**。本路线没有 RT 管线（拍板 ⑤ 只开 ray query），
 * `VkStridedDeviceAddressRegionKHR` 那套根本不存在，本字段没有第二个合法值。
 */
export constexpr uint32_t kTlasInstanceSbtRecordOffset = 0u;

/**
 * 实例级 flags：**恒 0** = 不在实例级覆盖剔除与不透明度（夹具同口径：Q5 只由射线 flags 决定，
 * 归因才干净）。以后要 `eForceOpaque` / 不透明度微图时改这里，一处。
 */
export constexpr uint32_t kTlasInstanceFlags = 0u;

// 🔴 四枚取值必须落在各自**位域宽度**内（`VkAccelerationStructureInstanceKHR` 的
// `instanceCustomIndex:24 / mask:8 / instanceShaderBindingTableRecordOffset:24 / flags:8`）。
// 越界不报错、只被**静默截断**（mask 写成 0x1FF ⟹ 实际存进去 0xFF；customIndex 写成 1<<24 ⟹ 实际 0）。
// 这四条断言把"以后改常量手滑"从运行期静默错换成编译期错（AGENTS 哲学 4：让错的东西编不过）。
static_assert(kTlasInstanceCustomIndex < (1u << 24));
static_assert(kTlasInstanceMask < (1u << 8));
static_assert(kTlasInstanceSbtRecordOffset < (1u << 24));
static_assert(kTlasInstanceFlags < (1u << 8));

/**
 * 4×4 **列主序**（glm / 引擎对象矩阵表）→ TLAS 实例要的 3×4 **行主序**（纯函数）。
 *
 * 式子 `out[row][col] = world[col][row]`（glm 的下标是 `[列][行]`）。🔴 **不能 memcpy**：两侧都是
 * 48/64B 的 float 数组，memcpy 编得过、跑得通、VVL 一声不响，只有几何会"斜着摆"
 * （`docs/rtgi批1_加速结构装配.md` §2 Q4 实测：转置写错时命中点逐分量不符）。
 * 第 4 行（透视分量）被丢弃——TLAS 实例变换只吃仿射，规范里没有 4×4 的实例矩阵。
 *
 * @param world 4×4 列主序世界矩阵
 * @return 3×4 行主序（调用点直接赋给 `vk::AccelerationStructureInstanceKHR::transform.matrix`）
 */
export inline TlasRowMajor3x4 instanceTransformRowMajor(const glm::mat4& world) {
	TlasRowMajor3x4 out{};
	for (uint32_t row = 0; row < 3u; ++row)
		for (uint32_t col = 0; col < 4u; ++col)
			out[row][col] = world[col][row];
	return out;
}

/**
 * 实例描述 → 「下标 = objectSlot」的稠密实例数组 + 逐槽 BLAS 地址（纯函数，零设备）。
 *
 * 本函数是**决定 A 的唯一落点**，也是本刀唯一"错了以后刀 4 会永久背一张反查表"的地方，
 * 所以它不碰设备、不碰 Vulkan 类型，判据全在 `tests/test_rtgi_tlas.cppm`（`just test` 跑）。
 *
 * 🔴 **决定 A 的另一半（空间）也在这里**：实例世界矩阵走 `coordinate_rebase::toRelative`
 * （double 域减 `origin`，最后一步才收窄成 float32）。TLAS 因此与光栅的实例矩阵一样住
 * **减过原点的空间**，只是两者的原点各自由消费者声明（光栅 = `RenderOrigin::position`，
 * 光追 = `RtAssembly::rtOrigin()`）。`origin = {}` 时逐位退化成"直接收窄"（门关恒等）。
 *
 * 三条拒绝（每条都是"静默分叉"的物理形态，宁可拒启动也不往下录）：
 *  1. **槽重复**：同一个 objectSlot 两条实例 ⟹ 后者覆盖前者，被覆盖那条几何**从射线世界里消失**；
 *  2. **槽空洞**：稠密是"instanceIndex 直接当 objectIndex"的前提，有洞 = 某个 objectIndex 背后
 *     没有实例，光栅画着而射线打不到，且画面照样是满的；
 *  3. **地址缺失/为 0**：`assetId` 越出地址表、或那枚资产根本没建出 BLAS。
 *
 * @param instances 实例描述（顺序**无关**——输出按 objectSlot 排，不认输入序；world 是绝对空间）
 * @param blasAddressByAsset 逐资产 BLAS 设备地址（= `blasDeviceAddresses()`）
 * @param origin RT 原点（射线与实例共同所在空间的原点；`{}` = 绝对空间，门关恒等）
 * @return 成功 = 下标即 objectSlot 的稠密数组；Error = 上述三条之一（消息里带具体槽号/资产号）
 */
export inline std::expected<std::vector<TlasPlacedInstance>, Error> placeTlasInstances(
	std::span<const TlasInstanceDesc> instances, std::span<const uint64_t> blasAddressByAsset,
	const glm::dvec3& origin) {
	if (instances.empty())
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: TLAS 实例数组为空——门开着而场景没有 MeshRef 实体（不建空 TLAS）"});
	// 先扫一遍定长度：objectSlot 是单调领取的稠密号，故上界 = max+1（不排序、不压紧）。
	uint32_t slotCount = 0;
	for (const auto& desc : instances)
		slotCount = std::max(slotCount, desc.objectSlot + 1u);
	std::vector<TlasPlacedInstance> placed(slotCount);  // blasAddress 默认 0 = "本槽还没填"的哨兵
	for (const auto& desc : instances) {
		if (placed[desc.objectSlot].blasAddress != 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: TLAS 实例槽 {} 重复（资产 {}）——一个槽两条实例，先录的那条会静默消失",
				desc.objectSlot, desc.assetId)});
		if (desc.assetId >= blasAddressByAsset.size())
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 槽 {} 引用的资产 {} 越出 BLAS 地址表（表长 {}）——MeshRef 晚于 buildSceneBlas？",
				desc.objectSlot, desc.assetId, blasAddressByAsset.size())});
		const uint64_t address = blasAddressByAsset[desc.assetId];
		if (address == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 槽 {} 的资产 {} 没有 BLAS 设备地址（buildSceneBlas 未覆盖该资产）",
				desc.objectSlot, desc.assetId)});
		// 🔴 double → float 的唯一收窄点（TLAS 实例矩阵只有 float 这一档）。减原点也在这里，
		// 且用的是全仓唯一入口（double 域减完才收窄——自己写 `glm::vec3(desc.world[3]) - origin`
		// 就把大数先塞进 float32，等于把相对坐标的精度收益退掉一半）。
		placed[desc.objectSlot] = TlasPlacedInstance{toRelative(desc.world, origin), address};
	}
	// 空洞检查放在填完之后：哨兵 0 恰好就是"没被任何实例认领的槽"。
	for (uint32_t slot = 0; slot < slotCount; ++slot)
		if (placed[slot].blasAddress == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: TLAS 实例数组在槽 {} 处有洞（共 {} 槽）——objectSlot 不再稠密，"
				"刀 4 的 instanceIndex→objectIndex 直查随之失效", slot, slotCount)});
	return placed;
}

/**
 * 启动期加速结构装配表。门开才有条目；门关 = 空容器、零 Vulkan 调用。
 *
 * 用法（装配层，顺序固定）：构造 → 逐资产 `buildBlas`（只录制）→ `submitBuilds()`（提交 + 等待 +
 * 汇总日志）→ 实体注册期 `buildTlas(实例数组)`（自带一次提交 + 汇总日志）。析构只做销毁。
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

	/**
	 * 用实例数组建**一枚** TLAS（批 2 刀 3）。与 BLAS 那批分开提交：本函数自己
	 * `end()` → 一次 submit → 一次 wait → 打汇总行（调用点晚于 `submitBuilds()`——
	 * `MeshRef` 要到实体注册期才成形，见 main 的接线注释）。
	 *
	 * 内部依次做：查三条设备上限并核对 `maxInstanceCount` → `placeTlasInstances`（决定 A +
	 * `toRelative(absolute, origin)`）→ 逐实例 `fillInstanceTransform` + 填位域 → 分配
	 * host-visible 实例数组 buffer（CPU 直写）→ 复用那块倍增 scratch →
	 * `cmdBuildAccelerationStructuresKHR`（`geometryType` = eInstances、`geometryCount` = 1、
	 * `primitiveCount` = 实例数）。
	 *
	 * @param instances 实例描述（顺序无关；下标契约由 `placeTlasInstances` 保证；world = 绝对空间）
	 * @param origin **RT 原点**（本次构建时刻的相机位置，见 `rtOrigin()` 的注释）。TLAS 的实例
	 *        变换与后续所有光追消费者的射线/AABB 都住这个空间；它随本次构建一并记进本类。
	 * @return 成功 = TLAS 已在设备上构建完成；Error = 门关 / 排布三条拒绝 /
	 *         `maxInstanceCount` 不够（🔴 **不是静默截断**）/ 分配或构建失败
	 */
	[[nodiscard]] std::expected<void, Error> buildTlas(std::span<const TlasInstanceDesc> instances,
		const glm::dvec3& origin);

	/**
	 * **RT 原点**（本类建 TLAS 时收到的那一个 `origin`；未建 TLAS = 默认 (0,0,0)）。
	 *
	 * ## 为什么必须是显式的、且由装配层在构建时刻给
	 * 本项目老规矩：**每个坐标消费者声明自己的原点**（`RenderOrigin` 那段注释先例）。光追侧
	 * 的射线都从相机出发，锚在**构建时刻的相机位置**（`Camera::position`，绝对层 double）让
	 * 射线起点与场景都保持小量级；实例矩阵因此是 `toRelative(tf.absolute, rtOrigin)`。
	 * 消费它的地方：`runRtgiProbe` / `runRtgiGridBake` / GT（sky / bounce）的 eye/target/AABB
	 * 必须减同一个值——漏一处 = 射线与几何差一个平移，而画面照样"看着像对的"。
	 *
	 * ## 为什么现在不做每帧 refit（拍板 ⑥ 的边界）
	 * 当前 RT 只在**启动期**跑（探针 / 烘焙 / GT 各一次），没有每帧光追消费者；启动之后相机
	 * 动了、TLAS 也不会被追，所以"原点随相机变"这件事今天没有消费者，做了就是没有消费者的
	 * 预留。将来若开每帧 RT（刀 4b / 拍板 ⑥），refit 的正确形态是：**新原点 + 重写实例数组
	 * （`instanceBuffer` 已按那个用途常驻映射）+ 重发一次 `cmdBuildAccelerationStructuresKHR`**，
	 * 并把 `rtOrigin` 换成**当帧**的渲染原点（或当帧相机位置）与实例矩阵同一份写入——三者
	 * 必须来自同一次快照，否则就是"减了两次原点"那一族静默错。
	 *
	 * @return 常量引用的 RT 原点（本类持有；未建 = 零向量 = 绝对空间）
	 */
	[[nodiscard]] const glm::dvec3& rtOrigin() const;

	/**
	 * 逐资产的 BLAS 设备地址表（🔴 数组下标 = `BlasInput::assetId`；门关 = 空）。
	 *
	 * 地址在**句柄创建后**即可查（不必等 `submitBuilds()`），但它的**内容**要到提交后才被 GPU 看见。
	 * @return 常量引用的地址表（本类持有，调用方不拥有）
	 */
	[[nodiscard]] const std::vector<uint64_t>& blasDeviceAddresses() const;

	/**
	 * 真正建进 TLAS 的那份世界矩阵（🔴 数组下标 = objectSlot；门关 / 未建 TLAS = 空）。
	 *
	 * **坐标空间 = `rtOrigin()` 空间**（平移列已减过 rtOrigin，见 `buildTlas`）。它与光栅那份
	 * （`RenderOrigin` 空间）之间只差两个原点之差一个纯平移——对账时由
	 * `coordinate_rebase::reconcileTlasTransforms` 的 `origin` 参数补上（不是"再减一次"，而是
	 * 把两份搬进同一空间那一次减法）。
	 *
	 * 存在的理由 = **决定 B 的首帧对账**：对账要比的两侧必须是"TLAS 里实际有的那一份"，
	 * 而不是装配层"打算写进去的那一份"。读它的是 registry ctx `RtgiTlasSnapshot` 的装配点。
	 * @return 常量引用的矩阵表（本类持有，调用方不拥有）
	 */
	[[nodiscard]] const std::vector<glm::mat4>& tlasWorldMatrices() const;

	/**
	 * TLAS 的**设备地址**（批 2 刀 4；未建 TLAS / 门关 = 0）。
	 *
	 * 存在的理由 = 刀 4 是第一个追这枚 TLAS 的消费者：ray query 的 `TraceRayInline` 吃的是写进
	 * descriptor heap 的 AS 描述符，而描述符填的是**设备地址**（`pAddressRange.pAddress`）。此前
	 * 全仓只给 BLAS 查过设备地址（`recordBlasAddress`），TLAS 的从未查过——本出口是那条空白的第一笔。
	 * 地址在句柄创建后即可查（不必等 GPU 侧被追）。
	 * @return TLAS 设备地址（0 = 未建，调用方据此拒跑探针而不是追空结构）
	 */
	[[nodiscard]] uint64_t tlasDeviceAddress() const;

	/**
	 * TLAS 背身字节（= AS 描述符 `pAddressRange.size`；未建 = 0）。
	 *
	 * 规范说 AS 描述符的 size 不参与寻址、可为 0，但"给一个合法范围"是规范建议的自我校验形态
	 * （夹具 TC4 同口径照实给），故与 `tlasDeviceAddress()` 成对暴露。
	 * @return TLAS 背身 buffer 字节数
	 */
	[[nodiscard]] uint64_t tlasSize() const;

	/**
	 * TLAS 的**句柄本体**（GT 刀 6-A；未建 = 空句柄）。
	 *
	 * 🔴 **为什么设备地址不够、必须给句柄**：本出口存在的唯一理由是 GT 那条**经典描述符**通路——
	 * `VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR` 的写入载荷是
	 * `VkWriteDescriptorSetAccelerationStructureKHR::pAccelerationStructures`（**句柄数组**），
	 * 规范里没有"按设备地址填经典 AS 描述符"这一支。刀 4 探针走的是 descriptor heap
	 * （`VkResourceDescriptorInfoEXT::data.pAddressRange.pAddress` 吃地址），两条通路对同一枚 TLAS
	 * 要的**不是同一个东西**。先例对照：`tlasDeviceAddress()` 是"第一个消费者要地址"加的，本访问器
	 * 是"第二个消费者要句柄"加的——两条都是被真判据要求加的，不是预留接口。
	 *
	 * ⚠ 本声明让**本接口 unit 第一次出现 Vulkan 类型**（`import rlvk` 随之进来）。代价核算过：
	 * 唯一 importer 是 main 装配层，而 `main.cppm` 自己就 `import rlvk`（`vk::raii::PhysicalDevice`
	 * 是 `checkMeshletDeviceFit` 的入参）⟹ 没有给任何 importer 新增一条它本来没有的编译前置。
	 * 反过来，若为了"接口零 vk 类型"把句柄降级成 `uint64_t`/`void*` 送出，得到的是**类型系统放弃
	 * 管这一格**：地址与句柄在 GT 里会被同时使用，换序不报错、不响（AGENTS 哲学第 4 条反例）。
	 * @return TLAS 句柄（`vk::AccelerationStructureKHR`；未建 TLAS / 门关 = 默认构造的空句柄）
	 */
	[[nodiscard]] vk::AccelerationStructureKHR tlasHandle() const;

   private:
	/**
	 * 全部成员（AS 句柄、backing/scratch buffer、命令缓冲、字节账）住实现分区。
	 *
	 * 🔴 这是**接口瘦身的缝**，不是风格偏好：接口 unit 因此不 import `VmaRaii`，importer（只有
	 * main 装配层）的 BMI 里不出现 VmaBuffer 与任何 raii 对象。⚠ 「不出现任何 Vulkan 类型」这句
	 * 自 GT 刀 6-A 起**不再成立**——`tlasHandle()` 送出一枚裸句柄，理由与代价核算见其声明处。
	 */
	struct Impl;
	/** 实现分区的成员容器（不完整类型 + 出线的构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

}  // namespace RGL
