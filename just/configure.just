# ASan/UBSan 诊断构建：开关本体 = 根 CMakeLists 的 KDX_ASAN；运行期 env 与取证批 → git:docs/债140_跨驱动与上游取证.md
# 打开 ASan/UBSan 诊断构建
asan-on:
    @cmake -B {{ BUILD }} -DKDX_ASAN=ON

# 关闭 ASan/UBSan 诊断构建
asan-off:
    @cmake -B {{ BUILD }} -DKDX_ASAN=OFF

# 条数与构成不在这里抄：唯一真相源 = cmake/KdxReflection.cmake 的 kdx_reflect_* 调用；kdx/generated/ 随改动提交
# 重跑反射管线（改 shaders/*.slang / *_schema.lua / tools/templates 后必跑）
reflect:
    @cmake --build {{ BUILD }} --target reflect

# 重生成 FSR shader blob（改 vendor 的 shader 契约后）
fsr-blobs *ARGS="":
    @python "{{ WORKSPACE }}/third_party/fsr/tools/gen_ffx_shader_blobs.py" {{ ARGS }}

# FSR blob SHA1 护栏 + 反射名对账（提交前）
fsr-check:
    @python "{{ WORKSPACE }}/third_party/fsr/tools/gen_ffx_shader_blobs.py" --check

# NVIDIA headless surface 用的 WSI Layer（vendored，MIT；仅 Linux；产物不装系统层）
wsi-layer:
    cmake -S "{{ WSI_LAYER_SRC }}" -B "{{ WSI_LAYER_BUILD }}" \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_WSI_HEADLESS=ON \
        -DBUILD_WSI_WAYLAND=OFF -DBUILD_WSI_DISPLAY=OFF
    cmake --build "{{ WSI_LAYER_BUILD }}" --parallel "{{ NPROC }}"
