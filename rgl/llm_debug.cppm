export module llm_debug;

import rlstd;
import vkerror;
import vk_renderer;
import runtime_config;  // LlmDebugConfig（2026-09-08 自 camera_config 迁入——截图属运行模式）

namespace RGL {

/**
 * llm_debug 截图消费端（2026-09-08：离屏重渲器退役——截图 = drawFrame 本帧真实输出的
 * 帧内回读，见 vkrenderer.cppm FrameCapture）。渲染侧已在 drawFrame 内完成（present 前
 * 录回读拷贝 + 同步等本帧 fence），本函数 = takeFrameCapture → 按格式转 RGBA8 →
 * image_codec PNG（libpng 简单 API，替代旧 stb）。
 *
 * 旧 rationale（"后缓冲 present 生命周期由 compositor 掌控、Wayland 息屏 present
 * 停滞、隐藏窗 extent 协商抖动，故离屏重渲"）被新设计消解：拷贝录在 present 之前
 *（buffer 尚归我们）、headless 主路径无 compositor；截图尺寸 = swapchain extent
 *（headless 下 main 契约对齐 llm_shot.size）。收益：截图与真实上屏内容零分歧、
 * capture 路径不再平行维护 pass 逻辑（图演进零跟随成本）。
 *
 * 文件名：dump_gbuf 直读 = screenshots/gbuffer_N.png；否则 cfg.file（空 = 时间戳名）。
 * 返回 PNG 绝对路径（agent 据此读取截图）。
 *
 * 声明在接口、定义在实现单元 llm_debug_impl.cppm（接口=声明+文档，实现=叶子单元）。
 * @param renderer 执行器（takeFrameCapture 取本帧捕获产物）
 * @param cfg 截图配置（file = PNG 相对路径，空 = 时间戳名）
 * @return PNG 绝对路径；无捕获产物 / 回读格式无转换规则 / 写盘失败 → Error
 */
export [[nodiscard]] std::expected<std::string, Error>
writeCapturePng(RGL::Renderer& renderer, const LlmDebugConfig& cfg);

/**
 * 同帧原始回读的落盘元数据（RPC `/readback` 拼装，写盘方只读）。
 *
 * `renderOrigin` 是**绝对层** double：gbuffer_position 的像素是渲染相对空间坐标，
 * 绝对 = 回读 position + renderOrigin；消费方自己加，落盘方不改像素。
 */
export struct RawCaptureMeta {
	std::string dir;                       ///< 输出目录（相对 CWD）
	std::string prefix = "raw_";           ///< 文件名前缀
	std::array<double, 3> renderOrigin{};  ///< 绝对层渲染原点（RenderOrigin::position）
	std::array<double, 3> cameraPosition{};
	std::array<double, 3> cameraTarget{};
	double cameraFovDegrees = 0.0;
	uint64_t frame = 0;                    ///< 实际落帧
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
 * 一份 manifest.json（渲染原点 / 相机 / 帧号 / 每附件元数据）。
 *
 * 顺序 = 捕获顺序 = `kRawReadbackAttachments`；`files` / `pngs` / manifest 的 attachments
 * 必须同序（判据靠它把字节对回附件名）。`formatName` 为空 = Error（不猜格式）。
 * @param renderer 执行器（takeRawFrameCapture 取本帧产物）
 * @param meta 输出目录 / 前缀 / 相机 / 渲染原点 / 帧号
 * @return 绝对路径回包；无产物 / 未知格式 / 写盘失败 → Error
 */
export [[nodiscard]] std::expected<RawCaptureOutput, Error>
writeRawCapture(RGL::Renderer& renderer, const RawCaptureMeta& meta);

}  // namespace RGL
