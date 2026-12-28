//
// fmt.cpp —— double → 读数文案的格式化单点（职责与"为什么是这一层"→ `fmt.h` 头注）。
//
// 六个函数体刻意保持"三行 stdlib"，一个都不许加逻辑：本层的价值全在**只有一份**，
// 任何往里加的分支（非有限怎么打、要不要乘 100）都会让某台仪器悄悄吃到别人的口径。
//
// 缓冲区 64 / 128 字节：合并前的副本是 16..48 不等（`%.17g` 那几份是 40，`%.*f` 是 40..48）。
// 常规读数的输出远短于此，所以换大小**不改变任何输出**；它只保证一件负向性质——
// 极端值（1e308 打成 `%.2f` 要 309 个字符）在新实现里比在旧副本里**更晚**被截断。
// 这条不是"顺手放宽"：截断本身仍然是真问题（`snprintf` 截断不报错，静默给出半句话），
// 但它住在调用方（哪台仪器可能拿到天文数字），不该由格式化层假装已经解决。
#include "fmt.h"

#include <cstdio>
#include <string>

namespace Knodax::imgqa {

std::string fx2(double v)
{
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.2f", v);
    return buf;
}

std::string fx3(double v)
{
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.3f", v);
    return buf;
}

std::string fx4(double v)
{
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.4f", v);
    return buf;
}

std::string fx6(double v)
{
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.6f", v);
    return buf;
}

std::string g17(double v)
{
    char buf[128];
    std::snprintf(buf, sizeof buf, "%.17g", v);
    return buf;
}

std::string fixedN(double v, int precision)
{
    char buf[128];
    std::snprintf(buf, sizeof buf, "%.*f", precision, v);
    return buf;
}

}  // namespace Knodax::imgqa
