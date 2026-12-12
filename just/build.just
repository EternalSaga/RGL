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

# build/ 挂 zram 内存盘并从 build.disk/ 冷备恢复（需 sudo；每天开工第一条）
build-mount:
    @sh "{{ WORKSPACE }}/tools/build_zram.sh" mount

# build/ 回写到 build.disk/ 冷备（挂载期间随时可跑）
build-sync:
    @sh "{{ WORKSPACE }}/tools/build_zram.sh" sync

# 回写并卸载 zram（收工；之后先 build-mount 再构建）
build-umount:
    @sh "{{ WORKSPACE }}/tools/build_zram.sh" umount

# 查看 build/ 是否在 zram 上、压缩率与冷备大小
build-mem-status:
    @sh "{{ WORKSPACE }}/tools/build_zram.sh" status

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
