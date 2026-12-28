//
// imgqa_io.cpp —— 文件读写的唯一口径层（职责与"为什么是这一层"→ `imgqa_io.h` 头注）。
//
// 三个函数体刻意保持"三行 stdlib"：本层的价值全在**只有一份**，任何往里加的便利逻辑
// （建目录、重试、大小上限）都会让某台仪器悄悄依赖上别的仪器没有的行为。
//
#include "imgqa_io.h"

#include <fstream>
#include <iterator>
#include <stdexcept>

namespace Knodax::imgqa {

std::string readTextFile(const std::filesystem::path& p, const char* errorPrefix)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error(std::string(errorPrefix) + p.string());
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

std::vector<uint8_t> readBinaryFile(const std::filesystem::path& p, const char* errorPrefix)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error(std::string(errorPrefix) + p.string());
    return std::vector<uint8_t>{std::istreambuf_iterator<char>{in},
        std::istreambuf_iterator<char>{}};
}

void writeTextFile(const std::filesystem::path& p, std::string_view text,
    const char* errorPrefix)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out)
        throw std::runtime_error(std::string(errorPrefix) + p.string());
    out << text;
}

}  // namespace Knodax::imgqa
