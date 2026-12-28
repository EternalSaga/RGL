# plugins/audio/ —— 按需挂载的音频后端（独立动态库插件 + 宿主支持库 + 测试假插件）。
#
# 目录归属理由：本目录在 kdx/ 之外，不被「kdx/**/*.cppm 必须登记进七层清单」闸门扫描；
# 插件动态库只链接 kdxbase 取 audio_api 契约 BMI（contract 是纯值模块，不拉 kdxbase 对象），
# 不被 kdx 可执行文件或其他引擎库链接。宿主支持库 kdxaudio_host 只被组合根 main:audio
# 与测试链接（不进入 kdxbase/kdxgfx/kdxscene/kdxframe/kdxgame 的 import 闭包）。

find_path(MINIAUDIO_INCLUDE_DIR miniaudio.h REQUIRED
    DOC "miniaudio 单头文件路径（vcpkg 的 miniaudio port）")

# ── 宿主支持库：插件加载 / ABI 握手 / clip 与事件映射 / 监听者转换（测试链得到）──
add_library(kdxaudio_host STATIC)
target_sources(kdxaudio_host PUBLIC
    FILE_SET CXX_MODULES FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/host/audio_host.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/host/audio_host_impl.cppm"
)
target_compile_features(kdxaudio_host PUBLIC cxx_std_23)
target_link_libraries(kdxaudio_host PUBLIC kdxbase ${CMAKE_DL_LIBS})

# ── 真插件：C++20 module + miniaudio 独立动态库（输出 build/kdx/plugins/）────
add_library(kdxaudio SHARED)
target_sources(kdxaudio PRIVATE
    FILE_SET CXX_MODULES FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/plugin/plugin_audio.cppm"
)
target_sources(kdxaudio PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/plugin/miniaudio_impl.cpp")
target_compile_features(kdxaudio PRIVATE cxx_std_23)
target_include_directories(kdxaudio SYSTEM PRIVATE "${MINIAUDIO_INCLUDE_DIR}")
# 只为取得 audio_api / kdxstd 的 BMI（契约模块无 out-of-line 符号，静态库不会被拉进 .so 对象）。
target_link_libraries(kdxaudio PRIVATE kdxbase)
# miniaudio 实现 TU 是第三方代码；警告面不进本项目 -Werror（模块 GMF 的头是 SYSTEM include）。
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/plugin/miniaudio_impl.cpp"
    PROPERTIES COMPILE_OPTIONS "-w")
set_target_properties(kdxaudio PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/kdx/plugins"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/kdx/plugins"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/kdx/plugins"
)

# ── 假插件：只给 kdx_tests / audio_host 测试（不碰声卡；EXCLUDE_FROM_ALL）────────
add_library(kdx_audio_fake_plugin SHARED EXCLUDE_FROM_ALL)
target_sources(kdx_audio_fake_plugin PRIVATE
    FILE_SET CXX_MODULES FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_audio_plugin.cppm"
)
target_compile_features(kdx_audio_fake_plugin PRIVATE cxx_std_23)
target_link_libraries(kdx_audio_fake_plugin PRIVATE kdxbase)
set_target_properties(kdx_audio_fake_plugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/plugins"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/plugins"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/plugins"
)
