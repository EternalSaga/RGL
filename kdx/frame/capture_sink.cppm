export module capture_sink;

import kdxstd;
import vkerror;
import vk_renderer;

namespace Knodax {

/**
 * **RPC 截图落盘出口**（`/shot` 与 `/shotburst` 的写盘那一半）。
 *
 * 名字口径（2026-11-06 改名）：本模块不认识「什么时候该截一张」——那件事归 RPC 请求方。
 * 旧名把「谁触发」写进了「谁落盘」，而配置驱动的「一次性自截自退」模式已随截图通路收敛删除，
 * 那个触发方不复存在，名字于是只剩误导。
 *
 * 截图 = drawFrame 本帧真实输出的帧内回读（见 vkrenderer.cppm FrameCapture）：渲染侧已在
 * drawFrame 内完成（present 前录回读拷贝 + 同步等本帧 fence），本函数 = takeFrameCapture →
 * 按格式转 RGBA8 → image_codec PNG（libpng 简单 API，替代旧 stb）。
 *
 * 为什么拷贝录在 present 之前：buffer 那时还归我们（headless 主路径无 compositor），
 * 收益 = 截图与真实上屏内容零分歧、capture 路径不平行维护 pass 逻辑（图演进零跟随成本）。
 *
 * 文件名：G-buffer 直读（`/shot {"gbuf":N}`）= screenshots/gbuffer_N.png；
 * 否则 file（空 = 时间戳名）。返回 PNG 绝对路径（调用方据此读取截图）。
 *
 * 声明在接口、定义在实现单元 capture_sink_impl.cppm（接口=声明+文档，实现=叶子单元）。
 * @param renderer 执行器（takeFrameCapture 取本帧捕获产物）
 * @param file PNG 相对路径（相对 CWD）；空 = screenshots/capture_<时间戳>.png 兜底名
 * @return PNG 绝对路径；无捕获产物 / 回读格式无转换规则 / 写盘失败 → Error
 */
export [[nodiscard]] std::expected<std::string, Error>
writeCapturePng(Knodax::Renderer& renderer, std::string_view file);

/**
 * 同帧原始回读的落盘元数据（RPC `/readback` 拼装，写盘方只读）。
 *
 * `renderOrigin` 是**绝对层** double：gbuffer_position 的像素是渲染相对空间坐标，
 * 绝对 = 回读 position + renderOrigin；消费方自己加，落盘方不改像素。
 *
 * `stepIndex` / `simHash` 是**模拟侧**记账（确定性 T1b-2a）：帧首结算时 registry 仍是产物帧
 * 的 systems 产物，读 `SceneLightClock`（缺 = 0）的步号并算摘要后写进 manifest；它们不是
 * 相机 / TAA 那类图像状态，写盘方原样转发，不重算、不改 RPC 回包形状。
 */
export struct RawCaptureMeta {
	std::string dir;                       ///< 输出目录（相对 CWD）
	std::string prefix = "raw_";           ///< 文件名前缀
	std::array<double, 3> renderOrigin{};  ///< 绝对层渲染原点（RenderOrigin::position）
	std::array<double, 3> cameraPosition{};
	std::array<double, 3> cameraTarget{};
	double cameraFovDegrees = 0.0;
	// ── 阶段 1B 动态配对序列：状态/采样可复核字段（只增 manifest 键，不改既有字段语义）──
	std::string cameraMode;                ///< "fps" / "trackball"
	std::array<double, 3> cameraUp{};      ///< 相机 up 方向量（float 值上扩到 double）
	double cameraYawDegrees = 0.0;         ///< fps 有效朝向（度；与 /camera 同口径）
	double cameraPitchDegrees = 0.0;
	std::array<float, 16> viewMatrix{};    ///< 产物帧 view（列主序 c*4+r）；含渲染原点平移
	std::array<float, 16> projMatrix{};    ///< 产物帧**未抖**投影（列主序 c*4+r）
	double nearPlane = 0.0;                ///< 投影实际生效 near（ViewProjection）
	double farPlane = 0.0;
	std::array<float, 2> jitterPx{0.0f, 0.0f};  ///< 产物帧注入投影的抖动（渲染像素）
	double exposure = 0.0;                 ///< SceneEnv.exposure（FSR preExposure 的来源）
	double frameTimeDeltaMs = -1.0;        ///< >0 = FSR 固定帧间隔配置值（定值采集）；-1 = 墙钟
	uint64_t frame = 0;                    ///< 实际落帧
	uint64_t stepIndex = 0;                ///< 产物帧的模拟步号（SceneLightClock，缺 = 0）
	std::string simHash;                   ///< 产物帧模拟状态摘要（sim_hash，16 位小写 hex）
};

/** 一次原始回读落盘的产物路径（绝对路径）+ 供 `/gt-direct` 直接消费的 payload。 */
export struct RawCaptureOutput {
	std::vector<std::string> files;   ///< .bin 绝对路径，顺序 = kRawReadbackAttachments
	std::vector<std::string> pngs;    ///< .png 绝对路径，同序
	std::string manifest;             ///< manifest.json 绝对路径
	/**
	 * `gbuffer_position` / `gbuffer_normal` 的 **payload**（去 64B 容器头）。
	 *
	 * 为什么在落盘时顺手拷一份而不是让消费方回读磁盘：`/gt-direct` 在**帧边界**同步执行，
	 * 多一次磁盘往返既无意义又让"缓存"依赖文件系统时序；捕获产物本来就在手里。
	 * 两者顺序与 `files` / `kRawReadbackAttachments` 同源（position 第 2、normal 第 3）。
	 */
	std::vector<uint8_t> positionPayload;
	std::vector<uint8_t> normalPayload;
	uint32_t width = 0;   ///< 捕获宽（位置/法线同尺寸）
	uint32_t height = 0;  ///< 捕获高
};

/**
 * 把 `renderer.takeRawFrameCapture()` 的同一帧多附件产物落盘：每个附件一份原始 `.bin`
 * （容器 = raw_image 模块的 encodeRawImage）+ 同帧 8-bit PNG（人眼查看 / 投影片对拍）+
 * 一份 manifest.json（渲染原点 / 相机 / 帧号 / 模拟步号与 simHash / 每附件元数据）。
 *
 * 顺序 = 捕获顺序 = `kRawReadbackAttachments`；`files` / `pngs` / manifest 的 attachments
 * 必须同序（判据靠它把字节对回附件名）。`formatName` 为空 = Error（不猜格式）。
 * @param renderer 执行器（takeRawFrameCapture 取本帧产物）
 * @param meta 输出目录 / 前缀 / 相机 / 渲染原点 / 帧号
 * @return 绝对路径回包；无产物 / 未知格式 / 写盘失败 → Error
 */
export [[nodiscard]] std::expected<RawCaptureOutput, Error>
writeRawCapture(Knodax::Renderer& renderer, const RawCaptureMeta& meta);

}  // namespace Knodax
