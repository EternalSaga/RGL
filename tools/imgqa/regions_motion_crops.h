#pragma once
//
// regions_motion_crops.h —— 动态表（往返推拉 × 区域）的**裁剪图**落盘层：从每一行自己的交付
// 可视化 PNG 上，按**固定窗口**裁出重点区域，区域外压暗，2× 最近邻放大，并把窗口写进一张清单
// JSON。先例 = 静态腿 `regions_measure.cpp` 的 `writeCrop`（同一条「图只给肉眼/多模态定位用，
// 判据一律吃 `.bin`」的纪律）。
//
// ## 为什么单独一个 TU（缝 = 生命周期阶段，不是「哪个文件有空位」）
//
// `regions_motion_measure.cpp` 是「读产物 → 装配 → 出表」；本文件是「按表挑出来的行 → 再读一次
// 那几行的 PNG → 画图 → 落清单」。两者的失败形态不同（出表挂 = 数字没了；画图挂 = 数字还在、
// 只是没图），而且本文件是这台仪器里**唯一**读像素去**画**的地方。画法本体（开窗 / 压暗 / 放大 /
// 选行）是纯函数，住在 `region_crops.{h,cpp}` 里被闭式自检钉着；这里只有 IO。
//
// ## 三条口径
//
//   1. **窗口只算一次、跨行跨臂共用**：窗口 = 区域掩膜（取自**静态那一跑**的几何）的包围盒外扩
//      `kCropPadPx`。同一区域在 slot 16 与 slot 24、在 N0 与 N3 上是同一个矩形 ⟹ 「这张比那张
//      干净」这句话才有意义。窗口逐张进清单 JSON（不是只写文件名）。
//   2. **像素来自引擎写的那张 `raw_rtgi_diffuse_full.png`**（与同一行的 `.bin` **同一帧**，
//      落帧就是 `rows.json` 里的 `readback_frame`）。本工具**不重新做**一次「线性 → 8-bit」映射：
//      引擎那条 log2 拉伸是**声明了尺度**的（参数就在同目录 manifest 的 `pngViz`），再造一条 =
//      同一块屏幕两套人眼通道，而图上没有任何东西说明是哪套。
//      ⚠ 所以这张图**不能**拿来读绝对亮度，只能读「这块有没有糊 / 有没有脏点 / 滞后看不看得见」。
//   4. **滞后必须另出一类图（`lagdiff`）**：`lag` 的定义是「同一个位姿、进场那张 vs 出场那张」
//      的差，**单帧图里根本不存在这个东西** —— 肉眼能在单帧图上核对的只有噪点/斑点（对得上火点
//      列）与糊（对得上 DCR 列）。所以每区域再出两张 `|出场 − 进场|`：原尺度与 ×10，
//      原料是两行的 `raw_rtgi_diffuse_full.bin`（线性域；🔴 不许拿 PNG 相减，两套映射之差实测
//      68 LSB 而同位姿往返残差只有 0.12 LSB）。位姿对**从 `rows.json` 里找**：取两条腿都出现过
//      的最大档位（阶梯 `0..hops` + `hops−1..0` 的最远点**只在进场出现一次**，所以「最后一行」
//      不是它的对家 —— 依据逐张写进清单的 `lagDiff.pair.basis`）。清单同时记该区域该位姿的
//      `mean|Δ| / p50 / p99 / max`（线性域，`rtgiSummarize` 那把尺子）⟹ 图与表一一对得上。
//
//   3. **起点档（slot 0）只出一份**：slot 0 = 阶梯的起点位姿，与静态收敛那一帧几乎同景；
//      六个臂各出一张同样的静态参考 = 六份重复图，而它们之间**没有**可比性差别（差别全在动的行）。
//      由调用侧决定哪个臂出（本轮 = N0），其余臂在清单里写 `startRowReference` 指过去。
//
// 退出码沿用 `--labels` 那条腿：本函数**不返回**错误码，失败 = 抛，由调用侧统一转 rc 3。
//
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "region_bands.h"
#include "region_crops.h"
#include "region_motion.h"

namespace Knodax::imgqa {

/// 一次出图的全部输入（值语义：本函数不起引擎、不改任何东西，可反复调）。
struct MotionCropSpec {
    cv::Mat labels;        ///< CV_16UC1（区域 id）
    cv::Mat distField;     ///< **静态帧**的距离场（带归属与窗口都来自它 ⟹ 跨臂同一批像素）
    BandCuts cuts;
    std::vector<MotionRegionRow> rows;  ///< 表行（选行 + 区域名）
    std::vector<MotionRow> ledger;      ///< 阶梯行（取行目录 / 位移 / 两个落帧）
    /// 腿名（`dolly` / `truck`）= 图名里行号那一格的前缀。空 = 按 `dolly`（旧调用方不变）。
    std::string motion;
    std::vector<int> slots;             ///< 要出图的 slot（图名里的 <腿><slot>，如 dolly07 / truck07）
    std::filesystem::path cropDir;      ///< 落盘目录（`<arm>/dollycrops/`）
    std::filesystem::path listPath;     ///< 清单 JSON 路径
    std::string arm;                    ///< 图名前缀的臂名（N0 / N2 / N3）
    std::string cam;                    ///< 图名前缀的机位（A / B）
    std::string tag;                    ///< 标签 tag（进清单做溯源）
    int64_t staticFrame = -1;           ///< 几何与区域 id 的来源帧（进清单）
    bool wantStartRow = true;           ///< false = 跳过 slot 0（引用别处已有的那一份）
    std::string startRowReference;      ///< 跳过时在清单里写明「去哪一张看起点档」
    /// 与 `ledger` **同序**的线性 luma（`rawViewLuma` 的产物）= 滞后差值图的原料。
    /// 指针而不是值：出表侧已经为算表读好了这 33 张，这里再读一遍就是白拷 250 MB，
    /// 而且「两份 luma」正是要避免的第二个来源。null = 不出 lagdiff（并如实写进清单）。
    const std::vector<cv::Mat>* linear = nullptr;
    /// 交付外观图（`/shotburst` **无附件**那张 = 用户真正看到的画面）。空路径 = 不出这一族，
    /// 并在清单里写 `whyNot`（不静默少出）。来源 = `--capture --delivery-shot` 落的
    /// `<arm>/delivery/delivery.json`；帧号是引擎回显的**实况值**，不是请求值。
    std::filesystem::path beautyPng;
    int64_t beautyFrame = -1;
    std::string beautyNote;  ///< 这一张的帧号口径（进清单，读图的人据此知道它是哪一帧）
};

/// 出图 + 落清单。@return 落盘的图清单（顺序 = slot 升序 → 表行序）。
/// 非法输入（表是空的 / slot 不在账本里 / 行目录里没有那张 PNG / 尺寸对不上）= 抛并点名。
[[nodiscard]] std::vector<MotionCropFile> writeMotionCrops(const MotionCropSpec& spec);

}  // namespace Knodax::imgqa
