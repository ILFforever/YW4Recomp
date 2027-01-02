/* The Ark Book as a 3D object (book3d.h). */
#include "book3d.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "gpu_internal.h"

enum { POINTS = 48, MAX_VERTS = 2 * BOOK_SPREADS * (POINTS + 1) * 2 + 512, MAX_DRAWS = 128, FRAMES = 4 };
static const float PI = 3.14159265f, SPINE = 834, TOP = 26, PAGE_W = 622, PAGE_H = 576, BOARD_TOP = 14, BOARD_W = 638,
                   BOARD_H = 604, THICK = 13, MID_Y = 316.5f;
static const float EYE_PAGE = 13000, EYE_BOARD = 4800;  /* how far we look from: nearer, a raised edge looks taller */

typedef struct { float pos[4], uv[4], tint[4]; } Vertex;
typedef struct { int first, count, a, b, plain, feather; } Draw;
typedef struct { VkImage image; VkDeviceMemory mem; VkImageView view; size_t bytes; } Picture;

static struct {
    Picture pic[BOOK_TEX];
    struct { VkBuffer buf; VkDeviceMemory mem; int age; } staging[2 * BOOK_TEX];
    int nstaging;
    VkSampler sampler;
    VkDescriptorSetLayout dsl;
    VkDescriptorPool pool;
    struct { int a, b; VkDescriptorSet set; } sets[96];
    int nsets;
    VkPipelineLayout layout;
    VkPipeline pipe;
    VkFormat format;
    VkBuffer verts[FRAMES];
    VkDeviceMemory verts_mem[FRAMES];
    Vertex *ptr[FRAMES];
    int failed;
} bk;

static Vertex vtx[MAX_VERTS];
static Draw draws[MAX_DRAWS];
static int nvtx, ndraws;
static float fit_s, fit_x, fit_y, win_w, win_h, slide;

static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static float ease(float x) { return 0.5f - 0.5f * cosf(PI * clamp01(x)); }
static float span(float x, float a, float b) { return ease((x - a) / (b - a)); }

/* ---- the card's side */
static int buffer_make(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buf, VkDeviceMemory *mem, void **ptr) {
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
    if (vkCreateBuffer(vk.device, &bci, NULL, buf) != VK_SUCCESS) return -1;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(vk.device, *buf, &mr);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = vk_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    if (vkAllocateMemory(vk.device, &mai, NULL, mem) != VK_SUCCESS) {
        vkDestroyBuffer(vk.device, *buf, NULL);
        return -1;
    }
    vkBindBufferMemory(vk.device, *buf, *mem, 0);
    return vkMapMemory(vk.device, *mem, 0, VK_WHOLE_SIZE, 0, ptr) == VK_SUCCESS ? 0 : -1;
}

static void level_barrier(VkCommandBuffer cmd, VkImage image, uint32_t n, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
                          VkAccessFlags dst) {
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = src, .dstAccessMask = dst,
                              .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
                              .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, n, 0, 1}};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1,
                         &b);
}

static void picture_free(int n) {
    Picture *p = &bk.pic[n];
    vkDestroyImageView(vk.device, p->view, NULL), vkDestroyImage(vk.device, p->image, NULL), vkFreeMemory(vk.device, p->mem, NULL);
    *p = (Picture){0};
}
static void sets_free(void) {  /* they name pictures: made again as they are needed */
    if (bk.pool) vkResetDescriptorPool(vk.device, bk.pool, 0);
    bk.nsets = 0;
}

int book3d_picture(VkCommandBuffer cmd, int n, const Bc7Picture *from) {
    if (n < 0 || n >= BOOK_TEX || bk.nstaging == 2 * BOOK_TEX) return -1;
    void *ptr;
    VkDeviceSize size = bc7_picture_size(from->w, from->h, from->levels);
    if (buffer_make(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &bk.staging[bk.nstaging].buf, &bk.staging[bk.nstaging].mem, &ptr))
        return -1;
    memcpy(ptr, from->data, size);
    bk.staging[bk.nstaging].age = 0;
    VkBuffer buf = bk.staging[bk.nstaging++].buf;
    /* Its new drawing: no frame uses the old one any more. Its first: a set made before it was there has empty paper instead (pair) */
    if (bk.pic[n].image) picture_free(n);
    sets_free();
    Picture p = {0};
    VkImageCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                             .format = VK_FORMAT_BC7_UNORM_BLOCK, .extent = {from->w, from->h, 1}, .mipLevels = from->levels,
                             .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    if (vkCreateImage(vk.device, &ici, NULL, &p.image) != VK_SUCCESS) return -1;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(vk.device, p.image, &mr);
    p.bytes = mr.size;
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = vk_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = p.image,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = ici.format,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, from->levels, 0, 1}};
    int bad = vkAllocateMemory(vk.device, &mai, NULL, &p.mem) != VK_SUCCESS || vkBindImageMemory(vk.device, p.image, p.mem, 0) != VK_SUCCESS ||
              vkCreateImageView(vk.device, &vi, NULL, &p.view) != VK_SUCCESS;
    bk.pic[n] = p;
    if (bad) return picture_free(n), -1;
    VkBufferImageCopy copy[16];
    VkDeviceSize at = 0;
    uint32_t levels = from->levels < 16 ? from->levels : 16;
    for (uint32_t i = 0; i < levels; i++) {
        uint32_t w = from->w >> i, h = from->h >> i;
        copy[i] = (VkBufferImageCopy){.bufferOffset = at, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1}, .imageExtent = {w, h, 1}};
        at += bc7_size(w, h);
    }
    level_barrier(cmd, p.image, levels, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                  VK_ACCESS_TRANSFER_WRITE_BIT);
    vkCmdCopyBufferToImage(cmd, buf, p.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, levels, copy);
    level_barrier(cmd, p.image, levels, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    return 0;
}

size_t book3d_release(void) {
    size_t bytes = 0;
    for (int i = 0; i < BOOK_TEX; i++) bytes += bk.pic[i].bytes, picture_free(i);
    for (int i = 0; i < bk.nstaging; i++) vkDestroyBuffer(vk.device, bk.staging[i].buf, NULL), vkFreeMemory(vk.device, bk.staging[i].mem, NULL);
    bk.nstaging = 0;
    sets_free();
    return bytes;
}

/* The buffers pictures were copied from go a few frames later */
static void old_staging(void) {
    for (int i = 0; i < bk.nstaging; i++) {
        if (++bk.staging[i].age < 4) continue;
        vkDestroyBuffer(vk.device, bk.staging[i].buf, NULL), vkFreeMemory(vk.device, bk.staging[i].mem, NULL);
        bk.staging[i--] = bk.staging[--bk.nstaging];
    }
}

static int resources(VkFormat format) {
    if (bk.pipe && bk.format == format) return 0;
    if (bk.failed || bk.pipe) return -1;
    bk.failed = 1;  /* until everything below is made */
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR,
                              .minFilter = VK_FILTER_LINEAR, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
                              .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = VK_LOD_CLAMP_NONE,
                              .anisotropyEnable = vk.sampler_anisotropy ? VK_TRUE : VK_FALSE, .maxAnisotropy = 8};
    if (vkCreateSampler(vk.device, &si, NULL, &bk.sampler) != VK_SUCCESS) return -1;
    VkDescriptorSetLayoutBinding bd[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2,
                                           .pBindings = bd};
    if (vkCreateDescriptorSetLayout(vk.device, &lci, NULL, &bk.dsl) != VK_SUCCESS) return -1;
    int max = (int)(sizeof bk.sets / sizeof *bk.sets);
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * (uint32_t)max};
    VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = (uint32_t)max,
                                      .poolSizeCount = 1, .pPoolSizes = &ps};
    if (vkCreateDescriptorPool(vk.device, &pci, NULL, &bk.pool) != VK_SUCCESS) return -1;
    VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 12};
    VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &bk.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (vkCreatePipelineLayout(vk.device, &pli, NULL, &bk.layout) != VK_SUCCESS) return -1;
    for (int i = 0; i < FRAMES; i++)
        if (buffer_make(sizeof vtx, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &bk.verts[i], &bk.verts_mem[i], (void **)&bk.ptr[i]))
            return -1;
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = gpu_native_shader("book.vert"), .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = gpu_native_shader("book.frag"), .pName = "main"}};
    if (!st[0].module || !st[1].module) return -1;
    VkVertexInputBindingDescription vb = {0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription va[3] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, pos)},
                                               {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, uv)},
                                               {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, tint)}};
    VkPipelineVertexInputStateCreateInfo vin = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &vb,
                                                .vertexAttributeDescriptionCount = 3, .pVertexAttributeDescriptions = va};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1,
                                            .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba = {.blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                               .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                               .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                               .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                               .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cbs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = 1, .pAttachments = &cba};
    static const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &format};
    VkGraphicsPipelineCreateInfo gci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2, .pStages = st,
        .pVertexInputState = &vin, .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
        .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cbs, .pDynamicState = &dy,
        .layout = bk.layout};
    if (vkCreateGraphicsPipelines(vk.device, VK_NULL_HANDLE, 1, &gci, NULL, &bk.pipe) != VK_SUCCESS) return -1;
    bk.format = format, bk.failed = 0;
    return 0;
}

static VkDescriptorSet pair(int a, int b) {
    for (int i = 0; i < bk.nsets; i++)
        if (bk.sets[i].a == a && bk.sets[i].b == b) return bk.sets[i].set;
    int pa = bk.pic[a].view ? a : BOOK_BLANK, pb = bk.pic[b].view ? b : BOOK_BLANK;  /* not there yet: empty paper */
    if (bk.nsets == (int)(sizeof bk.sets / sizeof *bk.sets) || !bk.pic[BOOK_BLANK].view) return VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo dai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = bk.pool,
                                       .descriptorSetCount = 1, .pSetLayouts = &bk.dsl};
    VkDescriptorSet set;
    if (vkAllocateDescriptorSets(vk.device, &dai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkDescriptorImageInfo ii[2] = {{bk.sampler, bk.pic[pa].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                   {bk.sampler, bk.pic[pb].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 2,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = ii};
    vkUpdateDescriptorSets(vk.device, 1, &wr, 0, NULL);
    bk.sets[bk.nsets].a = a, bk.sets[bk.nsets].b = b, bk.sets[bk.nsets].set = set;
    return bk.sets[bk.nsets++].set;
}

/* ---- the shapes: design units, z towards us */
static void begin(int a, int b, int plain, int feather) {
    if (ndraws < MAX_DRAWS) draws[ndraws] = (Draw){nvtx, 0, a, b, plain, feather};
}
static void end(void) {
    if (ndraws < MAX_DRAWS) draws[ndraws].count = nvtx - draws[ndraws].first, ndraws++;
}
/* eye_x: where we look from, across; the point's place in the window keeps w, so pictures on it aren't bent */
static void point(float x, float y, float z, float eye, float eye_x, float u, float v, float light, float facing,
                  const float *rgba) {
    if (nvtx == MAX_VERTS) return;
    float w = (eye - z) / eye, px = (eye_x + (x - eye_x) / w + slide) * fit_s + fit_x, py = (MID_Y + (y - MID_Y) / w) * fit_s + fit_y;
    Vertex *o = &vtx[nvtx++];
    o->pos[0] = (px / win_w * 2 - 1) * w, o->pos[1] = (py / win_h * 2 - 1) * w, o->pos[2] = 0, o->pos[3] = w;
    o->uv[0] = u, o->uv[1] = v, o->uv[2] = light, o->uv[3] = facing;
    for (int i = 0; i < 4; i++) o->tint[i] = rgba ? rgba[i] : 0;
}

static void flat(int pic, float x, float y, float w, float h, int feather) {
    begin(pic, pic, 3, feather);
    for (int i = 0; i < 4; i++) point(x + (i >> 1) * w, y + (i & 1) * h, 0, EYE_PAGE, SPINE, (float)(i >> 1), (float)(i & 1), 1, 1, NULL);
    end();
}
/* a shade: dark brown, a at its left side to b at its right */
static void shade(float x0, float x1, float y, float h, float a, float b) {
    begin(BOOK_BLANK, BOOK_BLANK, 1, 0);
    for (int i = 0; i < 4; i++) {
        float k = i >> 1 ? b : a, c[4] = {0.11f * k, 0.06f * k, 0.03f * k, k};
        point(i >> 1 ? x1 : x0, y + (i & 1) * h, 0, EYE_PAGE, SPINE, 0, 0, 1, 1, c);
    }
    end();
}

/* A sheet turned by q (0 lies right, 1 left). The paper near the spine leads and the far edge follows; returns where that edge is. */
static float sheet_at(float s, float q) { return PI * ease(q * 1.3f - 0.3f * s); }
static float sheet(int front, int back, float q) {
    float x = 0, z = 0, step = PAGE_W / POINTS;
    begin(front, back, 0, 2);
    for (int i = 0; i <= POINTS; i++) {
        float s = (float)i / POINTS, a = sheet_at(s, q);
        /* light from above, a little to the left: the front darkens as it lifts, the back is in the shade until it lies down */
        float light = 1 - (a < PI / 2 ? 0.30f : 0.24f) * sinf(a);
        for (int k = 0; k < 2; k++) point(SPINE + x, TOP + k * PAGE_H, z, EYE_PAGE, SPINE, s, (float)k, light, cosf(a), NULL);
        float m = sheet_at(s + 0.5f / POINTS, q);
        x += cosf(m) * step, z += sinf(m) * step;
    }
    end();
    return x;
}
static float sheet_tip(float q) {
    float x = 0;
    for (int i = 0; i < 16; i++) x += cosf(sheet_at((i + 0.5f) / 16, q)) * PAGE_W / 16;
    return x;
}
/* the shade a lifted sheet throws on the page under it, past its edge */
static void sheet_shade(float q, float most) {
    float up = sinf(PI * clamp01(q)), x = sheet_tip(q), side = x < 0 ? -1.0f : 1.0f, far = fabsf(x) + 80 * up;
    if (up < 0.01f) return;
    if (far > PAGE_W) far = PAGE_W;
    float a = most * up;
    shade(SPINE, SPINE + side * fabsf(x), TOP, PAGE_H, a, 0.55f * a);
    shade(SPINE + x, SPINE + side * far, TOP, PAGE_H, 0.55f * a, 0);
}

/* A red ring, its corners rounded as the places' (12 units); the shader draws it from the distance to the box's middle */
static void ring(float x, float y, float w, float h) {
    static const float red[4] = {0.70f, 0.15f, 0.18f, 1};
    enum { OUT = 3 };
    begin(BOOK_BLANK, BOOK_BLANK, 2, 0);
    for (int i = 0; i < 4; i++) {
        float sx = i >> 1 ? 1.0f : -1.0f, sy = i & 1 ? 1.0f : -1.0f;
        point(x + w / 2 + sx * (w / 2 + OUT), y + h / 2 + sy * (h / 2 + OUT), 0, EYE_PAGE, SPINE, sx * (w / 2 + OUT), sy * (h / 2 + OUT), w / 2, h / 2, red);
    }
    end();
}

static void gutter(float k) {
    shade(SPINE - 16, SPINE, TOP, PAGE_H, 0, 0.16f * k);
    shade(SPINE, SPINE + 16, TOP, PAGE_H, 0.16f * k, 0);
}

/* The tabs come out from behind the book one after the other as the last of its opening, and go back in the same way as it
 * closes; the chosen one lies 8 further out. Their right ends stay under the book. */
static void tabs(const BookPose *p) {
    if (!bk.pic[BOOK_TABS].view) return;
    for (int i = 0; i < BOOK_NTABS; i++) {
        float out = span(p->open, 0.76f + 0.011f * (float)i, 0.91f + 0.011f * (float)i), move = span(p->turn, 0, 220);
        if (out <= 0) continue;
        float chosen = (i == p->tab ? move : 0) + (i == p->tab_was ? 1 - move : 0);
        float x = 34 - 8 * chosen + 172 * (1 - out), y = 49 + BOOK_TAB_H * (float)i;
        begin(BOOK_TABS, BOOK_TABS, 3, 0);
        for (int k = 0; k < 4; k++)
            point(x + (float)(k >> 1) * BOOK_TAB_W, y + (float)(k & 1) * BOOK_TAB_H, 0, EYE_PAGE, SPINE,
                  0.5f * (float)((i == p->tab) + (k >> 1)), (float)(i + (k & 1)) / BOOK_NTABS, 1, 1, NULL);
        end();
    }
}

/* The front cover: a stiff board with a thickness, turned by `a` round the spine */
static void board(float a, float eye_x) {
    float c = cosf(a), s = sinf(a), lit = 0.5f + 0.5f * fmaxf(0, cosf(a - 0.25f)) / cosf(0.25f), in = 0.6f + 0.4f * fmaxf(0, -c);
    float edge = 0.72f + 0.28f * s, red[4] = {0.478f * edge, 0.125f * edge, 0.153f * edge, 1};
#define AT(d, t) SPINE + (d) * c - (t) * s, (d) * s + (t) * c  /* d from the spine, t up through the board */
    float corner[4][2] = {{AT(0, 0)}, {AT(BOARD_W, 0)}, {AT(BOARD_W, THICK)}, {AT(0, THICK)}};
    /* which faces look at us: by the order their corners have on the screen */
    float w0 = (EYE_BOARD - corner[0][1]) / EYE_BOARD, w1 = (EYE_BOARD - corner[1][1]) / EYE_BOARD;
    int inside = (corner[1][0] - eye_x) / w1 < (corner[0][0] - eye_x) / w0;
    for (int k = 0; k < 2; k++) {  /* the top and bottom edges */
        begin(BOOK_BLANK, BOOK_BLANK, 1, 0);
        for (int i = 0; i < 4; i++) {
            const float *p = corner[i == 0 ? 0 : i == 1 ? 3 : i == 2 ? 1 : 2];
            point(p[0], BOARD_TOP + k * BOARD_H, p[1], EYE_BOARD, eye_x, 0, 0, 1, 1, red);
        }
        end();
    }
    begin(BOOK_BLANK, BOOK_BLANK, 1, 0);  /* the far edge */
    for (int i = 0; i < 4; i++) point(corner[1 + (i >> 1)][0], BOARD_TOP + (i & 1) * BOARD_H, corner[1 + (i >> 1)][1], EYE_BOARD, eye_x, 0, 0, 1, 1, red);
    end();
    int p0 = inside ? 0 : 3, p1 = inside ? 1 : 2;
    begin(BOOK_COVER, BOOK_LINING, 0, 1);
    for (int i = 0; i < 4; i++) {
        const float *p = corner[i >> 1 ? p1 : p0];
        point(p[0], BOARD_TOP + (i & 1) * BOARD_H, p[1], EYE_BOARD, eye_x, (float)(i >> 1), (float)(i & 1), inside ? in : lit,
              inside ? -1.0f : 1.0f, NULL);
    }
    end();
}

static float turn_gap(int k) { return k > 1 ? fminf(100, 630.0f / (float)(k - 1)) : 0; }
static float turn_each(int k) { return k > 1 ? 550 : 650; }
float book3d_turn_ms(int from, int to) {
    int k = from < to ? to - from : from - to;
    return k ? turn_each(k) + turn_gap(k) * (float)(k - 1) : 0;
}

static int moving;
int book3d_moving(void) { return __atomic_load_n(&moving, __ATOMIC_RELAXED); }

int book3d_draw(VkCommandBuffer cmd, VkFormat format, int32_t x, int32_t y, uint32_t w, uint32_t h, const BookPose *p, int frame) {
    if (resources(format)) return -1;
#define LEFT(i) (2 * p->slot[i])
#define RIGHT(i) (2 * p->slot[i] + 1)
    old_staging();
    int on = (p->open > 0 && p->open < 1) || (p->gone > 0 && p->gone < 1) || (p->from != p->to && p->turn < book3d_turn_ms(p->from, p->to));
    __atomic_store_n(&moving, on, __ATOMIC_RELAXED);
    nvtx = ndraws = 0;
    win_w = (float)w, win_h = (float)h, fit_s = fminf(win_w / 1600, win_h / 675);
    fit_x = floorf((win_w - 1600 * fit_s) / 2), fit_y = floorf((win_h - 675 * fit_s) / 2), slide = 0;
    float alpha = 1;
    tabs(p);
    if (p->open < 1) {  /* opening: the cover, then the empty first sheet, then the book lies open */
        float q = 0.22f + 0.78f * p->open, c = span(q, 0.235f, 0.76f), mv = span(q, 0.40f, 0.82f), pg = clamp01((q - 0.46f) / 0.42f);
        float eye_x = SPINE + 353 * (1 - mv);
        alpha = clamp01(p->open / 0.07f), slide = -353 * (1 - mv);
        flat(BOOK_BOARD, SPINE, BOARD_TOP, BOARD_W, BOARD_H, 2);  /* its picture is one cover wide: the back one */
        if (c > 0.5f) board(PI * c, eye_x);
        flat(RIGHT(p->from), SPINE, TOP, PAGE_W, PAGE_H, 2);
        if (pg > 0 && pg < 1) sheet_shade(pg, 0.34f);
        sheet(BOOK_BLANK, LEFT(p->from), pg);
        float gut = span(q, 0.73f, 0.81f);
        if (gut > 0) gutter(gut);
        if (c < 0.62f) {
            float k = 0.68f * powf(1 - c / 0.62f, 0.7f);
            shade(SPINE, SPINE + PAGE_W, TOP, PAGE_H, k, 0.45f * k);
        }
        if (c <= 0.5f) board(PI * c, eye_x);
    } else {
        int lo = p->from < p->to ? p->from : p->to, k = p->from < p->to ? p->to - p->from : p->from - p->to;
        float total = book3d_turn_ms(p->from, p->to), t = p->turn < 0 ? 0 : p->turn > total ? total : p->turn, q[BOOK_SPREADS];
        if (p->to < p->from) t = total - t;  /* the way back is the same run backwards */
        flat(BOOK_BOARD, SPINE, BOARD_TOP, BOARD_W, BOARD_H, 2);
        flat(BOOK_BOARD, SPINE, BOARD_TOP, -BOARD_W, BOARD_H, 2);
        flat(LEFT(lo), SPINE - PAGE_W, TOP, PAGE_W, PAGE_H, 3);
        flat(RIGHT(lo + k), SPINE, TOP, PAGE_W, PAGE_H, 2);
        gutter(1);
        if (!k && p->ring[2] > 0) ring(SPINE - PAGE_W + p->ring[0], TOP + p->ring[1], p->ring[2], p->ring[3]);
        int first_right = k;
        for (int i = 0; i < k; i++) {
            q[i] = clamp01((t - turn_gap(k) * (float)i) / turn_each(k));
            if (sheet_tip(q[i]) >= 0 && first_right == k) first_right = i;
        }
        /* left: each later sheet lies on the one before; right: each earlier one on the next. Each shades what is under it. */
        for (int i = 0; i < first_right; i++) sheet_shade(q[i], 0.34f), sheet(RIGHT(lo + i), LEFT(lo + i + 1), q[i]);
        for (int i = k - 1; i >= first_right; i--) sheet_shade(q[i], 0.34f), sheet(RIGHT(lo + i), LEFT(lo + i + 1), q[i]);
    }
#undef LEFT
#undef RIGHT
    frame &= FRAMES - 1;
    memcpy(bk.ptr[frame], vtx, (size_t)nvtx * sizeof *vtx);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bk.pipe);
    VkViewport v = {(float)x, (float)y, win_w, win_h, 0, 1};
    VkRect2D sc = {{x, y}, {w, h}};
    vkCmdSetViewport(cmd, 0, 1, &v);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    VkDeviceSize at = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &bk.verts[frame], &at);
    for (int i = 0; i < ndraws; i++) {
        VkDescriptorSet set = pair(draws[i].a, draws[i].b);
        if (!set) continue;
        struct { float alpha; int plain, feather; } push = {alpha * (1 - clamp01(p->gone)), draws[i].plain, draws[i].feather};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bk.layout, 0, 1, &set, 0, NULL);
        vkCmdPushConstants(cmd, bk.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
        vkCmdDraw(cmd, (uint32_t)draws[i].count, 1, (uint32_t)draws[i].first, 0);
    }
    return nvtx;
}
