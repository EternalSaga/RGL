module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（rlvk 不含宏；C 头解析 ~0.4s）
export module frame_capture;

import rlstd;
import rlvk;
import VmaRaii;
import render_graph;
import vk_resources;
import render_target_cache;  // RenderTargetCache（架构债务续账步骤 2）

namespace RGL {

/**
 * 帧内捕获产物：请求帧的 drawFrame 在 present 前录一条回读拷贝（后缓冲，或
 * deferred G-buffer 第 N 号 RT = RPC `/shot {"gbuf":N}`），submit 后同步等本帧 inFlight
 * fence 搬进结果——截图恒等于真实上屏内容（2026-09-10 Phase 10 批次 0 手术 2：
 * 自 Renderer 嵌套类型平迁入独立模块，Renderer 内保留同名 alias 供消费方）。
 */
export struct FrameCapture {
	uint32_t width = 0;
	uint32_t height = 0;
	vk::Format format = vk::Format::eUndefined;
	int gbufChannel = -1;          // >=0 = G-buffer 直读（RPC `/shot` 的 gbuf）；-1 = 后缓冲
	float linearToSdrScale = 1.0f;  // 后缓冲 scRGB 回读用：half * 本值 → SDR 相对线性（80/203）
	std::string attachmentName;    // 非空 = 按附件名捕获（object_id）；空 = 后缓冲 / G-buffer
	std::string formatName;        // 图里的格式字符串（raw 通路必填；其余通路留空）
	VkDeviceSize bytes = 0;
	std::vector<uint8_t> pixels;   // 原格式回读（行紧凑），消费方转 RGBA8
};

/**
 * 捕获失败的**类别**（2026-10-19 批 3 加）。
 *
 * 为什么类别必须由产生失败的那一层给：只有帧捕获知道这次没产物是「你点名的东西不存在」还是
 * 「你参数写越界」——让 RPC 层去解析原因字符串挑状态码 = 把契约写在文案里，改一个字就漂。
 * 消费方（`/shot`、`/shotburst`）按类别挑状态码，**不许**解析 `message`。
 */
export enum class CaptureFailureKind {
	unresolved,      ///< 点名的回读源不存在（图里没这个附件 / 附件在但 RT 没建）
	invalidArgument, ///< 参数本身越界（gbuf 通道号不在词表里）
};

/**
 * 一条捕获失败：类别 + 可直接进错误体的原因。
 *
 * ⚠ 两者都**不是**「渲染能力用错误回包表示」：要问能力请读 `/state.capabilities`（那里是事实，
 * 不是错误）。这里的错误只说「你这个请求我没法照做」，不解释引擎为什么没有它。
 */
export struct CaptureFailure {
	CaptureFailureKind kind;  ///< 类别（消费方按它挑状态码）
	std::string message;      ///< 一句原因（给人看，不是判据）
};

/**
 * 捕获未命中的分类（**纯函数**，无设备可测——本类的 record/collect 要 VkDevice，
 * 而"这次未命中该重试还是该判死"是纯逻辑，拆出来才能在 `just test` 里钉住）。
 */
export enum class CaptureMiss {
	permanent,  ///< 重试永远不会命中 ⟹ 清请求 + 置 hasFailure()，别再每帧重演
	retryable,  ///< 暂时没就绪 ⟹ 保持 pending，下个帧边界重试
};

/**
 * 「图里有这个附件、但 RT 这帧还没建」的可重试预算（帧数）。
 *
 * 为什么要有上限而不是无限重试：无限重试的正确性依赖「RT 早晚会建」这个假设，而它一旦
 * 不成立（RT 因门未开/装饰条件不满足而永不建）就退化成与"永久失败当可重试"同一个 bug。
 * 8 帧 ≈ 一次 resize 重建的余量，又远小于"人眼能容忍的截图延迟"。
 */
export inline constexpr uint32_t kCaptureRtRetryBudget = 8;

/**
 * 判一次捕获未命中该重试还是该判死。
 * @param inGraph 请求的名字/通道**在编译好的图里**吗（false = 图不会自己长出来 = 永久）
 * @param missesSoFar 本请求已经因此未命中过几帧
 * @param budget 可重试预算
 * @return 分类
 */
export constexpr CaptureMiss classifyCaptureMiss(bool inGraph, uint32_t missesSoFar,
	uint32_t budget = kCaptureRtRetryBudget) {
	if (!inGraph)
		return CaptureMiss::permanent;
	return missesSoFar + 1u >= budget ? CaptureMiss::permanent : CaptureMiss::retryable;
}

/**
 * 一组同帧回读附件的 staging 偏移排布（**纯函数**，无设备可测）。
 *
 * 每个附件在同一个 host-visible staging 缓冲里占一段，起点按 `align` 向上对齐。
 * 为什么必须对齐：`VkBufferImageCopy::bufferOffset` 必须满足 texel block size 对齐
 * （1/4/16 字节都可能出现，256 覆盖全部），否则校验层报 VUID-...-offset 而拷贝本身
 * 可能仍是错的。为什么单拉成纯函数：这是整条原始回读路径最容易错的一处算术，
 * 只有拆出来才能在 `just test` 里逐格钉住（空输入 / 单件 / 三件 / 对齐边界 / 不重叠）。
 *
 * 排布规则：`off[i] = alignUp(off[i-1] + size[i-1], align)`，`off[0] = 0`；总大小由调用方
 * 按 `alignUp(末件末尾, align)` 取（本函数只返回偏移，不返回总量）。
 * @param sizes 各附件的字节数（顺序 = 请求顺序）
 * @param align 起始偏移对齐（默认 256；0 会被当作 1）
 * @return 同长偏移数组（空输入 → 空）
 */
export std::vector<uint64_t> rawSliceOffsets(std::span<const uint64_t> sizes,
	uint64_t align = 256);

/**
 * 帧内回读捕获器（RPC `/shot` / `/shotburst` / `/readback` 的唯一载体）。
 *
 * 生命周期跨帧三步：request（drawFrame 前挂请求，一次性）→ record（请求帧 ⑫
 * presentTransition 前录回读拷贝，消费布局追踪表）→ collect（⑬ submit 后同步等
 * 本帧 inFlight fence、把 mapped 字节搬进结果——停顿只发生在请求帧，正常帧零影响）。
 * acquire 超时跳帧时请求保持 pending（record 未执行），消费方经 has() 决定重试。
 * 截图 = 真实上屏内容：与渲染图演进零分歧、零平行渲染器维护负担（原离屏重渲
 * captureFrame 已于批次 5 退役）。
 */
export class FrameCapturer {
   public:
	/**
	 * 构造并定位 swapchain attachment slot（捕获时读写其布局追踪值）。
	 * @param resources 资源层（staging 分配器）
	 * @param rts offscreen RT 缓存（RT 查找 find，架构债务续账步骤 2）
	 * @param graph 编译渲染图（附件名单：GB 通道名 → slot 反查）
	 */
	FrameCapturer(RGL::Resources& resources, RGL::RenderTargetCache& rts,
		const RGL::CompiledRenderGraph& graph);

	/**
	 * drawFrame 前调用（gbufChannel = RPC `/shot` 请求里的 `gbuf`）；一次性——acquire 超时
	 * 跳帧时请求保持 pending，直到真正录制的帧消费。
	 * @param gbufChannel -1 = swapchain 后缓冲；>=0 = G-buffer 通道号（RPC `/shot` 的 `gbuf`，
	 *   deferred 图专属，前向图无对应 RT 时跳过并留 warn）
	 */
	void request(int gbufChannel = -1) {
		captureRequest = gbufChannel;
		captureRequestName.clear();  // 覆盖互斥：与 requestAttachment 二者只留其一
		rawRequestNames.clear();     // 与 requestRawAttachments 互斥（三选一）
		rawResult.reset();
		rawArmed = false;
		rawInFlight.clear();
		captureFailure.reset();      // 新请求 = 上一条失败作废（否则一次失败会毒化后续请求）
		captureRtMisses = 0;
	}

	/**
	 * drawFrame 前调用（**按附件名**捕获，Phase 12 批 12.2）：目前唯一消费方是
	 * 自动化 QA 层要的 `object_id`（picking pass 产物，r32_uint）——把 picking 的
	 * 1-texel 回读扩成**全分辨率** dump，让图像断言有可精确解码的锚点（"该 primitive
	 * 覆盖了多少像素"），不必依赖人眼或机器学习。
	 *
	 * 与 `request` 互斥且**覆盖**语义一致（同帧连取最后一个）：置本请求时清掉
	 * `request` 的通道选择，反之亦然。
	 *
	 * 布局安全性：record 点在 `pickingRecord` **之前**（vkrenderer_passrec ⑪.5 vs
	 * picking 段），故 object_id 此刻仍是 picking pass 写完的
	 * `ColorAttachmentOptimal`，source 依赖取"颜色附件写"。摘录
	 * `PickingService::record` 留下的 `TransferSrcOptimal` 不会被本路径看到。
	 * @param name 编译后图里的附件名（如 `PickingService` 的 `kObjectIdAttachmentName`）；
	 *   未命中分两种，处理**不同**（2026-10-19 修，此前两者同走"保持 pending"，实测把
	 *   `/shot` 端点一次拼错就永久打死）：
	 *     · **名字不在编译好的图里** = 永久失败 ⟹ warn 一次 + 清请求 + 置 hasFailure()
	 *       （图不会自己长出附件，重试只是每帧刷一条日志）
	 *     · 图里有、RT 这帧还没建 = 暂时失败 ⟹ 保持 pending 重试，但**限次**
	 *       （`kCaptureRtRetryBudget`），到点同样转 hasFailure()，否则 RT 永不建时洪水照旧
	 */
	void requestAttachment(std::string_view name) {
		captureRequestName = name;
		captureRequest = -2;
		rawRequestNames.clear();  // 与 requestRawAttachments 互斥（三选一）
		rawResult.reset();
		rawArmed = false;
		rawInFlight.clear();
		captureFailure.reset();
		captureRtMisses = 0;
	}

	/**
	 * drawFrame 前调用：请求**同一帧**回读一组具名附件（原始字节，不经 8-bit 转换）。
	 *
	 * 与 `request` / `requestAttachment` **互斥**（三者互相清掉对方的请求与结果）：
	 * 同一个 staging 缓冲与同一个 inFlight 槽，两个请求并存只会有一边的元数据被覆盖，
	 * 而消费方拿到的产物看起来仍然"成功"——这正是要避免的静默错配。
	 *
	 * 名单的唯一来源 = `kRawReadbackAttachments` + 条件追加的 `kRawReadbackDdgiAttachment`
	 * （raw_image 模块）。本方法不校验名单内容，只按名字查图/查 RT；固定项名字不在图里 =
	 * unresolved，条件追加项不在图里 = 静默不追加（见 recordRawAttachments）。
	 * @param names 附件名列表（顺序 = 产物顺序；固定项在前，条件追加项只准在末尾）
	 */
	void requestRawAttachments(std::span<const std::string_view> names) {
		rawRequestNames.assign(names.begin(), names.end());
		captureRequest = -2;
		captureRequestName.clear();
		captureResult.reset();  // 单附件通路的结果作废（互斥）
		captureArmed = false;
		rawResult.reset();
		captureFailure.reset();
		captureRtMisses = 0;
	}

	/**
	 * 本帧是否已产出原始多附件回读（raw 通路）。
	 * @return true = takeRawCapture 可取
	 */
	[[nodiscard]] bool hasRawCapture() const { return rawResult.has_value(); }

	/**
	 * 取走原始多附件回读（取走即清，与 take() 同语义）。
	 * @return 各附件产物（顺序 = 请求顺序）；空 = 无产物
	 */
	std::optional<std::vector<FrameCapture>> takeRawCapture() {
		auto out = std::move(rawResult);
		rawResult.reset();
		rawRequestNames.clear();
		rawArmed = false;
		return out;
	}

	/**
	 * drawFrame 后调用（fence 已在 collect 内等待）。
	 *
	 * **取走即清请求**（Phase 12 批 12.2 修的既有缺陷）：此前 `captureRequest` 挂上后
	 * 永不复位，`record` 每帧都录一条回读。旧的配置驱动自截模式靠"每帧重新 request"
	 * 且截完即退，把这个问题盖住了；RPC `/shot` 让进程继续跑，
	 * 于是**第一张之后每帧都在做全分辨率回读**（1280×720 r32_uint ≈ 3.7MB/帧）。
	 * ⚠ 原注释写的理由是「record 未命中（acquire 跳帧）时请求须保持 pending 重试」——
	 *   **这句把两件事混成了一件事**（2026-10-19 实测纠正）：acquire 超时是 `drawFrame`
	 *   提前 return，`record` 根本不被调用（见 `vkrenderer_impl` ③「acquire 100ms 超时
	 *   跳帧」），请求因此天然保持 pending，**不需要靠"未命中时不清"来保**。而一旦走进
	 *   未命中分支，就说明图里已经查过这个名字了 = 永久性结论，继续不清就得到上面那个
	 *   每帧重演的循环。两种未命中的正确处置见 `requestAttachment` 注释。
	 * G-buffer 直读（`/shot {"gbuf":N}`）的语义不受影响——它每次请求都是一次 request。
	 * @return 本帧捕获产物；空 = 本帧无捕获产物
	 */
	std::optional<FrameCapture> take() {
		captureRequest = -2;
		captureRequestName.clear();
		captureRtMisses = 0;
		return std::move(captureResult);
	}

	/**
	 * 本帧是否已产出捕获（acquire 超时跳帧时 drawFrame 不录拷贝、请求保持 pending，
	 * 消费方据此决定重试而非误读空）。
	 * @return true = 捕获产物就绪（take 可取）
	 */
	[[nodiscard]] bool has() const { return captureResult.has_value(); }

	/**
	 * 捕获请求是否已经**注定失败**（2026-10-19 修"一次拼错附件名打死 /shot 端点"）。
	 *
	 * 为什么必须有这个通道：消费方（RPC `/shot`、`/shotburst`、`/readback`）原来的写法是
	 * 「没产物就下个帧边界重试」。这个循环只在「未命中是暂时的」时才成立，而
	 * **请求的附件名不在编译好的图里**是永久性的——图不会自己长出附件。于是：
	 *   · `record` 每帧 warn 一次（实测 46 秒刷 **1505** 条，而本类接口原本承诺"warn 一次"）
	 *   · `pendingShot` 永不复位 ⟹ 之后**每一个** `/shot` 都吃 409
	 *     `another /shot is still pending`，直到进程重启 = 一次拼错把端点永久打死
	 *   · 客户端只能等到超时（504），拿不到任何原因
	 * ⟹ 失败必须变成一个**可被消费方读走的值**，而不是一个每帧重演的状态。
	 * @return true = 有失败待取（此时 has() 恒 false，消费方该报错并复位自己的 pending）
	 */
	[[nodiscard]] bool hasFailure() const { return captureFailure.has_value(); }

	/**
	 * 取走失败（取后即清，与 take() 的"取走即清"同语义：一条失败只兑现一个请求，
	 * 不许留在里面把下一个合法请求也判死）。
	 * @return 失败（类别 + 原因）；空 = 无失败
	 */
	std::optional<CaptureFailure> takeFailure() {
		auto out = std::move(captureFailure);
		captureFailure.reset();
		return out;
	}

	/**
	 * ⑪.5：presentTransition 前录制回读拷贝（请求存在时）。后缓冲：追踪布局 →
	 * TransferSrc 拷贝 → 追踪表推进为 TransferSrc（无恢复 barrier，⑫ 直接转 PresentSrc；
	 * 但 ⑫ 的 src **必须**含这次回读的 Transfer 读——由
	 * `SlotResolver::emitPresentBarrier` 按追踪布局补，缺它 syncval 报 WRITE_AFTER_READ）；
	 * GB 通道（RPC `/shot` 的 `gbuf`）：帧末追踪布局（SRO）→ TS 拷贝 → 转回（追踪值不变）。
	 * @param cmd 主命令缓冲（录制期）
	 * @param swapchainImage 本帧后缓冲
	 * @param swapchainExtent 后缓冲尺寸
	 * @param swapchainFormat 后缓冲格式（captureBpp 输入）
	 * @param layouts 附件布局追踪表（读写：swapchainSlot / GB slot 的布局推进）
	 */
	void record(vk::raii::CommandBuffer& cmd, VkImage swapchainImage,
		vk::Extent2D swapchainExtent, vk::Format swapchainFormat,
		std::vector<vk::ImageLayout>& layouts, float swapchainLinearToSdrScale = 1.0f);

	/**
	 * 捕获收口（⑬ submit 后调用）：同步等本帧命令（含回读拷贝）完成，把 mapped 字节
	 * 搬进结果。fence 不在此 reset（下帧 ① waitAll 对已信号 fence 立即通过 + 照常
	 * reset，语义不变）。无请求帧 = no-op。
	 * @param device 逻辑设备（waitForFences）
	 * @param inFlightFence 本帧 inFlight fence 裸句柄
	 */
	void collect(vk::raii::Device& device, vk::Fence inFlightFence);

   private:
	/**
	 * 捕获回读缓冲按需增长（GPU_TO_CPU + 常驻映射，同 scene staging 的创建模式反方向）；
	 * 重建安全：上一捕获的搬移在请求帧 drawFrame 内已完成（fence 已等），本函数只在
	 * 新拷贝录制前调用，无飞行中写冲突。
	 * @param bytes 所需字节数（w×h×captureBpp）
	 * @return true = 缓冲就绪（既有容量足够或已重建并自存 mapped 指针）；
	 *   false = VMA 分配失败（error 日志）
	 */
	[[nodiscard]] bool ensureCaptureStaging(VkDeviceSize bytes);

	/**
	 * 同帧多附件原始回读的录制段（从 record 拆出：record 已贴着函数行数红线）。
	 *
	 * 逐个名字查图 → 查 RT（未命中复用 captureRtMisses + classifyCaptureMiss 的限次
	 * 重试）→ 取格式串/bpp/字节数 → 算 staging 偏移 → 逐件 barrier + copy。任一**固定项**
	 * 名字解析失败 = 整批不录（置 captureFailure，绝不交付半批产物）；**条件追加项**
	 * （`kRawReadbackDdgiAttachment` = DDGI 辐照度）不在编译图里 = 跳过不追加，
	 * 于是产物与 manifest 只含实际捕获的那几项、顺序仍是名单顺序。
	 * @param cmd 主命令缓冲（录制期）
	 * @param layouts 附件布局追踪表（读 from，拷贝后恢复原值）
	 */
	void recordRawAttachments(vk::raii::CommandBuffer& cmd,
		std::vector<vk::ImageLayout>& layouts);

	/** raw 收口：等 fence 后把 mapped 各偏移切片搬进 rawInFlight → rawResult（拆出 = collect 复杂度余量）。 */
	void moveRawCaptureFromStaging();

	RGL::Resources& resources;
	RGL::RenderTargetCache& rts;  // offscreen RT 缓存（find，架构债务续账步骤 2）
	const RGL::CompiledRenderGraph& graph;
	uint32_t swapchainSlot = kRgNoAttachment;  // 构造期从图定位（捕获读写其布局追踪值）
	int captureRequest = -2;                    // -2 = 无请求；-1 = 后缓冲；>=0 = GB 通道号
	std::string captureRequestName;             // 非空 = 按附件名捕获（优先于 captureRequest）
	bool captureArmed = false;                  // 本请求帧已录拷贝（submit 后等待搬移）
	FrameCapture captureInFlight;               // 录制期元数据（bytes/extent/format/channel）
	std::optional<FrameCapture> captureResult;  // take() 消费
	RGL::VmaBuffer captureStaging;              // host-visible 回读缓冲（按需增长重建）
	VkDeviceSize captureStagingSize = 0;
	void* captureMapped = nullptr;              // 常驻映射指针（createBuffer 不回传 mapped，随分配自存）
	std::optional<CaptureFailure> captureFailure;  // 永久失败（hasFailure/takeFailure 消费，见其注释）
	uint32_t captureRtMisses = 0;               // 「图里有、RT 这帧没建」的连续未命中帧数（限次用）
	// ── 同帧多附件原始回读（raw 通路）──
	std::vector<std::string> rawRequestNames;   // 待回读的附件名（顺序 = 产物顺序；空 = 无请求）
	bool rawArmed = false;                      // raw 请求帧已录拷贝（submit 后等待搬移）
	std::vector<FrameCapture> rawInFlight;      // 录制期元数据（每件一条）
	std::optional<std::vector<FrameCapture>> rawResult;  // takeRawCapture() 消费
};

}  // namespace RGL
