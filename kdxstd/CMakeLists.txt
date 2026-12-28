add_library(kdxstd STATIC)
target_sources(kdxstd PUBLIC
    FILE_SET CXX_MODULES
    FILES kdxstd.cppm
)
target_compile_features(kdxstd PUBLIC cxx_std_23)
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