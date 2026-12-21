# plugins/rpc/ —— 按需挂载的 RPC 调试/自动化子系统（动态库插件 + 宿主支持库 + 测试假插件）。
#
# 目录归属理由（同 plugins/audio）：本目录在 rgl/ 之外，不被「rgl/**/*.cppm 必须登记进七层
# 清单」闸门扫描；插件动态库只链接 rlbase 取 rpc_api / rpc_schema_generated 的 BMI（纯值 /
# 纯查表模块，无 out-of-line 引擎符号），不被 rgl 可执行文件或其他引擎库链接。
# 宿主支持库 rlrpc_host 只被组合根 main 与测试链接（不进入 rlbase/rlgfx/rlscene/rlframe/
# rlgame 的 import 闭包）；httplib 只出现在插件源码里。
#
# 打包排除：顶层 option RGL_RPC_PLUGIN=OFF 时不构建 rglrpc（宿主库照建，运行时缺插件 =
# 一条错误日志 + 关闭 RPC，引擎/编辑器照常跑）。

# ── 宿主支持库：插件加载 / ABI 握手 / 请求队列 / 超时与停机结算 / 帧边界 poll ─────
add_library(rlrpc_host STATIC)
target_sources(rlrpc_host PUBLIC
    FILE_SET CXX_MODULES FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/host/rpc_host.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/host/rpc_host_impl.cppm"
)
target_compile_features(rlrpc_host PUBLIC cxx_std_23)
target_link_libraries(rlrpc_host PUBLIC rlbase ${CMAKE_DL_LIBS})

# ── 真插件：C++20 module + httplib 独立动态库（输出 build/rgl/plugins/）────────
if(RGL_RPC_PLUGIN)
    find_package(httplib CONFIG REQUIRED)
    add_library(rglrpc SHARED)
    target_sources(rglrpc PRIVATE
        FILE_SET CXX_MODULES FILES
            "${CMAKE_CURRENT_SOURCE_DIR}/plugin/rpc_plugin.cppm"
    )
    target_compile_features(rglrpc PRIVATE cxx_std_23)
    # 只为取得 rpc_api / rpc_schema_generated / rlstd 的 BMI（契约模块无 out-of-line 符号，
    # 静态库不会被拉进 .so 对象）。httplib 只在这里链接。
    target_link_libraries(rglrpc PRIVATE rlbase httplib::httplib)
    set_target_properties(rglrpc PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/rgl/plugins"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/rgl/plugins"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/rgl/plugins"
    )
endif()

# ── 假插件：只给 rgl_tests / rpc_host 测试（不开端口；EXCLUDE_FROM_ALL）────────
add_library(rgl_rpc_fake_plugin SHARED EXCLUDE_FROM_ALL)
target_sources(rgl_rpc_fake_plugin PRIVATE
    FILE_SET CXX_MODULES FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_rpc_plugin.cppm"
)
target_compile_features(rgl_rpc_fake_plugin PRIVATE cxx_std_23)
target_link_libraries(rgl_rpc_fake_plugin PRIVATE rlbase)
set_target_properties(rgl_rpc_fake_plugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/plugins"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/plugins"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/plugins"
)
