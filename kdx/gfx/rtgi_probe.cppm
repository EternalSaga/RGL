module;
// GMF 只放第三方头（STL 走 import kdxstd，Vulkan 类型一个都不出现在本接口里——先例 rt_assembly）。
// 这里曾有两行 `#include <array>` / `<cstdint>`：kdxstd 已导出 `std::array` 与 `std::uint8_t`，
// GMF 里的 STL 头对本模块 purview 可见但**不导出**，留着只会骗过 style-check 之外的读者。
#include <glm/glm.hpp>   // glm::dvec3 / glm::vec3（相机基与射线的探针自有类型，非 Vulkan）
export module rtgi_probe;

import kdxstd;
import vk_device;
import vk_resources;
import vkerror;
// 接口面（probeRayAt / analyzeProbeHits）直接以这两个类型作参数/返回值，故 **export import**
// ——先例 `gpu_cull.cppm`：消费者不必再单独 import 生成物模块。
export import rtgi_probe_types_generated;  // RtgiProbeRay / RtgiProbeHit（布局两侧同源）

/**
 * rtgi_probe —— 引擎里**第一个真的追射线**的 pass：启动期跑一次的 ray query 命中探针
 * （RTGI 批 2 刀 4，kdxgfx）。范围改判成"启动期一次性"的理由 → `git:docs/rtgi批2_场景TLAS.md` §1.7.1。
 *
 * ## 它证明什么（批 1/2/3 到今天才第一次能问的问题）
 *
 * 批 1 建了 1591 枚 BLAS、刀 3 把它们接成 1591 实例的 TLAS，但**没有任何代码追过一条射线**——
 * "RT 在引擎里跑通"此前只到"数据在 GPU 里躺着"。本模块就是第一次真的打：从配置的相机生成逐像素
 * 主射线，追刀 3 那枚 TLAS，把**命中事实**（instanceIndex / primitiveIndex / 距离）写回 buffer，
 * 落两张 PPM + 一份原始命中/射线，并打一行可归因的汇总。**输出的是命中事实，不是颜色**
 * （`docs/rtgi_plan.md` §8 末「路由无关签名规矩」）。
 *
 * ## 为什么是消费者新模块，而不是往 rt_assembly 里加
 *
 * 探针**消费** TLAS（读它的设备地址、绑它、追它），不是 TLAS 装配的一部分。塞进 rt_assembly 会把
 * "装配加速结构"和"追加速结构"两件事焊在一个类里，而它们的判据完全不同（前者判排布/析构次序，
 * 后者判命中/闭式）。先例 = 每个图外 compute 消费者各一个模块（izb_shadow / evssm_shadow）。
 *
 * ## 为什么"启动期一次性"而不是每帧（§1.7.1 改判）
 *
 * 每帧图外 compute 是第 5 条在册图外工作（`kOffGraphWorkCount = 4` 硬编码），要同时改四处、漏一处
 * 形态各不相同；而 `RgPassKind` 至今没有 compute 档，compute 进不了图的 pass 声明面。把这些集成
 * 风险放在"验证 RT 到底打不打得中"之前，是拿最贵的风险换最小的收益。启动期一次性有现成先例
 * （env_prefilter / mip_gen：启动期 compute、自带 CB、随提交 waitIdle）。**每帧化留给刀 4b**。
 *
 * ## 🔴 射线与 TLAS 同在 **RT 原点空间**（债-164，2026-11-02 改判）
 *
 * 此前 TLAS 实例矩阵取 `Transform::absolute`（绝对 float32 空间），射线也就"自己按绝对空间
 * 造"——那是**两条空间各走各的**：世界坐标一大，同一个三角形光栅画得准、射线打不准，而画面
 * 主体看着正常。现在 `buildTlas` 把实例矩阵经 `toRelative(absolute, rtOrigin)` 搬进 RT 原点
 * 空间（原点 = 构建时刻的相机位置），**射线也减同一个原点**：装配层调
 * `coordinate_rebase::toRelative` 把 eye/target 交给本模块，本模块自己不做任何原点加法/减法。
 * 探针与 GT 两条派发路径吃**同一份**相对化结果，对拍的前提（同一批射线）才继续成立。
 *
 * ⚠ `RtgiProbeInput::rtOrigin` 只用于**闭式判据**（地面 y = 0 在绝对层），不是射线的坐标系；
 * 把它从射线里减掉第二次 = 射线与几何差一个原点，而画面/命中统计照样"看着像对的"。
 *
 * ## 读回与落盘照抄 IzbShadow（recordDumpCopy → drainReadback → dumpMaskPpm）
 *
 * 全项目唯一一份"图外 compute 写 → staging 拷贝 → host 读 → 自己 `fopen` 落盘"的完整先例，
 * **零图改动、零 G-buffer 契约改动、零出厂锚风险**。🔴 不走 G-buffer 直读通道（那张表就是 G-buffer 契约），
 * 不走 `/shot?attachment=`（compute 写的 buffer 不是 RT 附件）。与 IzbShadow 的唯一差别：本探针
 * 是启动期一次性，dispatch 与读回之间隔一次 `submitCmdBufferAndWait`（waitIdle 已过、映射可直接读），
 * 不需要 IzbShadow 那套"下一帧 drain"的帧奇偶（那是每帧路径为不阻塞帧循环才有的）。
 *
 * ## 门关态零 Vulkan 调用（红线）
 *
 * 构造只存引用与门位；buffer、描述符槽、shader object、命令缓冲全部**惰性**到 `run()` 才创建。
 * 🔴 门必须在**创建期**：门关时装配层根本不调 `run()`（不建 shader object、不领 heap 槽、不 dispatch），
 * 不是运行时旁路——运行时分支挡不住 slang 的浮点重排（`ssrEnabled` 同族理由）。
 *
 * ## 生命周期红线（AGENTS §生命周期红线）
 *
 * 本类持有 3 块 VmaBuffer + 3 枚描述符堆槽 + 1 枚 shader object（raii）。装配层必须把它声明在
 * `DeviceContext` / `Resources` **之后**、与 `rtAssembly` 同作用域——放进更内层的局部块 = 块尾析构
 * = GPU 侧引用已释放的 VA。析构次序（buffer 先于 allocator/device）由实现分区 `Impl` 成员声明顺序承载。
 */

namespace Knodax {

/**
 * 探针网格的**固定分辨率常数**（不是渲染分辨率——探针是调试面，与出厂画面无关，动它不动任何锚）。
 *
 * 🔴 为什么写死而不是吃 render extent：闭式判据（中心像素命中距离 = 相机到 y=0 平面）要一个**两侧
 * 都认得的中心像素下标**，写死 ⟹ 单测能钉死中心下标、门开冒烟与闭式对拍用同一个数。400×225 = 16:9
 * 与出厂取景同调（相机按 16:9 摆的），90000 条射线一次 waitIdle 量级毫秒，启动期可接受。
 */
export inline constexpr uint32_t kProbeWidth = 400;
export inline constexpr uint32_t kProbeHeight = 225;

/** 中心像素下标（闭式判据读的就是这一格；🔴 单测与冒烟共用，别在别处重算 `width/2`）。 */
export inline constexpr uint32_t kProbeCenterX = kProbeWidth / 2u;
export inline constexpr uint32_t kProbeCenterY = kProbeHeight / 2u;

/**
 * 一次探针运行的全部输入（全纯类型，零 Vulkan 句柄——接口 unit 因此不 import kdxvk）。
 *
 * 刻意不含 TLAS 句柄本体，只含它的**设备地址 + 背身字节**：探针经 descriptor heap 的 AS 描述符
 * 消费 TLAS，而描述符填的就是设备地址（`pAddressRange.pAddress`），拿不到也不需要 `VkAccelerationStructureKHR`。
 */
export struct RtgiProbeInput {
	/** TLAS 设备地址（= `RtAssembly::tlasDeviceAddress()`；0 = 未建，`run` 直接拒）。 */
	uint64_t tlasAddress = 0;
	/** TLAS 背身字节（= `RtAssembly::tlasSize()`，AS 描述符 `pAddressRange.size`）。 */
	uint64_t tlasSize = 0;
	/** 相机眼点（**RT 原点空间**：= `toRelative(Camera::position, rtOrigin)`；见类注释"空间"一节）。 */
	glm::dvec3 eye{0.0, 0.0, 0.0};
	/** 相机注视点（**RT 原点空间**；forward = normalize(target − eye)）。 */
	glm::dvec3 target{0.0, 0.0, 0.0};
	/** 竖向视场角（弧度，= `Camera::fov`；GLM_FORCE_RADIANS 下配置加载期已手动换算过）。 */
	float fovRadians = 0.0f;
	/** 射线远界（= `Camera::farPlane`，米）。 */
	float tMax = 0.0f;
	/**
	 * TLAS 实例数（= `RtAssembly::tlasWorldMatrices().size()`）。探针用它判"命中的 instanceIndex
	 * 越出实例数组"——决定 A 的稠密排布被破坏时（排布/地址接错），命中会报出 ≥ 本上界的下标。
	 */
	uint32_t instanceCount = 0;
	/**
	 * **RT 原点**（= `RtAssembly::rtOrigin()`；本输入的 eye/target 与 TLAS 都住这个空间）。
	 *
	 * 🔴 本字段**不进射线**（射线用的 eye 已经是相对值），只喂**闭式判据**：判据的地面平面
	 * 是**绝对层** y = 0，而命中的 `distanceT` 沿同一条方向量、平移不变 ⟹ 用
	 * `eye.y + rtOrigin.y`（绝对 eyeY）套 `probePlaneDistance` 仍然正确。少了它，相对 eyeY
	 * 会是 ~0（原点就在相机上）⟹ 闭式那一支退化成"不适用"，而汇总行照样能打完。
	 */
	glm::dvec3 rtOrigin{0.0, 0.0, 0.0};
	/** 探针网格宽高（默认 = 上面的固定常数；测试可注入小网格）。 */
	uint32_t width = kProbeWidth;
	uint32_t height = kProbeHeight;
};

/**
 * 相机射线基（lookAt 口径，纯函数产物；🔴 与 `cameraView` 的 lookAt 同式，见 `probeRayBasis`）。
 *
 * forward/right/up 是**单位正交**基；right/up 的滚转（roll）只影响 PPM 的朝向，不影响中心像素的
 * 闭式距离（中心像素 dir = forward，与 roll 无关），故本基取世界 up = +Y 构造即可，不必复刻光栅的 up。
 */
export struct ProbeRayBasis {
	glm::vec3 forward{0.0f, 0.0f, -1.0f};  ///< 视线方向（单位）
	glm::vec3 right{1.0f, 0.0f, 0.0f};     ///< 屏幕右（单位）
	glm::vec3 up{0.0f, 1.0f, 0.0f};        ///< 屏幕上（单位）
	float tanHalfX = 0.0f;                 ///< 横向半视场切线 = tanHalfY · aspect
	float tanHalfY = 0.0f;                 ///< 竖向半视场切线 = tan(fov/2)
};

/**
 * 从 eye/target + 竖向 fov + 宽高比算射线基（**纯函数**，零设备，lookAt 口径）。
 *
 * forward = normalize(target − eye)（🔴 减法和归一化都在 double 域，只在落 vec3 时收窄——同
 * `cameraAimAt` 债-151 那条域约定：eye/target 是同一空间的两个点，先各自收窄再相减 = 用
 * ULP 0.0625m 的格子量一个几米长的差向量）。两个点可以都在绝对层、也可以都在 RT 原点空间
 * ——本函数只要求**同空间**（平移不改变方向）。right = normalize(cross(forward, worldUp))，
 * up = cross(right, forward)。
 * worldUp 取 +Y；forward 恰与 +Y 平行（正俯视）时 cross 退化——探针相机不会正俯视，且退化会由
 * normalize(0) 出 NaN，被 `probeRayBasis` 的调用方（run）在生成射线上暴露成全 NaN，不会静默。
 *
 * @param eye      相机眼点（绝对层）
 * @param target   相机注视点（绝对层）
 * @param fovRadians 竖向视场角（弧度）
 * @param aspect   宽高比（width / height）
 * @return 射线基（forward/right/up 单位正交 + 两向半视场切线）
 */
export inline ProbeRayBasis probeRayBasis(const glm::dvec3& eye, const glm::dvec3& target,
	float fovRadians, float aspect) {
	const glm::dvec3 f = target - eye;  // double 域相减（域约定见函数头）
	const double len = glm::length(f);
	ProbeRayBasis basis{};
	if (len <= 1e-9)
		return basis;  // eye≈target 退化：返回默认基（run 侧的闭式判据会因距离异常而响，不静默）
	basis.forward = glm::normalize(glm::vec3(f));  // 唯一一次收窄在结果侧（差向量本身不经 float）
	const glm::vec3 worldUp(0.0f, 1.0f, 0.0f);
	basis.right = glm::normalize(glm::cross(basis.forward, worldUp));
	basis.up = glm::cross(basis.right, basis.forward);
	basis.tanHalfY = std::tan(fovRadians * 0.5f);
	basis.tanHalfX = basis.tanHalfY * aspect;
	return basis;
}

/**
 * 像素 (x, y) 的主射线（**纯函数**，射线空间 = 入参 eye 所在空间；origin = eye、dir 归一化）。
 *
 * ndc 口径 = 引擎负 viewport 那条（framebuffer 行 0 = 顶 = ndc.y +1，同 `izb_create.comp.slang`
 * 的 `1 - uv*2`）：ndcX = (x+0.5)/width·2 − 1，ndcY = 1 − (y+0.5)/height·2。
 * dir = normalize(forward + right·(ndcX·tanHalfX) + up·(ndcY·tanHalfY))。
 * 🔴 中心像素（ndc≈0）的 dir ≈ forward，其到地面平面的距离就是闭式判据的期望值
 * （`probePlaneDistance` 吃绝对层 eyeY，理由见 `RtgiProbeInput::rtOrigin`）。
 *
 * @param basis  射线基
 * @param eye    射线原点（**RT 原点空间**，直接落 float 进 buffer——buffer 是 float，收窄在这里是布局必需）
 * @param x,y    像素下标
 * @param width,height 网格尺寸
 * @return 一条射线（origin + 归一化 dir）
 */
export inline RtgiProbeRay probeRayAt(const ProbeRayBasis& basis, const glm::dvec3& eye,
	uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
	const float ndcX = (static_cast<float>(x) + 0.5f) / static_cast<float>(width) * 2.0f - 1.0f;
	const float ndcY = 1.0f - (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * 2.0f;
	const glm::vec3 dir = glm::normalize(basis.forward + basis.right * (ndcX * basis.tanHalfX)
		+ basis.up * (ndcY * basis.tanHalfY));
	return RtgiProbeRay{
		.originX = static_cast<float>(eye.x), .originY = static_cast<float>(eye.y),
		.originZ = static_cast<float>(eye.z),
		.dirX = dir.x, .dirY = dir.y, .dirZ = dir.z,
	};
}

/**
 * 闭式：沿归一化 dir 从 eyeY 到 **y = 0 平面**的距离（中心像素判据的期望值来源）。
 *
 * 🔴 期望值出处 = 相机配置 + 地面平面的解析式，**不取引擎输出**。地面顶面 y=0 是
 * `qa/configs/proc_scene/scene.lua` 里 scale=24 / 中心 y=−12 的闭式结果（24 的立方体中心压到
 * y=−12 ⟹ 顶面 −12+12 = 0），不是抄来的数。
 * @param eyeY 射线原点的 y（米）
 * @param dirY 射线方向的 y 分量（归一化后）
 * @return 距离（eyeY 与地面相交且朝下时 > 0）；nullopt = 射线不朝地面（dirY ≥ 0 或已在地下）
 */
export inline std::optional<float> probePlaneDistance(double eyeY, float dirY) {
	if (dirY >= -1e-6f)
		return std::nullopt;  // 不朝下（或近平行）：主射线不会打到 y=0 地面（天空方向）
	const float t = static_cast<float>(-eyeY / static_cast<double>(dirY));
	if (t <= 0.0f)
		return std::nullopt;  // 地面在射线反方向（相机在地下）：无正向交点
	return t;
}

/**
 * 读一个文件的逐字节内容（落盘判据要用）。
 *
 * 🔴 定义在**实现分区**、接口只声明：本接口 unit 的 GMF 只有第三方头，把 stdio/filesystem 拖进来
 * 会让每个 importer 多背一条不该背的编译前置（AGENTS「假边会让慢模块进入本不该等它的编译前置」）。
 *
 * @param path 路径（相对 CWD）
 * @return 文件**不存在** → `std::nullopt`；存在 → 内容（**空文件是空 vector，不是 nullopt**——
 *         调用方要把"没有可比对象"与"存在但为空"分开，后者是上次写崩的现场，得重刷）
 */
export [[nodiscard]] std::optional<std::vector<std::byte>> readFileBytes(const char* path);

/**
 * 🔴 **内容变了才换文件**：写临时 → 与已有的逐字节比 → 相同则删临时，不同则同目录 rename 替换。
 *
 * 存在的理由 = 探针门开态每次启动都落 4 个文件，而重复启动内容逐字节相同。
 * owner 明确**否掉了"另开一个调试键"**：一个连设计者都答不上来"默认该开还是该关"的键，
 * 就是未来的错案（你会拿一张不知道是新是旧的图去下结论）。
 * 也**不用"哈希输入、输入没变就跳过"**：那个哈希必须列全能改变输出的每一样东西
 * （场景 / 相机 / 分辨率 / 预设 / **探针 shader 自己的二进制**），漏一项就给出**一张看起来很新的
 * 过期命中图**——比输出就不用列清单，比较对象本身就是全部输入的函数。
 * 完整因果 → `git:docs/rtgi批2_场景TLAS.md` §1.8。
 *
 * @param path 目标路径（相对 CWD）
 * @param bytes 本次要写的内容
 * @param[out] changed 是否真的换了文件（`false` = 内容相同、旧文件原样保留、**mtime 不动**）
 * @return true = 成功（**含"内容相同、未换"这一支**）；false = IO 失败（调用方出声）
 */
export bool writeIfChanged(const char* path, std::span<const std::byte> bytes, bool& changed);

/**
 * "命中点落在地面平面附近"的判定带宽（米）：中心像素的命中点 y 落进 ±本带宽时，汇总行把
 * "闭式对拍适用"标出来（**信息位**，不是 WARN 判据——见 `logProbeSummary` 头注释：y=0 是
 * proc_scene 的地面事实，WARN 不硬编码场景事实）。
 */
export inline constexpr float kProbePlaneBand = 0.5f;

/** 逐像素"GPU 距离 = y=0 平面闭式"的相符容差（米）：planeMatch 计数的判据带宽。 */
export inline constexpr float kProbePlaneMatchTol = 0.05f;

/** 一次 run 的统计量（汇总行与 WARN 的输入；命中事实的 CPU 聚合，不持 GPU 资源）。 */
export struct ProbeStats {
	uint32_t total = 0;
	uint32_t hits = 0;                       ///< 命中像素数（非平凡性判据的分子）
	uint32_t misses = 0;                     ///< miss 像素数
	uint32_t outOfRange = 0;                 ///< 命中 instanceIndex ≥ TLAS 实例数的像素数（🔴 恒应为 0）
	uint32_t planeMatches = 0;               ///< GPU 距离与 y=0 平面闭式相符（±kProbePlaneMatchTol）的像素数
	uint32_t planeMatchDistinct = 0;         ///< 上述像素里不同的 instanceIndex 个数（🔴 应只有地面那一种）
	std::map<uint32_t, uint32_t> histogram;  ///< instanceIndex → 像素数（std::map 有序 = 打印确定性）
	uint32_t topIndex = 0xFFFFFFFFu;         ///< 占像素最多的 instanceIndex（proc_scene = 地面）
	uint32_t topCount = 0;                   ///< 它占的像素数
	uint32_t centerInstance = 0xFFFFFFFFu;   ///< 中心像素命中的 instanceIndex（miss = 哨兵）
	float centerMeasured = 0.0f;             ///< 中心像素 GPU 命中距离（米）
	float centerExpected = 0.0f;             ///< 中心像素沿**同一条射线**到 y=0 平面的闭式距离
	bool centerExpectedValid = false;        ///< 中心射线是否朝地面（不朝地面 = 闭式不适用）
	bool centerNearPlane = false;            ///< 中心命中点是否落在 y=0 附近（信息位：画的是不是地面）
};

/**
 * 单像素判据（**纯函数**）：GPU 报的命中距离是否等于"这条射线到 y=0 平面的闭式距离"。
 * 两个独立实现（GPU 追射 vs CPU 解析式）对上才算数；射线不朝地面（闭式不适用）时恒 false。
 */
export inline bool probePixelMatchesPlane(const RtgiProbeHit& hit, const RtgiProbeRay& ray,
	double eyeY) {
	const auto t = probePlaneDistance(eyeY, ray.dirY);
	return t.has_value() && std::abs(hit.distanceT - *t) <= kProbePlaneMatchTol;
}

/**
 * 逐像素聚合（`analyzeProbeHits` 的第一段，**纯函数**）：命中/未命中、instanceIndex 直方图、
 * 越界计数、planeMatch 计数，以及"占像素最多的实例"（std::map 升序 + 严格大于 ⟹ 同计数取
 * **最小下标**，读数确定性）。
 * @param io  累加目标（`total` 由调用方先填；本函数只写 hits / misses / outOfRange / planeMatch
 *   计数 / histogram / top 三项）
 */
export inline void accumulateProbeHits(const std::vector<RtgiProbeHit>& hits,
	const std::vector<RtgiProbeRay>& rays, double eyeY, uint32_t instanceCount, ProbeStats& io) {
	std::map<uint32_t, uint8_t> planeMatchIdx;  // 相符像素的 instanceIndex 集合（set 语义）
	for (size_t i = 0; i < hits.size(); ++i) {
		const auto& h = hits[i];
		if (h.hitKind != 1u) {
			++io.misses;
			continue;
		}
		++io.hits;
		++io.histogram[h.instanceIndex];
		if (h.instanceIndex >= instanceCount)
			++io.outOfRange;  // 🔴 命中了下标越界的实例 = 排布/地址接错（决定 A 的稠密性被破坏）
		if (i < rays.size() && probePixelMatchesPlane(h, rays[i], eyeY)) {
			++io.planeMatches;
			planeMatchIdx[h.instanceIndex] = 1u;
		}
	}
	io.planeMatchDistinct = static_cast<uint32_t>(planeMatchIdx.size());
	for (const auto& [idx, count] : io.histogram)
		if (count > io.topCount) {
			io.topCount = count;
			io.topIndex = idx;
		}
}

/**
 * 中心像素那一格的读数（`analyzeProbeHits` 的第二段，**纯函数**）：命中了谁 / GPU 距离 /
 * 沿**同一条中心射线**到 y=0 的闭式距离 / 命中点是否落在地面平面附近。
 * 🔴 闭式那一路与命中事实相互独立——两者都是"中心像素该是什么"的两个说法，对不上就是坏了。
 */
export inline void fillProbeCenterStats(ProbeStats& io, const std::vector<RtgiProbeHit>& hits,
	const std::vector<RtgiProbeRay>& rays, uint32_t centerIdx, double eyeY) {
	if (centerIdx < hits.size() && hits[centerIdx].hitKind == 1u) {
		const auto& hc = hits[centerIdx];
		io.centerInstance = hc.instanceIndex;
		io.centerMeasured = hc.distanceT;
		// 命中点 y = eye.y + measured·dirY（dir 归一化 ⟹ measured 就是米）。落在 y=0 附近
		// ⟹ 中心像素画的是地面平面（proc_scene 的中心其实被中间那枚球挡着，本位如实标 false）。
		const float dirY = centerIdx < rays.size() ? rays[centerIdx].dirY : 0.0f;
		io.centerNearPlane = std::abs(static_cast<float>(eyeY) + hc.distanceT * dirY) < kProbePlaneBand;
	}
	if (centerIdx >= rays.size())
		return;
	if (const auto t = probePlaneDistance(eyeY, rays[centerIdx].dirY); t.has_value()) {
		io.centerExpected = *t;
		io.centerExpectedValid = true;
	}
}

/**
 * 读回的命中 + 生成时的射线 → 统计 + 闭式对拍（**纯函数**，判据住在 `tests/test_rtgi_probe.cppm`）。
 *
 * 🔴 期望值出处 = `probePlaneDistance`（相机配置 + 地面平面 y=0 的解析式，从**CPU 自己生成的那条
 * 射线**的 dirY 算），不取引擎输出当期望值。GPU 那份是"射线打到了什么"，CPU 这份是"这条射线该在
 * 多远碰到 y=0"——两个独立实现，对上才算数。planeMatch 计数 = "距离与'该像素画的是哪个面'自洽"
 * 的机器读数（§1.7.4 判据 3 的逐像素形态）：相符的像素应当**全是地面**。
 * @param hits  读回的命中数组（长度 = total）
 * @param rays  生成时的射线数组（与 hits 同长同序——planeMatch 要逐像素的 dirY）
 * @param centerIdx 中心像素下标（= (height/2)·width + width/2）
 * @param eyeY  射线原点的**绝对层** y（= 相对 eye.y + `RtgiProbeInput::rtOrigin.y`；判据的地面
 *              y = 0 是绝对层事实，见 `RtgiProbeInput::rtOrigin`）
 * @param instanceCount TLAS 实例数（越界判据的上界）
 */
export inline ProbeStats analyzeProbeHits(const std::vector<RtgiProbeHit>& hits,
	const std::vector<RtgiProbeRay>& rays, uint32_t centerIdx, double eyeY,
	uint32_t instanceCount) {
	ProbeStats s;
	s.total = static_cast<uint32_t>(hits.size());
	accumulateProbeHits(hits, rays, eyeY, instanceCount, s);
	fillProbeCenterStats(s, hits, rays, centerIdx, eyeY);
	return s;
}
/**
 * instanceIndex → 调试颜色（**纯函数**，PPM 目检用；两通道分开出图，本函数管"谁"这一通道）。
 *
 * miss → 纯黑（0,0,0）；命中 → 12 色定长调色板按 index 取模。🔴 前 9 色两两不同是判据载体的可用性：
 * proc_scene 恰好 9 个 objectSlot（1 地面 + 2 墙 + 3 盒 + 3 球），前 9 色互异才能一眼数出"打了几个
 * 不同实例"。miss 取黑而调色板不含黑，保证"没打中"与"打中了某个黑实例"不会混。
 * @param instanceIndex TLAS 实例数组下标（= objectSlot）
 * @param hit           是否命中（false = miss）
 * @return rgb 三字节
 */
export inline std::array<uint8_t, 3> probeInstanceColor(uint32_t instanceIndex, bool hit) {
	if (!hit)
		return {0, 0, 0};
	static constexpr std::array<std::array<uint8_t, 3>, 12> kPalette{{
		{220, 60, 60}, {60, 200, 60}, {60, 90, 230}, {230, 200, 50},
		{200, 80, 200}, {60, 200, 200}, {240, 130, 40}, {130, 240, 130},
		{130, 130, 240}, {200, 200, 90}, {90, 200, 130}, {240, 90, 160},
	}};
	return kPalette[instanceIndex % kPalette.size()];
}

/**
 * 命中距离 → 灰度（**纯函数**，PPM 目检用；"多远"这一通道，与 instanceIndex 通道分开）。
 *
 * miss → 白（255）；命中 → 距离线性映射到 [0,255]（近=黑、远=白，`kProbeDepthWindow` 米封顶）。
 * 🔴 单调性是判据（"距离灰度是不是近深远浅"），窗口取 12m 覆盖 proc_scene 相机到地面的量级
 * （中心像素闭式 ≈ 6.5m）。窗口外的远处饱和到白，不影响"地面比物体近"这一可读性。
 * @param distanceT 命中距离（米）
 * @param hit       是否命中
 * @return 灰度字节
 */
export inline uint8_t probeDistanceGray(float distanceT, bool hit) {
	if (!hit)
		return 255;
	static constexpr float kProbeDepthWindow = 12.0f;
	const float clamped = std::clamp(distanceT, 0.0f, kProbeDepthWindow);
	return static_cast<uint8_t>(clamped / kProbeDepthWindow * 255.0f);
}

/**
 * 启动期一次性 ray query 命中探针。门关 = 装配层根本不构造/不调用（零分配零 shader object）。
 *
 * 用法（装配层）：门开、`buildTlas` 之后，构造本类（只存引用）→ `run(input)`（自带一次
 * submit + waitIdle + 落盘 + 汇总日志）。析构只做销毁。
 */
export class RtgiProbe {
   public:
	/**
	 * 只存引用与门位，**不碰设备**（门关态零 Vulkan 调用的落点）。
	 * @param device 设备层（raii device、图形队列与命令池经它取；门位 `rtgiEnabled()`）
	 * @param resources 资源层（VMA 分配器 + descriptor heap + compute 访问日志经它取）
	 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_surface_probe.cppm::RtgiSurfaceProbe` 的构造
	 * 刻意平行（表面探针复用体探针的装配 plumbing）。
	 */
	RtgiProbe(Knodax::DeviceContext& device, Knodax::Resources& resources);
	/** 销毁 buffer / shader object（描述符槽随 Resources 生命周期，本类不归还）。
	 * @parallel_group rtgi_surface_mirror —— 与 `RtgiSurfaceProbe` 的析构刻意平行。 */
	~RtgiProbe();

	/** 禁拷贝：持有独占 GPU buffer 与 raii shader object。
	 * @parallel_group rtgi_surface_mirror —— 与 `RtgiSurfaceProbe` 的禁拷贝声明刻意平行。 */
	RtgiProbe(const RtgiProbe&) = delete;
	/** 拷贝赋值删除：同上。 */
	RtgiProbe& operator=(const RtgiProbe&) = delete;

	/**
	 * 跑一次探针：CPU 生成射线 → 上传 → dispatch 追 TLAS → 读回 → 统计 + 闭式核对 → 落 PPM/原始
	 * → 打汇总行。门开且 TLAS 已建才有意义（`tlasAddress == 0` 直接拒）。
	 * @param input 相机 + TLAS 地址 + 网格（见 `RtgiProbeInput`）
	 * @return 成功 = 已落盘并打完汇总；Error = 门关 / tlasAddress 为 0 / 分配或提交失败
	 */
	[[nodiscard]] std::expected<void, Error> run(const RtgiProbeInput& input);

	/**
	 * 上一次 `run` 的命中数（判据/诊断读；未跑 = 0）。
	 * @return 命中像素数
	 */
	[[nodiscard]] uint32_t hitCount() const;

   private:
	/** 全部成员（buffer、槽号、shader object、统计）住实现分区（接口 unit 不含 Vulkan 类型）。 */
	struct Impl;
	/** 实现分区容器（不完整类型 + 出线构造/析构 = 标准 pImpl）。 */
	std::unique_ptr<Impl> impl;
};

}  // namespace Knodax
