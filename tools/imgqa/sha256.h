#ifndef KDX_IMGQA_SHA256_H
#define KDX_IMGQA_SHA256_H
// imgqa_sha256 —— imgqa 侧的**内容指纹**工具（不属于任何一台仪器，故单独一个 TU）。
//
// ## 为什么仓库里此前没有它、现在为什么必须有
//
// 既有判据的逐位对账全在**图字节**层面（PNG 两两比字节），指纹只在文档与 shell 里出现
// （`sha256sum`）。`imgqa regions` 要交付的产物里有一条新纪律：图例 JSON 必须写明「这份标签
// 是按**哪一份 glb** 算出来的」——材质名的唯一真相源是那个 481 MB 的文件，而资产一旦被重新
// 导出，objectID → 材质名的映射就整片换名字（数字照样好看，只有名字在骗人）。把指纹交给
// shell 去算 = 工具交出的产物**自己不完整**（换台机器、换个 CI 就跑不出这条），所以在工具侧
// 实现一份。
//
// ## 这份实现怎么被证明没算错（"看着像对"不算）
//
//   1. `sha256SelfTest()`：FIPS 180-4 的标准已知答案（"abc" 与空串两条）不通过就返回 false，
//      调用方（`imgqa regions`）**当场抛**，不产出带坏指纹的产物；
//   2. 常数表不是手抄的：H0 = 前 8 枚素数平方根的小数部分前 32 位、K = 前 64 枚素数立方根的
//      小数部分前 32 位，由高精度算术（60 位十进制）离线生成后落在这里，生成脚本与核对值
//      记在同目录 `sha256.cpp` 的头注释（H0[0]=0x6a09e667、K[0]=0x428a2f98、K[63]=0xc67178f2
//      三枚与公开标准逐位相同）；
//   3. 实机对账 = 同一份文件与 coreutils `sha256sum` 比前缀（→ 报告与台账）。
//
// ## 边界
//
// 只用于**资产指纹与产物自证**，不是密码学用途（无 HMAC / 无密钥 / 无侧信道防护）。
#include <array>
#include <cstdint>
#include <string>

namespace Knodax::imgqa {

/// 流式 SHA-256（481 MB 的资产不能整份进内存，故必须分块喂）。
class Sha256 {
public:
    /// 初始 H = 前 8 枚素数平方根的小数部分前 32 位（定义在 .cpp：那枚常数表不外泄）。
    Sha256();
    void update(const uint8_t* data, size_t len);
    [[nodiscard]] std::array<uint8_t, 32> finish();

private:
    void compress(const uint8_t* block);
    std::array<uint32_t, 8> m_h;
    std::array<uint8_t, 64> m_buf{};
    uint64_t m_len = 0;  ///< 已喂入的**字节**数（末尾要按比特写进长度块）
    size_t m_bufLen = 0;
};

/// 文本 → 64 位十六进制摘要。
[[nodiscard]] std::string sha256Hex(const std::string& text);

/// 整份文件 → 64 位十六进制摘要（1 MB 分块读）。文件读不到 / 读一半失败 = **抛**
/// （静默给一个短文件的摘要会让产物里的指纹变成假话）。
/// @param bytesOut 回传文件字节数（产物里顺手要这一列，省一次 stat）
[[nodiscard]] std::string sha256HexFile(const std::string& path, int64_t& bytesOut);

/// 已知答案自检（"abc" + 空串两条标准向量）。**调用方必须拒绝在 false 时继续**。
[[nodiscard]] bool sha256SelfTest();

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_SHA256_H
