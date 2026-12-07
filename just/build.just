# 直接调 cmake ⟹ 退出码天然透传；别改回「没人接返回值」的 subprocess.call（历史坑见 docs/构建.md）
# 增量编译（先 just config）
build:
    @test -f "{{ BUILD }}/build.ninja" || { echo "Error: Run just config first."; exit 1; }
    @cmake --build "{{ BUILD }}" --parallel {{ NPROC }}

# 全量编译基准：clean-all + config + 计时编译
profile:
    just clean-all
    just config
    time just build

# 纯增量编译基准
profile-fast:
    just clean
    time just build

# 一键配置并编译 Release
build-release COMPILER="default":
    just config {{ COMPILER }} Release
    just build

# 一键配置并编译 Debug
build-debug COMPILER="default":
    just config {{ COMPILER }} Debug
    just build

# 清理 CMake 产物（保留 build/ 配置）
clean:
    @if [ -d "{{ BUILD }}" ]; then cmake --build "{{ BUILD }}" --target clean; fi

# 删除整个 build/ 目录
clean-all:
    @rm -rf "{{ BUILD }}"

# clean-all + build-release
all:
    just clean-all
    just build-release
