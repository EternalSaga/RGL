/* rgl/basisu_bridge.h —— basisu 编解码的 **C ABI 边界**（纯 C 头，只含 <stdint.h>/<stddef.h>）。

   【为什么要有这个文件】basisu 是 C++17 库，其 README 明说新标准不受支持；而本仓的引擎代码
   全部是 C++23 + modules。把 `<basisu/...>` include 进任何 `.cppm` 都会把它的整套 C++17 头
   灌进 BMI（以及每个 import 该模块的 TU 与测试）。所以：

       rgl/basisu_bridge.cpp  —— C++17 静态库目标 rgl_basisu_bridge 的唯一源文件，
                                 它 include basisu，链接 basisu::basisu_encoder
       rgl/basisu_bridge.h    —— 本文件，C ABI，**不泄漏任何 basisu 头**
       rgl/texture_compress.cppm —— C++23 模块，只 include 本头（extern "C" 符号）

   【为什么是 C ABI 而不是"C++17 的窄 C++ 头"】C++17/C++23 混编在同一个 TU 里合法，但
   name mangling 会带上标准库实体的模板实例；extern "C" 把这一层彻底切掉，两侧各自看到
   的只有 POD 与整数。代价 = 没有 std::optional/std::string，失败口径改成
   「返回 0 + err 文本」（异常绝对不许越过这条边界）。

   【生命周期】`rglBasisuEncode*` 成功时，`out->blocks` 是一块 **malloc 出来的**连续内存
   （全 mip 链），由调用方负责交给 `rglBasisuFree` 释放（该函数 free 后置空）。桥内部不持
   有任何跨调用状态，除了一次性的 `basisu_encoder_init()`（幂等，见 .cpp）。 */
#ifndef RGL_BASISU_BRIDGE_H
#define RGL_BASISU_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** `RglBcImage::format` 的取值（与 `texture_compress` 的 `BcFormat` 枚举逐值对齐，改一处必须改两处——两侧都有 static_assert/用例钉住）。 */
#define RGL_BC_FORMAT_BC7 0u
#define RGL_BC_FORMAT_BC5 1u

/** 头部能记下的最多 mip 级数（16384² 的链是 15 级，留一级余量；超出即编码失败）。 */
#define RGL_BC_MAX_LEVELS 16u

/**
 * 一块**连续全 mip 链**的块压缩图像（BC7 每 block 16B = 4×4 像素 4 通道；BC5 同 16B）。
 * 每级的字节数 = `levelBlocks * 16`，级间无 padding（basisu transcoder 逐 level 输出紧排）。
 */
typedef struct RglBcImage {
	uint8_t* blocks;      /**< 全 mip 链首字节（malloc；用 rglBasisuFree 释放） */
	size_t blocksSize;    /**< blocks 总字节数 == levelOffset[levels-1] + levelBlocks[levels-1]*16 */
	uint32_t width;       /**< 源宽（level 0） */
	uint32_t height;      /**< 源高（level 0） */
	uint32_t levels;      /**< mip 级数 = 1 + floor(log2(max(w,h)))（与引擎未压缩路径同口径） */
	uint32_t format;      /**< RGL_BC_FORMAT_BC7 / RGL_BC_FORMAT_BC5 */
	uint64_t levelOffset[RGL_BC_MAX_LEVELS]; /**< 每级在 blocks 里的**字节**偏移 */
	uint32_t levelBlocks[RGL_BC_MAX_LEVELS]; /**< 每级的 block 数（basisu 的 total_blocks） */
} RglBcImage;

/**
 * RGBA8（w×h×4B，top-down）→ UASTC 中间编码 → **BC7 RGBA** 全 mip 链。
 * @param rgba 源像素（4 通道，alpha 保留——MASK 材质的 baseColor 需要它）
 * @param w/h 尺寸（须 > 0）
 * @param srgb 非 0 = 输入按 sRGB 解释（感知色差 + sRGB 加权的 mip 生成 + KTX2 传输函数标记）
 * @param[out] out 成功时填充（调用方负责 rglBasisuFree）
 * @param[out] err 失败时写入可读原因（errCap 字节内含 NUL）
 * @return 1 = 成功；0 = 失败（out 未被填充，err 有内容）
 */
int rglBasisuEncodeBc7(const uint8_t* rgba, uint32_t w, uint32_t h, int srgb,
	RglBcImage* out, char* err, size_t errCap);

/**
 * 法线 RGBA8 → UASTC → **BC5 RG** 全 mip 链。
 *
 * 🔴 **X/Y 约定只在这一处**：basisu 的 `cTFBC5_RG` 取 **R 作 X、A 作 Y**，而 glTF 的 normal
 * 贴图把 X 放在 R、Y 放在 **G**。所以本函数的**输入按 glTF 原样给**（R=X, G=Y），
 * 重排成 `R=src.R, A=src.G` 由**桥内部**做（调用方不得再排一遍 = 双重排是恒等破坏）。
 * 输出 BC5 的 .rg 解回 (X, Y) 后，shader 侧 `decodeNormalDx` 用 `.r/.g` 并重建 Z ⟹ 零 shader 改动。
 * @param rgba_packed glTF 原样法线像素（R=X、G=Y；G/B 的值本函数不消费）
 * @param w/h 尺寸（须 > 0）
 * @param[out] out 成功时填充
 * @param[out] err 失败原因
 * @return 1 = 成功；0 = 失败
 */
int rglBasisuEncodeBc5(const uint8_t* rgba_packed, uint32_t w, uint32_t h,
	RglBcImage* out, char* err, size_t errCap);

/** 释放 `RglBcImage::blocks` 并把指针置空（对 blocks == NULL 的零状态对象安全，可重复调）。 */
void rglBasisuFree(RglBcImage* img);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif  /* RGL_BASISU_BRIDGE_H */
