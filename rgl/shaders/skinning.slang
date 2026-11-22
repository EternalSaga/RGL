// 骨骼动画 B1b：共享 GPU 蒙皮核（被 model.mesh.slang import；非入口单元，不单独编 SPV）。
//
// 拆的判据 = 生命周期 / 数据流方向：本模块只做「ObjectSkin + 独立蒙皮顶点流 + 关节调色板
// → 逐顶点 pos/nrm/tan」这一个变换，输入输出的生命周期都在一次 mesh 调用内；它不认识
// 顶点 buffer 的装载（model.slang）、per-object 几何（scene_tables.slang）、也不发 draw。
// 将来 shadow.mesh / izb_mask.mesh 接蒙皮（B2）只 import 本文件，不复制第二份公式。
//
// 门关（jointCount == 0，无蒙皮资产 / animation.enabled=false）在第一行原样返回，
// pos/nrm/tan 一个 bit 不动 ⟹ 门关逐位不变是构造性的，不靠"算了但值恰好相同"。
import scene;

// 两张表的子范围描述符同号（SceneDataService::writeRegionDescriptors，binding 58/59）。
// 与批 T1 的 scene_tables.slang 同纪律：未声明这两条 binding 的 SPV 由批 M 声明过滤裁掉。
[[vk::binding(58, 0)]]
StructuredBuffer<ObjectSkin> objectSkinTable;

[[vk::binding(59, 0)]]
StructuredBuffer<ObjectMatrix> jointPaletteTable;

ObjectSkin readObjectSkin(uint objectIndex) {
    return objectSkinTable[objectIndex];
}

// 单实例关节数上限（资产实测 24；薯片值防畸形数据让 CPU 写端越界）。CPU 侧启动预检 +
// animationSystem 的 logger->error 才是异常的出声面，shader 这里只做防御性早退。
static const uint kMaxJointsPerInstance = 256u;

/**
 * 逐顶点 4 骨加权蒙皮（资产局部空间；实例矩阵由下游 objectMatrixTable 另乘，不在此合并）。
 *
 * @param s          本 objectSlot 的 ObjectSkin（BDA 地址 + 调色板起点 + jointCount）
 * @param vertexIndex 去索引顶点下标（独立蒙皮顶点流与主顶点流等长同序）
 * @param pos/nrm/tan 入出参：读到的原始顶点属性 → 蒙皮后的顶点属性
 *
 * 策略说明（jointCount 异常大）：> 上限（256）按不蒙皮处理直接返回，不 clamp、
 * 不读越界调色板，也不在像素上造哨兵色——绑定姿态下"不蒙皮"与"正确蒙皮"本就逐位相同，
 * 像素哨兵只会污染门开/门关对拍判据；真正的暴露点 = CPU 侧启动预检抛错 / 运行期
 * logger->error + 该实例 jointCount 置 0（见 animationSystem）。
 * paletteOffset + jointIndex **不做 clamp**：哨兵契约要求越界索引读到毒值必炸（scene data
 * 表尾 0xFFC00000），clamp 掉 = 把护栏拆了。
 */
void skinVertex(ObjectSkin s, uint vertexIndex, inout float3 pos, inout float3 nrm, inout float4 tan) {
    if (s.jointCount == 0u)
        return;
    if (s.jointCount > kMaxJointsPerInstance)
        return;

    // BDA 重组 64 位地址（先例 = rtgi_hit.slang / rtgi_probe_grid.comp.slang 的顶点地址）。
    const uint64_t skinBase
        = (uint64_t(s.skinVertexAddressHi) << 32u) | uint64_t(s.skinVertexAddressLo);
    const uint64_t vaddr = skinBase + uint64_t(vertexIndex) * 16u;  // SkinVertex = 16B/顶点
    // joints/weights 各 = ushort4（8B），按两个 32 位字读回再拆高低半字——Slang 没有
    // `ushort4` 这个名字，且 32 位 BDA 读不需要 Int16 buffer 能力；字节布局与
    // gltf_skin::SkinVertex（glm::u16vec4 joints@0 / weights@8）逐位同。
    const uint2 jointWords = *(uint2*)(uint64_t(vaddr));
    const uint2 weightWords = *(uint2*)(uint64_t(vaddr + 8u));

    const uint4 j = uint4(jointWords.x & 0xFFFFu, jointWords.x >> 16u,
                          jointWords.y & 0xFFFFu, jointWords.y >> 16u);
    const float4 w = float4(float(weightWords.x & 0xFFFFu), float(weightWords.x >> 16u),
                            float(weightWords.y & 0xFFFFu), float(weightWords.y >> 16u)) / 65535.0;

    float3 skinnedPos = float3(0.0);
    float3 skinnedNrm = float3(0.0);
    float3 skinnedTan = float3(0.0);
    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        const ObjectMatrix m = jointPaletteTable[s.paletteOffset + j[i]];
        // 🔴 列组合（scene.slang 的 clipPos / mulM 原话）：ObjectMatrix 的 c0..c3 是
        // **列**，`float4x4(c0,c1,c2,c3)` 在 Slang/HLSL 把入参当**行**，列主序内存会被
        // 读成转置 —— 带旋转的非对称变换直接炸形。位置吃满 4 列（含平移 c3）；
        // 法线/切线只吃 c0/c1/c2 的 3×3 旋转部分（无平移），最后各自归一化。
        skinnedPos += (m.c0.xyz * pos.x + m.c1.xyz * pos.y + m.c2.xyz * pos.z + m.c3.xyz) * w[i];
        skinnedNrm += (m.c0.xyz * nrm.x + m.c1.xyz * nrm.y + m.c2.xyz * nrm.z) * w[i];
        skinnedTan += (m.c0.xyz * tan.x + m.c1.xyz * tan.y + m.c2.xyz * tan.z) * w[i];
    }
    pos = skinnedPos;
    nrm = normalize(skinnedNrm);
    tan = float4(normalize(skinnedTan), tan.w);  // 手性 w 原样透传（同 worldTangent 约定）
}
