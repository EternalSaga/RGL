add_library(kdxlogger)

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
