module;
/**
 * training_dataset —— `gt-dynamic-seq-v1` 训练帧（GT + 输入）的读取/校验（kdxbase，零设备）。
 *
 * 只回答一件事：按 manifest 找到一帧/一窗线性 HDR GT（KDXRAW01 `rgba32_sfloat`，输出
 * 分辨率）或一帧的四个上采样输入（`rgba16_sfloat` / `d32_sfloat`，LR render 分辨率），
 * 做严格校验后返回 float 像素。缺文件 / schema 不符 / 格式不符 / 尺寸不符 / 非有限值 /
 * 窗口越界 / 窗口内尺寸不一致一律 `ConfigLoadFailed` fail-fast，消息点名路径/帧/输入名；
 * 不写任何临时指标，容器解码复用 `raw_image` 的唯一契约（half→float 也吃
 * `raw_image::rawHalfToFloat` 单源），路径与 manifest 约定复用阶段 1 规范
 * `docs/GT口径与序列格式_规范.md` §2。
 *
 * 实现住实现分区 `training_dataset:impl`（接口只给值类型/声明 ⟹ 消费者 BMI 不背
 * JSON/IO 解析体；训练节点体闭包预算 60 贴线时这一刀把 3 个解析依赖挡在接口之外）。
 */
export module training_dataset;

import kdxstd;
import vkerror;

namespace Knodax {

/** 一帧 GT 的线性 HDR RGBA 图像（RGB 为 loss 用，alpha 原样保留；pixels.size() = w*h*4）。 */
export struct TrainingGtImage {
	uint32_t width = 0;            ///< 输出分辨率宽
	uint32_t height = 0;           ///< 输出分辨率高
	std::vector<float> pixels;     ///< 行紧凑 top-down RGBA float
};

/**
 * 一帧上采样输入的单张图像（已解码成 float 行紧凑 top-down）。
 *
 * `channels` 口径：`color` / `sceneHdr` / `velocity` = 4（容器 `rgba16_sfloat`，逐通道
 * half→float）；`depth` = 1（容器 `d32_sfloat`，原 4B float）。`pixels.size() = w*h*channels`。
 */
export struct TrainingInputImage {
	uint32_t width = 0;            ///< LR render 分辨率宽
	uint32_t height = 0;           ///< LR render 分辨率高
	uint32_t channels = 0;         ///< 4 = RGBA（rgba16_sfloat）/ 1 = 标量（d32_sfloat）
	std::vector<float> pixels;     ///< 行紧凑 top-down，w*h*channels
};

/** 一帧的四个上采样输入（字段名 = manifest `frames[i].inputs` 的键；四张同尺寸）。 */
export struct TrainingInputFrame {
	TrainingInputImage color;      ///< `ao_applied`（FSR 色链头，rgba16_sfloat）
	TrainingInputImage sceneHdr;   ///< `scene_hdr`（tonemap 前线性 HDR，rgba16_sfloat）
	TrainingInputImage depth;      ///< `depth`（D32 主深度，d32_sfloat，channels=1）
	TrainingInputImage velocity;   ///< `velocity`（基空间 un-jittered MV，rgba16_sfloat）
};

/**
 * 读取并校验 `datasetDir` 的 `gt-dynamic-seq-v1` manifest，返回帧数量（`frames` 数组长度）。
 *
 * 训练器窗口采样必须先知道序列长度（窗口起点越界 = fail-fast，不靠加载失败探测）；
 * 与 GT/输入加载共用同一份 manifest 校验（schema/frames 形态/坏 JSON）。
 * @param datasetDir 数据集目录（含 manifest.json）
 * @return 帧数量（可为 0；调用方按窗口配置拒无窗口）；任何 manifest 缺/坏 = ConfigLoadFailed
 */
export [[nodiscard]] std::expected<uint32_t, Error> trainingDatasetFrameCount(
	std::string_view datasetDir);

/**
 * 读取并校验 `datasetDir` 的 `gt-dynamic-seq-v1` 第 `frameIndex` 帧 GT。
 * @param datasetDir 数据集目录（含 manifest.json）
 * @param frameIndex manifest `frames` 下标
 * @return GT 图像；任何缺/错/非有限 = ConfigLoadFailed（消息点名路径/帧/原因）
 */
export [[nodiscard]] std::expected<TrainingGtImage, Error> loadTrainingGtFrame(
	std::string_view datasetDir, uint32_t frameIndex);

/**
 * 读取并校验 `datasetDir` 的 `gt-dynamic-seq-v1` 连续窗口 `[startFrame, startFrame+count)`
 * 的 GT 帧（manifest 只读/解析一次）。
 *
 * 窗口必须非空、完全落在 `frames` 内（越界用 64 位判断，防 uint32 加法回绕），且窗口内
 * 所有帧 GT 尺寸一致（可整窗上传）。每帧的字段/容器/格式/尺寸/非有限校验与单帧
 * `loadTrainingGtFrame` 共用同一套 helper 与错误语义。
 * @param datasetDir 数据集目录（含 manifest.json）
 * @param startFrame 起始帧下标
 * @param count 帧数（≥ 1）
 * @return 按帧序排列的 GT 图像；任何越界/不一致/帧错误 = ConfigLoadFailed（点名
 *         startFrame/count/frames/帧序号/尺寸/路径）
 */
export [[nodiscard]] std::expected<std::vector<TrainingGtImage>, Error> loadTrainingGtWindow(
	std::string_view datasetDir, uint32_t startFrame, uint32_t count);

/**
 * 读取并校验 `datasetDir` 的 `gt-dynamic-seq-v1` 第 `frameIndex` 帧的四个输入
 * （`inputs.{color,scene_hdr,depth,velocity}`）。
 *
 * 严格校验：四键齐全且为对象；`file` 必须是数据集内相对路径（不得绝对、不得含 `..`）；
 * `format` 期望 `color/scene_hdr/velocity = rgba16_sfloat`、`depth = d32_sfloat`；
 * `width/height` 正整数；KDXRAW01 容器头合法且格式/尺寸/bytesPerPixel 与 manifest 一致；
 * manifest 若给 `bytes` 则必须等于文件实际字节数；四张输入尺寸一致；解码后所有值有限
 * （NaN/Inf 拒）。不做 sha256 校验（与 GT 加载器一致）。
 * @param datasetDir 数据集目录（含 manifest.json）
 * @param frameIndex manifest `frames` 下标
 * @return 四个已解码输入；任何缺/错/非有限 = ConfigLoadFailed（点名 frame + 输入名 + 原因）
 */
export [[nodiscard]] std::expected<TrainingInputFrame, Error> loadTrainingInputFrame(
	std::string_view datasetDir, uint32_t frameIndex);

}  // namespace Knodax
