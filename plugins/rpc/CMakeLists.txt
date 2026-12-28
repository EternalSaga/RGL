# plugins/rpc/ —— 按需挂载的 RPC 调试/自动化子系统（动态库插件 + 宿主支持库 + 测试假插件）。
#
# 目录归属理由（同 plugins/audio）：本目录在 kdx/ 之外，不被「kdx/**/*.cppm 必须登记进七层
# 清单」闸门扫描；插件动态库只链接 kdxbase 取 rpc_api / rpc_schema_generated 的 BMI（纯值 /
# 纯查表模块，无 out-of-line 引擎符号），不被 kdx 可执行文件或其他引擎库链接。
# 宿主支持库 kdxrpc_host 只被组合根 main 与测试链接（不进入 kdxbase/kdxgfx/kdxscene/kdxframe/
# kdxgame 的 import 闭包）；httplib 只出现在插件源码里。
#
# 打包排除：顶层 option KDX_RPC_PLUGIN=OFF 时不构建 kdxrpc（宿主库照建，运行时缺插件 =
# 一条错误日志 + 关闭 RPC，引擎/编辑器照常跑）。

# ── 宿主支持库：插件加载 / ABI 握手 / 请求队列 / 超时与停机结算 / 帧边界 poll ─────
add_library(kdxrpc_host STATIC)
target_sources(kdxrpc_host PUBLIC
    FILE_SET CXX_MODULES FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/host/rpc_host.cppm"
        "${CMAKE_CURRENT_SOURCE_DIR}/host/rpc_host_impl.cppm"
)
target_compile_features(kdxrpc_host PUBLIC cxx_std_23)
target_link_libraries(kdxrpc_host PUBLIC kdxbase ${CMAKE_DL_LIBS})

# ── 真插件：C++20 module + httplib 独立动态库（输出 build/kdx/plugins/）────────
if(KDX_RPC_PLUGIN)
    find_package(httplib CONFIG REQUIRED)
    add_library(kdxrpc SHARED)
    target_sources(kdxrpc PRIVATE
        FILE_SET CXX_MODULES FILES
            "${CMAKE_CURRENT_SOURCE_DIR}/plugin/rpc_plugin.cppm"
    )
    target_compile_features(kdxrpc PRIVATE cxx_std_23)
    # 只为取得 rpc_api / rpc_schema_generated / kdxstd 的 BMI（契约模块无 out-of-line 符号，
    # 静态库不会被拉进 .so 对象）。httplib 只在这里链接。
    target_link_libraries(kdxrpc PRIVATE kdxbase httplib::httplib)
    set_target_properties(kdxrpc PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/kdx/plugins"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/kdx/plugins"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/kdx/plugins"
    )
endif()

# ── 假插件：只给 kdx_tests / rpc_host 测试（不开端口；EXCLUDE_FROM_ALL）────────
add_library(kdx_rpc_fake_plugin SHARED EXCLUDE_FROM_ALL)
target_sources(kdx_rpc_fake_plugin PRIVATE
    FILE_SET CXX_MODULES FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fake_rpc_plugin.cppm"
)
target_compile_features(kdx_rpc_fake_plugin PRIVATE cxx_std_23)
target_link_libraries(kdx_rpc_fake_plugin PRIVATE kdxbase)
set_target_properties(kdx_rpc_fake_plugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/plugins"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/plugins"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/plugins"
)
