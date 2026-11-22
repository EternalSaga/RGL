# 把两个 .spv 内嵌成 C++ 头。用它是为了让 spike **不依赖任何运行时路径**：
# 二进制跑起来就能画，不会因为「从哪个目录启动」而找不到着色器。
# 用法：cmake -DVERT=<a.spv> -DFRAG=<b.spv> -DOUT=<h> -P embed_spv.cmake
if(NOT VERT OR NOT FRAG OR NOT OUT)
    message(FATAL_ERROR "embed_spv.cmake 需要 VERT / FRAG / OUT 三个变量")
endif()

function(spv_to_array out_symbol spv_path)
    # 正确签名是 file(READ <file> <out-var> HEX)：HEX 是**选项**，写在 out-var 之后。
    # 写成 file(READ <file> HEX) 会创建一个叫 HEX 的变量（实测踩过，产出空数组）；
    # 不写 HEX 则按 UTF-8 文本读二进制（实测踩过，产出乱码数组）——两种坏法都在这里挡住。
    file(READ "${spv_path}" hex HEX)
    string(LENGTH "${hex}" hexlen)
    if(NOT hex MATCHES "^[0-9a-f]+$")
        string(SUBSTRING "${hex}" 0 40 head)
        message(FATAL_ERROR "embed_spv: ${spv_path} 读出的不是十六进制串，前 40 字符='${head}'")
    endif()
    if(hexlen LESS 16)
        message(FATAL_ERROR "embed_spv: ${spv_path} 读出来只有 ${hexlen} 个十六进制字符，明显不对")
    endif()
    string(REGEX REPLACE "(..)" "0x\\1," arr "${hex}")
    string(REGEX REPLACE ",$" "" arr "${arr}")
    set(${out_symbol} "${arr}" PARENT_SCOPE)
    math(EXPR bytes "${hexlen} / 2")
    message(STATUS "embed ${spv_path}: ${bytes} 字节")
endfunction()

spv_to_array(VERT_HEX "${VERT}")
spv_to_array(FRAG_HEX "${FRAG}")

file(WRITE "${OUT}"
"// 由 CMake + glslc 生成，勿手改。重新生成：just 无关，见 spike_wx/CMakeLists.txt 的 SHADER 段。
// 源文件：spike_wx/shaders/tri.vert / tri.frag
#pragma once

alignas(4) static const unsigned char kTriVertSpv[] = {
${VERT_HEX}
};

alignas(4) static const unsigned char kTriFragSpv[] = {
${FRAG_HEX}
};
")
message(STATUS "生成 ${OUT}")
