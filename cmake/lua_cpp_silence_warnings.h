// 第三方子模块 lua_cpp 的告警静音头（Knodax 侧专用，不改子模块构建）。
//
// 为什么需要强制包含而不是 target_compile_options(lua_core PRIVATE -w)：
// CMake 会为「被别的 target 消费的模块接口」再合成一次 BMI（`lua_core@synth_N`，
// 注释写的是 INTERFACE_LIBRARY target），合成目标的编译行**只继承非警告类编译选项**
// （实测 `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0` 在、`-w` / `-Wno-everything` 不在），
// 于是子模块里 offsetof/未用变量/未穷尽 switch 这类告警被本仓的 -Werror 放大成错误。
// `-include` 不属于警告类选项，两种形态都会带上 ⟹ 由它在 TU 开头统一关警告。
//
// 只作用于 lua_core 的编译（含其合成目标），不影响 Knodax 自己的告警面。
#if defined(__clang__)
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wall"
#endif
