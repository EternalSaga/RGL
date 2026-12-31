# ─── Slang 编译器：系统 slangc 优先 + FetchContent 官方预构建回退 ────────────────
# vcpkg shader-slang port 停在 2026.7.1（上游 master 亦同，Slang 月更，落后 9+ release），
# 见 git:docs/archive/heap_texture_research.md §九.4。历史上这里只 pin 2026.16 走 FetchContent；
# 2026-12-31 计划（docs/上采样可微训练_plan.md §3.6 / 阶段 0）改为：
#
#   1. $ENV{SLANGC_DIR} 显式覆盖（试别版本/离线；只查该目录，不查 PATH）；
#   2. 系统 PATH 上的 slangc（KDX_SLANG_SYSTEM=ON，默认）；
#   3. Windows: Vulkan SDK 自带的 slangc；
#   4. FetchContent 拉取官方预构建 pin（SLANG_VERSION，默认 2026.16）；
#
# 开关：-DKDX_SLANG_SYSTEM=OFF 跳过系统 slangc，强制走 FetchContent 回退（保留旧 pin 路径可验）。
#
# 用法：include(cmake/SlangFetch.cmake) 后调用 kdx_fetch_slang()
#   → 设置：
#     · SLANGC_EXECUTABLE         编译器路径
#     · KDX_SLANG_VERSION         实测版本（slangc -v 首行）
#     · KDX_SLANG_SOURCE          来源（SLANGC_DIR / 系统 PATH / Vulkan SDK / FetchContent）
#     · SLANG_CAPI_INCLUDE_DIR    含 slang.h 的目录（reflection_tool 用）
#     · SLANG_CAPI_LIBRARY        Slang C API 共享库完整路径
#     · SLANG_CAPI_LIBDIR         rpath 目录
#     · SLANG_PREBUILT_DIR        兼容旧变量：FetchContent 解压根；系统路径为空
#   并把同一组信息写到 ${CMAKE_BINARY_DIR}/slang_build_info.txt（dev 脚本按同一优先级查）。
#
# 升级：改 SLANG_VERSION 后从 release 页取新资产 sha256sum 回填 SLANG_SHA256。
#   资产命名：slang-<ver>-linux-x86_64.tar.gz（glibc 老系统换 -glibc-2.27 变体）。

include(FetchContent)

option(KDX_SLANG_SYSTEM "优先使用系统 slangc（PATH）；OFF = 强制 FetchContent 回退" ON)

set(KDX_SLANG_PIN_VERSION "2026.16")
set(KDX_SLANG_PIN_SHA256 "e572e1a293f21971d8a98124c4576848ad4cd6a19b922ce5bad784fee0950648")

# 读 slangc -v 首行 → 版本串（如 2026.22.1）+ 原始首行。
function(_kdx_slang_probe_version slangc_exe out_version out_raw)
    execute_process(
        COMMAND "${slangc_exe}" -version
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err
        RESULT_VARIABLE _rc
        TIMEOUT 30
    )
    string(REPLACE "\r\n" "\n" _text "${_out}\n${_err}")
    string(REPLACE "\r" "\n" _text "${_text}")
    string(REPLACE "\n" ";" _lines "${_text}")
    set(_raw "")
    foreach(_line IN LISTS _lines)
        string(STRIP "${_line}" _s)
        if(NOT _s STREQUAL "")
            set(_raw "${_s}")
            break()
        endif()
    endforeach()
    if(NOT _rc EQUAL 0 OR _raw STREQUAL "")
        message(WARNING "slangc -version 失败（rc=${_rc}，输出='${_raw}'）：${slangc_exe}；版本记为 unknown")
        set(_raw "unknown")
    endif()
    if(_raw MATCHES "([0-9]+\\.[0-9]+(\\.[0-9]+)?)")
        set(_version "${CMAKE_MATCH_1}")
    else()
        set(_version "${_raw}")
    endif()
    set(${out_version} "${_version}" PARENT_SCOPE)
    set(${out_raw} "${_raw}" PARENT_SCOPE)
endfunction()

# 验证一个 slang.h 确实是 shader-slang 的头（不是 S-Lang 的 /usr/include/slang.h）。
function(_kdx_slang_header_is_shader hdr out_ok)
    set(_ok FALSE)
    if(EXISTS "${hdr}")
        file(STRINGS "${hdr}" _hit LIMIT_COUNT 1 REGEX "slang_createGlobalSession")
        if(_hit)
            set(_ok TRUE)
        endif()
    endif()
    set(${out_ok} "${_ok}" PARENT_SCOPE)
endfunction()

# 验证共享库导出 Slang C API（优先 libslang-compiler.so 直接信任；libslang.so 需查符号，
# 避免把系统的 S-Lang 编程库 libslang.so 当 shader slang 链接——本机 /usr/lib64 两者并存）。
function(_kdx_slang_library_is_capi lib out_ok)
    set(_ok FALSE)
    if(EXISTS "${lib}")
        get_filename_component(_name "${lib}" NAME)
        if(_name MATCHES "^libslang-compiler\\.so" OR _name MATCHES "^libslang-compiler\\.dylib"
                OR _name MATCHES "^slang-compiler\\.")
            set(_ok TRUE)
        else()
            file(STRINGS "${lib}" _hit LIMIT_COUNT 1 REGEX "slang_createGlobalSession")
            if(_hit)
                set(_ok TRUE)
            endif()
        endif()
    endif()
    set(${out_ok} "${_ok}" PARENT_SCOPE)
endfunction()

# 从 slangc 路径/预构建根/pkg-config 定位 Slang C API 头目录与共享库。
# 输出：out_ok, out_include, out_library, out_libdir, out_prelude
function(_kdx_slang_find_capi slangc_exe prebuilt_root
        out_ok out_include out_library out_libdir out_prelude)
    get_filename_component(_bin_dir "${slangc_exe}" DIRECTORY)
    get_filename_component(_prefix "${_bin_dir}" DIRECTORY)

    set(_inc_candidates "")
    if(prebuilt_root)
        list(APPEND _inc_candidates "${prebuilt_root}/include")
    endif()
    list(APPEND _inc_candidates
        "${_prefix}/include"
        "${_prefix}/include/shader-slang"
    )

    set(_pc_lib_dirs "")
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        # Gentoo / 常见发行版的 dev 包名是 slang-compiler（Libs: -lslang-compiler）
        pkg_check_modules(KDX_SLANG_PC QUIET slang-compiler)
        if(KDX_SLANG_PC_FOUND)
            list(APPEND _inc_candidates ${KDX_SLANG_PC_INCLUDE_DIRS})
            list(APPEND _pc_lib_dirs ${KDX_SLANG_PC_LIBRARY_DIRS})
        endif()
    endif()
    list(APPEND _inc_candidates
        "/usr/include/shader-slang"
        "/usr/local/include/shader-slang"
    )

    set(_include "")
    foreach(_dir IN LISTS _inc_candidates)
        if(NOT _dir STREQUAL "" AND NOT _include)
            _kdx_slang_header_is_shader("${_dir}/slang.h" _is_shader)
            if(_is_shader)
                set(_include "${_dir}")
            endif()
        endif()
    endforeach()

    set(_lib_dirs "")
    if(prebuilt_root)
        list(APPEND _lib_dirs "${prebuilt_root}/lib" "${prebuilt_root}/lib64")
    endif()
    list(APPEND _lib_dirs
        "${_prefix}/lib" "${_prefix}/lib64"
        ${_pc_lib_dirs}
        "/usr/lib64" "/usr/lib"
        "/usr/local/lib" "/usr/local/lib64"
    )

    set(_library "")
    if(_include)
        foreach(_dir IN LISTS _lib_dirs)
            if(NOT _dir STREQUAL "" AND NOT _library)
                foreach(_name IN ITEMS
                        "libslang-compiler.so" "libslang-compiler.dylib"
                        "libslang.so" "libslang.dylib"
                        "slang-compiler.lib" "slang.lib")
                    if(EXISTS "${_dir}/${_name}")
                        _kdx_slang_library_is_capi("${_dir}/${_name}" _is_capi)
                        if(_is_capi)
                            set(_library "${_dir}/${_name}")
                            break()
                        endif()
                    endif()
                endforeach()
            endif()
        endforeach()
    endif()

    set(_ok FALSE)
    set(_libdir "")
    set(_prelude "")
    if(_include AND _library)
        set(_ok TRUE)
        get_filename_component(_libdir "${_library}" DIRECTORY)
        if(EXISTS "${_include}/slang-cpp-prelude.h")
            set(_prelude "${_include}")
        endif()
    else()
        set(_include "")
    endif()
    set(${out_ok} "${_ok}" PARENT_SCOPE)
    set(${out_include} "${_include}" PARENT_SCOPE)
    set(${out_library} "${_library}" PARENT_SCOPE)
    set(${out_libdir} "${_libdir}" PARENT_SCOPE)
    set(${out_prelude} "${_prelude}" PARENT_SCOPE)
endfunction()

function(_kdx_slang_write_info slangc_exe ver source inc lib libdir prelude)
    if(NOT CMAKE_BINARY_DIR)
        return()
    endif()
    set(_info "")
    string(APPEND _info "slangc=${slangc_exe}\n")
    string(APPEND _info "version=${ver}\n")
    string(APPEND _info "source=${source}\n")
    string(APPEND _info "capi_include=${inc}\n")
    string(APPEND _info "capi_library=${lib}\n")
    string(APPEND _info "capi_libdir=${libdir}\n")
    string(APPEND _info "prelude_include=${prelude}\n")
    string(APPEND _info "system_enabled=${KDX_SLANG_SYSTEM}\n")
    file(WRITE "${CMAKE_BINARY_DIR}/slang_build_info.txt" "${_info}")
endfunction()

function(kdx_fetch_slang)
    set(_slangc "")
    set(_source "")
    set(_prebuilt_root "")

    # 1) $ENV{SLANGC_DIR} 显式覆盖（只查该目录，不查系统 PATH）
    if(DEFINED ENV{SLANGC_DIR} AND NOT "$ENV{SLANGC_DIR}" STREQUAL "")
        find_program(SLANGC_DIR_EXECUTABLE slangc
            HINTS "$ENV{SLANGC_DIR}"
            NO_SYSTEM_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH)
        if(SLANGC_DIR_EXECUTABLE)
            set(_slangc "${SLANGC_DIR_EXECUTABLE}")
            set(_source "SLANGC_DIR 覆盖")
        else()
            message(WARNING "SLANGC_DIR='$ENV{SLANGC_DIR}' 下找不到 slangc，忽略该覆盖")
        endif()
    endif()

    # 2) 系统 PATH（KDX_SLANG_SYSTEM=OFF 时跳过）
    if(NOT _slangc AND KDX_SLANG_SYSTEM)
        find_program(KDX_SYSTEM_SLANGC NAMES slangc)
        if(KDX_SYSTEM_SLANGC)
            set(_slangc "${KDX_SYSTEM_SLANGC}")
            set(_source "系统 PATH")
        endif()
    endif()

    # 3) Windows: Vulkan SDK 自带的 slangc
    if(NOT _slangc AND WIN32 AND KDX_SLANG_SYSTEM)
        find_program(VULKAN_SDK_SLANGC slangc
            HINTS "$ENV{VULKAN_SDK}/Bin"
            NO_DEFAULT_PATH)
        if(VULKAN_SDK_SLANGC)
            set(_slangc "${VULKAN_SDK_SLANGC}")
            set(_source "Vulkan SDK")
        endif()
    endif()

    if(_slangc)
        _kdx_slang_find_capi("${_slangc}" "${_prebuilt_root}"
            _capi_ok _inc _lib _libdir _prelude)
        if(_capi_ok)
            _kdx_slang_probe_version("${_slangc}" _ver _ver_raw)
            message(STATUS "slangc: ${_slangc}（版本 ${_ver}；来源：${_source}）")
            message(STATUS "Slang C API: include=${_inc} lib=${_lib}")
            set(SLANGC_EXECUTABLE "${_slangc}" PARENT_SCOPE)
            set(KDX_SLANG_VERSION "${_ver}" PARENT_SCOPE)
            set(KDX_SLANG_SOURCE "${_source}" PARENT_SCOPE)
            set(SLANG_CAPI_INCLUDE_DIR "${_inc}" PARENT_SCOPE)
            set(SLANG_CAPI_LIBRARY "${_lib}" PARENT_SCOPE)
            set(SLANG_CAPI_LIBDIR "${_libdir}" PARENT_SCOPE)
            set(SLANG_PRELUDE_INCLUDE_DIR "${_prelude}" PARENT_SCOPE)
            set(SLANG_PREBUILT_DIR "" PARENT_SCOPE)
            _kdx_slang_write_info("${_slangc}" "${_ver}" "${_source}"
                "${_inc}" "${_lib}" "${_libdir}" "${_prelude}")
            return()
        endif()
        if(_source STREQUAL "系统 PATH")
            # 系统 slangc 可用但缺 C API 头/库：不静默把 reflection_tool 打残，明确告警并回退
            # FetchContent（pin 保持可复现；想用系统 slang 就装 slang-compiler dev 包）。
            message(WARNING
                "系统 slangc（${_slangc}）找不到 Slang C API 头/库（需 include/slang.h + "
                "libslang-compiler.so 或 libslang.so；可装发行版 slang-compiler dev 包，或设 "
                "SLANGC_DIR 指向完整安装，或 -DKDX_SLANG_SYSTEM=OFF 显式走 FetchContent）。"
                "本配置自动回退 FetchContent pin ${KDX_SLANG_PIN_VERSION}。")
            set(_slangc "")
            set(_source "")
        else()
            # 显式覆盖（SLANGC_DIR / Vulkan SDK）：保留用户指定编译器；C API 缺失时由
            # tools/CMakeLists.txt 给出可归因 WARNING（reflection_tool 的 slang 子命令禁用）。
            _kdx_slang_probe_version("${_slangc}" _ver _ver_raw)
            message(STATUS "slangc: ${_slangc}（版本 ${_ver}；来源：${_source}）")
            message(WARNING
                "所选 slangc（${_slangc}）缺 Slang C API 头/库：reflection_tool 的 'slang' "
                "子命令与反射管线（just reflect）在此配置下不可用。改用含 include/slang.h + "
                "libslang-compiler.so/libslang.so 的安装目录（SLANGC_DIR），或删去覆盖回退 "
                "系统/FetchContent。")
            set(SLANGC_EXECUTABLE "${_slangc}" PARENT_SCOPE)
            set(KDX_SLANG_VERSION "${_ver}" PARENT_SCOPE)
            set(KDX_SLANG_SOURCE "${_source}" PARENT_SCOPE)
            set(SLANG_CAPI_INCLUDE_DIR "" PARENT_SCOPE)
            set(SLANG_CAPI_LIBRARY "" PARENT_SCOPE)
            set(SLANG_CAPI_LIBDIR "" PARENT_SCOPE)
            set(SLANG_PRELUDE_INCLUDE_DIR "" PARENT_SCOPE)
            set(SLANG_PREBUILT_DIR "" PARENT_SCOPE)
            _kdx_slang_write_info("${_slangc}" "${_ver}" "${_source}"
                "" "" "" "")
            return()
        endif()
    endif()

    # 4) FetchContent 拉取官方预构建 pin（离线可复用 build/_deps 缓存）
    set(SLANG_VERSION "${KDX_SLANG_PIN_VERSION}")
    # 仅已验证 Linux 预构建资产（Windows 回退 FetchContent 形态未验证，沿用 Linux URL 不在
    # Windows 猜资产名/sha；Windows 常规路径 = Vulkan SDK slangc，KDX_SLANG_SYSTEM=OFF 仅供 Linux
    # 回退验证）。
    set(SLANG_URL "https://github.com/shader-slang/slang/releases/download/v${SLANG_VERSION}/slang-${SLANG_VERSION}-linux-x86_64.tar.gz")
    set(SLANG_SHA256 "${KDX_SLANG_PIN_SHA256}")

    FetchContent_Declare(slang-prebuilt
        URL "${SLANG_URL}"
        URL_HASH "SHA256=${SLANG_SHA256}"
    )
    FetchContent_Populate(slang-prebuilt)

    set(_prebuilt_root "${slang-prebuilt_SOURCE_DIR}")
    set(_slangc "${_prebuilt_root}/bin/slangc")
    if(NOT EXISTS "${_slangc}" AND CMAKE_HOST_WIN32)
        set(_slangc "${_prebuilt_root}/bin/slangc.exe")
    endif()
    _kdx_slang_probe_version("${_slangc}" _ver _ver_raw)
    message(STATUS "slangc: ${_slangc}（版本 ${_ver}；来源：FetchContent pin ${SLANG_VERSION}）")

    _kdx_slang_find_capi("${_slangc}" "${_prebuilt_root}"
        _capi_ok _inc _lib _libdir _prelude)
    if(NOT _capi_ok)
        message(WARNING
            "FetchContent Slang 预构建缺 C API（include/slang.h + lib/libslang-compiler.so 或 "
            "libslang.so）：reflection_tool 的 'slang' 子命令与反射管线将不可用。")
        set(_inc "")
        set(_lib "")
        set(_libdir "")
        set(_prelude "")
    endif()
    if(_capi_ok)
        message(STATUS "Slang C API: include=${_inc} lib=${_lib}")
    endif()
    set(SLANGC_EXECUTABLE "${_slangc}" PARENT_SCOPE)
    set(KDX_SLANG_VERSION "${_ver}" PARENT_SCOPE)
    set(KDX_SLANG_SOURCE "FetchContent pin ${SLANG_VERSION}" PARENT_SCOPE)
    set(SLANG_CAPI_INCLUDE_DIR "${_inc}" PARENT_SCOPE)
    set(SLANG_CAPI_LIBRARY "${_lib}" PARENT_SCOPE)
    set(SLANG_CAPI_LIBDIR "${_libdir}" PARENT_SCOPE)
    set(SLANG_PRELUDE_INCLUDE_DIR "${_prelude}" PARENT_SCOPE)
    set(SLANG_PREBUILT_DIR "${_prebuilt_root}" PARENT_SCOPE)
    _kdx_slang_write_info("${_slangc}" "${_ver}" "FetchContent pin ${SLANG_VERSION}"
        "${_inc}" "${_lib}" "${_libdir}" "${_prelude}")
endfunction()
