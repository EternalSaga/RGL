add_library(kdxstd STATIC)
target_sources(kdxstd PUBLIC
    FILE_SET CXX_MODULES
    FILES
        kdxstd.cppm
        kdxentt.cppm
        kdxfmt.cppm
        kdxglm.cppm
        kdxxjson.cppm
)
target_compile_features(kdxstd PUBLIC cxx_std_23)
# 第三方包装模块（kdxentt/kdxfmt/kdxglm/kdxxjson）是这些重型头的**唯一** include 面；
# 其余模块一律 import 它们（见 tools/checks 的 GMF 第三方头白名单）。
# PUBLIC 让 importer 取得同一份 GLM 宏配置（宏不一致不会链接失败，只会静默改语义）。
find_package(glm CONFIG REQUIRED)
find_package(EnTT CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
target_link_libraries(kdxstd PUBLIC
    glm::glm
    EnTT::EnTT
    fmt::fmt
    nlohmann_json::nlohmann_json
)
target_compile_definitions(kdxstd PUBLIC ${KDX_GLM_DEFINES})
# kdxstd 的 BMI 记录 POSIX 线程支持开关（<thread> 在 GMF 里，export using std::jthread）：
# 必须与所有 importer 一致，否则 wx/GTK 带进来的 -pthread 会让 clang 拒绝加载
# 「thread support disabled」的 PCM（实测 2026-11-27：main.cppm import kdxstd 报
# module-file-config-mismatch）。PUBLIC = 沿依赖链统一加 -pthread。
find_package(Threads REQUIRED)
target_link_libraries(kdxstd PUBLIC Threads::Threads)
# CMake 在本机把 Threads::Threads 判成空（glibc 2.34+ 合并了 libpthread），但 wx/GTK 的
# 编译选项里带 `-pthread` ⟹ importer 的「线程支持」开关与 kdxstd 的 PCM 不一致。显式
# 统一加同一个 flag（PUBLIC 传递到所有 importer），让 PCM 配置两边一致。
if(UNIX)
    target_compile_options(kdxstd PUBLIC -pthread)
    target_link_options(kdxstd PUBLIC -pthread)
endif()
# glibc fortify 在 <cstdio> 等头里定义**内链接**的 __snprintf_chk 包装；kdxstd 与 kdxxjson
# 的 GMF 都（间接）包含 <cstdio>，两份 PCM 同时被 import 时 clang 报
# "definition with same mangled name"（实测 debug_rpc_exec_impl）。关掉本 target 的
# _FORTIFY_SOURCE，让 GMF 只留普通 extern "C" 声明（先例 = 根 CMake 的 lua_core）。
if(UNIX)
    target_compile_options(kdxstd PRIVATE -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0)
endif()
