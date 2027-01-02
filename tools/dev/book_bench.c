/* Measures the Ark Book's drawing (runtime/src/book3d.c) without the game: every graphics card, an offscreen picture of the
 * given size, the card's own clock. Usage: book_bench <folder> <w> <h> <card number> [<scene>:<frame to save>...]
 * The folder holds the made pages (pages.bin, arkbook.h; half their size for a small w, as in the game) and the two
 * shaders (book.vert.spv, book.frag.spv), and gets the saved frames (.raw). Windows; build with the runtime's compiler:
 *   clang -std=gnu11 -O2 -Iruntime/src -Iruntime/include -Iwork/recomp -Ithird_party/vulkan/include \
 *         tools/dev/book_bench.c runtime/src/book3d.c runtime/src/bc7.c -o book_bench.exe
 * BOOK_VALIDATE=1 asks for Vulkan's own checks (they need its SDK). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#undef GPTR

#include "book3d.h"
#include "gpu_internal.h"
#undef CHECK

#define DEFINE(f) PFN_##f f;
VK_GLOBAL_FNS(DEFINE)
VK_INSTANCE_FNS(DEFINE)
VK_DEVICE_FNS(DEFINE)
VkContext vk;
static const char *dir;
#define CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("%s: %d\n", #x, r_); exit(1); } } while (0)

static void *file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END), *n = (size_t)ftell(f), rewind(f);
    void *p = malloc(*n);
    if (fread(p, 1, *n, f) != *n) exit(1);
    fclose(f);
    return p;
}
uint32_t vk_memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(vk.gpu, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if (bits >> i & 1 && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
VkShaderModule gpu_native_shader(const char *name) {
    char path[512];
    size_t n;
    snprintf(path, sizeof path, "%s/%s.spv", dir, name);
    void *p = file(path, &n);
    VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n, .pCode = p};
    VkShaderModule m;
    CHECK(vkCreateShaderModule(vk.device, &ci, NULL, &m));
    return m;
}
static double ms(void) {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t), QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1e3 / (double)f.QuadPart;
}

int main(int argc, char **argv) {
    if (argc < 5) return printf("book_bench <folder> <w> <h> <card> [<scene>:<frame>...]\n"), 1;
    dir = argv[1];
    uint32_t W = (uint32_t)atoi(argv[2]), H = (uint32_t)atoi(argv[3]), card = (uint32_t)atoi(argv[4]);
    HMODULE dll = LoadLibraryA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(dll, "vkGetInstanceProcAddr");
#define LOAD_I(f) f = (PFN_##f)gipa(vk.instance, #f);
    VK_GLOBAL_FNS(LOAD_I)
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    const char *layer = "VK_LAYER_KHRONOS_validation";
    if (getenv("BOOK_VALIDATE")) ici.enabledLayerCount = 1, ici.ppEnabledLayerNames = &layer;
    CHECK(vkCreateInstance(&ici, NULL, &vk.instance));
    VK_INSTANCE_FNS(LOAD_I)
    uint32_t n = 8;
    VkPhysicalDevice gpus[8];
    vkEnumeratePhysicalDevices(vk.instance, &n, gpus);
    if (card >= n) return 2;
    vk.gpu = gpus[card];
    vkGetPhysicalDeviceProperties(vk.gpu, &vk.props);
    VkQueueFamilyProperties qf[16];
    uint32_t nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(vk.gpu, &nq, qf);
    while (vk.queue_family < nq && !(qf[vk.queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) vk.queue_family++;
    float one = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = vk.queue_family,
                                   .queueCount = 1, .pQueuePriorities = &one};
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .dynamicRendering = VK_TRUE};
    VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f13,
                                    .features = {.samplerAnisotropy = VK_TRUE, .textureCompressionBC = VK_TRUE}};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f2, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci};
    CHECK(vkCreateDevice(vk.gpu, &dci, NULL, &vk.device));
    vk.sampler_anisotropy = 1;
#define LOAD_D(f) f = (PFN_##f)vkGetDeviceProcAddr(vk.device, #f);
    VK_DEVICE_FNS(LOAD_D)
    vkGetDeviceQueue(vk.device, vk.queue_family, 0, &vk.queue);
    printf("== %s, %ux%u\n", vk.props.deviceName, W, H);

    VkCommandPool pool;
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = vk.queue_family};
    CHECK(vkCreateCommandPool(vk.device, &pci, NULL, &pool));
    VkCommandBuffer cmd;
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                       .commandBufferCount = 1};
    CHECK(vkAllocateCommandBuffers(vk.device, &cai, &cmd));
    VkFence fence;
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(vkCreateFence(vk.device, &fci, NULL, &fence));
    VkQueryPool times;
    VkQueryPoolCreateInfo qpi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2};
    CHECK(vkCreateQueryPool(vk.device, &qpi, NULL, &times));
    VkImageCreateInfo im = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VkImage image;
    CHECK(vkCreateImage(vk.device, &im, NULL, &image));
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(vk.device, image, &mr);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = vk_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    VkDeviceMemory mem, rmem;
    CHECK(vkAllocateMemory(vk.device, &mai, NULL, &mem));
    vkBindImageMemory(vk.device, image, mem, 0);
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = im.format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView view;
    CHECK(vkCreateImageView(vk.device, &vi, NULL, &view));
    VkBuffer rb;
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)W * H * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    CHECK(vkCreateBuffer(vk.device, &bci, NULL, &rb));
    vkGetBufferMemoryRequirements(vk.device, rb, &mr);
    uint32_t mt = vk_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    mai.allocationSize = mr.size, mai.memoryTypeIndex = mt;
    CHECK(vkAllocateMemory(vk.device, &mai, NULL, &rmem));
    vkBindBufferMemory(vk.device, rb, rmem, 0);
    void *rp;
    CHECK(vkMapMemory(vk.device, rmem, 0, VK_WHOLE_SIZE, 0, &rp));

    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    CHECK(vkBeginCommandBuffer(cmd, &bi));
    double t0 = ms(), bytes = 0;
    char path[512];
    size_t len;
    snprintf(path, sizeof path, "%s/pages.bin", dir);
    uint8_t *pages = file(path, &len), *at = pages + 20;
    if (!pages) return printf("no %s\n", path), 1;
    for (uint32_t i = 0; i < ((uint32_t *)(void *)pages)[2]; i++) {
        uint32_t head[4];
        memcpy(head, at, sizeof head);
        Bc7Picture p = {at + sizeof head, head[1], head[2], head[3]};
        at = p.data + bc7_picture_size(p.w, p.h, p.levels);
        if ((float)W / 1600 <= 0.92f && p.levels > 1) p.data += bc7_size(p.w, p.h), p.w >>= 1, p.h >>= 1, p.levels--;
        if (book3d_picture(cmd, (int)head[0], &p)) return printf("picture %u\n", head[0]), 1;
        bytes += (double)bc7_picture_size(p.w, p.h, p.levels);
    }
    free(pages);
    CHECK(vkEndCommandBuffer(cmd));
    CHECK(vkQueueSubmit(vk.queue, 1, &si, fence));
    vkWaitForFences(vk.device, 1, &fence, VK_TRUE, UINT64_MAX), vkResetFences(vk.device, 1, &fence);
    printf("pictures: %.0f MB on the card, %.0f ms to read and copy them all\n", bytes / 1e6, ms() - t0);

    struct { const char *name; BookPose a; float len; } scene[] = {
        {"open and still", {3, 3, 0, 1, {22, 69, 139, 113}}, 0}, {"one page", {3, 4, 0, 1, {0}}, 0}, {"opening", {3, 3, 0, 0, {0}}, 2300},
        {"every page", {0, 8, 0, 1, {0}}, 0}, {"every page back", {8, 0, 0, 1, {0}}, 0}};
    for (int s = 0; s < 5; s++) {
        float len = scene[s].len ? scene[s].len : book3d_turn_ms(scene[s].a.from, scene[s].a.to);
        int frames = len ? (int)(len * 0.06f) + 1 : 120, points = 0;
        double gpu = 0, worst = 0, cpu = 0, cworst = 0;
        for (int f = 0; f < frames; f++) {
            BookPose p = scene[s].a;
            if (scene[s].len) p.open = fminf(0.99999f, (float)f / (float)(frames - 1));
            else p.turn = (float)f / 0.06f;
            char want[32], path[512];
            snprintf(want, sizeof want, "%d:%d", s, f);
            int save = 0;
            for (int i = 5; i < argc; i++) save |= !strcmp(argv[i], want);
            CHECK(vkBeginCommandBuffer(cmd, &bi));
            vkCmdResetQueryPool(cmd, times, 0, 2);
            VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                      .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .image = image,
                                      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
            VkRenderingAttachmentInfo att = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view,
                                             .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                             .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color.float32 = {0.06f, 0.13f, 0.17f, 1}};
            VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {W, H}}, .layerCount = 1,
                                  .colorAttachmentCount = 1, .pColorAttachments = &att};
            vkCmdBeginRendering(cmd, &ri);
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, times, 0);
            double c0 = ms();
            points = book3d_draw(cmd, im.format, 0, 0, W, H, &p, f);
            c0 = ms() - c0;
            if (points < 0) return printf("book3d_draw failed\n"), 1;
            vkCmdEndRendering(cmd);
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, times, 1);
            if (save) {
                b.oldLayout = b.newLayout, b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.srcAccessMask = b.dstAccessMask,
                b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
                VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}};
                vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &copy);
            }
            CHECK(vkEndCommandBuffer(cmd));
            CHECK(vkQueueSubmit(vk.queue, 1, &si, fence));
            vkWaitForFences(vk.device, 1, &fence, VK_TRUE, UINT64_MAX), vkResetFences(vk.device, 1, &fence);
            uint64_t q[2];
            vkGetQueryPoolResults(vk.device, times, 0, 2, sizeof q, q, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
            double g = (double)(q[1] - q[0]) * vk.props.limits.timestampPeriod / 1e6;
            if (f) gpu += g, cpu += c0, worst = g > worst ? g : worst, cworst = c0 > cworst ? c0 : cworst;  /* the first makes the pipeline */
            if (save) {
                snprintf(path, sizeof path, "%s/frame_%d_%d.raw", dir, s, f);
                FILE *o = fopen(path, "wb");
                fwrite(rp, 4, (size_t)W * H, o), fclose(o);
            }
        }
        printf("%-16s %3d frames  card %.3f ms (worst %.3f)  processor %.3f ms (worst %.3f)\n", scene[s].name, frames,
               gpu / (frames - 1), worst, cpu / (frames - 1), cworst);
    }
    return 0;
}
