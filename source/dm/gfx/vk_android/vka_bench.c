// SEASONS RDR [engine]: DM_RDR_DRV_BENCH, a micro-benchmark of the driver's CPU cost per draw, run once at device start (before the game draws), on a command buffer
// of its own that is recorded and reset but never submitted: only the recording CPU time is measured (CLOCK_THREAD_CPUTIME_ID around the recording loop), which is what
// the encoder thread spends inside the driver. It calls the driver's entry points directly (vkGetDeviceProcAddr), not the vk table, so the encoder and the wrappers
// are not in it. Each case records N draws (DM_RDR_DRV_BENCH_N, default 3800, the game's draws a frame) into one dynamic rendering pass over a 64x64 image, five times;
// the log gets [rdr-bench] lines with the best and median CPU ns a draw and the CPU ms a frame that would make at 3800 draws:
//   plain        vkCmdDrawIndexed only (state bound once): the floor
//   push M       a vkCmdPushDescriptorSetKHR of M descriptors before each draw (binding 0 a combined image sampler, the rest uniform buffers at moving offsets), M = 2, 4, 8, 16
//   dbuf M       the same M descriptors through VK_EXT_descriptor_buffer: vkGetDescriptorEXT of each into a mapped buffer, then vkCmdSetDescriptorBufferOffsetsEXT, each draw
//   dbuf-off M   only vkCmdSetDescriptorBufferOffsetsEXT each draw (descriptors written beforehand): the command's own cost, apart from writing descriptors
//   multi B      the N draws as vkCmdDrawMultiIndexedEXT calls of B draws (VK_EXT_multi_draw), B = 4, 16, 64
//   binds        vkCmdBindVertexBuffers2 (2 slots) and vkCmdBindIndexBuffer2 at moving offsets before each draw, against plain (one bind, offsets in the draw)
//   pipe         a vkCmdBindPipeline before each draw, alternating two pipelines that differ only in blend enable (what extended dynamic state 3 could set instead)
// With the switch the device is made with VK_EXT_descriptor_buffer and VK_EXT_multi_draw where offered (vka_dev.c); the replay does not use them. A case whose
// extension or feature is missing is reported as skipped. The whole run stops after DM_RDR_DRV_BENCH_MS (default 1500) ms of wall time
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_present_rot.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int vka_rdr_bench_db, vka_rdr_bench_md;   // set by vka_dev.c: the device was made with descriptorBuffer / multiDraw
int vka_rdr_bench_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_RDR_DRV_BENCH"); v = e && atoi(e) != 0; } return v; }

static uint64_t cpu_ns(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

#define BF(X) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) X(vkCreateImageView) \
    X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkMapMemory) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkResetCommandPool) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdBindPipeline) \
    X(vkCmdBindIndexBuffer) X(vkCmdBindVertexBuffers2) X(vkCmdPushConstants) X(vkCmdDrawIndexed) X(vkGetBufferDeviceAddress)
#define BX(X) X(vkCmdPushDescriptorSetKHR) X(vkCmdBindIndexBuffer2KHR) X(vkGetDescriptorEXT) X(vkGetDescriptorSetLayoutSizeEXT) X(vkGetDescriptorSetLayoutBindingOffsetEXT) \
    X(vkCmdBindDescriptorBuffersEXT) X(vkCmdSetDescriptorBufferOffsetsEXT) X(vkCmdDrawMultiIndexedEXT)
static struct {
#define DECL(f) PFN_##f f;
    BF(DECL) BX(DECL)
#undef DECL
} B;

enum { MAXM = 16, NREP = 5 };
static int g_n;                  // draws a case
static uint64_t g_t0, g_budget;  // wall clock start, budget (ns)
static struct {
    VkImage img; VkDeviceMemory imem; VkImageView view; VkSampler samp;
    VkBuffer buf; VkDeviceMemory bmem; VkDeviceSize bsz;
    VkBuffer db; VkDeviceMemory dbmem; uint8_t *dbmap; VkDeviceAddress dba; VkDeviceSize dbsz;
    VkShaderModule vs, fs; VkCommandPool pool; VkCommandBuffer cb;
} R;

static int over(void) { return mono_ns() - g_t0 > g_budget; }
static int cmp_u64(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }

static VkDescriptorSetLayout set_layout(int m, VkDescriptorSetLayoutCreateFlags fl) {
    VkDescriptorSetLayoutBinding b[MAXM];
    for (int i = 0; i < m; i++) b[i] = (VkDescriptorSetLayoutBinding){(uint32_t)i, i ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                                                      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = fl, .bindingCount = (uint32_t)m, .pBindings = b};
    VkDescriptorSetLayout l = VK_NULL_HANDLE; if (B.vkCreateDescriptorSetLayout(V.dev, &ci, NULL, &l)) return VK_NULL_HANDLE;
    return l;
}
static VkPipelineLayout pipe_layout(VkDescriptorSetLayout sl) {
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT, 0, 32};
    VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &sl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    VkPipelineLayout l = VK_NULL_HANDLE; if (B.vkCreatePipelineLayout(V.dev, &ci, NULL, &l)) return VK_NULL_HANDLE;
    return l;
}
static VkPipeline pipeline(VkPipelineLayout lay, int blend, VkPipelineCreateFlags fl) {
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = R.vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = R.fs, .pName = "main"}};
    VkVertexInputBindingDescription vb[2] = {{0, 16, VK_VERTEX_INPUT_RATE_VERTEX}, {1, 16, VK_VERTEX_INPUT_RATE_VERTEX}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = 2, .pVertexBindingDescriptions = vb};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1.f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {(VkBool32)blend, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO,
                                              VK_BLEND_OP_ADD, 0xf};
    VkPipelineColorBlendStateCreateInfo bs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &cf};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .flags = fl, .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &bs,
                                       .pDynamicState = &dy, .layout = lay};
    VkPipeline p = VK_NULL_HANDLE; if (B.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p)) return VK_NULL_HANDLE;
    return p;
}
static int mk_buffer(VkDeviceSize sz, VkBufferUsageFlags use, VkBuffer *b, VkDeviceMemory *m, void **map) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sz, .usage = use};
    if (B.vkCreateBuffer(V.dev, &bi, NULL, b)) return 0;
    VkMemoryRequirements mr; B.vkGetBufferMemoryRequirements(V.dev, *b, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    if (t == UINT32_MAX) return 0;
    VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = (use & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ? &af : NULL, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (B.vkAllocateMemory(V.dev, &ai, NULL, m)) return 0;
    if (B.vkBindBufferMemory(V.dev, *b, *m, 0)) return 0;
    if (map && B.vkMapMemory(V.dev, *m, 0, VK_WHOLE_SIZE, 0, map)) return 0;
    return 1;
}

// One case: begin, the common state, body(i) for each draw (or the whole loop), end; timed over the loop. Returns 0 when the budget ran out
typedef struct { int kind, m, batch; VkPipeline p[2]; VkPipelineLayout lay; uint32_t setsz, boff[MAXM]; } bcase;
static VkDeviceSize g_ubalign, g_dbalign; static size_t g_dsz_ub, g_dsz_cis; static VkDeviceAddress g_ubaddr;   // the uniform blocks' buffer address
static void desc_get(const bcase *c, int i, uint8_t *dst) {   // the M descriptors of draw i into dst (one set)
    VkDescriptorImageInfo ii = {R.samp, R.view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorGetInfoEXT g = {VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT, .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .data.pCombinedImageSampler = &ii};
    B.vkGetDescriptorEXT(V.dev, &g, g_dsz_cis, dst + c->boff[0]);
    for (int k = 1; k < c->m; k++) {
        VkDescriptorAddressInfoEXT a = {VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT, .address = g_ubaddr + (VkDeviceAddress)(((unsigned)(i * 7 + k) & 255) * g_ubalign), .range = 256};
        VkDescriptorGetInfoEXT gu = {VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT, .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .data.pUniformBuffer = &a};
        B.vkGetDescriptorEXT(V.dev, &gu, g_dsz_ub, dst + c->boff[k]);
    }
}
static int run_case(const bcase *c, uint64_t *best, uint64_t *med) {
    uint64_t t[NREP]; int n = g_n;
    VkDescriptorBufferInfo bi[MAXM]; VkWriteDescriptorSet w[MAXM]; VkDescriptorImageInfo ii = {R.samp, R.view, VK_IMAGE_LAYOUT_GENERAL};
    VkMultiDrawIndexedInfoEXT *mi = NULL;
    if (c->kind == 4) { mi = calloc((size_t)c->batch, sizeof *mi); if (!mi) return 0; }
    if (c->kind == 3) for (int i = 0; i < n; i++) desc_get(c, i, R.dbmap + (size_t)i * c->setsz);   // dbuf-off: written beforehand
    for (int r = 0; r < NREP; r++) {
        if (over()) { free(mi); return 0; }
        B.vkResetCommandPool(V.dev, R.pool, 0);
        VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        B.vkBeginCommandBuffer(R.cb, &cbi);
        VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = R.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE};
        VkRenderingInfo rin = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {64, 64}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca};
        B.vkCmdBeginRendering(R.cb, &rin);
        VkViewport vp = {0, 0, 64, 64, 0, 1}; VkRect2D sc = {{0, 0}, {64, 64}};
        B.vkCmdSetViewport(R.cb, 0, 1, &vp); B.vkCmdSetScissor(R.cb, 0, 1, &sc);
        B.vkCmdBindPipeline(R.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->p[0]);
        float pcv[8] = {1, 0, 0, 1, 0, 0, 0, 0}; B.vkCmdPushConstants(R.cb, c->lay, VK_SHADER_STAGE_VERTEX_BIT, 0, 32, pcv);
        B.vkCmdBindIndexBuffer(R.cb, R.buf, 0, VK_INDEX_TYPE_UINT16);
        { VkBuffer vb[2] = {R.buf, R.buf}; VkDeviceSize vo[2] = {0, 4096}; B.vkCmdBindVertexBuffers2(R.cb, 0, 2, vb, vo, NULL, NULL); }
        if (c->kind == 2 || c->kind == 3) {
            VkDescriptorBufferBindingInfoEXT bb = {VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT, .address = R.dba,
                                                   .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT};
            B.vkCmdBindDescriptorBuffersEXT(R.cb, 1, &bb);
        }
        if (c->kind == 0 || c->kind == 4 || c->kind == 5) {   // one set for every draw (push, written once)
            for (int k = 0; k < (c->m ? c->m : 1); k++) { w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = (uint32_t)k, .descriptorCount = 1,
                .descriptorType = k ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER}; bi[k] = (VkDescriptorBufferInfo){R.buf, 0, 256};
                if (k) w[k].pBufferInfo = &bi[k]; else w[k].pImageInfo = &ii; }
            if (B.vkCmdPushDescriptorSetKHR) B.vkCmdPushDescriptorSetKHR(R.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->lay, 0, 1, w);
        }
        uint64_t t0 = cpu_ns();
        switch (c->kind) {
        case 0: for (int i = 0; i < n; i++) B.vkCmdDrawIndexed(R.cb, 3, 1, (uint32_t)(i & 63) * 3, 0, 0); break;   // plain
        case 1: for (int i = 0; i < n; i++) {   // push M
                    for (int k = 0; k < c->m; k++) { w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = (uint32_t)k, .descriptorCount = 1,
                        .descriptorType = k ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
                        if (k) { bi[k] = (VkDescriptorBufferInfo){R.buf, ((unsigned)(i * 7 + k) & 255) * g_ubalign, 256}; w[k].pBufferInfo = &bi[k]; } else w[k].pImageInfo = &ii; }
                    B.vkCmdPushDescriptorSetKHR(R.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->lay, 0, (uint32_t)c->m, w);
                    B.vkCmdDrawIndexed(R.cb, 3, 1, (uint32_t)(i & 63) * 3, 0, 0); } break;
        case 2: case 3: for (int i = 0; i < n; i++) {   // dbuf M / dbuf-off M
                    VkDeviceSize off = (VkDeviceSize)i * c->setsz; uint32_t idx = 0;
                    if (c->kind == 2) desc_get(c, i, R.dbmap + off);
                    B.vkCmdSetDescriptorBufferOffsetsEXT(R.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->lay, 0, 1, &idx, &off);
                    B.vkCmdDrawIndexed(R.cb, 3, 1, (uint32_t)(i & 63) * 3, 0, 0); } break;
        case 4: for (int i = 0; i < n; i += c->batch) {   // multi B
                    int k = n - i < c->batch ? n - i : c->batch;
                    for (int j = 0; j < k; j++) mi[j] = (VkMultiDrawIndexedInfoEXT){(uint32_t)((i + j) & 63) * 3, 3, 0};
                    B.vkCmdDrawMultiIndexedEXT(R.cb, (uint32_t)k, mi, 1, 0, sizeof *mi, NULL); } break;
        case 5: for (int i = 0; i < n; i++) {   // binds
                    VkBuffer vb[2] = {R.buf, R.buf}; VkDeviceSize vo[2] = {(VkDeviceSize)(i & 255) * 64, 65536 + (VkDeviceSize)(i & 255) * 64}, vs[2] = {16384, 16384};
                    B.vkCmdBindVertexBuffers2(R.cb, 0, 2, vb, vo, vs, NULL);
                    if (B.vkCmdBindIndexBuffer2KHR) B.vkCmdBindIndexBuffer2KHR(R.cb, R.buf, (VkDeviceSize)(i & 255) * 64, 4096, VK_INDEX_TYPE_UINT16);
                    else B.vkCmdBindIndexBuffer(R.cb, R.buf, (VkDeviceSize)(i & 255) * 64, VK_INDEX_TYPE_UINT16);
                    B.vkCmdDrawIndexed(R.cb, 3, 1, 0, 0, 0); } break;
        case 6: for (int i = 0; i < n; i++) { B.vkCmdBindPipeline(R.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->p[i & 1]); B.vkCmdDrawIndexed(R.cb, 3, 1, (uint32_t)(i & 63) * 3, 0, 0); } break;
        }
        t[r] = cpu_ns() - t0;
        B.vkCmdEndRendering(R.cb); B.vkEndCommandBuffer(R.cb);
    }
    B.vkResetCommandPool(V.dev, R.pool, VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT);
    free(mi);
    qsort(t, NREP, sizeof *t, cmp_u64); *best = t[0] / (uint64_t)n; *med = t[NREP / 2] / (uint64_t)n;
    return 1;
}
static void report(const char *name, const bcase *c, uint64_t plain_med) {
    uint64_t b = 0, m = 0;
    if (!run_case(c, &b, &m)) { VLOG("[rdr-bench] %-12s stopped: the time budget ran out", name); return; }
    VLOG("[rdr-bench] %-12s best %5llu ns a draw, median %5llu ns (%+lld ns over plain): %.2f ms a frame at 3800 draws", name, (unsigned long long)b, (unsigned long long)m,
         plain_med ? (long long)m - (long long)plain_med : 0ll, m * 3800 / 1e6);
}

void vka_rdr_bench_run(void) {
    if (!vka_rdr_bench_on()) return;
    const char *en = getenv("DM_RDR_DRV_BENCH_N"), *eb = getenv("DM_RDR_DRV_BENCH_MS");
    g_n = en && atoi(en) > 0 ? atoi(en) : 3800; if (g_n > 20000) g_n = 20000;
    g_budget = (uint64_t)(eb && atoi(eb) > 0 ? atoi(eb) : 1500) * 1000000ull; g_t0 = mono_ns();
#define LOAD(f) B.f = (PFN_##f)vk.vkGetDeviceProcAddr(V.dev, #f);
    BF(LOAD) BX(LOAD)
#undef LOAD
    if (!B.vkCmdBindIndexBuffer2KHR) B.vkCmdBindIndexBuffer2KHR = (PFN_vkCmdBindIndexBuffer2KHR)vk.vkGetDeviceProcAddr(V.dev, "vkCmdBindIndexBuffer2");
#define CHECK(f) if (!B.f) { VLOG("[rdr-bench] not run: no %s", #f); return; }
    BF(CHECK)
    CHECK(vkCmdPushDescriptorSetKHR)   // (the cases bind their texture by a push: without push descriptors nothing would be bound at the draws)
#undef CHECK
    memset(&R, 0, sizeof R);
    int ok = 1;
    // the 64x64 colour target, its view and a sampler
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {64, 64, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    if (B.vkCreateImage(V.dev, &ic, NULL, &R.img)) ok = 0;
    if (ok) { VkMemoryRequirements mr; B.vkGetImageMemoryRequirements(V.dev, R.img, &mr); uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
              if (t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, 0, 0);
              VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
              ok = t != UINT32_MAX && !B.vkAllocateMemory(V.dev, &ai, NULL, &R.imem) && !B.vkBindImageMemory(V.dev, R.img, R.imem, 0); }
    if (ok) { VkImageViewCreateInfo vc = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = R.img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                          .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
              ok = !B.vkCreateImageView(V.dev, &vc, NULL, &R.view); }
    if (ok) { VkSamplerCreateInfo sc = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .maxLod = 0.25f}; ok = !B.vkCreateSampler(V.dev, &sc, NULL, &R.samp); }
    // one buffer for indices, vertices and uniform blocks
    R.bsz = 1 << 20; void *bmap = NULL;
    if (ok) ok = mk_buffer(R.bsz, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | (V.bda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0),
                           &R.buf, &R.bmem, &bmap);
    if (ok) { memset(bmap, 0, (size_t)R.bsz); uint16_t *ix = bmap; for (int i = 0; i < 192; i++) ix[i] = (uint16_t)(i % 3); }
    g_ubalign = V.props.limits.minUniformBufferOffsetAlignment ? V.props.limits.minUniformBufferOffsetAlignment : 256; if (g_ubalign < 256) g_ubalign = 256;
    if (ok && B.vkGetBufferDeviceAddress && V.bda) { VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = R.buf}; g_ubaddr = B.vkGetBufferDeviceAddress(V.dev, &ai); }
    if (ok) { VkShaderModuleCreateInfo m1 = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_vert, .pCode = vka_rot_vert};
              VkShaderModuleCreateInfo m2 = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_frag, .pCode = vka_rot_frag};
              ok = !B.vkCreateShaderModule(V.dev, &m1, NULL, &R.vs) && !B.vkCreateShaderModule(V.dev, &m2, NULL, &R.fs); }
    if (ok) { VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = V.qf}; ok = !B.vkCreateCommandPool(V.dev, &pc, NULL, &R.pool); }
    if (ok) { VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = R.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
              ok = !B.vkAllocateCommandBuffers(V.dev, &ca, &R.cb); }
    if (!ok) { VLOG("[rdr-bench] not run: the test resources could not be made"); goto out; }

    // descriptor buffer properties and the arena (one set per draw)
    int dbo = vka_rdr_bench_db && B.vkGetDescriptorEXT && B.vkGetDescriptorSetLayoutSizeEXT && B.vkGetDescriptorSetLayoutBindingOffsetEXT && B.vkCmdBindDescriptorBuffersEXT &&
              B.vkCmdSetDescriptorBufferOffsetsEXT && g_ubaddr;
    if (dbo) {
        VkPhysicalDeviceDescriptorBufferPropertiesEXT dp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dp}; vk.vkGetPhysicalDeviceProperties2(V.pd, &p2);
        g_dsz_ub = dp.uniformBufferDescriptorSize; g_dsz_cis = dp.combinedImageSamplerDescriptorSize; g_dbalign = dp.descriptorBufferOffsetAlignment ? dp.descriptorBufferOffsetAlignment : 64;
        VLOG("[rdr-bench] descriptor buffer: uniform buffer descriptor %zu bytes, combined image sampler %zu, sampled image %zu, storage buffer %zu, offset alignment %llu, "
             "max resource descriptor buffer range %llu, push descriptors through descriptor buffers %s", (size_t)dp.uniformBufferDescriptorSize, (size_t)dp.combinedImageSamplerDescriptorSize,
             (size_t)dp.sampledImageDescriptorSize, (size_t)dp.storageBufferDescriptorSize, (unsigned long long)dp.descriptorBufferOffsetAlignment,
             (unsigned long long)dp.maxResourceDescriptorBufferRange, dp.bufferlessPushDescriptors ? "bufferless" : "with a buffer");
        R.dbsz = (VkDeviceSize)g_n * 1024; void *m = NULL;
        if (!mk_buffer(R.dbsz, VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, &R.db, &R.dbmem, &m)) dbo = 0;
        else { R.dbmap = m; VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = R.db}; R.dba = B.vkGetBufferDeviceAddress(V.dev, &ai); }
    }
    VLOG("[rdr-bench] %d draws a case, %d repetitions, budget %llu ms; descriptor buffers %s, multi-draw %s, push descriptors %s, bounded index binds %s", g_n, NREP,
         (unsigned long long)(g_budget / 1000000), dbo ? "measured" : vka_rdr_bench_db ? "not measured (an entry point or buffer address is missing)" : "not measured (no VK_EXT_descriptor_buffer feature)",
         vka_rdr_bench_md && B.vkCmdDrawMultiIndexedEXT ? "measured" : "not measured (no VK_EXT_multi_draw feature)", B.vkCmdPushDescriptorSetKHR ? "yes" : "no", B.vkCmdBindIndexBuffer2KHR ? "yes" : "no");

    // plain first: the floor every other case is compared with
    VkDescriptorSetLayout sl1 = set_layout(1, B.vkCmdPushDescriptorSetKHR ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0);
    VkPipelineLayout pl1 = sl1 ? pipe_layout(sl1) : VK_NULL_HANDLE;
    VkPipeline p0 = pl1 ? pipeline(pl1, 0, 0) : VK_NULL_HANDLE, p1 = pl1 ? pipeline(pl1, 1, 0) : VK_NULL_HANDLE;
    if (!p0 || !p1) { VLOG("[rdr-bench] not run: no test pipeline"); goto out_pl; }
    uint64_t pb = 0, pm = 0;
    { bcase c = {0, 1, 0, {p0, p1}, pl1}; if (!run_case(&c, &pb, &pm)) goto out_pl;
      VLOG("[rdr-bench] %-12s best %5llu ns a draw, median %5llu ns: %.2f ms a frame at 3800 draws", "plain", (unsigned long long)pb, (unsigned long long)pm, pm * 3800 / 1e6); }
    { bcase c = {5, 1, 0, {p0, p1}, pl1}; report("binds", &c, pm); }
    { bcase c = {6, 1, 0, {p0, p1}, pl1}; report("pipe", &c, pm); }
    if (vka_rdr_bench_md && B.vkCmdDrawMultiIndexedEXT) {
        static const int bs[3] = {4, 16, 64};
        for (int i = 0; i < 3; i++) { bcase c = {4, 1, bs[i], {p0, p1}, pl1}; char nm[16]; snprintf(nm, sizeof nm, "multi %d", bs[i]); report(nm, &c, pm); }
    }
    static const int ms[4] = {2, 4, 8, 16};
    if (B.vkCmdPushDescriptorSetKHR) for (int i = 0; i < 4 && !over(); i++) {
        VkDescriptorSetLayout sl = set_layout(ms[i], VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR); VkPipelineLayout pl = sl ? pipe_layout(sl) : VK_NULL_HANDLE;
        VkPipeline p = pl ? pipeline(pl, 0, 0) : VK_NULL_HANDLE;
        if (p) { bcase c = {1, ms[i], 0, {p, p}, pl}; char nm[16]; snprintf(nm, sizeof nm, "push %d", ms[i]); report(nm, &c, pm); }
        else VLOG("[rdr-bench] push %d: no pipeline", ms[i]);
        if (p) B.vkDestroyPipeline(V.dev, p, NULL); if (pl) B.vkDestroyPipelineLayout(V.dev, pl, NULL); if (sl) B.vkDestroyDescriptorSetLayout(V.dev, sl, NULL);
    }
    if (dbo) for (int i = 0; i < 4 && !over(); i++) {
        VkDescriptorSetLayout sl = set_layout(ms[i], VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT); VkPipelineLayout pl = sl ? pipe_layout(sl) : VK_NULL_HANDLE;
        VkPipeline p = pl ? pipeline(pl, 0, VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT) : VK_NULL_HANDLE;
        if (p) {
            bcase c = {2, ms[i], 0, {p, p}, pl}; VkDeviceSize ssz = 0; B.vkGetDescriptorSetLayoutSizeEXT(V.dev, sl, &ssz);
            ssz = (ssz + g_dbalign - 1) / g_dbalign * g_dbalign; c.setsz = (uint32_t)ssz;
            for (int k = 0; k < ms[i]; k++) { VkDeviceSize o = 0; B.vkGetDescriptorSetLayoutBindingOffsetEXT(V.dev, sl, (uint32_t)k, &o); c.boff[k] = (uint32_t)o; }
            if ((VkDeviceSize)g_n * ssz > R.dbsz) VLOG("[rdr-bench] dbuf %d: a set of %llu bytes does not fit the arena", ms[i], (unsigned long long)ssz);
            else { char nm[16]; snprintf(nm, sizeof nm, "dbuf %d", ms[i]); report(nm, &c, pm); c.kind = 3; snprintf(nm, sizeof nm, "dbuf-off %d", ms[i]); report(nm, &c, pm); }
        } else VLOG("[rdr-bench] dbuf %d: no pipeline", ms[i]);
        if (p) B.vkDestroyPipeline(V.dev, p, NULL); if (pl) B.vkDestroyPipelineLayout(V.dev, pl, NULL); if (sl) B.vkDestroyDescriptorSetLayout(V.dev, sl, NULL);
    }
    VLOG("[rdr-bench] done in %.0f ms (wall)", (mono_ns() - g_t0) / 1e6);
out_pl:
    if (p0) B.vkDestroyPipeline(V.dev, p0, NULL); if (p1) B.vkDestroyPipeline(V.dev, p1, NULL);
    if (pl1) B.vkDestroyPipelineLayout(V.dev, pl1, NULL); if (sl1) B.vkDestroyDescriptorSetLayout(V.dev, sl1, NULL);
out:   // (the memory of the buffers is freed with them: unmapped by vkFreeMemory)
    if (R.pool) B.vkDestroyCommandPool(V.dev, R.pool, NULL);
    if (R.vs) B.vkDestroyShaderModule(V.dev, R.vs, NULL); if (R.fs) B.vkDestroyShaderModule(V.dev, R.fs, NULL);
    if (R.db) B.vkDestroyBuffer(V.dev, R.db, NULL); if (R.dbmem) B.vkFreeMemory(V.dev, R.dbmem, NULL);
    if (R.buf) B.vkDestroyBuffer(V.dev, R.buf, NULL); if (R.bmem) B.vkFreeMemory(V.dev, R.bmem, NULL);
    if (R.samp) B.vkDestroySampler(V.dev, R.samp, NULL); if (R.view) B.vkDestroyImageView(V.dev, R.view, NULL);
    if (R.img) B.vkDestroyImage(V.dev, R.img, NULL); if (R.imem) B.vkFreeMemory(V.dev, R.imem, NULL);
}
#endif
