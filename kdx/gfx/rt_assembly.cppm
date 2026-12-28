module;
// GMF 只放第三方头（STL 走 import kdxstd）。
// 🔴 **本接口此前零 Vulkan 类型，GT 刀 6-A 起有一枚**（`tlasHandle()` 的返回类型）——理由与
// 代价核算写在该声明处，别照着本行"零 vk 类型"的旧说法再往下推；`Impl` 的 pImpl 缝照旧成立
// （buffer / 命令缓冲 / scratch 仍然只在实现分区，接口里只剩这一枚句柄）。
// glm 先例 = render_list.cppm（成员就是 std::vector<glm::mat4>）；fmt 先例 = utils.cppm。
export module rt_assembly;
import kdxglm;
import kdxfmt;

import kdxstd;
import kdxvk;  // GT 刀 6-A：`tlasHandle()` 的返回类型（见其声明处——本接口此前零 vk 类型）
export import rtgi_tlas_desc;  // TlasInstanceDesc（纯值输入描述，住 kdxbase；见下面那段"为什么搬走"）
import vk_device;
import vk_resources;
import vkerror;
import offgraph_sync;  // 逐帧 refit 的 barrier 发射账（`recordTlasBuild` 的入参；同层 kdxgfx，
                        // 先例 = kdxscene 的 MeshletCullService::recordDispatch 收同一个引用）
import coordinate_rebase;  // 实例世界矩阵的「绝对 → RT 原点空间」换算（全仓唯一那条减法）

/**
 * rt_assembly —— 启动期为每个网格资产建一枚 BLAS、并把它们接成一枚 TLAS 的装配表
 * （RTGI 批 1 刀 5b + 批 2 刀 3，kdxgfx）
 *
 * ## 本模块存在的唯一理由：把"扩展启了"与"特性链了"焊成一次真实调用
 *
 * `git:docs/rtgi批1_加速结构装配.md` §6b 登记过一条**冒烟和单元测试都抓不到**的分叉（M3）：设备创建期
 * 三条 RT 扩展照 push、而 `accelerationStructure` 的特性结构没链进 pNext 时，`vkCreateDevice` 零
 * 报错（VVL 没有"pNext 缺 feature 结构"这条检查，实测 RADV 直接把特性当 FALSE），导出面上也没有
 * "本 device 启用了哪些特性结构"的可查路径。案发点是第一次真正调 AS 构建入口
 * （`VUID-vkCmdBuildAccelerationStructuresKHR-accelerationStructure-08923`，出处
 * `Vulkan-Docs/chapters/accelstructures.adoc`），离改坏的那一行已经隔了一个模块。
 *
 * ⟹ 本模块就是那次"真实调用"：**门开态必须真的建出加速结构来，建不出来就红**。这是 AGENTS 哲学
 * 第 1 条的正面对偶——单一来源不承重，"访问路径必须消费那个来源"才承重。
 *
 * ## 射线消费者已经有了；每帧 refit 是门控的**新**能力
 *
 * 批 1 交付的是"数据在 GPU 里躺着"的孤立 BLAS；批 2 刀 3 把它们接成一枚**可追的 TLAS**（`traceRayEXT`
 * 的入参是 TLAS 句柄，BLAS 只能作为实例数组里的 `accelerationStructureReference` 被引用）。射线侧
 * 第一个消费者 = 刀 4 的 ray query 探针（启动期）与实时链的 `rtgi_trace`（逐帧）。
 *
 * 🔴 **本模块不建 descriptor heap 槽、不写 shader、不 dispatch** —— 那些归各消费者模块。
 *
 * ## 逐帧 refit（门 `rtgi.dynamic_tlas`，默认关）：为什么换矩阵**不许**换句柄
 *
 * `updateTlasInstances` + `recordTlasBuild` 这一对把拍板 ⑥ 里最小的一格（**同一枚 TLAS** 的实例矩阵
 * 逐帧重写）落地。拆成两个函数而不是一个，是因为两半的**失效形态**与**所处阶段**都不同：CPU 半边
 * 只碰映射内存（host 写，发不出命令也伤不到 GPU 状态），GPU 半边只碰命令流（录进主 CB，不 submit）。
 *
 * 🔴 **句柄、设备地址、背身尺寸在 refit 全程不变**，这条不是"尽量"而是硬前提：`RtgiBake` 已把
 * `tlasDeviceAddress()` 烘进描述符、GT 已把 `tlasHandle()` 写进经典描述符，换句柄 = 那些描述符
 * 全部悬空，而**它不报错、只在被追时读垃圾**（AGENTS 生命周期红线里"悬空指针不报错"的显存版）。
 * 所以 refit 走 `mode = eBuild` 打进**同一个** `dstAccelerationStructure`，而不是"毁掉重建一枚"。
 *
 * ## 为什么实例数组与 refit scratch 必须**按帧槽**分块
 *
 * `kFramesInFlight = 2` 下，本帧往实例数组里写矩阵时，**上一帧**那次 build 可能还在读同一块
 * buffer。设备侧 barrier 修不了这件事——竞争的一端是 **host 写**，不在任何 pipeline stage 里
 * （`meshlet_cull_service.cppm` 头注释处理的是同一类跨帧复用，但它的实例数组是 device-local
 * 且只有 compute 一个写者，所以那边选"单份 + 写前依赖 barrier"；这边 host 写 ⟹ 只剩 ring 一条路）。
 * ⟹ `instanceBuffers[frameSlot]` 与 `refitScratch[frameSlot]` 各 `kTlasFrameSlots` 份，
 * **惰性分配**（门关 = 一份都不建）。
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
 * `instanceCustomIndex`（`git:docs/rtgi批1_加速结构装配.md` §2 Q3 的分辨器读数）。而 `objectSlot` 由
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
 *
 * ## 图资源表里的名字（§P3a1）
 *
 * 装配层把 `scene_tlas`（`kSceneTlasResourceName`）注册进 `render_graph` 的 AS 注册表
 * （`registerAccelerationStructure`，在编译图之前；P3a2a 起 GI/DI 的图形态以 `asRead` 引用
 * 它），`rtgi.dynamic_tlas` 的工作项申报声明它是 `asBuildWrite`
 * 的写资源。**名字注册不改变所有权**：句柄 / 设备地址 / 背身仍只在本类手里，图不问这些值。
 * P3a2b 才把真实 TLAS 生命周期（previous ring）与 barrier 预言机接进图；build/refit 行为
 * 一行未改。
 */

namespace Knodax {

/**
 * 一枚 BLAS 的几何输入。刻意不含任何 Vulkan 类型：接口 unit 不因此拖进 vk 头。
 *
 * 顶点格式不在本结构里——它是**引擎顶点布局的事实**而非每次调用的参数：`ModelVertex`（48B）
 * 的 position 在偏移 0、是 `float3`（反射生成物 model_types_generated 逐字段 static_assert
 * 钉死），所以实现分区一律用 `R32G32B32_SFLOAT`。把它做成字段等于给调用方一个"能填错"的口子。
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
	 * 几何内容哈希（`MeshAsset::geometryHash`；0 = 未知，不参与重复组统计）。
	 * 只进启动期 BLAS 对账日志，不改变构建/遍历行为。
	 */
	uint64_t geometryHash = 0;
	/**
	 * 日志与失败消息里的资产身份，必须静态存活（本字段是 string_view）。
	 *
	 * ⚠ 它**不进** VMA 逐分配台账：那条台账存的是 `const char*` 裸指针（债-31 要求静态字面量），
	 * 而逐资产的 label 在调用方是拼出来的（不保证 NUL 结尾、也不保证活到析构）。背身 buffer 与
	 * scratch 因此在台账里各用一枚固定字面量（`rt_assembly/blas_backing` / `rt_assembly/scratch`），
	 * 与 `model_importer/vertex_index` 那种"一块 buffer 一个名字"的先例同形。
	 */
	std::string_view label;
	/**
	 * 骨骼动画 C1 **专用**：绑定姿态的 CPU position 副本（12B/顶点，长度 = vertexCount）。
	 * 只在 `buildDynamicBlas` 里消费（初始化按帧槽 ring 的每块 position buffer）；资产 BLAS
	 * 的 `buildBlas` 完全不读它。非空时 `vertexAddress` / `indexAddress` 必须 0 —— 动态 BLAS
	 * 的顶点 buffer 由本类按帧槽持有，调用方给地址就是第二个真相源（启动期就拒）。
	 */
	std::span<const glm::vec3> bindPositions{};
};

/**
 * 一枚 TLAS 实例的**输入**描述 → 已搬到 `rtgi_tlas_desc`（kdxbase 纯值模块）。
 *
 * 为什么搬走：`frame_draw_list` 要把它装进逐帧绘制契约，而那个模块的立身之本是"import 它
 * 不必拖进 Vulkan 执行层"——为了几个字段去 import 本装配表（kdxvk / VmaRaii / offgraph_sync
 * 全套）不划算；而本类型一个 VkDevice 都不碰，按分层判据本就属 kdxbase。
 * 下面那行 `export import` 让所有 `import rt_assembly;` 的既有调用点零改动。
 */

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
	/**
	 * 该槽的实例可见性掩码（`TlasInstanceDesc::instanceMask` 原样透传；默认 `kTlasMaskNormal`）。
	 * `fillInstance` 把它写进 `VkAccelerationStructureInstanceKHR::mask`；DI 可见性射线据此在
	 * TLAS 硬件遍历层跳过自发光灯具实例。
	 */
	uint8_t instanceMask = kTlasMaskNormal;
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
 * （`git:docs/rtgi批1_加速结构装配.md` §2 Q3 那条分辨器正是靠两者不同才成立）。命中索引的唯一契约 =
 * 数组下标（决定 A）。判据 = tests/test_rtgi_tlas「四枚实例常量」那条（改值即红）。
 */
export constexpr uint32_t kTlasInstanceCustomIndex = 0u;

/**
 * 实例掩码的**全位**值（= 任何射线过滤掩码都命中）。
 *
 * 注意实际填进 `VkAccelerationStructureInstanceKHR::mask` 的是 `TlasPlacedInstance::instanceMask`
 * （默认 `kTlasMaskNormal = 0xFD`，自发光灯具为 `kTlasMaskEmissiveFixture = 0x02`；两枚常量的
 * 唯一源头在 `rtgi_tlas_desc`）。本常量保留为「全 1」的位域对账基准：既有射线掩码 0xFF 与
 * 0xFD / 0x02 相与都非 0 ⟹ 对全仓其他光追 pass 等价透明。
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
 * （`git:docs/rtgi批1_加速结构装配.md` §2 Q4 实测：转置写错时命中点逐分量不符）。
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
		// 🔴 C1：动态 BLAS 的**逐槽地址覆盖**。0 = 照旧查资产表（门关 / 非蒙皮实例，逐位不变）；
		// 非 0 只能来自装配表自己的 dynamicBlasAddress()（调用方不许自造地址），
		// 资产表下标仍要合法 —— 颜色表按 assetId 排，换错资产会让颜色与几何错位。
		const uint64_t address = desc.blasAddress != 0u
			? desc.blasAddress : blasAddressByAsset[desc.assetId];
		if (address == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 槽 {} 的资产 {} 没有 BLAS 设备地址（buildSceneBlas 未覆盖该资产）",
				desc.objectSlot, desc.assetId)});
		// 🔴 double → float 的唯一收窄点（TLAS 实例矩阵只有 float 这一档）。减原点也在这里，
		// 且用的是全仓唯一入口（double 域减完才收窄——自己写 `glm::vec3(desc.world[3]) - origin`
		// 就把大数先塞进 float32，等于把相对坐标的精度收益退掉一半）。
		placed[desc.objectSlot] = TlasPlacedInstance{
			.world = toRelative(desc.world, origin),
			.blasAddress = address,
			.instanceMask = desc.instanceMask,
		};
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
 * TLAS 实例数组 / refit scratch 的**帧槽数**。
 *
 * 🔴 值必须等于 `FrameSession::kFramesInFlight`（kdx/frame_session.cppm），但本模块**不 import 它**
 * ——那是 kdxframe，逆向 import 立刻被 `tools/checks/rules_layers.py` 点名。先例 =
 * `gpu_profiler.cppm` 的 `kGpuSlots`（同一条"槽复用节奏 = frames-in-flight，分层故不 import，
 * 改值须同步"）。改 `kFramesInFlight` 而忘改这里 ⟹ 后果不是崩而是** WAR 保护变薄 **
 * （两个在飞的帧共用一块实例 buffer，host 写与上一帧的 build 读互相打架，而 barrier 管不到 host）。
 */
export constexpr uint32_t kTlasFrameSlots = 2;

/**
 * previous TLAS copy ring 的枚数（骨骼动画 C2a）。
 *
 * 🔴 必须等于 `kTlasFrameSlots`：每帧把主 TLAS clone 进 `previous[frameSlot]`，
 * 槽数就是"上一帧仍可查"所需的全部容量（两帧在飞）。这里单列一个常数而不是直接用
 * `kTlasFrameSlots`，是为了让单测有一条**独立**的钉子：将来有人把帧槽改成 3 而忘了 ring，
 * 下面的 static_assert 当场编译失败（而不是运行期读到半初始化的第 3 枚）。
 */
export constexpr uint32_t kPreviousTlasRingSlots = 2;
static_assert(kPreviousTlasRingSlots == kTlasFrameSlots,
	"previous TLAS ring 枚数必须等于 kTlasFrameSlots（每帧槽一枚，见 C2a 设计）");

/**
 * previous TLAS copy ring 的**纯值面**（地址 + 尺寸 + 轮换选择；零 Vulkan、零设备）。
 *
 * 存在的理由不是"把两条 uint64 包起来"，而是给轮换规则一个**可单测的单一落点**：
 * `recordTlasBuild` 只调 `ring.slot(frameSlot)` 选 dst，调用点不再各写一次取模。
 * 真机地址由 `buildTlas` 查得后填进来；门关时两枚地址与 size 全 0。
 */
export struct PreviousTlasRing {
	/** 两枚 previous TLAS 的设备地址（下标 = 帧槽；0 = 未建 = 门关）。 */
	std::array<uint64_t, kPreviousTlasRingSlots> addresses{};
	/** 背身字节（与主 TLAS 同 size；0 = 未建）。 */
	uint64_t sizeBytes = 0;

	/** 帧槽 → 本帧 clone 的 dst 槽（frameSlot % 枚数；0/1/0/1 … 轮换）。 */
	constexpr uint32_t slot(uint32_t frameSlot) const {
		return frameSlot % kPreviousTlasRingSlots;
	}
	/** 该帧槽对应的 previous TLAS 地址（0 = 未建）。 */
	constexpr uint64_t address(uint32_t frameSlot) const {
		return addresses[slot(frameSlot)];
	}
	/** 环已建成 = size 非 0 **且**两枚地址都非 0（门关 = 全 0，出厂零分配）。 */
	constexpr bool ready() const {
		if (sizeBytes == 0u)
			return false;
		for (uint64_t address : addresses)
			if (address == 0u)
				return false;
		return true;
	}
};

/**
 * 「实例**集合**与启动时相同」的硬校验（纯函数，零设备；逐帧 refit 的准入闸门）。
 *
 * ## 为什么必须有这条（而不是"信装配层每帧扫出来的当然一样"）
 * 本刀只换矩阵，不增删实体。若集合真的变了，最坏的一条不在 TLAS 里而在**消费者**那边：
 * `restir_init.comp.slang` 拿 `CommittedInstanceIndex()` 直接查 `g_colors[idx]`，而它"不越界"是
 * **构造性**论证的——颜色表长度 = 建 TLAS 用的实例数（`restir_init.comp.slang` 那段注释自己写着
 * "这条不变量在『动态实例进 TLAS』时会失效——届时颜色表要随 TLAS 重建，或这里补回上界"）。
 * 🔴 那条越界读**没有机器判据**（VVL 不报堆槽内偏移、画面照样是满的），所以只能在这里当场拒。
 *
 * ## 判据为什么"数量相等 + 槽号不越界 + 无重复"就够
 * 启动那次 `placeTlasInstances` 已拒绝过重复与空洞 ⟹ 启动集合恰是稠密的 `{0..N-1}`。
 * 于是 `size == N` ∧ `∀slot. slot < N` ∧ 无重复 ⟹ 新集合 = `{0..N-1}` = 启动集合（鸽笼，无需排序）。
 * 第四条（逐槽 `assetId` 相同）不在那个闭包里，但它守的是同一类静默错：slot→资产 换了，
 * 颜色表（按 slot 排）就与几何错位——读起来仍是"合法的实例"。
 *
 * @param instances 本帧的实例描述（refit 入参）
 * @param assetBySlot 启动时逐槽资产号（🔴 下标 = objectSlot；`RtAssembly` 在 `buildTlas` 里记下）
 * @return Error = 四种不符之一（消息点名是哪一种、给两侧的数字，供帧末直接归因）
 */
export inline std::expected<void, Error> checkTlasInstanceSetStable(
	std::span<const TlasInstanceDesc> instances, std::span<const uint32_t> assetBySlot) {
	if (instances.size() != assetBySlot.size())
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: TLAS refit 的实例数 {} ≠ 启动时的 {}——本刀只换矩阵不增删实体；数量一变，"
			"rtgi_trace 的 g_colors[instanceIndex] 就失去『构造性不越界』那条论证",
			instances.size(), assetBySlot.size())});
	std::vector<uint8_t> seen(assetBySlot.size(), 0u);
	for (const auto& desc : instances) {
		if (desc.objectSlot >= assetBySlot.size())
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: TLAS refit 出现启动时没有的实例槽 {}（启动 N={}）——NextObjectSlot 不再单调？",
				desc.objectSlot, assetBySlot.size())});
		if (seen[desc.objectSlot] != 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: TLAS refit 的实例槽 {} 出现两次（资产 {}）——一个槽两枚实体",
				desc.objectSlot, desc.assetId)});
		seen[desc.objectSlot] = 1u;
		if (assetBySlot[desc.objectSlot] != desc.assetId)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: TLAS refit 的槽 {} 换了资产（启动 {} → 本帧 {}）——颜色表按 slot 排，"
				"这一换就让 baseColor 与几何错位", desc.objectSlot, assetBySlot[desc.objectSlot],
				desc.assetId)});
	}
	return {};
}

/**
 * 启动期加速结构装配表。门开才有条目；门关 = 空容器、零 Vulkan 调用。
 *
 * 用法（装配层，顺序固定）：构造 → 逐资产 `buildBlas`（只录制）→ `submitBuilds()`（提交 + 等待 +
 * 汇总日志）→ 实体注册期 `buildTlas(实例数组)`（自带一次提交 + 汇总日志）→（门
 * `rtgi.dynamic_tlas` 开）逐帧 `updateTlasInstances(实例数组, 帧槽)` + `recordTlasBuild(cmd, 帧槽)`。
 * 析构只做销毁。
 */
export class RtAssembly {
   public:
	/**
	 * 只存引用与门位，**不碰设备**（门关态零 Vulkan 调用的落点）。
	 * @param device 设备层（门位 `rtgiEnabled()`、raii device、图形队列与命令池都经它取）
	 * @param resources 资源层（VMA 分配器经它取；backing/scratch 都走引擎那条分配路）
	 */
	RtAssembly(Knodax::DeviceContext& device, Knodax::Resources& resources);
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
	 * 骨骼动画 C1：给**一个蒙皮实例**建一枚**动态 BLAS**（只录制，提交沿用 `submitBuilds()`）。
	 *
	 * 与资产 BLAS 分开存：资产 BLAS 全实例共享、按 `assetId` 索引、永不改；动态 BLAS 按
	 * `objectSlot` 索引、每帧 refit。`input` 里只用 `vertexCount` / `bindPositions` / `label`
	 * （顶点步长恒 12B、无索引、position-only）；`vertexAddress` / `indexAddress` 必须为 0，
	 * 因为顶点 buffer 由本类按帧槽分配并持有（见下面 `updateDynamicBlas`）。
	 *
	 * 启动时带 `eAllowUpdate`（`mode=eBuild`），并把 `bindPositions` 写进**每一个**帧槽的映射
	 * buffer ⟹ 首帧即使没赶上传也不会读到未初始化显存。raw scratch 按帧槽惰性分配
	 * （尺寸用 `getBuildSizes` 的 `updateScratchSize`，与 TLAS refit 同一条纪律）。
	 * @return Error = 门关 / 输入自相矛盾 / 尺寸报 0 / 分配或构建失败
	 */
	[[nodiscard]] std::expected<void, Error> buildDynamicBlas(uint32_t objectSlot,
		const BlasInput& input);

	/**
	 * 骨骼动画 C1 逐帧 **CPU 半边**：把本帧 CPU 蒙皮位置写进该实例的帧槽 position buffer 并
	 * flush（**不发命令**）。可见性由 `recordDynamicBlasPreBarriers` 里的
	 * `skinnedPosHostToBuild` 负责。ring 的理由与 TLAS 实例数组逐字相同：竞争的一端是
	 * host 写，barrier 管不到。
	 * @return Error = 未建该槽的动态 BLAS / 帧槽越界 / 位置数不符 / 未映射
	 */
	[[nodiscard]] std::expected<void, Error> updateDynamicBlas(uint32_t objectSlot,
		std::span<const glm::vec3> positions, uint32_t frameSlot);

	/**
	 * 骨骼动画 C1 逐帧 **前置** barrier（**一次包围全部动态 BLAS 构建**，与实例数无关）：
	 * `skinnedPosHostToBuild`（host 写 positions → AS_BUILD 读输入）+ `skinnedBlasScratchPrior`
	 * （跨帧 scratch / dst AS 复用）。两条各发一次 ⟹ `expectedPerFrame` 恒 1，N=2 不改账。
	 * 拆的判据 = 命令生命周期：barrier 的源/汇是"所有 host 写"与"所有 AS 写"这两个集合，
	 * 不是某一实例；放在逐实例函数里会让边表计数随实例数变（实测设计缺陷）。
	 */
	void recordDynamicBlasPreBarriers(vk::raii::CommandBuffer& cmd, OffGraphSync& sync);

	/**
	 * 骨骼动画 C1 逐帧**后置** barrier（全部 build 之后一次）：`skinnedBlasBuildToCompute`
	 * = 本帧所有动态 BLAS 的 AS_BUILD 写 → compute 里 ray query 读 AS。
	 * 与前置两条一样各发一次（expected=1），依据见实现处 spec 注释。
	 */
	void recordDynamicBlasPostBarrier(vk::raii::CommandBuffer& cmd, OffGraphSync& sync);

	/**
	 * 骨骼动画 C1 逐帧 **GPU 半边**：对同一句柄录一条 `mode=eUpdate` refit（不 submit、不 wait）。
	 * 三条 barrier 由 `recordDynamicBlasBarriers` 在循环外统一发；本函数只录构建本体。
	 * 必须在 `recordTlasBuild` **之前**录。依赖依据见 `recordDynamicBlasBarriers` 实现处注释。
	 */
	void recordDynamicBlasUpdate(vk::raii::CommandBuffer& cmd, uint32_t objectSlot,
		uint32_t frameSlot);

	/**
	 * 该 objectSlot **在该帧槽**的动态 BLAS 设备地址（0 = 该槽没有动态 BLAS = 走资产表）。
	 *
	 * 🔴 C2a 起每 slot 每帧槽一枚 BLAS：frame N-1 的 TLAS 引用 frameSlot 0 那枚时，
	 * frame N 只 refit frameSlot 1 那枚，不再原地改写前者的几何（跨帧 in-flight 的写读竞争）。
	 * 启动时用帧槽 0 的地址覆盖（见 `buildSceneTlas`），逐帧用当前帧槽的地址覆盖
	 * （见 `Renderer::recordTlasUpdate`）。只由 `buildDynamicBlas` 成功后填入。
	 */
	[[nodiscard]] uint64_t dynamicBlasAddress(uint32_t objectSlot, uint32_t frameSlot) const;

	/** 已建出的动态 BLAS 数（启动日志的可观测产物）。 */
	[[nodiscard]] uint32_t dynamicBlasCount() const;

	/**
	 * 已建出的 BLAS 数（同内容几何共享一枚；门关 = 0）。
	 *
	 * ⚠ 本数是**录制**条数（去重后的实际 AS 枚数，不是资产条数）：`submitBuilds()` 之前，
	 * GPU 上还没有这些加速结构。逐资产设备地址表（`blasDeviceAddresses()`）仍按 assetId 全覆盖。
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
	 * 🔴 C2a：`enablePreviousRing=true` 时主 TLAS 建成后**额外分配两枚同 size / 同 type 的
	 * previous TLAS**（copy ring）。门 `rtgi.dynamic_tlas` 关时传 false = 零分配零命令
	 * （由装配层显式传进来，装配表自己读不到配置门）；clone 命令只在 `recordTlasBuild` 里录。
	 * @param enablePreviousRing 是否建 previous copy ring（门 `rtgi.dynamic_tlas` 的值）
	 *
	 * @param instances 实例描述（顺序无关；下标契约由 `placeTlasInstances` 保证；world = 绝对空间）
	 * @param origin **RT 原点**（本次构建时刻的相机位置，见 `rtOrigin()` 的注释）。TLAS 的实例
	 *        变换与后续所有光追消费者的射线/AABB 都住这个空间；它随本次构建一并记进本类。
	 * @return 成功 = TLAS 已在设备上构建完成；Error = 门关 / 排布三条拒绝 /
	 *         `maxInstanceCount` 不够（🔴 **不是静默截断**）/ 分配或构建失败
	 */
	[[nodiscard]] std::expected<void, Error> buildTlas(std::span<const TlasInstanceDesc> instances,
		const glm::dvec3& origin, bool enablePreviousRing);

	/**
	 * 逐帧 refit 的 **CPU 半边**：把本帧的实例矩阵写进第 `frameSlot` 块实例数组（门
	 * `rtgi.dynamic_tlas`；**不发任何命令、不改 `rtOrigin` / 设备地址 / 背身尺寸**）。
	 *
	 * 依次做：门位与"TLAS 已建"核对 → `checkTlasInstanceSetStable`（🔴 集合变了就拒，理由见那条）
	 * → `placeTlasInstances(instances, blasAddresses, **rtOrigin()**)`（复用启动那条排布 +
	 * 同一条减法，本刀**不换原点**）→ 该帧槽的实例 buffer 不在就惰性分配 → 逐格 `fillInstance`
	 * + `vmaFlushAllocation` → 该帧槽的 scratch 不在就按启动记下的字节数惰性分配 → 把排布结果
	 * **暂存**（🔴 不直接刷 `tlasWorldBySlot`，见下面那条）。
	 *
	 * 🔴 **对账表延迟到 `recordTlasBuild` 才提交**。本函数只写了一块 host 映射内存，那一刻设备上
	 * 的 TLAS 还是旧的；若这里就把 `tlasWorldBySlot`（= 决定 B 对账读的"真正建进 TLAS 的那一份"）
	 * 刷成本帧那份，则"构建命令根本没录"这种坏法在对账上**看不出来**——实测变异 M-A 正是如此
	 * （WARN 不响，只有发射账响），对账就静默退化成"比装配层打算写的那一份"，正是决定 B 要防的。
	 *
	 * 🔴 **scratch 在本函数里备齐、而不是留到 `recordTlasBuild`**：VMA 分配 + 映射是帧循环里
	 * 绝对不该出现的东西，而本函数返回 `expected` 而 `recordTlasBuild` 返回 `void`——把"可能失败"
	 * 集中到有失败通道的那一半，`recordTlasBuild` 才是真的不可能失败（它只剩一条防御性早退 +
	 * 一条 error 出声）。两半之间的唯一状态就是这两块 buffer，都由本函数保证存在。
	 *
	 * @param instances 本帧实例描述（顺序无关；world = **绝对空间**，与 `buildTlas` 同一条契约——
	 *        减 RT 原点只在 `placeTlasInstances` 那一处）
	 * @param frameSlot 帧槽（`< kTlasFrameSlots`；由调用方从 `FrameSession::currentFrameSlot()` 给）
	 * @return Error = 门关 / TLAS 未建 / 帧槽越界 / 集合与启动不符 / 排布三条拒绝 / 分配失败
	 */
	[[nodiscard]] std::expected<void, Error> updateTlasInstances(
		std::span<const TlasInstanceDesc> instances, uint32_t frameSlot);

	/**
	 * 逐帧 refit 的 **GPU 半边**：对**同一句柄**录一次 `buildAccelerationStructuresKHR`
	 * （门 `rtgi.dynamic_tlas`；**不 submit、不 wait**——它录进的是本帧主命令缓冲）。
	 *
	 * 模块发**四条** barrier + 一条 AS copy，全部经 `OffGraphSync` 发射/记账（申报即发射，
	 * 帧末按 `expectedPerFrame` 对账）：
	 *  1. `tlasInstancesHostToBuild`（Host/HostWrite → AS_BUILD/ShaderRead）——实例数组是 host
	 *     直写的，而 build 读它属于"other input buffers"那一档（`accelstructures.adoc`：
     *     `GeometryInstancesDataKHR::data` 的访问要用 AS_BUILD 阶段 + `SHADER_READ`）；
	 *  2. `tlasScratchPriorToBuild`（AS_BUILD/R|W → AS_BUILD/R|W）——scratch 与 dst AS 的跨帧复用；
	 *  3. `tlasBuildToCopy`（AS_BUILD/AS_WRITE → AllCommands/AS_READ）——clone 读的是**本帧**主 TLAS；
	 *  4. `tlasCopyToCompute`（AllCommands/AS_WRITE → CS/AS_READ）——clone 写的前一枚对后续 ray query
	 *     可见。copy 侧阶段用 AllCommands 而非 AS_COPY：后者要 rayTracingMaintenance1（本机没有）。
	 * 🔴 **build→ray query 那条不归本模块**（P3b 第一半，发射权已切给图/执行器）：消费者是图内
	 * 首个 `scene_tlas/asRead` 读者 pass，只有图知道它在哪；图产 `RgMemoryBarrierPlan`
	 * （AS_BUILD/AS_WRITE → CS/AS_READ，掩码直接取 `syncUsageMasks` 同一来源），执行器发。
	 * 本模块保留的是那条命令**内部**的序（build / copy 之间图插不进去）。
	 * 命令流因此 = 2 barrier + build + barrier + copy + barrier = 6 条（见发射点）。
	 *
	 * 🔴 **`mode = eBuild` 而不是 `eUpdate`**，三条理由缺一不可：
	 *  - `eUpdate` 要求**上一次构建**带 `eAllowUpdate` 位，而 `buildTlas` 只给了 `ePreferFastTrace`
	 *    （`VUID-vkCmdBuildAccelerationStructuresKHR-mode-00161`）——照 `eUpdate` 写就是非法调用；
	 *  - `eUpdate` 要 `updateScratchSize`（通常比 build 版更大），而本模块只记了 `buildScratchSize`；
	 *  - `eUpdate` 还要求实例数与上次相同（那条恰好由 `checkTlasInstanceSetStable` 保证，但它不是
	 *    选 `eBuild` 的理由）。
	 * `eBuild` 打进同一块背身 ⟹ 句柄 / 设备地址 / 尺寸三者全程不变（这是本刀唯一的硬前提）。
	 *
	 * 🔴 本函数还负责**提交对账表**（`tlasWorldBySlot`，决定 B 读的那份）：只有真的录完构建命令，
	 * 那张表才允许说"TLAS 里是这份矩阵"。延迟到这里的完整理由 → `updateTlasInstances` 声明处。
	 *
	 * @param cmd 本帧主命令缓冲（录制期）
	 * @param frameSlot 帧槽（须先经同值的 `updateTlasInstances` 备好）
	 * @param sync 图外同步发射账（barrier 由 usage 词表物化 + 记账，口径同
	 *        `MeshletCullService::recordDispatch`）
	 */
	void recordTlasBuild(vk::raii::CommandBuffer& cmd, uint32_t frameSlot, OffGraphSync& sync);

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
	 * ## 逐帧 refit 里它**不随帧变**（本刀的边界）
	 * 门 `rtgi.dynamic_tlas` 开时，`updateTlasInstances` 每帧用的还是**建 TLAS 那一刻**记下的这个
	 * `rtOrigin`（烘焙 / 网格 / 天空表全在那个空间里，换原点 = 把它们全部搬一遍）。所以本刀还掉的是
	 * 拍板 ⑥ 的**「实例矩阵逐帧跟住 spin」**那一格，**没还**「RT 原点随相机走」那一格——后者要连
	 * 烘焙与天空表一起 rebase，是完整的那笔账，不在本刀范围。
	 *
	 * 将来做完整 rebase 时的正确形态没变：**新原点 + 重写实例数组 + 重发一次 build**，三者必须来自
	 * 同一次快照，否则就是"减了两次原点"那一族静默错。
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
	 * ⚠ 本声明让**本接口 unit 第一次出现 Vulkan 类型**（`import kdxvk` 随之进来）。代价核算过：
	 * 唯一 importer 是 main 装配层，而 `main.cppm` 自己就 `import kdxvk`（`vk::raii::PhysicalDevice`
	 * 是 `checkMeshletDeviceFit` 的入参）⟹ 没有给任何 importer 新增一条它本来没有的编译前置。
	 * 反过来，若为了"接口零 vk 类型"把句柄降级成 `uint64_t`/`void*` 送出，得到的是**类型系统放弃
	 * 管这一格**：地址与句柄在 GT 里会被同时使用，换序不报错、不响（AGENTS 哲学第 4 条反例）。
	 * @return TLAS 句柄（`vk::AccelerationStructureKHR`；未建 TLAS / 门关 = 默认构造的空句柄）
	 */
	[[nodiscard]] vk::AccelerationStructureKHR tlasHandle() const;

	/**
	 * previous TLAS copy ring 中第 `frameSlot` 枚的**设备地址**（0 = 未建环 / 帧槽越界）。
	 *
	 * 与 `tlasDeviceAddress()` 同口径：句柄一存在就可查（启动期 `buildTlas` 里查一次并落账），
	 * 内容对 ray query 可见要等本帧 `recordTlasBuild` 里的 clone + `tlasCopyToCompute` 边。
	 * C2a 暂无消费者；C2b 的 `g_prevTlas` 绑定将吃这个出口（本批**不**加绑定）。
	 */
	[[nodiscard]] uint64_t previousTlasDeviceAddress(uint32_t frameSlot) const;

	/** previous ring 第 `frameSlot` 枚的句柄本体（用途与 `tlasHandle()` 同：经典 AS 描述符）。 */
	[[nodiscard]] vk::AccelerationStructureKHR previousTlasHandle(uint32_t frameSlot) const;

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

}  // namespace Knodax
