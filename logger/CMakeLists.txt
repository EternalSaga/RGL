# SHARED（阶段 4a）：kdxsub_playground 共享库与 kdx 可执行都要用 KDXLogger::getInstance()
# 同一份进程级单例（§3.5.4）。若保持 STATIC，.so 会链入第二份 KDXLogger 静态数据与
# once_flag/unique_ptr（双单例：initialize 与 getInstance 各认一份）。改 SHARED 后定义只在
# libkdxlogger.so 一份，kdx/.so 经构建树 RPATH 链接到同一份。输出留默认构建树（build/logger/）。
# spdlog::spdlog / fmt 静态库测过可链进共享库（vcpkg 的 .a 带 PIC，实测 -shared 链接成功）。
add_library(kdxlogger SHARED)

target_sources(kdxlogger PUBLIC
    FILE_SET CXX_MODULES FILES kdxlogger.cppm
)

target_compile_features(kdxlogger PUBLIC cxx_std_23)

find_package(spdlog CONFIG REQUIRED)
target_link_libraries(kdxlogger PUBLIC spdlog::spdlog)

find_package(nlohmann_json CONFIG REQUIRED)
target_link_libraries(kdxlogger PUBLIC nlohmann_json::nlohmann_json)

# 线程支持开关必须与 importer 一致（wx/GTK 带 -pthread；kdxstd 也显式加了）。
# 否则 kdxlogger.pcm 被 -pthread 的 TU 导入时 clang 报 module-file-config-mismatch。
if(UNIX)
    target_compile_options(kdxlogger PUBLIC -pthread)
    target_link_options(kdxlogger PUBLIC -pthread)
endif()
