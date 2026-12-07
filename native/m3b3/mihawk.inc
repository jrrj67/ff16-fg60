/* mihawk.inc - FF16 experiment: MihawkGen in place of LSFG (G6_MIHAWK=1, included by loop_label_paced.inc).
 *
 * MihawkGen is the neural frame generator of LPZ-Framegen (github.com/Lilpez/LPZ-Framegen, GPL-3.0-or-later, by Mihawk).
 * LPZ runs it as precompiled GPU code written straight into one game's command buffers on a base PS5. Here the same
 * shaders (mihawk/: the GLSL sources and LPZ's SPIR-V) run through this module's Vulkan device instead, with LPZ's pass
 * graph (mihawk/pipe.h) and weights (mihawk/weights.c) unchanged: 40 compute passes - both frames downsampled to 512x288
 * and pooled to 32x18, a four-level recurrent network for the flow and the blend mask, the 4K warp and blend (final_C),
 * then RCAS sharpening.
 *
 * It takes the place of lsfg::Backend in the paced loop: two 4K R8G8B8A8 frame images (a ring: this frame and the last
 * one) and one output image, each tiled like the display buffers (COLOR_ATTACHMENT usage, as LSFG's) and host-mapped,
 * so gpucopy.inc copies the game's frame in (10 -> 8 bit) and the generated frame out (8 -> 10 bit) unchanged.
 * mh_frame_mapped / mh_output_mapped / mh_record mirror the backend's FrameMapped / OutputMapped / Record. */

#include "mihawk/mihawk_gen.h"
#include "mihawk/mihawk_weights.h"

#define MH_LOG "/data/ps5-fg/logs/ps5-worker.txt"
#define MH_W 3840u
#define MH_H 2160u

struct mh_img
{
    VkImage image;
    VkImageView view;
    VmaAllocation alloc;
    void *mapped;
};

static bool g_mh_ready = false;
static bool g_mh_layouts_done = false;
static uint64_t g_mh_count = 0, g_mh_made = 0;
static bool g_mh_classic = false, g_mh_nopick = false; /* v2.1: the last chain used v2's blend (mh-classic) */
static mh_img g_mh_imgs[MH_NIMAGES] = {};
static mh_img g_mh_ring[2] = {};
static uint64_t g_mh_turn_skips = 0, g_mh_turn_hist[16] = {};
static uint32_t g_mh_turn_max = 0, g_mh_turn_thr = 28;
static mh_img g_mh_out = {};
static VkBuffer g_mh_wbuf = VK_NULL_HANDLE;
static VmaAllocation g_mh_walloc = VK_NULL_HANDLE;
static VkSampler g_mh_sampler = VK_NULL_HANDLE;
static VkDescriptorSetLayout g_mh_dsl[MH_NKERNELS] = {};
static VkPipelineLayout g_mh_pl[MH_NKERNELS] = {};
static VkPipeline g_mh_pipe[MH_NKERNELS] = {};
static VkDescriptorPool g_mh_pool = VK_NULL_HANDLE;
static VkDescriptorSet g_mh_set[2][MH_NPASSES] = {}; /* [the current frame's ring slot][pass] */

static VkDescriptorType mh_dtype(char t)
{
    return t == 'S' ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
         : t == 'B' ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                    : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
}

static VkResult mh_view(VkDevice device, mh_img &m, VkFormat fmt, uint32_t layers)
{
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = m.image;
    vi.viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
    return vkCreateImageView(device, &vi, nullptr, &m.view);
}

/* a 4K frame or output image laid out like the display buffers, host-mapped (its mapping is its GPU address) */
static VkResult mh_frame_image(VkDevice device, VmaAllocator allocator, mh_img &m, const char *what)
{
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent = {MH_W, MH_H, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
               VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo aci = {};
    aci.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
    aci.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info = {};
    VkResult r = vmaCreateImage(allocator, &ii, &aci, &m.image, &m.alloc, &info);
    if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY)
    {
        aci.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        r = vmaCreateImage(allocator, &ii, &aci, &m.image, &m.alloc, &info);
    }
    VkMemoryRequirements req = {};
    if (r == VK_SUCCESS)
    {
        m.mapped = info.pMappedData;
        vkGetImageMemoryRequirements(device, m.image, &req);
        r = mh_view(device, m, ii.format, 1);
    }
    flog(MH_LOG, "mihawk: %s image %d, %llu bytes, alignment %llu (%s), mapped %p\n", what, (int)r,
         (unsigned long long)req.size, (unsigned long long)req.alignment,
         req.alignment >= 0x200000 ? "tiled like the display" : "NOT TILED: the picture will be scrambled", m.mapped);
    if (r == VK_SUCCESS && !m.mapped)
        r = VK_ERROR_MEMORY_MAP_FAILED;
    return r;
}

static void mh_write_sets(VkDevice device)
{
    for (uint32_t slot = 0; slot < 2; slot++)
        for (uint32_t p = 0; p < MH_NPASSES; p++)
        {
            const mh_pass &ps = MH_PASSES[p];
            VkDescriptorImageInfo ii[8] = {};
            VkDescriptorBufferInfo bi = {g_mh_wbuf, 0, VK_WHOLE_SIZE};
            VkWriteDescriptorSet w[8] = {};
            for (uint32_t b = 0; b < ps.nbind; b++)
            {
                const int32_t ref = ps.ref[b];
                w[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                w[b].dstSet = g_mh_set[slot][p];
                w[b].dstBinding = b;
                w[b].descriptorCount = 1;
                w[b].descriptorType = mh_dtype(ps.type[b]);
                if (ref == -10)
                {
                    w[b].pBufferInfo = &bi;
                    continue;
                }
                const mh_img &m = ref == -1 ? g_mh_ring[slot ^ 1u] /* the previous frame */
                                : ref == -2 ? g_mh_ring[slot]      /* this frame */
                                : ref == -3 ? g_mh_out
                                            : g_mh_imgs[ref];
                ii[b].sampler = ps.type[b] == 'S' ? g_mh_sampler : VK_NULL_HANDLE;
                ii[b].imageView = m.view;
                ii[b].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                w[b].pImageInfo = &ii[b];
            }
            vkUpdateDescriptorSets(device, ps.nbind, w, 0, nullptr);
        }
}

/* everything MihawkGen needs; false (logged) leaves the loop without a generator */
static bool mh_create(VkDevice device, VmaAllocator allocator)
{
    VkResult r = VK_SUCCESS;
    /* the network's images */
    for (uint32_t i = 0; i < MH_NIMAGES && r == VK_SUCCESS; i++)
    {
        const mh_image &d = MH_IMAGES[i];
        VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = d.fmt;
        ii.extent = {d.w, d.h, 1};
        ii.mipLevels = 1;
        ii.arrayLayers = d.layers;
        ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VmaAllocationCreateInfo aci = {};
        aci.usage = VMA_MEMORY_USAGE_GPU_ONLY;
        r = vmaCreateImage(allocator, &ii, &aci, &g_mh_imgs[i].image, &g_mh_imgs[i].alloc, nullptr);
        if (r == VK_SUCCESS)
            r = mh_view(device, g_mh_imgs[i], d.fmt, d.layers);
        if (r != VK_SUCCESS)
            flog(MH_LOG, "mihawk: image %u (%ux%u x%u, format %d) failed: %d\n", i, d.w, d.h, d.layers, (int)d.fmt,
                 (int)r);
    }
    if (r == VK_SUCCESS)
        r = mh_frame_image(device, allocator, g_mh_ring[0], "frame 0");
    if (r == VK_SUCCESS)
        r = mh_frame_image(device, allocator, g_mh_ring[1], "frame 1");
    if (r == VK_SUCCESS)
        r = mh_frame_image(device, allocator, g_mh_out, "output");
    /* the weights, uploaded once */
    if (r == VK_SUCCESS)
    {
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = MH_WEIGHTS_BYTES;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VmaAllocationCreateInfo aci = {};
        aci.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
        aci.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info = {};
        r = vmaCreateBuffer(allocator, &bci, &aci, &g_mh_wbuf, &g_mh_walloc, &info);
        if (r == VK_SUCCESS && info.pMappedData)
        {
            memcpy(info.pMappedData, g_mh_weights, MH_WEIGHTS_BYTES);
            ps5vk_flush_cpu_cache(info.pMappedData, MH_WEIGHTS_BYTES);
        }
        else if (r == VK_SUCCESS)
            r = VK_ERROR_MEMORY_MAP_FAILED;
        flog(MH_LOG, "mihawk: weights %u bytes -> %d\n", MH_WEIGHTS_BYTES, (int)r);
    }
    /* LPZ's sampler: linear, clamped to the edge */
    if (r == VK_SUCCESS)
    {
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = VK_FILTER_LINEAR;
        si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 0.0f;
        r = vkCreateSampler(device, &si, nullptr, &g_mh_sampler);
    }
    /* one layout and pipeline per kernel (its passes all bind the same types) */
    VkShaderModule modules[MH_SHADERS] = {};
    for (uint32_t s = 0; s < MH_SHADERS && r == VK_SUCCESS; s++)
    {
        VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smi.codeSize = g_mh_spv_bytes[s];
        smi.pCode = g_mh_spv[s];
        r = vkCreateShaderModule(device, &smi, nullptr, &modules[s]);
    }
    uint32_t pool_sizes[3] = {0, 0, 0}; /* sampler, storage image, storage buffer */
    lsfg_heap_scope(1); /* the compiler's small blocks from our own arena (heap.cpp) */
    for (uint32_t k = 0; k < MH_NKERNELS && r == VK_SUCCESS; k++)
    {
        const mh_kernel &kd = MH_KERNELS[k];
        const mh_pass *first = nullptr;
        for (uint32_t p = 0; p < MH_NPASSES; p++)
            if (MH_PASSES[p].kernel == k)
            {
                first = &MH_PASSES[p];
                break;
            }
        if (!first)
            continue;
        VkDescriptorSetLayoutBinding b[8] = {};
        for (uint32_t i = 0; i < first->nbind; i++)
        {
            b[i].binding = i;
            b[i].descriptorType = mh_dtype(first->type[i]);
            b[i].descriptorCount = 1;
            b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        lci.bindingCount = first->nbind;
        lci.pBindings = b;
        r = vkCreateDescriptorSetLayout(device, &lci, nullptr, &g_mh_dsl[k]);
        VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, kd.push_bytes};
        VkPipelineLayoutCreateInfo pci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pci.setLayoutCount = 1;
        pci.pSetLayouts = &g_mh_dsl[k];
        pci.pushConstantRangeCount = 1;
        pci.pPushConstantRanges = &pcr;
        if (r == VK_SUCCESS)
            r = vkCreatePipelineLayout(device, &pci, nullptr, &g_mh_pl[k]);
        VkSpecializationMapEntry me[6] = {};
        for (uint32_t i = 0; i < kd.nspec; i++)
            me[i] = {i, i * 4u, 4u};
        VkSpecializationInfo spi = {kd.nspec, me, kd.nspec * 4u, kd.spec};
        VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpi.stage.module = modules[kd.shader];
        cpi.stage.pName = "main";
        cpi.stage.pSpecializationInfo = kd.nspec ? &spi : nullptr;
        cpi.layout = g_mh_pl[k];
        cpi.basePipelineIndex = -1;
        const uint64_t t0 = tsc();
        if (r == VK_SUCCESS)
            r = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &g_mh_pipe[k]);
        flog(MH_LOG, "mihawk: pipeline %s -> %d (%llu ms)\n", kd.name, (int)r,
             (unsigned long long)(TSC_NS(t0, tsc()) / 1000000ull));
    }
    lsfg_heap_scope(-1);
    for (uint32_t s = 0; s < MH_SHADERS; s++)
        if (modules[s] != VK_NULL_HANDLE)
            vkDestroyShaderModule(device, modules[s], nullptr);
    /* two descriptor sets per pass: one for each ring slot the current frame can be in */
    for (uint32_t p = 0; p < MH_NPASSES; p++)
        for (uint32_t b = 0; b < MH_PASSES[p].nbind; b++)
        {
            const char t = MH_PASSES[p].type[b];
            pool_sizes[t == 'S' ? 0 : t == 'B' ? 2 : 1] += 2;
        }
    if (r == VK_SUCCESS)
    {
        VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, pool_sizes[0]},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, pool_sizes[1]},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, pool_sizes[2]}};
        VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 2 * MH_NPASSES;
        dpi.poolSizeCount = 3;
        dpi.pPoolSizes = ps;
        r = vkCreateDescriptorPool(device, &dpi, nullptr, &g_mh_pool);
    }
    for (uint32_t slot = 0; slot < 2 && r == VK_SUCCESS; slot++)
        for (uint32_t p = 0; p < MH_NPASSES && r == VK_SUCCESS; p++)
        {
            VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = g_mh_pool;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &g_mh_dsl[MH_PASSES[p].kernel];
            r = vkAllocateDescriptorSets(device, &ai, &g_mh_set[slot][p]);
        }
    if (r == VK_SUCCESS)
        mh_write_sets(device);
    g_mh_ready = r == VK_SUCCESS;
    flog(MH_LOG, "mihawk: MihawkGen (LPZ-Framegen) %s (%d): %u kernels, %u images, %u passes\n",
         g_mh_ready ? "ready" : "FAILED", (int)r, (unsigned)MH_NKERNELS, (unsigned)MH_NIMAGES, (unsigned)MH_NPASSES);
    return g_mh_ready;
}

/* this frame's image (Backend::FrameMapped) and the generated frame (Backend::OutputMapped) */
static void *mh_frame_mapped(void) { return g_mh_ready ? g_mh_ring[g_mh_count & 1u].mapped : nullptr; }
static void *mh_output_mapped(void) { return g_mh_ready ? g_mh_out.mapped : nullptr; }

static void mh_barrier(VkCommandBuffer cmd)
{
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0,
                         nullptr, 0, nullptr);
}

/* Backend::Record: the frame now in the ring joins the history; with a previous frame, the passes that generate the
 * frame between them into the output image. true: a generated frame was recorded. */
static bool mh_record(VkCommandBuffer cmd)
{
    if (!g_mh_ready)
        return false;
    if (!g_mh_layouts_done)
    {
        /* every image into GENERAL once (the network's are written before they are read, the frames are copied in) */
        VkImageMemoryBarrier ib[MH_NIMAGES + 3] = {};
        uint32_t n = 0;
        auto add = [&](VkImage img, uint32_t layers) {
            VkImageMemoryBarrier &b = ib[n++];
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.srcAccessMask = 0;
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = img;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
        };
        for (uint32_t i = 0; i < MH_NIMAGES; i++)
            add(g_mh_imgs[i].image, MH_IMAGES[i].layers);
        add(g_mh_out.image, 1);
        /* (the ring images keep their contents: the copy-in that wrote this frame is already recorded) */
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, n, ib);
        g_mh_layouts_done = true;
    }
    const uint32_t slot = (uint32_t)(g_mh_count & 1u);
    const bool generate = g_mh_count > 0; /* the first frame has no previous one */
    g_mh_count++;
    if (!generate)
        return false;
    /* v2.1 teste4: a fast turn of the camera. The network's flow (256x144) cannot follow it and every generated frame is
     * then a double picture. The two frames before this one (both complete: the ring's other slot and the one this chain
     * overwrites) are compared on the CPU at 2048 points; a large mean change pauses generation for this frame and the next
     * 3 (the real frames alone, 30 fps, no ghost). The threshold: /data/ps5-fg/turn-threshold.txt (levels 0-255, default
     * 28); /data/ps5-fg/switches/no-turn-pause turns it off. The metric's spread is logged to tune it. */
    {
        static int tp_checked = 0, tp_off = 0, tp_left = 0;
        static uint32_t tp_thr = 28;
        if (!tp_checked)
        {
            tp_checked = 1;
            struct stat tst;
            tp_off = stat("/data/ps5-fg/switches/turn-metric", &tst) != 0; /* v2.1: CPU sampling off unless asked */
            int fd = open("/data/ps5-fg/turn-threshold.txt", O_RDONLY);
            if (fd >= 0)
            {
                char b[16] = {};
                if (read(fd, b, sizeof(b) - 1) > 0)
                {
                    const uint32_t v = (uint32_t)atoi(b);
                    if (v > 0 && v < 256)
                        tp_thr = v;
                }
                close(fd);
            }
            g_mh_turn_thr = tp_thr;
        }
        const uint8_t *a = (const uint8_t *)g_mh_ring[slot ^ 1u].mapped, *b = (const uint8_t *)g_mh_ring[slot].mapped;
        if (!tp_off && a && b && g_mh_count > 2)
        {
            uint64_t sum = 0, x = 0x9E3779B97F4A7C15ull ^ g_mh_count;
            const uint64_t words = (uint64_t)MH_W * MH_H;
            for (int i = 0; i < 2048; i++)
            {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                const uint64_t o = (x % words) * 4u;
                const uint32_t pa = *(const volatile uint32_t *)(a + o), pb = *(const volatile uint32_t *)(b + o);
                for (int c = 0; c < 3; c++)
                {
                    const int d = (int)((pa >> (8 * c)) & 255u) - (int)((pb >> (8 * c)) & 255u);
                    sum += (uint64_t)(d < 0 ? -d : d);
                }
            }
            const uint32_t metric = (uint32_t)(sum / (2048u * 3u));
            g_mh_turn_hist[metric >= 64 ? 15 : metric / 4]++;
            if (metric > g_mh_turn_max)
                g_mh_turn_max = metric;
            /* teste5: measured and logged only, no pause (60 fps always) */
        }
        if (tp_left > 0)
        {
            tp_left--;
            g_mh_turn_skips++;
            return false;
        }
    }
    /* v2.1: the anti-ghosting final_C (text kept in place, one frame where the warps disagree) is the default;
     * /data/ps5-fg/switches/mh-classic gives v2's blend back (push word 6, "crisp": 0 new, 7 v2) */
    struct stat cst;
    const bool classic = stat("/data/ps5-fg/switches/mh-classic", &cst) == 0;
    const bool nopick = false; /* teste2: the text fix (crisp 8) made text worse on the console - left out */
    g_mh_classic = classic;
    g_mh_nopick = nopick;
    for (uint32_t p = 0; p < MH_NPASSES; p++)
    {
        const mh_pass &ps = MH_PASSES[p];
        const mh_kernel &kd = MH_KERNELS[ps.kernel];
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_mh_pipe[ps.kernel]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_mh_pl[ps.kernel], 0, 1, &g_mh_set[slot][p], 0,
                                nullptr);
        uint32_t push[9];
        memcpy(push, ps.push, sizeof(push));
        if (classic && strcmp(kd.name, "downs") == 0)
            push[2] = 0; /* mh-classic: v2's network input, not pre-aligned */
        if ((classic || nopick) && strcmp(kd.name, "final_C") == 0)
            push[6] = classic ? 7 : 8;
        else if (strcmp(kd.name, "final_C") == 0)
            push[6] = 10; /* teste5: v2's blend + the camera's global shift where the network's warps disagree */
        vkCmdPushConstants(cmd, g_mh_pl[ps.kernel], VK_SHADER_STAGE_COMPUTE_BIT, 0, kd.push_bytes, push);
        vkCmdDispatch(cmd, ps.gx, ps.gy, 1);
        mh_barrier(cmd);
    }
    g_mh_made++;
    return true;
}

static void mh_counters_append(void)
{
    flog("/data/ps5-fg/logs/ps5-lsfg-run.txt", "mihawk: %s | frames %llu generated %llu | final %s\n",
         g_mh_ready ? "ready" : "NOT READY", (unsigned long long)g_mh_count, (unsigned long long)g_mh_made,
         g_mh_classic ? "v2 (mh-classic)" : g_mh_nopick ? "text only (mh-nopick)" : "v2 blend + global camera shift (v2.1 teste10)");
    flog("/data/ps5-fg/logs/ps5-lsfg-run.txt",
         "turn metric (no pause): threshold %u, %llu frames paused, max change %u | change histogram (4-level bins, last 64+): "
         "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",
         g_mh_turn_thr, (unsigned long long)g_mh_turn_skips, g_mh_turn_max,
         (unsigned long long)g_mh_turn_hist[0], (unsigned long long)g_mh_turn_hist[1], (unsigned long long)g_mh_turn_hist[2],
         (unsigned long long)g_mh_turn_hist[3], (unsigned long long)g_mh_turn_hist[4], (unsigned long long)g_mh_turn_hist[5],
         (unsigned long long)g_mh_turn_hist[6], (unsigned long long)g_mh_turn_hist[7], (unsigned long long)g_mh_turn_hist[8],
         (unsigned long long)g_mh_turn_hist[9], (unsigned long long)g_mh_turn_hist[10], (unsigned long long)g_mh_turn_hist[11],
         (unsigned long long)g_mh_turn_hist[12], (unsigned long long)g_mh_turn_hist[13], (unsigned long long)g_mh_turn_hist[14],
         (unsigned long long)g_mh_turn_hist[15]);
}
