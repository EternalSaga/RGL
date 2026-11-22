// Vulkan 的「每帧」阶段：swapchain + renderpass / pipeline / framebuffer（随 resize 整组重建）、
// 以及一帧的 barrier / draw / 读回 / present。
//
// 阳性锚点的口径全在这里写死，报告不另作解释：
//   三角形顶点（NDC）A(-0.5,-0.5) B(0.5,-0.5) C(0,0.5)
//     → 视口矩形内 base = w/2、height = h/2 ⟹ 面积 = (1/2)(w/2)(h/2) = w*h/8
//     ⟹ 期望三角形像素数 = rectW*rectH/8（闭式，不靠截图标定）
//   质心 NDC (0, -1/6) → 帧缓冲 (w/2, 5h/12)，用来取「三角形内部」的真值像素。
//   清屏色与三角形色只用纯原色（分量 0.0 / 1.0）⟹ 无论 UNORM 还是 sRGB 编码，
//   都逐字节等于 0 / 255，所以读回是**逐字节相等**判定；且无 MSAA、无混合
//   ⟹「既不是三角形也不是背景」的像素数期望恰好是 0，不是「大概很少」。
#include "spike_vk_impl.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <vector>

namespace spike
{
namespace
{

/// 从 supportedFormats 里挑一个能做逐字节判定的 8bit 格式。
/// 返回 false ⟹ 上层必须把锚点标成「未验到」，不许退而求其次继续报 PASS。
bool ChooseFormat(std::vector<VkSurfaceFormatKHR> const& avail, VkSurfaceFormatKHR& out, std::string& why)
{
    static constexpr std::array<VkFormat, 4> kPreferred{VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
                                                        VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB};
    for (auto const f : kPreferred)
    {
        for (auto const& c : avail)
        {
            if (c.format == f)
            {
                out = c;
                why = std::format("命中优先表第 {} 项，候选共 {} 个",
                                  std::ranges::find(kPreferred, f) - kPreferred.begin() + 1, avail.size());
                return true;
            }
        }
    }
    if (!avail.empty())
    {
        out = avail.front();
        why = "没有可用的 8bit UNORM/SRGB 格式，退用第一个";
        return false;
    }
    out = {};
    why = "supportedFormats 为空";
    return false;
}

void BarrierImage(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                  VkPipelineStageFlags srcStage, VkAccessFlags srcAccess, VkPipelineStageFlags dstStage,
                  VkAccessFlags dstAccess)
{
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

bool EnsureReadbackBuffer(VkState& I, uint32_t w, uint32_t h, std::string& err)
{
    if (I.readbackBuffer && I.readbackW == w && I.readbackH == h)
        return true;
    auto const bytes = static_cast<VkDeviceSize>(w) * h * 4u;
    if (bytes > I.readbackBytes) // 只在长大时重分配（缩小沿用旧分配即可）
    {
        if (I.readbackBuffer)
        {
            vkDestroyBuffer(I.device, I.readbackBuffer, nullptr);
            vkFreeMemory(I.device, I.readbackMemory, nullptr);
            I.readbackBuffer = VK_NULL_HANDLE;
            I.readbackMemory = VK_NULL_HANDLE;
            I.readbackBytes = 0;
        }
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (auto const r = vkCreateBuffer(I.device, &bi, nullptr, &I.readbackBuffer); r != VK_SUCCESS)
        {
            err = std::format("vkCreateBuffer(readback) 失败: {}", VkResultName(r));
            return false;
        }
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(I.device, I.readbackBuffer, &req);
        uint32_t memType = 0xFFFFFFFFu;
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(I.physical, &mp);
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        {
            auto const want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
            {
                memType = i;
                break;
            }
        }
        if (memType == 0xFFFFFFFFu)
        {
            err = "找不到 HOST_VISIBLE|HOST_COHERENT 内存类型 —— 读回锚点无从建立";
            return false;
        }
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = memType;
        if (auto const r = vkAllocateMemory(I.device, &ai, nullptr, &I.readbackMemory); r != VK_SUCCESS)
        {
            err = std::format("vkAllocateMemory(readback) 失败: {}", VkResultName(r));
            return false;
        }
        if (auto const r = vkBindBufferMemory(I.device, I.readbackBuffer, I.readbackMemory, 0); r != VK_SUCCESS)
        {
            err = std::format("vkBindBufferMemory(readback) 失败: {}", VkResultName(r));
            return false;
        }
        I.readbackBytes = req.size;
    }
    I.readbackW = w;
    I.readbackH = h;
    return true;
}

} // namespace

bool CreateRenderTargets(VkState& I, std::string& err)
{
    // renderpass：单个颜色附件，进出都是 COLOR_ATTACHMENT_OPTIMAL，布局切换全交给显式 barrier
    //（读回侧因此始终知道「当前真布局」，不必猜）。
    VkAttachmentDescription attach{};
    attach.format = I.format;
    attach.samples = VK_SAMPLE_COUNT_1_BIT;
    attach.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attach.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attach.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attach.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attach.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attach.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &ref;

    std::array<VkSubpassDependency, 2> deps{
        VkSubpassDependency{VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_MEMORY_READ_BIT,
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_DEPENDENCY_BY_REGION_BIT},
        VkSubpassDependency{0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                            VK_ACCESS_MEMORY_READ_BIT, VK_DEPENDENCY_BY_REGION_BIT}};

    VkRenderPassCreateInfo rpInfo{};
    rpInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpInfo.attachmentCount = 1;
    rpInfo.pAttachments = &attach;
    rpInfo.subpassCount = 1;
    rpInfo.pSubpasses = &subpass;
    rpInfo.dependencyCount = static_cast<uint32_t>(deps.size());
    rpInfo.pDependencies = deps.data();
    if (auto const r = vkCreateRenderPass(I.device, &rpInfo, nullptr, &I.renderPass); r != VK_SUCCESS)
    {
        err = std::format("vkCreateRenderPass 失败: {}", VkResultName(r));
        return false;
    }

    // pipeline：无顶点缓冲（gl_VertexIndex）、viewport/scissor 动态、push constant 传三角形颜色
    VkPushConstantRange pcRange{VK_SHADER_STAGE_FRAGMENT_BIT, 0, static_cast<uint32_t>(4 * sizeof(float))};
    VkPipelineLayoutCreateInfo plInfo{};
    plInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plInfo.pushConstantRangeCount = 1;
    plInfo.pPushConstantRanges = &pcRange;
    if (auto const r = vkCreatePipelineLayout(I.device, &plInfo, nullptr, &I.pipelineLayout); r != VK_SUCCESS)
    {
        err = std::format("vkCreatePipelineLayout 失败: {}", VkResultName(r));
        return false;
    }

    // 字段顺序 sType, pNext, flags, stage, module, pName, pSpecializationInfo —— 少写一个就整体错位。
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{
        VkPipelineShaderStageCreateInfo{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr,
                                        0,
                                        VK_SHADER_STAGE_VERTEX_BIT, I.vsModule, "main", nullptr},
        VkPipelineShaderStageCreateInfo{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr,
                                        0,
                                        VK_SHADER_STAGE_FRAGMENT_BIT, I.fsModule, "main", nullptr}};

    VkPipelineVertexInputStateCreateInfo vin{};
    vin.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport seedViewport{0, 0, 1, 1, 0, 1};
    VkRect2D seedScissor{{0, 0}, {1, 1}};
    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.pViewports = &seedViewport;
    vp.scissorCount = 1;
    vp.pScissors = &seedScissor;
    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE; // 不靠「背面剔除后还在」证明画到了，数像素才是证据
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT; // 无 MSAA ⟹ otherPixels 期望恰为 0
    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                           VK_COLOR_COMPONENT_A_BIT;
    blend.blendEnable = VK_FALSE; // 无混合 ⟹ 读回的字节就是着色器写的那个
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &blend;
    std::array<VkDynamicState, 2> dyn{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynInfo{};
    dynInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynInfo.dynamicStateCount = static_cast<uint32_t>(dyn.size());
    dynInfo.pDynamicStates = dyn.data();

    VkGraphicsPipelineCreateInfo pipeInfo{};
    pipeInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipeInfo.stageCount = static_cast<uint32_t>(stages.size());
    pipeInfo.pStages = stages.data();
    pipeInfo.pVertexInputState = &vin;
    pipeInfo.pInputAssemblyState = &ia;
    pipeInfo.pViewportState = &vp;
    pipeInfo.pRasterizationState = &rs;
    pipeInfo.pMultisampleState = &ms;
    pipeInfo.pDepthStencilState = &ds;
    pipeInfo.pColorBlendState = &cb;
    pipeInfo.pDynamicState = &dynInfo;
    pipeInfo.layout = I.pipelineLayout;
    pipeInfo.renderPass = I.renderPass;
    if (auto const r = vkCreateGraphicsPipelines(I.device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &I.pipeline);
        r != VK_SUCCESS)
    {
        err = std::format("vkCreateGraphicsPipelines 失败: {}", VkResultName(r));
        return false;
    }

    I.frames.resize(I.views.size());
    for (size_t i = 0; i < I.views.size(); ++i)
    {
        VkFramebufferCreateInfo fb{};
        fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb.renderPass = I.renderPass;
        fb.attachmentCount = 1;
        fb.pAttachments = &I.views[i];
        fb.width = I.extent.width;
        fb.height = I.extent.height;
        fb.layers = 1;
        if (auto const r = vkCreateFramebuffer(I.device, &fb, nullptr, &I.frames[i]); r != VK_SUCCESS)
        {
            err = std::format("vkCreateFramebuffer 失败: {}", VkResultName(r));
            return false;
        }
    }
    return true;
}

bool CreateSyncObjects(VkState& I, uint32_t count, std::string& err)
{
    VkCommandBufferAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = I.cmdPool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = count;
    I.cmds.assign(count, VK_NULL_HANDLE);
    if (auto const r = vkAllocateCommandBuffers(I.device, &alloc, I.cmds.data()); r != VK_SUCCESS)
    {
        err = std::format("vkAllocateCommandBuffers 失败: {}", VkResultName(r));
        return false;
    }
    I.frameFence.assign(count, VK_NULL_HANDLE);
    I.acquireFence.assign(count, VK_NULL_HANDLE);
    I.presentSem.assign(count, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < count; ++i)
    {
        VkFenceCreateInfo fi{};
        fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT; // 起点视为已完成
        if (auto const r = vkCreateFence(I.device, &fi, nullptr, &I.frameFence[i]); r != VK_SUCCESS)
        {
            err = std::format("vkCreateFence 失败: {}", VkResultName(r));
            return false;
        }
        if (auto const r = vkCreateFence(I.device, &fi, nullptr, &I.acquireFence[i]); r != VK_SUCCESS)
        {
            err = std::format("vkCreateFence(acquire) 失败: {}", VkResultName(r));
            return false;
        }
        VkSemaphoreCreateInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (auto const r = vkCreateSemaphore(I.device, &si, nullptr, &I.presentSem[i]); r != VK_SUCCESS)
        {
            err = std::format("vkCreateSemaphore(present) 失败: {}", VkResultName(r));
            return false;
        }
    }
    return true;
}

void DestroySyncObjects(VkState& I)
{
    if (I.device != VK_NULL_HANDLE)
    {
        if (I.cmdPool && !I.cmds.empty())
            vkFreeCommandBuffers(I.device, I.cmdPool, static_cast<uint32_t>(I.cmds.size()), I.cmds.data());
        for (auto f : I.frameFence)
            if (f) vkDestroyFence(I.device, f, nullptr);
        for (auto f : I.acquireFence)
            if (f) vkDestroyFence(I.device, f, nullptr);
        for (auto s : I.presentSem)
            if (s) vkDestroySemaphore(I.device, s, nullptr);
    }
    I.cmds.clear();
    I.frameFence.clear();
    I.acquireFence.clear();
    I.presentSem.clear();
    I.slot = 0;
}

void DestroyRenderTargets(VkState& I)
{
    if (I.device == VK_NULL_HANDLE)
        return;
    for (auto fb : I.frames)
        if (fb) vkDestroyFramebuffer(I.device, fb, nullptr);
    I.frames.clear();
    if (I.pipeline) vkDestroyPipeline(I.device, I.pipeline, nullptr);
    if (I.pipelineLayout) vkDestroyPipelineLayout(I.device, I.pipelineLayout, nullptr);
    if (I.renderPass) vkDestroyRenderPass(I.device, I.renderPass, nullptr);
    I.pipeline = VK_NULL_HANDLE;
    I.pipelineLayout = VK_NULL_HANDLE;
    I.renderPass = VK_NULL_HANDLE;
}

void SpikeVk::DestroySwapchain()
{
    auto& I = *m_state;
    if (I.device != VK_NULL_HANDLE)
        vkDeviceWaitIdle(I.device);
    DestroyRenderTargets(I);
    DestroySyncObjects(I);
    for (auto v : I.views)
        if (v) vkDestroyImageView(I.device, v, nullptr);
    I.views.clear();
    if (I.swapchain)
    {
        vkDestroySwapchainKHR(I.device, I.swapchain, nullptr);
        I.swapchain = VK_NULL_HANDLE;
    }
    if (I.readbackBuffer)
    {
        vkDestroyBuffer(I.device, I.readbackBuffer, nullptr);
        vkFreeMemory(I.device, I.readbackMemory, nullptr);
        I.readbackBuffer = VK_NULL_HANDLE;
        I.readbackMemory = VK_NULL_HANDLE;
    }
    I.images.clear();
    I.layouts.clear();
    I.readbackBytes = 0;
    I.readbackW = I.readbackH = 0;
}

bool SpikeVk::RecreateSwapchain(uint32_t wPx, uint32_t hPx, std::string& err)
{
    auto& I = *m_state;
    if (!m_ready || I.surface == VK_NULL_HANDLE)
    {
        err = "Init 未完成就调 RecreateSwapchain";
        return false;
    }

    // 先整组销毁旧的，再建新的。**不用 oldSwapchain 复用**：那条路要求旧的 image view /
    // framebuffer 全部活着并手动销毁，漏一个就变成 VVL 的 object-leaked 报告——
    // 对本 spike 而言「零泄漏」比省下几毫秒重建时间重要得多。
    DestroySwapchain();

    VkSurfaceCapabilitiesKHR caps{};
    if (auto const r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(I.physical, I.surface, &caps); r != VK_SUCCESS)
    {
        err = std::format("vkGetPhysicalDeviceSurfaceCapabilitiesKHR 失败: {}", VkResultName(r));
        return false;
    }

    uint32_t nFmt = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(I.physical, I.surface, &nFmt, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(nFmt);
    vkGetPhysicalDeviceSurfaceFormatsKHR(I.physical, I.surface, &nFmt, fmts.data());
    VkSurfaceFormatKHR chosen{};
    std::string fmtWhy;
    bool const byteExact = ChooseFormat(fmts, chosen, fmtWhy);
    I.format = chosen.format;
    I.colorspace = chosen.colorSpace;
    m_readings.formatIsSrgb = (I.format == VK_FORMAT_B8G8R8A8_SRGB || I.format == VK_FORMAT_R8G8B8A8_SRGB);
    m_readings.surfaceFormat = std::format("{} + {}", VkFormatName(I.format),
                                           m_readings.formatIsSrgb ? "sRGB 编码" : "线性/UNORM");
    m_readings.surfaceFormatWhy = fmtWhy;
    m_readings.anchorFormatByteExact = byteExact;

    uint32_t nMode = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(I.physical, I.surface, &nMode, nullptr);
    std::vector<VkPresentModeKHR> modes(nMode);
    vkGetPhysicalDeviceSurfacePresentModesKHR(I.physical, I.surface, &nMode, modes.data());
    // 钉 FIFO：读数要可复现（MAILBOX/IMMEDIATE 的 fps 会随 GPU 忙闲漂，就没法当锚点用）。
    // 默认 MAILBOX：编辑器视口低延迟优先。FIFO 会把「窗口被遮挡 / 合成器不发帧回调」
    // 直接变成 GUI 卡顿（实测 Wayland+FIFO：fps 12.9、事件延迟中位数 663ms）。
    auto const hasMailbox = std::ranges::find(modes, VK_PRESENT_MODE_MAILBOX_KHR) != modes.end();
    auto const hasFifo = std::ranges::find(modes, VK_PRESENT_MODE_FIFO_KHR) != modes.end();
    if (m_preferMailbox && hasMailbox)
        I.presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
    else if (hasFifo)
        I.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    else
        I.presentMode = modes.empty() ? VK_PRESENT_MODE_FIFO_KHR : modes.front();
    m_readings.presentModeRequested = m_preferMailbox ? "MAILBOX" : "FIFO";
    m_readings.presentModeFallback =
        (I.presentMode == VK_PRESENT_MODE_MAILBOX_KHR || !m_preferMailbox) ? "" : "（请求的模式不被支持，已退用）";
    std::string modeList;
    for (auto m : modes)
        modeList += (modeList.empty() ? "" : ",") + PresentModeName(m);
    m_readings.presentMode = std::format("{} (supported: {})", PresentModeName(I.presentMode), modeList);

    auto wantW = caps.currentExtent.width;
    auto wantH = caps.currentExtent.height;
    if (wantW == 0xFFFFFFFFu || wantH == 0xFFFFFFFFu || wantW == 0 || wantH == 0)
    {
        // Wayland 上 currentExtent 未定 = 合成器还没 configure 这个 surface（或建的 surface
        // 根本不会被 configure，见 spike_gdk.cpp 的判据注释）。这时退用 GTK 自己报的
        // 窗口像素尺寸，并把「退路用过」记进读数——不然是静默用猜的尺寸建 swapchain。
        if (wPx == 0 || hPx == 0)
        {
            err = std::format("surface currentExtent 未定（{}x{}）且调用方没给兜底尺寸", wantW, wantH);
            return false;
        }
        m_readings.extentSource = std::format("兜底用 GTK 窗口像素尺寸 {}x{}（currentExtent 原值 {}x{}）", wPx, hPx,
                                              wantW, wantH);
        wantW = wPx;
        wantH = hPx;
    }
    else
    {
        m_readings.extentSource = "surface 的 currentExtent（合成器已 configure）";
    }
    if (caps.maxImageExtent.width == 0 || caps.maxImageExtent.height == 0)
    {
        err = "maxImageExtent 是 0 —— 这个 surface 还不能用来建 swapchain";
        return false;
    }
    if (caps.minImageExtent.width > caps.maxImageExtent.width ||
        caps.minImageExtent.height > caps.maxImageExtent.height)
    {
        // std::clamp 在 lo > hi 时是 UB，这里显式挡掉并出声。
        err = std::format("驱动给的 extent 区间自相矛盾: min={}x{} max={}x{}", caps.minImageExtent.width,
                          caps.minImageExtent.height, caps.maxImageExtent.width, caps.maxImageExtent.height);
        return false;
    }
    wantW = std::clamp(wantW, caps.minImageExtent.width, caps.maxImageExtent.width);
    wantH = std::clamp(wantH, caps.minImageExtent.height, caps.maxImageExtent.height);
    if (wantW == 0 || wantH == 0)
    {
        // 实测：X11 下窗口刚 realize、还没被映射时 currentExtent 会报 0x0。
        // 把 0 交给 vkCreateSwapchainKHR 不会报错（WSI 规范里 0 表示「用 currentExtent」），
        // 于是造出一个尺寸不明的 swapchain，后面每帧都失败 —— 所以 0 一律当「还没就绪」。
        err = std::format("夹取后 extent 仍是 0x0（min={}x{}）—— surface 尚未可见，等下一轮重试",
                          caps.minImageExtent.width, caps.minImageExtent.height);
        return false;
    }
    I.extent = VkExtent2D{wantW, wantH};
    // RectPx 是 {x,y,w,h} 四个字段；这里必须用指定初始化——写成 {wantW, wantH}
    // 会把宽高落到 x/y 上（实测踩过：读数里 extent 全 0，视口矩形被夹成 0x0）。
    m_readings.extent = RectPx{.x = 0, .y = 0, .w = wantW, .h = wantH};
    m_readings.surfaceExtentRaw = std::format("currentExtent={}x{} min={}x{} max={}x{}", caps.currentExtent.width,
                                              caps.currentExtent.height, caps.minImageExtent.width,
                                              caps.minImageExtent.height, caps.maxImageExtent.width,
                                              caps.maxImageExtent.height);

    I.preTransform = (caps.supportedTransforms & caps.currentTransform) ? caps.currentTransform
                                                                        : VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    m_readings.preTransform = std::format("used={} (currentTransform={} supported={:#x})",
                                          VkTransformName(I.preTransform),
                                          VkTransformName(caps.currentTransform), caps.supportedTransforms);

    I.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
                           ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                           : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    m_readings.compositeAlpha = std::format("{} (supported={:#x})", VkAlphaName(I.compositeAlpha),
                                            caps.supportedCompositeAlpha);

    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && imageCount > caps.maxImageCount)
        imageCount = caps.maxImageCount;

    VkSwapchainCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    ci.surface = I.surface;
    ci.minImageCount = imageCount;
    ci.imageFormat = I.format;
    ci.imageColorSpace = I.colorspace;
    ci.imageExtent = I.extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    std::array<uint32_t, 2> fams{I.gfxFamily, I.presentFamily};
    if (I.gfxFamily != I.presentFamily)
    {
        ci.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        ci.queueFamilyIndexCount = static_cast<uint32_t>(fams.size());
        ci.pQueueFamilyIndices = fams.data();
    }
    else
    {
        ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    ci.preTransform = I.preTransform;
    ci.compositeAlpha = I.compositeAlpha;
    ci.presentMode = I.presentMode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = VK_NULL_HANDLE;

    if (auto const r = vkCreateSwapchainKHR(I.device, &ci, nullptr, &I.swapchain); r != VK_SUCCESS)
    {
        err = std::format("vkCreateSwapchainKHR({}x{}) 失败: {}", wantW, wantH, VkResultName(r));
        return false;
    }
    ++I.creations;

    uint32_t n = 0;
    vkGetSwapchainImagesKHR(I.device, I.swapchain, &n, nullptr);
    I.images.resize(n);
    vkGetSwapchainImagesKHR(I.device, I.swapchain, &n, I.images.data());
    I.layouts.assign(n, VK_IMAGE_LAYOUT_UNDEFINED); // 新 image 内容未定义，布局也是

    I.views.resize(n);
    for (uint32_t i = 0; i < n; ++i)
    {
        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = I.images[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = I.format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (auto const r = vkCreateImageView(I.device, &vi, nullptr, &I.views[i]); r != VK_SUCCESS)
        {
            err = std::format("vkCreateImageView 失败: {}", VkResultName(r));
            return false;
        }
    }

    m_readings.imageCount = n;
    if (!CreateSyncObjects(I, n, err))
        return false;
    if (!CreateRenderTargets(I, err))
        return false;

    m_needsRecreate = false;
    return true;
}

bool SpikeVk::Draw(DrawArgs const& args, ReadbackResult* outReadback, std::string& err)
{
    auto& I = *m_state;
    if (!I.HasSwapchain())
    {
        err = "没有 swapchain";
        return false;
    }

    auto const rect = args.viewport;
    if (rect.w == 0 || rect.h == 0 || rect.x + rect.w > I.extent.width || rect.y + rect.h > I.extent.height)
    {
        err = std::format("视口矩形 {}+{} {}x{} 越出 swapchain extent {}x{}"
                          "（surface 尺寸由窗口系统定，视口矩形要等它稳定后再算）",
                          rect.x, rect.y, rect.w, rect.h, I.extent.width, I.extent.height);
        return false;
    }

    // ① acquire：用轮转槽的 fence（此刻还不知道 imageIndex）
    auto const slot = I.slot;
    I.slot = (I.slot + 1) % static_cast<uint32_t>(I.acquireFence.size());
    vkResetFences(I.device, 1, &I.acquireFence[slot]);
    uint32_t imageIndex = 0;
    auto const ar = vkAcquireNextImageKHR(I.device, I.swapchain, UINT64_MAX, VK_NULL_HANDLE, I.acquireFence[slot],
                                          &imageIndex);
    if (ar == VK_ERROR_OUT_OF_DATE_KHR)
    {
        err = "OUT_OF_DATE";
        m_needsRecreate = true;
        return false;
    }
    if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR)
    {
        err = std::format("vkAcquireNextImageKHR 失败: {}", VkResultName(ar));
        return false;
    }
    if (ar == VK_SUBOPTIMAL_KHR)
        m_needsRecreate = true; // Wayland 改尺寸后常先给 SUBOPTIMAL

    // acquire 用的是 fence（不是信号量）⟹ 必须在这里等它，否则 VVL 直接报
    // UNASSIGNED-non-acquired-swapchain-image-used / MissingAcquireWait（实测 30 条）。
    if (auto const r = vkWaitForFences(I.device, 1, &I.acquireFence[slot], VK_TRUE, 2'000'000'000ull);
        r != VK_SUCCESS)
    {
        err = std::format("等 acquire fence 失败: {}", VkResultName(r));
        return false;
    }

    // ② 现在可以按 image 下标取对象了：重新 acquire 到同一 image，说明它上一次
    //    present 的等待链已结束、提交也已完成（frameFence 已 signal），可以直接复用。
    vkWaitForFences(I.device, 1, &I.frameFence[imageIndex], VK_TRUE, UINT64_MAX);
    vkResetFences(I.device, 1, &I.frameFence[imageIndex]);

    if (args.readback && !EnsureReadbackBuffer(I, rect.w, rect.h, err))
        return false;

    auto const cmd = I.cmds[imageIndex];
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    if (auto const r = vkBeginCommandBuffer(cmd, &begin); r != VK_SUCCESS)
    {
        err = std::format("vkBeginCommandBuffer 失败: {}", VkResultName(r));
        return false;
    }

    auto const from = I.layouts[imageIndex];
    BarrierImage(cmd, I.images[imageIndex], from, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 from == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT
                                                         : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    I.layouts[imageIndex] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkClearValue clearValue{};
    clearValue.color.float32[0] = args.bgColor[0];
    clearValue.color.float32[1] = args.bgColor[1];
    clearValue.color.float32[2] = args.bgColor[2];
    clearValue.color.float32[3] = 1.0f;

    VkRenderPassBeginInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass = I.renderPass;
    rp.framebuffer = I.frames[imageIndex];
    rp.renderArea = {{0, 0}, I.extent}; // 整个 surface 都清：视口只是其中一块矩形
    rp.clearValueCount = 1;
    rp.pClearValues = &clearValue;

    vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
    // 忘了这一句的话驱动会直接段错误（实测：崩在 libvulkan_radeon 内部，
    // 而 VVL 的 VUID-vkCmdDraw-None-08606 才是真正的原因）。
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, I.pipeline);
    VkViewport vpRect{static_cast<float>(rect.x), static_cast<float>(rect.y), static_cast<float>(rect.w),
                      static_cast<float>(rect.h), 0.0f, 1.0f};
    VkRect2D scissor{{static_cast<int32_t>(rect.x), static_cast<int32_t>(rect.y)}, {rect.w, rect.h}};
    vkCmdSetViewport(cmd, 0, 1, &vpRect);
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    float const tri[4] = {args.triColor[0], args.triColor[1], args.triColor[2], 1.0f};
    vkCmdPushConstants(cmd, I.pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(tri), tri);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);

    // 读回：COLOR → TRANSFER_SRC → copy → PRESENT_SRC。全部在 present 之前的同一次 submit 里。
    if (args.readback)
    {
        BarrierImage(cmd, I.images[imageIndex], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_ACCESS_TRANSFER_READ_BIT);
        I.layouts[imageIndex] = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {static_cast<int32_t>(rect.x), static_cast<int32_t>(rect.y), 0};
        region.imageExtent = {rect.w, rect.h, 1};
        vkCmdCopyImageToBuffer(cmd, I.images[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, I.readbackBuffer,
                               1, &region);

        BarrierImage(cmd, I.images[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                     VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
        I.layouts[imageIndex] = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    }
    else
    {
        BarrierImage(cmd, I.images[imageIndex], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
        I.layouts[imageIndex] = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    }

    vkEndCommandBuffer(cmd);

    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    // 没有 wait 信号量：acquire 的 fence 已在 CPU 侧等过，image 的所有权已经到手。
    submit.waitSemaphoreCount = 0;
    submit.pWaitSemaphores = nullptr;
    submit.pWaitDstStageMask = nullptr;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &I.presentSem[imageIndex];
    if (auto const r = vkQueueSubmit(I.gfxQueue, 1, &submit, I.frameFence[imageIndex]); r != VK_SUCCESS)
    {
        err = std::format("vkQueueSubmit 失败: {}", VkResultName(r));
        return false;
    }

    if (args.readback && outReadback)
    {
        auto const wr = vkWaitForFences(I.device, 1, &I.frameFence[imageIndex], VK_TRUE, 2'000'000'000ull);
        if (wr != VK_SUCCESS)
        {
            outReadback->failReason = "等读回 fence 失败: " + VkResultName(wr);
            return false;
        }
        void* data = nullptr;
        if (auto const r = vkMapMemory(I.device, I.readbackMemory, 0, VK_WHOLE_SIZE, 0, &data); r != VK_SUCCESS)
        {
            outReadback->failReason = "vkMapMemory 失败: " + VkResultName(r);
            return false;
        }
        auto const* px = static_cast<uint8_t const*>(data);

        uint8_t expTri[4] = {};
        uint8_t expBg[4] = {};
        bool const packed =
            PackPixel(I.format, args.triColor[0], args.triColor[1], args.triColor[2], 1.0f, expTri) &&
            PackPixel(I.format, args.bgColor[0], args.bgColor[1], args.bgColor[2], 1.0f, expBg);
        outReadback->expectedTri = {expTri[0], expTri[1], expTri[2], expTri[3]};
        outReadback->expectedBg = {expBg[0], expBg[1], expBg[2], expBg[3]};
        if (!packed)
        {
            outReadback->failReason = "swapchain 格式 " + VkFormatName(I.format) +
                                      " 不是可逐字节判定的 8bit 格式 ⟹ 锚点未验到";
            vkUnmapMemory(I.device, I.readbackMemory);
            return false;
        }

        uint64_t tri2 = 0, bg2 = 0, other = 0;
        for (uint32_t y = 0; y < rect.h; ++y)
        {
            auto const* row = px + static_cast<size_t>(y) * rect.w * 4u;
            for (uint32_t x = 0; x < rect.w; ++x)
            {
                auto const* p = row + static_cast<size_t>(x) * 4u;
                if (std::memcmp(p, expTri, 4) == 0)
                    ++tri2;
                else if (std::memcmp(p, expBg, 4) == 0)
                    ++bg2;
                else
                    ++other;
            }
        }
        auto const at = [&](uint32_t x, uint32_t y) {
            uint32_t v = 0;
            std::memcpy(&v, px + (static_cast<size_t>(y) * rect.w + x) * 4u, 4);
            return v;
        };
        outReadback->triPixels = tri2;
        outReadback->bgPixels = bg2;
        outReadback->otherPixels = other;
        outReadback->rectW = rect.w;
        outReadback->rectH = rect.h;
        outReadback->cornerPixel = at(0, 0);
        outReadback->centerPixel = at(rect.w / 2, (5u * rect.h) / 12u); // 质心，见文件头推导
        outReadback->ok = true;
        vkUnmapMemory(I.device, I.readbackMemory);
    }

    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &I.presentSem[imageIndex];
    pi.swapchainCount = 1;
    pi.pSwapchains = &I.swapchain;
    pi.pImageIndices = &imageIndex;
    VkResult presentInner = VK_SUCCESS;
    pi.pResults = &presentInner;
    auto const r = vkQueuePresentKHR(I.presentQueue, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || presentInner == VK_ERROR_OUT_OF_DATE_KHR)
    {
        err = "OUT_OF_DATE";
        m_needsRecreate = true;
        return false;
    }
    if (r == VK_SUBOPTIMAL_KHR || presentInner == VK_SUBOPTIMAL_KHR)
        m_needsRecreate = true;
    else if (r != VK_SUCCESS || presentInner != VK_SUCCESS)
    {
        err = std::format("vkQueuePresentKHR 失败: {} / {}", VkResultName(r), VkResultName(presentInner));
        return false;
    }
    return true;
}

uint32_t SpikeVk::Creations() const { return m_state->creations; }

} // namespace spike
