// nrd_probe.cpp —— NRD vendor 的 CPU 侧契约探针（无 Vulkan、无设备）。
//
// 目的：在接 descriptor-set 后端之前，把 NRD 实例暴露的 pipeline / 资源池 / 常量缓冲
// 契约打印出来。它只验证“库能链、实例能建、Desc 可读”，不证明任何图像质量。
#include <NRD.h>

#include <cstdio>

int main() {
    const nrd::LibraryDesc* lib = nrd::GetLibraryDesc();
    std::printf("NRD %u.%u.%u\n", lib->versionMajor, lib->versionMinor, lib->versionBuild);
    std::printf("SPIRV offsets: sampler=%u texture=%u cb=%u storage=%u\n",
        lib->spirvBindingOffsets.samplerOffset, lib->spirvBindingOffsets.textureOffset,
        lib->spirvBindingOffsets.constantBufferOffset,
        lib->spirvBindingOffsets.storageTextureAndBufferOffset);

    const nrd::DenoiserDesc denoiser{0u, nrd::Denoiser::REBLUR_DIFFUSE};
    nrd::InstanceCreationDesc creation{};
    creation.denoisers = &denoiser;
    creation.denoisersNum = 1;
    nrd::Instance* instance = nullptr;
    const nrd::Result create = nrd::CreateInstance(creation, instance);
    std::printf("CreateInstance=%u\n", static_cast<unsigned>(create));
    if (create != nrd::Result::SUCCESS || instance == nullptr)
        return 1;

    const nrd::InstanceDesc* desc = nrd::GetInstanceDesc(*instance);
    std::printf("spaces: resources=%u cb+samplers=%u\n",
        desc->resourcesSpaceIndex, desc->constantBufferAndSamplersSpaceIndex);
    std::printf("base registers: cb=%u samplers=%u resources=%u cbMax=%u\n",
        desc->constantBufferRegisterIndex, desc->samplersBaseRegisterIndex,
        desc->resourcesBaseRegisterIndex, desc->constantBufferMaxDataSize);
    std::printf("pipelines=%u samplers=%u permanentPool=%u transientPool=%u\n",
        desc->pipelinesNum, desc->samplersNum, desc->permanentPoolSize, desc->transientPoolSize);
    for (uint32_t i = 0; i < desc->permanentPoolSize; ++i)
        std::printf("perm[%u] format=%u downsample=%u\n", i,
            static_cast<unsigned>(desc->permanentPool[i].format),
            desc->permanentPool[i].downsampleFactor);
    for (uint32_t i = 0; i < desc->transientPoolSize; ++i)
        std::printf("trans[%u] format=%u downsample=%u\n", i,
            static_cast<unsigned>(desc->transientPool[i].format),
            desc->transientPool[i].downsampleFactor);
    for (uint32_t i = 0; i < desc->samplersNum; ++i)
        std::printf("sampler[%u] type=%u\n", i, static_cast<unsigned>(desc->samplers[i]));
    for (uint32_t i = 0; i < desc->pipelinesNum; ++i) {
        const nrd::PipelineDesc& p = desc->pipelines[i];
        std::printf("pipe[%u] entry=%s cb=%u ranges=%u", i, desc->shaderEntryPoint,
            p.hasConstantData ? 1u : 0u, p.resourceRangesNum);
        for (uint32_t r = 0; r < p.resourceRangesNum; ++r)
            std::printf(" [%u:%u]", static_cast<unsigned>(p.resourceRanges[r].descriptorType),
                p.resourceRanges[r].descriptorsNum);
        std::printf("\n");
    }
    std::printf("descriptor pool: perSetTex=%u perSetStorage=%u totalTex=%u totalStorage=%u sets=%u\n",
        desc->descriptorPoolDesc.perSetTexturesMaxNum,
        desc->descriptorPoolDesc.perSetStorageTexturesMaxNum,
        desc->descriptorPoolDesc.totalTexturesNum,
        desc->descriptorPoolDesc.totalStorageTexturesNum,
        desc->descriptorPoolDesc.setsMaxNum);
    for (uint32_t i = 0; i < desc->pipelinesNum; ++i) {
        const nrd::PipelineDesc& p = desc->pipelines[i];
        std::printf("pipe[%u] ranges=%u tex=%u storage=%u cb=%d spirv=%zu\n", i,
            p.resourceRangesNum,
            p.resourceRangesNum > 0 ? p.resourceRanges[0].descriptorsNum : 0u,
            p.resourceRangesNum > 1 ? p.resourceRanges[1].descriptorsNum : 0u,
            p.hasConstantData ? 1 : 0, p.computeShaderSPIRV.size);
    }
    nrd::DestroyInstance(*instance);
    return 0;
}
