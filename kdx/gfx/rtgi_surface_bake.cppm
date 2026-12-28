module;
// GMF 只放第三方头（STL 走 import kdxstd，Vulkan 类型一个都不出现在本接口里——先例 rtgi_surface_probe）。
#include <glm/glm.hpp>  // glm::vec3（射线原点逐位照抄的来源，纯类型算术，非 Vulkan）
export module rtgi_surface_bake;
import rtgi_probe_grid_types_generated;  // RtgiProbeGridColor（A3c 静态材质表）


import kdxstd;
import vk_device;
import vk_resources;
import vkerror;
import rtgi_bake;           // gridGoldenRay / kGridCellFloats / kGridPlaneCount / gridScanIssues /
                            // RtgiInstanceGeometry / RtgiInstanceMask / SkyTableData / buildSkyTableData
                            // （全部**复用**，本模块不另造第二份）
import rtgi_surface_probe;  // SurfaceProbe（阶段 1 内存探针表的元素类型 = 本模块输入的唯一来源）
// 射线元素契约复用刀 4 那一份（RtgiProbeRay）；export import 同 rtgi_bake/rtgi_surface_probe：
// 消费者不必单独 import 生成物模块。
export import rtgi_probe_types_generated;

/**
 * rtgi_surface_bake —— 给阶段 1 播种的表面探针烘 SH9 的启动期一次性 pass（表面探针阶段 2，kdxgfx）。
 *
 * ## 它交付什么、不交付什么
 *
 * 交付：每探针 27 个 float 的 SH9 radiance 投影系数（与 `RtgiProbeGridCell` **同布局**，声明处 =
 * `shaders/rtgi_probe_grid.slang`），落盘 `rtgi_surface_probe_cells.bin`（32B 头 + count×108B）。
 * 链路 = 读阶段 1 的**内存**探针表 → CPU 生成射线（每探针 = 网格烘焙同一份 golden 方向序列、
 * 同一顺序，高档 4R=1024 条）→ **复用** `rtgi_probe_grid.comp.spv` 追 TLAS 累加 SH → 分批读回 →
 * 落盘。🔴 **消费者一个都没有**（同刀 5）：不接光照、不改任何 frag、不动渲染图；判据（DC 分位与
 * 体探针同量级、朝上/朝侧 DC 均值分离）在工具侧读落盘文件算——引擎不赌场景事实。
 *
 * ## 为什么是独立模块，而不是往 rtgi_surface_probe / rtgi_bake 里加
 *
 * 缝 = **职责边界**：「探针从哪来」（阶段 1：播种/去重，判据 = 覆盖度，失效形态 = 种子与去重坏了）
 * vs「给定位置集怎么烘 SH9」（本模块：射线换算/分批 dispatch/落盘，判据 = 分位对照与逐位确定性，
 * 失效形态 = 接线与布局漂了）。两者的验收命令、失败排查路径都不同，塞进任何一家都是给对方的判据
 * 面掺水。而 `rtgi_bake:impl` 已 499 代码行贴 500 红线——那是**症状**，"两种探针位置集共用一份 GPU
 * 累加数学、却各有各的输入契约与落盘契约"才是病因；正解是复用 shader（零改动）而不是复用 C++ 装配。
 * 先例 = 每个图外 compute 消费者各一个模块（rtgi_probe / rtgi_bake / rt_gt_* / rtgi_surface_probe）。
 *
 * ## 🔴 输入 = 阶段 1 的内存探针表（RT 原点空间），不是 .bin
 *
 * `RtgiSurfaceProbe::probes()` 是唯一入口。从 `rtgi_surface_probes.bin` 读回 = 给同一个事实开第二
 * 条访问路径（AGENTS 哲学第 1 条：单一来源不承重，「访问路径必须消费那个来源」才承重）。内存表
 * 本来就是 **RT 原点空间**（绝对化只发生在阶段 1 的落盘边界）⟹ 射线原点**逐位照抄**，本模块不存在
 * 任何射线原点加减法——减第二次就是两侧文件头都点名的红线错法。A3c 收尾起多带 `rtOrigin`
 * 与 `wetBake`：唯一用途是算命中面湿面图案的 `(rtOrigin − wetSceneAnchor)`（命中点 P 住 RT
 * 原点空间 ⟹ world − anchor = P + (rtOrigin − anchor)），不参与射线生成（`surfaceBakeRays`
 * 仍零算术）。
 *
 * ## 复用 shader = 复用累加数学，零 shader 改动
 *
 * `rtgi_probe_grid.comp.slang` 对"探针"是通用的：只吃 rays buffer + probeCount/raysPerProbe/
 * rayStride，换一份 rays buffer（原点 = 表面点、方向集 = 同一份 golden 序列同序）即"累加原样复用"，
 * 不动 schema、不动反射、不动生成物。SH 仍**整球积分**、不做半球裁剪（与体探针同口径才谈得上分位
 * 对照）；探针法向**不参与烘焙**——朝上/朝侧的 DC 分离是**判据**，不是输入（拿 n·ω 裁剪等于把判据
 * 喂成自变量，判据当场失效）。
 *
 * ## 分批 dispatch（约束显存，不改确定性）
 *
 * rays/hitInst/uvDebug 随 probeCount×raysPerProbe 线性增长（实测 4827 探针 × 1024 射线单发 ≈ 220MB，
 * 其中 uvDebug 79MB 是 shader 无条件写的纯浪费）。按 `kSurfaceBakeBatchProbes` 分批：一线程一探针、
 * 线程内串行累加 ⟹ 批边界不引入任何跨线程依赖，逐位确定性与单发等价（确定性三条推导同
 * rtgi_surface_probe 文件头；验收 = 同配置连跑两次 sha256 相同）。
 *
 * ## 门关态零对象零 Vulkan 调用（红线）
 *
 * 门 = `rtgi.surface_probes`（与阶段 1 **同一道门**，默认 false；要求 RT 设备能力，硬前置）。门关 =
 * 装配层连本类都不构造（`std::optional` + 判门在 `runRtgiSurfaceBake` 内，`runRtGt` 先例）——出厂锚
 * `224096bd…` 与三枚门关锚逐位不变由这条构造性保证；判据 = 门关冒烟日志没有 `rtgi: surface bake` 行
 * + 两个 .bin 都不生成（门关阳性锚与阶段 1 合跑一条）。
 *
 * ## 生命周期红线（AGENTS §生命周期红线）
 *
 * 本类持有 17 块 VmaBuffer + 17 枚描述符堆槽 + 1 枚 shader object（raii）。装配层必须把它声明在
 * `DeviceContext` / `Resources` **之后**、与 `rtAssembly` 同作用域（描述符引用 TLAS 设备地址 ⟹ 逆序
 * 析构才是"先毁本类、再毁它追的那枚 TLAS"）。析构次序由实现分区 `Impl` 成员声明顺序承载（shader
 * 最前 = 最后毁，先例 rtgi_surface_probe::Impl）。
 */
namespace Knodax {

/**
 * 每批 dispatch 的探针数上限（显存预算见文件头"分批"一节：1024 探针/批 ≈ 45MB 峰值，与探针总数
 * 解耦）。批间 submit+waitIdle 串行——host-mapped 的 rays buffer 必须等上一批读完才能覆写，
 * 这既是正确性（WAR）也是"分批不改确定性"的实现形态。
 */
export inline constexpr uint32_t kSurfaceBakeBatchProbes = 1024u;

/**
 * 探针集 → 烘焙射线（**RT 原点空间**；上传顺序 = 探针主序 × 每探针 raysPerProbe 条，
 * rayStride = raysPerProbe——体烘焙那边是 4R 铺底吃前缀，这里没有前缀问题，射线缓冲就是本档铺的）。
 * 方向集 = 网格烘焙**同一生成器同一顺序**（`gridGoldenRay(i)`，i 从 0）——"同一批方向、两种探针
 * 位置"是 DC 分位对照的成立前提；换任何一份方向集（分层随机/别的种子流）对照就废。
 * 🔴 原点 = `probe.pos` **逐位**（float 拷贝，零算术）：内存表已在 RT 原点空间，这里再减一次原点
 * = 射线与几何差一个平移，而读数照样"看着像对的"（文件头点名的红线错法，也是单测的阳性锚点）。
 * @param probes 阶段 1 内存探针表（或其分批切片——分批不改每条射线的字节，纯函数按切片调用）
 * @param raysPerProbe 每探针射线数（装配层传高档 = rtgiGridRaysPerProbe × kGridRayMultiplier）
 */
export inline std::vector<RtgiProbeRay> surfaceBakeRays(std::span<const SurfaceProbe> probes,
	uint32_t raysPerProbe) {
	std::vector<RtgiProbeRay> out(static_cast<size_t>(probes.size()) * raysPerProbe);
	for (size_t pr = 0; pr < probes.size(); ++pr)
		for (uint32_t i = 0; i < raysPerProbe; ++i) {
			const glm::vec3 d = gridGoldenRay(i);
			// 🔴 指定初始化（债-118：位置聚合初始化让"同类型换序"静默不红）；origin 零算术。
			out[pr * raysPerProbe + i] = RtgiProbeRay{
				.originX = probes[pr].pos.x, .originY = probes[pr].pos.y,
				.originZ = probes[pr].pos.z,
				.dirX = d.x, .dirY = d.y, .dirZ = d.z};
		}
	return out;
}

// ── 落盘契约（`rtgi_surface_probe_cells.bin`；工具侧按同一布局各自实现，互不 import）────────
//
// 头 32B + payload = count × 27 × float32（108B/探针，与 RtgiProbeGridCell 同布局——布局声明处 =
// `shaders/rtgi_probe_grid.slang`，本模块按 kGridCellFloats 与 sizeof 对账，一个字节偏移都不抄）。
// 🔴 与体探针 `rtgi_grid_cells_r{4R}.bin`（裸 payload、工具按参数推长度）的差别只有头：这边自带
// count——探针枚数是**运行期事实**（播种多少取决于场景命中），文件必须自描述。
// 小端、宿主 ABI（与仓里全部 .bin 产物同一条口径）。

/** 落盘 magic（8 字节，含末尾 NUL；消费方按前 7 字符 "KDXSPC1" 比较）。 */
export inline constexpr std::array<char, 8> kSurfaceProbeCellsMagic{
	'K', 'D', 'X', 'S', 'P', 'C', '1', '\0'};

/** 落盘格式版本（改字段/语义时 +1，消费方按它决定怎么读）。 */
export inline constexpr uint32_t kSurfaceProbeCellsVersion = 1u;

/**
 * `rtgi_surface_probe_cells.bin` 的头（32B，小端、宿主 ABI）。
 *
 * ```
 *  0  char[8]  magic        = "KDXSPC1\0"
 *  8  u32      version      = 1
 * 12  u32      count        探针数（= 阶段 1 去重后的内存表长）
 * 16  u32      cellFloats   = 27（自描述：kGridCellFloats，消费方交叉校验自己的读法）
 * 20  u32      raysPerProbe 本档射线预算（高档 = 4R；读数不写档位就是无源数字）
 * 24  u32[2]   reserved     恒 0
 * 32  payload：count × 27 float（total 形态 = 命中面 + 天空 − 被遮挡，与体探针 cells 同口径）
 * ```
 */
export struct SurfaceProbeCellsFileHeader {
	char magic[8];         ///< kSurfaceProbeCellsMagic
	uint32_t version;      ///< kSurfaceProbeCellsVersion
	uint32_t count;        ///< 探针数
	uint32_t cellFloats;   ///< kGridCellFloats = 27
	uint32_t raysPerProbe; ///< 本档射线数
	uint32_t reserved[2];  ///< 恒 0
};
static_assert(sizeof(SurfaceProbeCellsFileHeader) == 32,
	"rtgi_surface_probe_cells.bin 的头必须恰好 32 字节（工具侧按它读）");

/** 一条 cell 记录的字节数（27 × float32；与生成物对账——布局漂了这条 static_assert 编不过）。 */
export inline constexpr uint32_t kSurfaceProbeCellsRecordBytes
	= kGridCellFloats * static_cast<uint32_t>(sizeof(float));
static_assert(kSurfaceProbeCellsRecordBytes == sizeof(RtgiProbeGridCell),
	"cells 记录必须与 RtgiProbeGridCell 同尺寸（声明处 = shaders/rtgi_probe_grid.slang）");

/**
 * 组装 `rtgi_surface_probe_cells.bin` 的完整字节（头 + payload 原样转存）。
 * 前提 = `cells.size()` 是 `kGridCellFloats` 的整数倍——读回侧构造性成立（每探针恰好一条
 * RtgiProbeGridCell = 27 float，尺寸全走 sizeof 推），本函数不取整也不静默丢尾：count 按整除算，
 * 前提破了 payload 对账会在 decode 的反向用例里当场响。
 * @param cells 读回的 SH 系数（探针主序 × 27 float）
 * @param raysPerProbe 本档射线数（进头，读数绑档位）
 * @return 文件字节（空表 = 只有 32B 头——"跑过但一个系数没有"与"没跑"在文件上必须可区分；
 *         本模块 run 拒空输入，这条边界只为编解码函数自身的完备性留）
 */
export inline std::vector<std::byte> encodeSurfaceProbeCellsFile(std::span<const float> cells,
	uint32_t raysPerProbe) {
	SurfaceProbeCellsFileHeader header{};
	std::memcpy(header.magic, kSurfaceProbeCellsMagic.data(), kSurfaceProbeCellsMagic.size());
	header.version = kSurfaceProbeCellsVersion;
	header.count = static_cast<uint32_t>(cells.size() / kGridCellFloats);
	header.cellFloats = kGridCellFloats;
	header.raysPerProbe = raysPerProbe;
	// header.reserved 已由 `SurfaceProbeCellsFileHeader header{}` 值初始化归零（数组不可赋值）。
	std::vector<std::byte> out(sizeof(header) + cells.size() * sizeof(float));
	std::memcpy(out.data(), &header, sizeof(header));
	if (!cells.empty())
		std::memcpy(out.data() + sizeof(header), cells.data(), cells.size() * sizeof(float));
	return out;
}

/** 解析结果（encode 的往返对账对象；磁盘内容不可信的读入守卫输出形态）。 */
export struct SurfaceProbeCellsFile {
	uint32_t count = 0;         ///< 头声明的探针数（decode 已交叉校验 = cells.size()/27）
	uint32_t raysPerProbe = 0;  ///< 本档射线数
	std::vector<float> cells;   ///< payload（探针主序 × 27 float）
};

/**
 * 解析 `rtgi_surface_probe_cells.bin`（**读入守卫**：逐字段校验，任一不符 = nullopt，调用方当
 * "文件坏了/不是这一版"处理，不许静默读到错位字节）。校验：长度 ≥ 32；magic；version；
 * cellFloats == 27；count·108 == 文件长 − 32；reserved 全 0（先例 decodeSurfaceProbeFile）。
 */
export inline std::optional<SurfaceProbeCellsFile> decodeSurfaceProbeCellsFile(
	std::span<const std::byte> bytes) {
	if (bytes.size() < sizeof(SurfaceProbeCellsFileHeader))
		return std::nullopt;
	SurfaceProbeCellsFileHeader header{};
	std::memcpy(&header, bytes.data(), sizeof(header));
	if (std::memcmp(header.magic, kSurfaceProbeCellsMagic.data(), 8) != 0
		|| header.version != kSurfaceProbeCellsVersion
		|| header.cellFloats != kGridCellFloats
		|| (header.reserved[0] | header.reserved[1]) != 0u)
		return std::nullopt;
	const size_t payload = bytes.size() - sizeof(SurfaceProbeCellsFileHeader);
	if (payload % kSurfaceProbeCellsRecordBytes != 0u
		|| payload / kSurfaceProbeCellsRecordBytes != header.count)
		return std::nullopt;
	SurfaceProbeCellsFile out;
	out.count = header.count;
	out.raysPerProbe = header.raysPerProbe;
	out.cells.resize(payload / sizeof(float));
	if (payload > 0u)
		std::memcpy(out.cells.data(), bytes.data() + sizeof(header), payload);
	return out;
}

/**
 * 一次表面烘焙的全部输入（全纯类型，零 Vulkan 句柄——接口 unit 因此不 import kdxvk）。
 * 形态照 `RtgiSurfaceProbeInput`/`RtgiBakeInput`；🔴 `rtOrigin` **只**用于湿面锚定偏移
 * （见下）：cells 文件不含坐标、射线原点仍已在 RT 原点空间逐位照抄，不许拿它再减一次射线原点。
 */
export struct RtgiSurfaceBakeInput {
	/** TLAS 设备地址（= `RtAssembly::tlasDeviceAddress()`；0 = 未建，`run` 直接拒）。 */
	uint64_t tlasAddress = 0;
	/** TLAS 背身字节（= `RtAssembly::tlasSize()`，AS 描述符 `pAddressRange.size`）。 */
	uint64_t tlasSize = 0;
	/** TLAS 实例数（三张逐实例表长度必须等于它；命中越界判据上界）。 */
	uint32_t instanceCount = 0;
	/** instanceIndex → 静态派生材质表（与体烘焙同一份；A3c）。 */
	std::vector<RtgiProbeGridColor> instanceColors;
	/** 逐实例几何访问表（命中处读 UV 的唯一来源；与体烘焙 M1 同一份——地址口径教训在那边）。 */
	std::vector<RtgiInstanceGeometry> instanceGeometries;
	/** 逐实例 MASK 判定输入（alpha-test 与体烘焙同语义、同 shader；本 pass 不落对拍账）。 */
	std::vector<RtgiInstanceMask> instanceMasks;
	/**
	 * 🔴 阶段 1 的**内存**探针表（RT 原点空间，`RtgiSurfaceProbe::probes()` 的拷贝）。从 .bin 读回
	 * = 第二个真相源（文件头）；空表 = 输入非法（`run` 拒——显式开的门不许静默降级成"没烘"）。
	 */
	std::vector<SurfaceProbe> probes;
	/** 每探针射线数（装配层传高档 = rtgiGridRaysPerProbe × kGridRayMultiplier；0 或 > 2^20 拒）。 */
	uint32_t raysPerProbe = 0;
	/** 射线远界（= `Camera::farPlane`，米；与刀 4 探针同源）。 */
	float tMax = 0.0f;
	/** 环境 HDR 路径（债-172 天空回落表的输入；空 = 输入非法，同体烘焙口径——不许静默退全黑）。 */
	std::string skyHdrPath;
	/**
	 * 环境强度（= `SceneEnv.intensity`；建天空表时经 `scaleSkyTableRadiance` 乘一次进
	 * 辐亮度，与体/镜面烘焙同一口径）。缺省 **0** = `SceneEnv::intensity` 成员默认（无环境），
	 * 与 `RtgiBakeInput::envIntensity` 同口径——漏传时不会静默按 1.0 渲染。
	 */
	float envIntensity = 0.0f;
	/** RT 原点（= `RtAssembly::rtOrigin()`；**只**喂 `rtgiProbeGridWetRecord` 的锚定差）。 */
	glm::dvec3 rtOrigin{0.0, 0.0, 0.0};
	/** A3c 收尾：命中面湿面参数快照（与体烘焙 / 实时链同一份 WetTuning/SsrTuning/场景半径/锚）。 */
	RtgiWetBakeParams wetBake;
};

/**
 * 启动期一次性表面探针 SH9 烘焙。门关 = 装配层根本不构造（`std::optional` 恒空，runRtGt 先例）。
 *
 * 用法（装配层）：门开、`buildTlas` 之后且**在 `runRtgiSurfaceProbe` 之后**（读它的内存表——时序
 * 契约就这一条），构造本类（只存引用）→ `run(input)`（自带分批 submit + waitIdle + 落盘 + 汇总行）。
 * 析构只做销毁。
 */
export class RtgiSurfaceBake {
  public:
	/**
	 * 只存引用与门位，**不碰设备**（门关态零 Vulkan 调用的落点）。
	 * @param device 设备层（raii device、图形队列与命令池经它取；门位 `rtgiEnabled()`）
	 * @param resources 资源层（VMA 分配器 + descriptor heap + compute 访问日志经它取）
	 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_bake.cppm::RtgiBake` 的构造刻意平行（同一套装
	 * 配的两条路径）；合并会跨模块改接口面，理由见 `rtgi_surface_bake_gpu.cppm` 头注释。
	 */
	RtgiSurfaceBake(Knodax::DeviceContext& device, Knodax::Resources& resources);
	/** 销毁 buffer / shader object（描述符槽随 Resources 生命周期，本类不归还）。
	 * @parallel_group rtgi_surface_mirror —— 与 `RtgiBake` 的析构刻意平行。 */
	~RtgiSurfaceBake();

	/** 禁拷贝：持有独占 GPU buffer 与 raii shader object。
	 * @parallel_group rtgi_surface_mirror —— 与 `RtgiBake` 的禁拷贝声明刻意平行。 */
	RtgiSurfaceBake(const RtgiSurfaceBake&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtgiSurfaceBake& operator=(const RtgiSurfaceBake&) = delete;

	/**
	 * 跑一次完整烘焙（分批）：逐批「CPU 生成射线 → 上传 → dispatch → 读回」→ 天空定位哨兵对账 →
	 * 坏形态出声 → 落盘 → 汇总行。
	 * @param input TLAS + 内存探针表 + 三张逐实例表 + 射线预算（见 `RtgiSurfaceBakeInput`）
	 * @return 成功 = 已落盘并打完汇总；Error = 门关 / 输入非法 / 天空定位哨兵非 0 / 分配或提交失败
	 */
	[[nodiscard]] std::expected<void, Error> run(const RtgiSurfaceBakeInput& input);

	/**
	 * 上一次 `run` 读回的**内存 SH9 cells**（阶段 3 消费端建查找表的唯一输入——🔴 不许从
	 * `rtgi_surface_probe_cells.bin` 读回：文件是判据载体，内存表才是真相源，读回 = 给同一个
	 * 事实开第二条访问路径，AGENTS 哲学第 1 条；`RtgiSurfaceProbe::probes()` 同一条红线）。
	 * @return 探针主序 × 27 float 展平表（长度 = 探针数 × kGridCellFloats；未跑 = 空）。
	 *   span 不拥有元素，本对象析构后失效（装配层保证同作用域且本对象后析构）
	 */
	[[nodiscard]] std::span<const float> cells() const;

  private:
	/** 全部成员（buffer、槽号、shader object）住实现分区（接口 unit 不含 Vulkan 类型）。 */
	struct Impl;
	/** 实现分区容器（不完整类型 + 出线构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

}  // namespace Knodax
