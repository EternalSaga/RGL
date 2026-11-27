add_library(rllogger)

target_sources(rllogger PUBLIC
    FILE_SET CXX_MODULES FILES rllogger.cppm
)

target_compile_features(rllogger PUBLIC cxx_std_23)

find_package(spdlog CONFIG REQUIRED)
target_link_libraries(rllogger PUBLIC spdlog::spdlog)

find_package(nlohmann_json CONFIG REQUIRED)
target_link_libraries(rllogger PUBLIC nlohmann_json::nlohmann_json)

# 线程支持开关必须与 importer 一致（wx/GTK 带 -pthread；rlstd 也显式加了）。
# 否则 rllogger.pcm 被 -pthread 的 TU 导入时 clang 报 module-file-config-mismatch。
if(UNIX)
    target_compile_options(rllogger PUBLIC -pthread)
    target_link_options(rllogger PUBLIC -pthread)
endif()
