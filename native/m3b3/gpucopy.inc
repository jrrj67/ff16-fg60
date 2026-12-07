/* gpucopy.inc - FF16 v1.1: the paced loop's frame copies on the GPU (included by loop_label_paced.inc).
 * v1 did them on the CPU in the frame worker: the game's 10-bit frame converted into LSFG's 8-bit frame image plus a
 * 10-bit staging copy, the staging copy into our display buffer, and LSFG's 8-bit output converted back into our
 * other display buffer - four passes over 33 MB, ~8 ms of a ~21 ms frame step (and up to 60 ms when the game's own
 * threads were busy, the stutter on camera turns). Here they are three dispatches in the chain's command buffer
 * around LSFG's Record, a fraction of a millisecond of GPU.
 *
 * Every side is wrapped as a storage buffer over its existing mapping with the driver's ps5vk_ps5_memory_at
 * (borrowed memory: nothing allocated), the pattern copyin.inc proved in the inline loop. Descriptors are written into
 * the command buffer when a dispatch is recorded, so one set is updated between dispatches.
 * /data/ps5-fg/switches/cpucopy (read at start) keeps v1's CPU copies. */

#include "gpucopy_spv.h"

#define GC_CACHE 16 /* game 2, ours 4, LSFG's frame images and output, room for a re-registration */
#define GC_LOG "/data/ps5-fg/logs/ps5-worker.txt"

enum
{
    GC_COPY = 0,
    GC_TO8 = 1,
    GC_TO10 = 2
};

struct gc_buf
{
    uintptr_t addr;
    VkBuffer buffer;
    VkDeviceMemory memory;
};

static int g_gc_state = -1; /* -1 not set up yet, 1 ready, 0 off (switch or failure: the CPU copies) */
static VkPipeline g_gc_pipe = VK_NULL_HANDLE;
static VkPipelineLayout g_gc_playout = VK_NULL_HANDLE;
static VkDescriptorSetLayout g_gc_dsl = VK_NULL_HANDLE;
static VkDescriptorPool g_gc_pool = VK_NULL_HANDLE;
static VkDescriptorSet g_gc_set = VK_NULL_HANDLE;
static gc_buf g_gc_bufs[GC_CACHE] = {};
static uint32_t g_gc_next = 0;
static uint64_t g_gc_frames = 0, g_gc_cpu_frames = 0, g_gc_buffers_made = 0, g_gc_failures = 0;

extern "C" VkResult ps5vk_ps5_memory_at(VkDevice device, void *address, uint64_t bytes, VkDeviceMemory *out);

static bool gc_ready(void)
{
    if (g_gc_state >= 0)
        return g_gc_state == 1;
    struct stat st;
    if (stat("/data/ps5-fg/switches/cpucopy", &st) == 0 || g_vkdevice == VK_NULL_HANDLE || (g_buf_bytes & 15u) != 0)
    {
        g_gc_state = 0;
        flog(GC_LOG, "gpucopy: off (%s) - the CPU copies the frames\n",
             g_vkdevice == VK_NULL_HANDLE ? "no device" : (g_buf_bytes & 15u) ? "odd size" : "switches/cpucopy");
        return false;
    }
    VkDevice device = g_vkdevice;
    VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smi.codeSize = g_gpucopy_spv_words * 4;
    smi.pCode = g_gpucopy_spv;
    VkShaderModule module = VK_NULL_HANDLE;
    VkResult r = vkCreateShaderModule(device, &smi, nullptr, &module);
    VkDescriptorSetLayoutBinding b[2] = {};
    for (uint32_t i = 0; i < 2; i++)
    {
        b[i].binding = i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 2;
    lci.pBindings = b;
    if (r == VK_SUCCESS)
        r = vkCreateDescriptorSetLayout(device, &lci, nullptr, &g_gc_dsl);
    VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
    VkPipelineLayoutCreateInfo pci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pci.setLayoutCount = 1;
    pci.pSetLayouts = &g_gc_dsl;
    pci.pushConstantRangeCount = 1;
    pci.pPushConstantRanges = &pcr;
    if (r == VK_SUCCESS)
        r = vkCreatePipelineLayout(device, &pci, nullptr, &g_gc_playout);
    VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = module;
    cpi.stage.pName = "main";
    cpi.layout = g_gc_playout;
    cpi.basePipelineIndex = -1;
    if (r == VK_SUCCESS)
        r = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &g_gc_pipe);
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 1;
    dpi.poolSizeCount = 1;
    dpi.pPoolSizes = &ps;
    if (r == VK_SUCCESS)
        r = vkCreateDescriptorPool(device, &dpi, nullptr, &g_gc_pool);
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = g_gc_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &g_gc_dsl;
    if (r == VK_SUCCESS)
        r = vkAllocateDescriptorSets(device, &ai, &g_gc_set);
    if (module != VK_NULL_HANDLE)
        vkDestroyShaderModule(device, module, nullptr);
    g_gc_state = r == VK_SUCCESS ? 1 : 0;
    flog(GC_LOG, "gpucopy: frame copies on the GPU %s (%d)\n",
         g_gc_state ? "ready" : "UNAVAILABLE - the CPU copies the frames", (int)r);
    return g_gc_state == 1;
}

/* a storage buffer over the g_buf_bytes at addr, made once and kept */
static VkBuffer gc_buffer(const void *p)
{
    const uintptr_t addr = (uintptr_t)p;
    if (!addr)
        return VK_NULL_HANDLE;
    for (const gc_buf &c : g_gc_bufs)
        if (c.addr == addr && c.buffer != VK_NULL_HANDLE)
            return c.buffer;
    gc_buf &c = g_gc_bufs[g_gc_next];
    g_gc_next = (g_gc_next + 1) % GC_CACHE;
    if (c.buffer != VK_NULL_HANDLE)
        vkDestroyBuffer(g_vkdevice, c.buffer, nullptr);
    if (c.memory != VK_NULL_HANDLE)
        vkFreeMemory(g_vkdevice, c.memory, nullptr);
    c = gc_buf{};
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = (VkDeviceSize)g_buf_bytes;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult r = ps5vk_ps5_memory_at(g_vkdevice, (void *)addr, (uint64_t)g_buf_bytes, &c.memory);
    if (r == VK_SUCCESS)
        r = vkCreateBuffer(g_vkdevice, &bci, nullptr, &c.buffer);
    if (r == VK_SUCCESS)
        r = vkBindBufferMemory(g_vkdevice, c.buffer, c.memory, 0);
    g_gc_buffers_made++;
    flog(GC_LOG, "gpucopy: buffer at %p (%llu bytes) -> %d\n", (void *)addr, (unsigned long long)g_buf_bytes, (int)r);
    if (r != VK_SUCCESS)
    {
        if (c.buffer != VK_NULL_HANDLE)
            vkDestroyBuffer(g_vkdevice, c.buffer, nullptr);
        if (c.memory != VK_NULL_HANDLE)
            vkFreeMemory(g_vkdevice, c.memory, nullptr);
        c = gc_buf{};
        g_gc_failures++;
        return VK_NULL_HANDLE;
    }
    c.addr = addr;
    return c.buffer;
}

/* everything before reads/writes it, everything after sees it */
static void gc_barrier(VkCommandBuffer cmd)
{
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT |
                       VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                         nullptr, 0, nullptr);
}

/* one g_buf_bytes pass from s to d (buffers from gc_buffer), no barrier */
static void gc_dispatch(VkCommandBuffer cmd, VkBuffer s, VkBuffer d, uint32_t mode)
{
    const VkDescriptorBufferInfo bi[2] = {{s, 0, VK_WHOLE_SIZE}, {d, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w[2] = {};
    for (uint32_t i = 0; i < 2; i++)
    {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = g_gc_set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[i].pBufferInfo = &bi[i];
    }
    vkUpdateDescriptorSets(g_vkdevice, 2, w, 0, nullptr);
    const uint32_t n = (uint32_t)(g_buf_bytes / 16u);
    const uint32_t pc[2] = {n, mode};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_gc_pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_gc_playout, 0, 1, &g_gc_set, 0, nullptr);
    vkCmdPushConstants(cmd, g_gc_playout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), pc);
    vkCmdDispatch(cmd, (n + 63u) / 64u, 1, 1);
}

static void gc_counters_append(void)
{
    flog("/data/ps5-fg/logs/ps5-lsfg-run.txt",
         "gpucopy: %s | gpu frames %llu cpu frames %llu buffers %llu failures %llu\n",
         g_gc_state == 1 ? "GPU" : g_gc_state == 0 ? "CPU" : "not started", (unsigned long long)g_gc_frames,
         (unsigned long long)g_gc_cpu_frames, (unsigned long long)g_gc_buffers_made,
         (unsigned long long)g_gc_failures);
}
