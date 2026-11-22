# wxWidgets 进程内 + Vulkan 视口 spike —— 独立工程，与引擎构建完全隔离。
# 不进引擎 Justfile / 根 CMakeLists，不写单测（探索性 spike）。
#
# 依赖：wxwidgets(default-features=off) + gtk3[wayland]（见 vcpkg.json）。
# 为什么显式写 gtk3[wayland]：vcpkg 的 wxwidgets 依赖 gtk3，而 gtk3 的
# default-features 里没有 wayland —— 不加这个 feature，装出来的 wxGTK 只有 X11 后端，
# 本 spike 就会被静默推到 XWayland 上，主路径（原生 Wayland surface）压根测不到。
cmake_minimum_required(VERSION 3.25)
project(spike_wx_vulkan LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---- 依赖 ----
find_package(wxWidgets CONFIG REQUIRED)
find_package(Vulkan REQUIRED)
find_package(PkgConfig REQUIRED)

# pkg-config 必须指向 spike 自己的安装树，否则会拿到系统 GTK3（头与库不同一树）。
set(SPIKE_VCPKG_PKGC "${CMAKE_BINARY_DIR}/vcpkg_installed/${VCPKG_TARGET_TRIPLET}/lib/pkgconfig")
if(EXISTS "${SPIKE_VCPKG_PKGC}")
    set(ENV{PKG_CONFIG_PATH} "${SPIKE_VCPKG_PKGC}")
    message(STATUS "spike: PKG_CONFIG_PATH -> ${SPIKE_VCPKG_PKGC}")
else()
    message(WARNING "spike: 没找到 vcpkg 的 pkgconfig 目录 ${SPIKE_VCPKG_PKGC}，GTK 头/库可能串树")
endif()

pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
# Wayland surface 的 Vulkan 头要 <wayland-client.h>：优先 vcpkg 那棵，退到系统。
pkg_check_modules(WAYLAND_CLIENT wayland-client IMPORTED_TARGET)
if(NOT WAYLAND_CLIENT_FOUND)
    unset(ENV{PKG_CONFIG_PATH})
    pkg_check_modules(WAYLAND_CLIENT REQUIRED wayland-client)
endif()

# ---- 这份 GTK3 到底带了哪些后端的开发头（决定能不能建对应类型的 surface）----
include(CheckIncludeFile)
set(_saved_CMAKE_REQUIRED_QUIET ON)
list(APPEND CMAKE_REQUIRED_INCLUDES ${GTK3_INCLUDE_DIRS})
check_include_file(gdk/gdkwayland.h SPIKE_GDK_HAS_WAYLAND)
check_include_file(gdk/gdkx.h SPIKE_GDK_HAS_X11)
list(REMOVE_ITEM CMAKE_REQUIRED_INCLUDES ${GTK3_INCLUDE_DIRS})
message(STATUS "spike: GTK3 gdkwayland.h=${SPIKE_GDK_HAS_WAYLAND} gdkx.h=${SPIKE_GDK_HAS_X11}")

# ---- 着色器：构建期 glslc 编 GLSL → SPIR-V → 内嵌头（不留陈旧二进制副本）----
find_program(GLSLC glslc REQUIRED)
set(_spv_dir "${CMAKE_CURRENT_BINARY_DIR}/_spv")
file(MAKE_DIRECTORY ${_spv_dir})
foreach(_s IN ITEMS vert frag)
    add_custom_command(
        OUTPUT "${_spv_dir}/tri.${_s}.spv"
        # --target-env=vulkan1.0：实测 glslc 用 vulkan1.1 会产出 SPIR-V 1.3，
        # 而本机 VVL 按 vulkan1.0 语义校验 ⟹ 报 VUID-VkShaderModuleCreateInfo-pCode-08737。
        COMMAND ${GLSLC} -O --target-env=vulkan1.0
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/tri.${_s}"
                -o "${_spv_dir}/tri.${_s}.spv"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/tri.${_s}"
        COMMENT "glslc: tri.${_s} → SPIR-V")
endforeach()
add_custom_command(
    OUTPUT "${_spv_dir}/spike_shaders_spv.h"
    COMMAND ${CMAKE_COMMAND}
            -DVERT=${_spv_dir}/tri.vert.spv
            -DFRAG=${_spv_dir}/tri.frag.spv
            -DOUT=${_spv_dir}/spike_shaders_spv.h
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_spv.cmake
    DEPENDS ${_spv_dir}/tri.vert.spv ${_spv_dir}/tri.frag.spv
            ${CMAKE_CURRENT_SOURCE_DIR}/embed_spv.cmake
    COMMENT "内嵌 SPIR-V → spike_shaders_spv.h")
add_custom_target(spike_shaders DEPENDS "${_spv_dir}/spike_shaders_spv.h")

# ---- 主目标 ----
add_executable(spike_wx
    main.cpp
    spike_gdk.cpp
    spike_readouts.cpp
    spike_vk_setup.cpp
    spike_vk_frame.cpp
    spike_vk_util.cpp
    "${_spv_dir}/spike_shaders_spv.h")
add_dependencies(spike_wx spike_shaders)
target_include_directories(spike_wx PRIVATE ${_spv_dir})

target_compile_definitions(spike_wx PRIVATE
    $<$<BOOL:${SPIKE_GDK_HAS_WAYLAND}>:SPIKE_GDK_HAS_WAYLAND=1>
    $<$<BOOL:${SPIKE_GDK_HAS_X11}>:SPIKE_GDK_HAS_X11=1>
    VK_USE_PLATFORM_WAYLAND_KHR=1
    VK_USE_PLATFORM_XLIB_KHR=1)

target_link_libraries(spike_wx PRIVATE
    wx::core wx::base
    PkgConfig::GTK3
    PkgConfig::WAYLAND_CLIENT
    Vulkan::Vulkan)

target_compile_options(spike_wx PRIVATE -Wall -Wextra -Wno-unused-parameter)

# 定位堆破坏用（实测：退出时 double free，根因在更早）：
#   cmake -S spike_wx -B spike_wx/build-asan ... -DSPIKE_ASAN=ON
option(SPIKE_ASAN "用 AddressSanitizer 编 spike 自己的代码（依赖库不插桩）" OFF)
if(SPIKE_ASAN)
    target_compile_options(spike_wx PRIVATE -fsanitize=address -fno-omit-frame-pointer -g)
    target_link_options(spike_wx PRIVATE -fsanitize=address)
endif()
