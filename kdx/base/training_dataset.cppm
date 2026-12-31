module;
/**
 * training_dataset —— `gt-dynamic-seq-v1` 训练 GT 帧的读取/校验（kdxbase，零设备）。
 *
 * 只回答一件事：按 manifest 的 `frames[frame_index].gt` 找到一帧线性 HDR GT（KDXRAW01
 * `rgba32_sfloat`，输出分辨率），做严格校验后返回 float RGBA 像素。缺文件 / schema 不符 /
 * 格式不符 / 尺寸不符 / 非有限值一律 `ConfigLoadFailed` fail-fast；不写任何临时指标，
 * 容器解码复用 `raw_image` 的唯一契约，路径与 manifest 约定复用阶段 1 规范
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
 * 读取并校验 `datasetDir` 的 `gt-dynamic-seq-v1` 第 `frameIndex` 帧 GT。
 * @param datasetDir 数据集目录（含 manifest.json）
 * @param frameIndex manifest `frames` 下标
 * @return GT 图像；任何缺/错/非有限 = ConfigLoadFailed（消息点名路径/帧/原因）
 */
export [[nodiscard]] std::expected<TrainingGtImage, Error> loadTrainingGtFrame(
	std::string_view datasetDir, uint32_t frameIndex);

}  // namespace Knodax
