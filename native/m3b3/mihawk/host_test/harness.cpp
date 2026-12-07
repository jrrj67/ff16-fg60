// host check of mihawk.inc on lavapipe: two frames of a textured scene moved 24 px right, the generated middle
// frame compared with the scene moved 12 px (the truth) and with the plain blend of the two frames
#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 1
#include <vulkan/vulkan.h>
#include "vk_mem_alloc.h"
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
static void flog(const char *, const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    vprintf(fmt, a);
    va_end(a);
}
static uint64_t tsc() { return (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count(); }
#define TSC_NS(a, b) ((b) - (a))
static void lsfg_heap_scope(int) {}
static void ps5vk_flush_cpu_cache(const void *, size_t) {}
#include "mihawk.inc"

#define CK(x) do { VkResult _r = (x); if (_r) { printf("FAIL %s = %d\n", #x, _r); exit(1); } } while (0)
static float hsh(int x, int y) { uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u; h = (h ^ (h >> 13)) * 1274126177u; return ((h ^ (h >> 16)) & 0xffff) / 65535.0f; }
static float vn(float x, float y) { int ix = (int)floorf(x), iy = (int)floorf(y); float fx = x - ix, fy = y - iy; fx = fx*fx*(3-2*fx); fy = fy*fy*(3-2*fy);
  float a = hsh(ix,iy), b = hsh(ix+1,iy), c = hsh(ix,iy+1), d = hsh(ix+1,iy+1); return a + (b-a)*fx + (c-a)*fy + (a-b-c+d)*fx*fy; }
static float scene(float x, float y)
{
    return 0.15f + 0.4f * vn(x / 97.f, y / 97.f) + 0.25f * vn(x / 23.f + 50, y / 23.f) + 0.2f * vn(x / 7.f + 9, y / 7.f + 3);
}
static void *g_flowp;
int main()
{
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst;
    CK(vkCreateInstance(&ici, nullptr, &inst));
    uint32_t n = 1;
    VkPhysicalDevice pd;
    vkEnumeratePhysicalDevices(inst, &n, &pd);
    float prio = 1;
    VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueCount = 1;
    q.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &q;
    VkDevice dev;
    CK(vkCreateDevice(pd, &dci, nullptr, &dev));
    VkQueue queue;
    vkGetDeviceQueue(dev, 0, 0, &queue);
    VmaAllocatorCreateInfo vci = {};
    vci.vulkanApiVersion = VK_API_VERSION_1_1;
    vci.physicalDevice = pd;
    vci.device = dev;
    vci.instance = inst;
    VmaAllocator al;
    CK(vmaCreateAllocator(&vci, &al));
    if (!mh_create(dev, al))
        return 1;
    VkCommandPool pool;
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    CK(vkCreateCommandPool(dev, &pci, nullptr, &pool));
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.commandBufferCount = 1;
    VkCommandBuffer cmd;
    CK(vkAllocateCommandBuffers(dev, &cai, &cmd));
    // staging buffer
    const size_t bytes = (size_t)MH_W * MH_H * 4;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo aci = {};
    aci.usage = VMA_MEMORY_USAGE_CPU_ONLY;
    aci.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer stg;
    VmaAllocation sa;
    VmaAllocationInfo si;
    CK(vmaCreateBuffer(al, &bci, &aci, &stg, &sa, &si));
    uint8_t *px = (uint8_t *)si.pMappedData;
    const float shift = 160.0f;
    auto fill = [&](float dx) {
        for (uint32_t y = 0; y < MH_H; y++)
            for (uint32_t x = 0; x < MH_W; x++)
            {
                float v = scene(x - dx, y);
                uint8_t *p = px + ((size_t)y * MH_W + x) * 4;
                p[0] = (uint8_t)(255 * fminf(fmaxf(v, 0), 1));
                p[1] = (uint8_t)(255 * fminf(fmaxf(v * 0.8f, 0), 1));
                p[2] = (uint8_t)(255 * fminf(fmaxf(1 - v, 0), 1));
                p[3] = 255;
            }
    };
    VkBufferImageCopy reg = {};
    reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    reg.imageExtent = {MH_W, MH_H, 1};
    for (int frame = 0; frame < 2; frame++)
    {
        fill(frame * shift);
        VkImage ring = g_mh_ring[g_mh_count & 1].image;
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkResetCommandBuffer(cmd, 0);
        vkBeginCommandBuffer(cmd, &bi);
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = ring;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &b);
        vkCmdCopyBufferToImage(cmd, stg, ring, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, 0, 0, 0);
        const bool made = mh_record(cmd);
        if (made)
        {
            mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, 0, 0, 0);
            vkCmdCopyImageToBuffer(cmd, g_mh_out.image, VK_IMAGE_LAYOUT_GENERAL, stg, 1, &reg);
            static VkBuffer fb; static VmaAllocation fa; static VmaAllocationInfo fi;
            VkBufferCreateInfo c2 = bci; c2.size = 256*144*8*2; vmaCreateBuffer(al, &c2, &aci, &fb, &fa, &fi);
            VkBufferImageCopy r2 = reg; r2.imageExtent = {256,144,1};
            vkCmdCopyImageToBuffer(cmd, g_mh_imgs[24].image, VK_IMAGE_LAYOUT_GENERAL, fb, 1, &r2);
            r2.bufferOffset = 256*144*8;
            vkCmdCopyImageToBuffer(cmd, g_mh_imgs[25].image, VK_IMAGE_LAYOUT_GENERAL, fb, 1, &r2);
            g_flowp = fi.pMappedData;
        }
        vkEndCommandBuffer(cmd);
        VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        sub.commandBufferCount = 1;
        sub.pCommandBuffers = &cmd;
        auto t0 = std::chrono::steady_clock::now();
        CK(vkQueueSubmit(queue, 1, &sub, VK_NULL_HANDLE));
        CK(vkQueueWaitIdle(queue));
        printf("frame %d made %d (%.0f ms on lavapipe)\n", frame, made,
               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    { FILE *g = fopen("/tmp/mhtest/flow.raw", "wb"); fwrite(g_flowp, 1, 256*144*16, g); fclose(g); }
    // compare (red channel), away from the borders
    double e_gen = 0, e_blend = 0;
    size_t cnt = 0;
    for (uint32_t y = 64; y < MH_H - 64; y += 3)
        for (uint32_t x = 64; x < MH_W - 64; x += 3)
        {
            const float g = px[((size_t)y * MH_W + x) * 4] / 255.0f;
            auto r = [&](float dx) { return fminf(fmaxf(scene(x - dx, y), 0), 1); };
            const float truth = r(shift * 0.5f), blend = 0.5f * (r(0) + r(shift));
            e_gen += fabs(g - truth);
            e_blend += fabs(blend - truth);
            cnt++;
        }
    printf("mean abs error vs truth: generated %.4f, plain blend %.4f\n", e_gen / cnt, e_blend / cnt);
    { FILE *g = fopen("/tmp/mhtest/full.raw", "wb"); fwrite(px, 1, bytes, g); fclose(g); }
    FILE *f = fopen("/tmp/mhtest/out.ppm", "wb");
    fprintf(f, "P6 %u %u 255\n", MH_W / 4, MH_H / 4);
    for (uint32_t y = 0; y < MH_H; y += 4)
        for (uint32_t x = 0; x < MH_W; x += 4)
            fwrite(px + ((size_t)y * MH_W + x) * 4, 1, 3, f);
    fclose(f);
    return 0;
}
