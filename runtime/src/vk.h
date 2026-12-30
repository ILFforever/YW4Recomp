/* Vulkan, loaded at run time through SDL (decision 0019), shared by the window (window.c)
 * and the draw path (gpu.c, decision 0021).
 *
 * Functions are global pointers named like the Vulkan functions (VK_NO_PROTOTYPES, so they
 * don't clash); window.c defines and loads them. One queue for everything; vkQueueSubmit
 * and vkQueuePresentKHR are called with vk.queue_lock held, and vkDeviceWaitIdle uses the queue too: vk_wait_idle.
 */
#ifndef YW4_VK_H
#define YW4_VK_H

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "host.h"

#define VK_GLOBAL_FNS(X) X(vkCreateInstance) X(vkEnumerateInstanceLayerProperties)
#define VK_INSTANCE_FNS(X)                                                                                      \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)                       \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceMemoryProperties) X(vkCreateDevice)          \
    X(vkGetDeviceProcAddr) X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceFeatures2)            \
    X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFormatProperties)                                  \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR) X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceMemoryProperties2)
#define VK_DEVICE_FNS(X)                                                                                      \
    X(vkGetDeviceQueue) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR)          \
    X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkCreateCommandPool) X(vkAllocateCommandBuffers)         \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkCreateFence) X(vkWaitForFences)       \
    X(vkResetFences) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateBuffer) X(vkDestroyBuffer)         \
    X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory) \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory)                  \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage) X(vkCmdCopyBuffer) X(vkCmdCopyImageToBuffer) X(vkCmdBlitImage) X(vkCmdCopyImage) X(vkUnmapMemory)          \
    X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdClearAttachments) X(vkDeviceWaitIdle)       \
    X(vkResetCommandBuffer)                                                                                   \
    X(vkWaitSemaphores) X(vkGetSemaphoreCounterValue) X(vkGetMemoryHostPointerPropertiesEXT)                 \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkCreateShaderModule)                   \
    X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateGraphicsPipelines)                     \
    X(vkCreateDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer)        \
    X(vkCmdBindVertexBuffers2)                                                                                \
    X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdSetViewport)         \
    X(vkCmdSetScissor) X(vkCmdSetCullMode) X(vkCmdSetFrontFace) X(vkCmdSetDepthTestEnable)                  \
    X(vkCmdSetDepthWriteEnable) X(vkCmdSetDepthCompareOp) X(vkCmdSetStencilTestEnable) X(vkCmdSetStencilOp)  \
    X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) X(vkCmdSetStencilReference)                    \
    X(vkCmdSetDepthBias) X(vkCmdSetDepthBiasEnable) X(vkCmdSetBlendConstants) X(vkCmdPushConstants)          \
    X(vkCmdSetRasterizerDiscardEnable) X(vkCmdSetDepthBoundsTestEnable) X(vkCmdSetPrimitiveRestartEnable)  \
    X(vkCreateComputePipelines) X(vkCmdDispatch) X(vkCreateQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults) \
    X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkCmdCopyQueryPoolResults) X(vkCmdFillBuffer)                       \
    X(vkCmdBeginConditionalRenderingEXT) X(vkCmdEndConditionalRenderingEXT)                                   \
    X(vkCreatePipelineCache) X(vkGetPipelineCacheData) X(vkDestroyPipeline) X(vkDestroyPipelineLayout)        \
    X(vkDestroyShaderModule) X(vkDestroyDescriptorSetLayout) X(vkCmdPushDescriptorSetKHR)

#define VK_DECLARE_EXTERN(f) extern PFN_##f f;
VK_GLOBAL_FNS(VK_DECLARE_EXTERN)
VK_INSTANCE_FNS(VK_DECLARE_EXTERN)
VK_DEVICE_FNS(VK_DECLARE_EXTERN)

typedef struct {
    VkInstance instance;
    VkPhysicalDevice gpu;
    VkDevice device;
    int up;                        /* the device, its functions and the DLSS checks are done (set once, in vk_init):
                                      until then the guest's threads, which boot meanwhile, get "decide later" */
    VkQueue queue;
    uint32_t queue_family;
    HostLock queue_lock;
    VkPhysicalDeviceProperties props;
    int host_import;               /* VK_EXT_external_memory_host is enabled */
    int memory_budget;             /* VK_EXT_memory_budget is enabled: video memory use (gpu_vram) */
    int occlusion_precise;         /* the occlusionQueryPrecise feature is enabled: sample counts, not just 0 or not */
    int conditional_rendering;     /* VK_EXT_conditional_rendering is enabled (gpu_query.c) */
    int driver_id;                 /* VkDriverId of the driver in use (gpu_query.c: occlusion off on Intel's Mesa driver) */
    int sampler_anisotropy;        /* the samplerAnisotropy feature is enabled */
    int push_descriptor;           /* VK_KHR_push_descriptor is enabled (gpu_draw.c; YW4_PUSH_DESC=0: not asked for) */
    uint32_t max_push_descriptors; /* ... and how many descriptors one pushed set may have */
    /* what the device was created with, for AMD FSR's Linux build (gpu_fsr.c): it may use only what is enabled */
    const char *const *device_exts;
    uint32_t ndevice_exts;
    int shader_f16, shader_i16, sync2;
    VkDeviceSize host_import_align;
} VkContext;
extern VkContext vk;

/* A memory type index in `bits` with the properties `want`; UINT32_MAX if none. */
/* vkDeviceWaitIdle with the queue lock held (don't call it with it held): no thread may use the queue meanwhile, and frame
 * generation presents from its own. */
void vk_wait_idle(void);
uint32_t vk_memory_type(uint32_t bits, VkMemoryPropertyFlags want);

#endif
