// miniaudio 的实现 TU（非模块化；只编进音频插件动态库）。
// 单独隔离在普通 C++ TU 里，不把 90k 行实现的警告/编译成本带进模块 BMI 或引擎库。
#define MA_IMPLEMENTATION
#include <miniaudio.h>
