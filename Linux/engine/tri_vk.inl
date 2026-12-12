// tri_vk.inl - round 101: the Triangle Mesh generator (Engine\msm_tri.h, the owner's: 3DRS on a mesh's corners, the
// mesh cut along edges, drawn by the card's rasteriser) on Vulkan. Included INSIDE class MsmVk (msm_vk.h): it works in
// that class's brightness, marks, picture at large, passes' recorder and descriptor pools, as msm_tri.h works in
// msm_fg.h's. Its passes are SPIR-V made from msm_tri.h's own shader text (spirv\tri_spirv.h, tools\build_tri_spirv.py);
// what msm_tri.h does with D3D12 this does with Vulkan, pass for pass, number for number:
//   - the drawing is a render pass of one colour picture and a depth picture, the pipeline's set and push constants
//     laid out as the compute passes' (a layout of its own: the same bindings, for the vertex and the pixel shader);
//   - the pictures drawn into stay in GENERAL like every picture here; the depth picture is the render pass's own.
// Not here: the motion for DLSS MFG and XeSS MFG (TriMotion) - there is neither on Linux.
public:
    // "Triangle Mesh" (the layer's setting tri=1). Changed while it runs: the next pair starts anew.
    void TriSet(bool on)
    {
        if (on == tri_on) return;
        tri_on = on;
        chained = false; tri_kept = false; marks_hold = 0;
    }
    bool TriWanted() const { return tri_on && !tri_failed; }
    // Round 114 (the owner: "everything to Linux too"): SMT's own numbers from the app's gear - the layer's tri_*
    // settings - taken as the Windows engine takes them (lf_dlssg.inl): below the least, what is kept stays. A mesh of
    // another size is made anew (the card done with the old one first: once, when the size is changed).
    void TriTune(int pitch, int rounds, int fine, int full, int home, int top, int exact, int relax)
    {
        if (pitch >= 4 && pitch <= 32 && static_cast<uint32_t>(pitch) != tri_pitch)
        {
            if (tri_w) { f.vkDeviceWaitIdle(f.device); TriClose(); }
            tri_pitch = static_cast<uint32_t>(pitch);
            chained = false; marks_hold = 0;
            tri_told = false;       // (the new mesh said in the log)
        }
        if (rounds >= 1 && rounds <= 8) tri_rounds = static_cast<float>(rounds);
        if (fine >= 0 && fine <= 4) tri_fine_rounds = fine;
        if (full >= 0 && full <= 4) tri_full_rounds = full;
        if (home >= 0 && home <= 16) tri_home = static_cast<float>(home);
        if (top >= 1 && top <= 4) tri_top = top;
        if (exact >= 0 && exact <= 6) tri_exact_rounds = exact;
        if (relax >= 0 && relax <= 6) tri_relax_rounds = relax;
    }

private:
    bool tri_on = false, tri_made = false, tri_failed = false, tri_kept = false, tri_told = false;
    // msm_tri.h's numbers (TriState), as it has them.
    uint32_t tri_pitch = 16;
    int tri_top = 3, tri_fine_rounds = 2, tri_full_rounds = 2, tri_exact_rounds = 2, tri_relax_rounds = 2, tri_detail_div = 2;
    float tri_rounds = 2.0f, tri_home = 4.0f, tri_relax_slack = 0.0007f, tri_exact_floor = 2e-4f;
    VkPipeline t_search = VK_NULL_HANDLE, t_fine = VK_NULL_HANDLE, t_exact = VK_NULL_HANDLE, t_relax = VK_NULL_HANDLE, t_mesh = VK_NULL_HANDLE,
               t_large = VK_NULL_HANDLE, t_words = VK_NULL_HANDLE, t_blend = VK_NULL_HANDLE, t_draw = VK_NULL_HANDLE;
    std::vector<VkPipeline> tri_pipes;
    VkShaderModule tri_vs = VK_NULL_HANDLE, tri_ps = VK_NULL_HANDLE;
    VkDescriptorSetLayout tri_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout tri_layout = VK_NULL_HANDLE;
    VkRenderPass tri_pass = VK_NULL_HANDLE;
    VkFramebuffer tri_target[2] = {};
    VkFormat tri_format = VK_FORMAT_UNDEFINED;
    uint32_t tgw = 0, tgh = 0, tdw = 0, tdh = 0, tri_w = 0, tri_h = 0;
    MsmImage tri_field[2][2], tri_mesh[2], tri_detail[2], tri_drawn[2], tri_words;
    int tri_now[2] = {};
    VkImage tri_depth = VK_NULL_HANDLE;
    VkDeviceMemory tri_depth_memory = VK_NULL_HANDLE;
    VkImageView tri_depth_view = VK_NULL_HANDLE;

    bool TriFail(const char *what)
    {
        tri_failed = true;
        char line[300];
        snprintf(line, sizeof(line), "[tri] unavailable (SMFG's own frames instead): %s", what);
        say(line);
        return false;
    }

    // The passes, once.
    bool TriInit()
    {
        if (tri_made) return true;
        if (tri_failed) return false;
        for (const TriSpirvPass &one : kTriSpirv)
        {
            VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize = one.bytes; mi.pCode = one.code;
            VkShaderModule module = VK_NULL_HANDLE;
            if (f.vkCreateShaderModule(f.device, &mi, nullptr, &module) != VK_SUCCESS) return TriFail(one.name);
            if (strcmp(one.name, "TriVS") == 0) { tri_vs = module; continue; }
            if (strcmp(one.name, "TriPS") == 0) { tri_ps = module; continue; }
            VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, one.name, nullptr};
            ci.layout = layout;
            VkPipeline pipe = VK_NULL_HANDLE;
            const VkResult made = f.vkCreateComputePipelines(f.device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
            f.vkDestroyShaderModule(f.device, module, nullptr);
            if (made != VK_SUCCESS) return TriFail(one.name);
            tri_pipes.push_back(pipe);
            if (strcmp(one.name, "TriSearchMain") == 0) t_search = pipe;
            else if (strcmp(one.name, "TriFineMain") == 0) t_fine = pipe;
            else if (strcmp(one.name, "TriExactMain") == 0) t_exact = pipe;
            else if (strcmp(one.name, "TriRelaxMain") == 0) t_relax = pipe;
            else if (strcmp(one.name, "TriMeshMain") == 0) t_mesh = pipe;
            else if (strcmp(one.name, "TriLargeMain") == 0) t_large = pipe;
            else if (strcmp(one.name, "TriWordsMain") == 0) t_words = pipe;
            else if (strcmp(one.name, "TriBlendMain") == 0) t_blend = pipe;
        }
        if (!tri_vs || !tri_ps || !t_search || !t_fine || !t_exact || !t_relax || !t_mesh || !t_large || !t_words || !t_blend) return TriFail("a pass is missing");
        // The drawing's table: the compute passes' own bindings, for the vertex and the pixel shader.
        const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutBinding b[11] = {};
        for (uint32_t i = 0; i < 8; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, stages, nullptr};
        b[8] = {16, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, stages, nullptr};
        b[9] = {17, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, stages, nullptr};
        b[10] = {32, VK_DESCRIPTOR_TYPE_SAMPLER, 1, stages, nullptr};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 11; li.pBindings = b;
        if (f.vkCreateDescriptorSetLayout(f.device, &li, nullptr, &tri_set_layout) != VK_SUCCESS) return TriFail("the drawing's descriptor layout");
        VkPushConstantRange range = {stages, 0, 112};
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pi.setLayoutCount = 1; pi.pSetLayouts = &tri_set_layout; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &range;
        if (f.vkCreatePipelineLayout(f.device, &pi, nullptr, &tri_layout) != VK_SUCCESS) return TriFail("the drawing's pipeline layout");
        tri_made = true;
        return true;
    }

    void TriCloseDrawing()
    {
        for (auto &target : tri_target) { if (target) f.vkDestroyFramebuffer(f.device, target, nullptr); target = VK_NULL_HANDLE; }
        if (t_draw) f.vkDestroyPipeline(f.device, t_draw, nullptr);
        if (tri_pass) f.vkDestroyRenderPass(f.device, tri_pass, nullptr);
        t_draw = VK_NULL_HANDLE; tri_pass = VK_NULL_HANDLE;
        if (tri_depth_view) f.vkDestroyImageView(f.device, tri_depth_view, nullptr);
        if (tri_depth) f.vkDestroyImage(f.device, tri_depth, nullptr);
        if (tri_depth_memory) f.vkFreeMemory(f.device, tri_depth_memory, nullptr);
        tri_depth_view = VK_NULL_HANDLE; tri_depth = VK_NULL_HANDLE; tri_depth_memory = VK_NULL_HANDLE;
        for (auto &image : tri_drawn) Free(image);
        tri_format = VK_FORMAT_UNDEFINED;
    }

    // The pictures of one size (msm_tri.h: TriClose). The device must be done with them.
    void TriClose()
    {
        TriCloseDrawing();
        for (auto &way : tri_field) for (auto &image : way) Free(image);
        for (auto &image : tri_mesh) Free(image);
        for (auto &image : tri_detail) Free(image);
        Free(tri_words);
        tri_kept = false;
        tri_w = tri_h = tgw = tgh = 0;
    }

    void TriDestroy()
    {
        TriClose();
        for (VkPipeline pipe : tri_pipes) f.vkDestroyPipeline(f.device, pipe, nullptr);
        tri_pipes.clear();
        if (tri_vs) f.vkDestroyShaderModule(f.device, tri_vs, nullptr);
        if (tri_ps) f.vkDestroyShaderModule(f.device, tri_ps, nullptr);
        if (tri_layout) f.vkDestroyPipelineLayout(f.device, tri_layout, nullptr);
        if (tri_set_layout) f.vkDestroyDescriptorSetLayout(f.device, tri_set_layout, nullptr);
        tri_vs = tri_ps = VK_NULL_HANDLE; tri_layout = VK_NULL_HANDLE; tri_set_layout = VK_NULL_HANDLE;
        tri_made = false;
    }

    // What it works in, for this size and frames of this format (msm_tri.h: TriReady). Called by Pair, after Ready.
    bool TriEnsure(VkFormat frames)
    {
        if (!TriInit()) return false;
        const VkFormat field = VK_FORMAT_R16G16B16A16_SFLOAT;
        if (tri_w != full_w || tri_h != full_h)
        {
            TriClose();
            tgw = (full_w + tri_pitch - 1) / tri_pitch + 1;
            tgh = (full_h + tri_pitch - 1) / tri_pitch + 1;
            tdw = full_w / static_cast<uint32_t>(tri_detail_div); tdh = full_h / static_cast<uint32_t>(tri_detail_div);
            for (int way = 0; way < 2; ++way)
            {
                for (int turn = 0; turn < 2; ++turn)
                    if (!MakeImage(tgw, tgh, field, tri_field[way][turn])) return TriFail("its pictures");
                if (!MakeImage(tgw, tgh, field, tri_mesh[way]) || !MakeImage(tdw, tdh, field, tri_detail[way])) return TriFail("its pictures");
            }
            if (!MakeImage(bw[0], bh[0], field, tri_words)) return TriFail("its pictures");
            tri_w = full_w; tri_h = full_h;
        }
        // (The drawn pictures: eight bits a colour as the frames are, or sixteen for linear HDR ones.)
        const VkFormat drawn = frames == VK_FORMAT_R16G16B16A16_SFLOAT ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
        if (tri_format == drawn && t_draw) return true;
        TriCloseDrawing();
        const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        for (auto &image : tri_drawn) if (!MakeImage(full_w, full_h, drawn, image, usage)) return TriFail("its pictures");
        {
            VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ii.imageType = VK_IMAGE_TYPE_2D; ii.format = VK_FORMAT_D16_UNORM; ii.extent = {full_w, full_h, 1};
            ii.mipLevels = 1; ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
            ii.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT; ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (f.vkCreateImage(f.device, &ii, nullptr, &tri_depth) != VK_SUCCESS) { tri_depth = VK_NULL_HANDLE; return TriFail("its depth picture"); }
            VkMemoryRequirements req = {};
            f.vkGetImageMemoryRequirements(f.device, tri_depth, &req);
            uint32_t type = UINT32_MAX;
            for (uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i)
                if ((req.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = i;
            for (uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i)
                if (req.memoryTypeBits & (1u << i)) type = i;
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size; ai.memoryTypeIndex = type;
            if (type == UINT32_MAX || f.vkAllocateMemory(f.device, &ai, nullptr, &tri_depth_memory) != VK_SUCCESS ||
                f.vkBindImageMemory(f.device, tri_depth, tri_depth_memory, 0) != VK_SUCCESS) return TriFail("its depth picture");
            VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = tri_depth; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = VK_FORMAT_D16_UNORM;
            vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
            if (f.vkCreateImageView(f.device, &vi, nullptr, &tri_depth_view) != VK_SUCCESS) return TriFail("its depth picture");
        }
        VkAttachmentDescription at[2] = {};
        at[0].format = drawn; at[0].samples = VK_SAMPLE_COUNT_1_BIT;
        at[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; at[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[0].initialLayout = VK_IMAGE_LAYOUT_GENERAL; at[0].finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        at[1].format = VK_FORMAT_D16_UNORM; at[1].samples = VK_SAMPLE_COUNT_1_BIT;
        at[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; at[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; at[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        const VkAttachmentReference colour = {0, VK_IMAGE_LAYOUT_GENERAL}, depth = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub = {};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1; sub.pColorAttachments = &colour; sub.pDepthStencilAttachment = &depth;
        VkRenderPassCreateInfo ri = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        ri.attachmentCount = 2; ri.pAttachments = at; ri.subpassCount = 1; ri.pSubpasses = &sub;
        if (f.vkCreateRenderPass(f.device, &ri, nullptr, &tri_pass) != VK_SUCCESS) { tri_pass = VK_NULL_HANDLE; return TriFail("the drawing's render pass"); }
        for (int way = 0; way < 2; ++way)
        {
            const VkImageView views[2] = {tri_drawn[way].view, tri_depth_view};
            VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fi.renderPass = tri_pass; fi.attachmentCount = 2; fi.pAttachments = views; fi.width = full_w; fi.height = full_h; fi.layers = 1;
            if (f.vkCreateFramebuffer(f.device, &fi, nullptr, &tri_target[way]) != VK_SUCCESS) { tri_target[way] = VK_NULL_HANDLE; return TriFail("the drawing's target"); }
        }
        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, tri_vs, "TriVS", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, tri_ps, "TriPS", nullptr};
        VkPipelineVertexInputStateCreateInfo vertex = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = 1; viewport.scissorCount = 1;
        // (A triangle that turned over is not drawn: clockwise on the screen is its front, as Direct3D has it - the
        // vertex shader's place was turned over for Vulkan when it was compiled.)
        VkPipelineRasterizationStateCreateInfo raster = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL; raster.cullMode = VK_CULL_MODE_BACK_BIT; raster.frontFace = VK_FRONT_FACE_CLOCKWISE; raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo samples = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo depth_state = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth_state.depthTestEnable = VK_TRUE; depth_state.depthWriteEnable = VK_TRUE; depth_state.depthCompareOp = VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState blend_one = {};
        blend_one.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend_state = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend_state.attachmentCount = 1; blend_state.pAttachments = &blend_one;
        const VkDynamicState moving[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2; dynamic.pDynamicStates = moving;
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.stageCount = 2; gi.pStages = stages; gi.pVertexInputState = &vertex; gi.pInputAssemblyState = &assembly; gi.pViewportState = &viewport;
        gi.pRasterizationState = &raster; gi.pMultisampleState = &samples; gi.pDepthStencilState = &depth_state; gi.pColorBlendState = &blend_state;
        gi.pDynamicState = &dynamic; gi.layout = tri_layout; gi.renderPass = tri_pass;
        if (f.vkCreateGraphicsPipelines(f.device, VK_NULL_HANDLE, 1, &gi, nullptr, &t_draw) != VK_SUCCESS) { t_draw = VK_NULL_HANDLE; return TriFail("the drawing's pipeline"); }
        tri_format = drawn;
        if (!tri_told)
        {
            tri_told = true;
            char line[240];
            snprintf(line, sizeof(line), "[tri] triangles (Vulkan): a mesh of %u x %u corners (one every %u pixels), %u triangles, drawn by the rasteriser at %ux%u",
                     tgw, tgh, tri_pitch, (tgw - 1) * (tgh - 1) * 2, full_w, full_h);
            say(line);
        }
        return true;
    }

    // The pair's own work, in place of SMFG's (msm_tri.h: TriPair). Pair has taken the pair's pool and settled.
    void TriPair(VkCommandBuffer cb, const MsmImage &before, const MsmImage &after, const MsmAsk &ask)
    {
        int set_before = -1;
        if (chained) for (int set = 0; set < 2; ++set) if (holds[set] == before.image) set_before = set;
        const bool follows = set_before >= 0 && tri_kept;
        auto detail = [&](const MsmImage &frame, int set) {
            Pass p;
            p.pipe = luma;
            p.read[0] = &frame; p.write = &tri_detail[set];
            p.w = tdw; p.h = tdh;
            p.inv_a[0] = 1.0f / full_w; p.inv_a[1] = 1.0f / full_h;
            Record(cb, p);
        };
        if (set_before < 0) { set_before = 0; Brightness(cb, before, 0); detail(before, 0); }
        const int set_after = 1 - set_before;
        Brightness(cb, after, set_after);
        detail(after, set_after);
        chained = true;
        fast = ask.fast;
        const float per_x = static_cast<float>(full_w) / w, per_y = static_cast<float>(full_h) / h;
        for (int way = 0; way < 2; ++way)
        {
            const int from = way == 0 ? set_before : set_after, to = way == 0 ? set_after : set_before;
            const float sign = way == 0 ? 1.0f : -1.0f;
            bool nothing = !follows;
            auto pass_of = [&](VkPipeline pipe, uint32_t level) {
                Pass p;
                p.pipe = pipe;
                p.read[0] = &bright[from][level]; p.read[1] = &bright[to][level];
                p.read[2] = &tri_field[way][tri_now[way]];
                tri_now[way] = 1 - tri_now[way];
                p.write = &tri_field[way][tri_now[way]];
                p.inv_a[0] = 1.0f / lw[level]; p.inv_a[1] = 1.0f / lh[level];
                p.w = tgw; p.h = tgh;
                p.n[0] = 1.0f / full_w; p.n[1] = 1.0f / full_h; p.n[2] = static_cast<float>(tri_pitch);
                p.m[0] = sign * ask.expected_x; p.m[1] = sign * ask.expected_y;
                p.m[2] = static_cast<float>(tgw - 1); p.m[3] = static_cast<float>(tgh - 1);
                p.o[0] = nothing ? 1.0f : 0.0f;
                p.o[2] = per_x * static_cast<float>(1u << level); p.o[3] = per_y * static_cast<float>(1u << level);
                nothing = false;
                return p;
            };
            const int rounds = static_cast<int>(tri_rounds) + (follows ? 0 : 2);
            for (int level = follows ? tri_top : 4; level >= 1; --level)
                for (int round = 0; round < (level >= 3 ? std::max(1, rounds - 1) : rounds); ++round)
                    for (int colour = 0; colour < 2; ++colour)
                    {
                        Pass p = pass_of(t_search, static_cast<uint32_t>(level));
                        p.k[0] = static_cast<float>(colour); p.k[1] = static_cast<float>(round * 3 + level);
                        p.k[2] = (round & 1) ? -1.0f : 1.0f;
                        p.k[3] = per_x * static_cast<float>(1u << level);
                        Record(cb, p);
                    }
            for (int level = 1; level >= 0; --level)
                for (int round = 0; round < tri_fine_rounds; ++round)
                    Record(cb, pass_of(t_fine, static_cast<uint32_t>(level)));
            // The last rounds, on the brightness at half the picture's size.
            const float texel = static_cast<float>(tri_detail_div);
            auto last = [&](VkPipeline pipe, float k0, float k1, float step) {
                Pass p = pass_of(pipe, 0);
                p.read[0] = &tri_detail[from]; p.read[1] = &tri_detail[to];
                p.inv_a[0] = 1.0f / tdw; p.inv_a[1] = 1.0f / tdh;
                p.k[0] = k0; p.k[1] = k1; p.k[2] = p.k[3] = 0.0f;
                p.o[2] = p.o[3] = step;
                Record(cb, p);
            };
            for (int round = 0; round < tri_full_rounds; ++round) last(t_fine, 0.0f, 0.0f, round == 0 ? 1.5f : 0.75f);
            for (int round = 0; round < tri_exact_rounds; ++round) last(t_exact, tri_exact_floor, 0.0f, texel);
            for (int round = 0; round < tri_relax_rounds; ++round) last(t_relax, tri_relax_slack, 1.5f * full_w / 1920.0f, texel);
            if (tri_relax_rounds > 0 && tri_exact_rounds > 0) last(t_exact, tri_exact_floor, 0.0f, texel);
        }
        // How the picture at large moves (the way forward), into SMFG's own picture for it.
        const uint32_t top = kLevels - 1;
        {
            Pass p;
            p.pipe = t_large;
            p.read[0] = &tri_field[0][tri_now[0]];
            p.write = &large[0];
            p.w = bw[top]; p.h = bh[top];
            p.k[0] = per_x; p.k[1] = per_y;
            p.k[2] = std::max(1.0f, std::round(static_cast<float>(full_w) / bw[top] / tri_pitch * 0.6f));
            p.m[2] = static_cast<float>(tgw - 1); p.m[3] = static_cast<float>(tgh - 1);
            Record(cb, p);
        }
        // The mesh, each way - after both ways' motion: a corner asks the other way whether its own leads home.
        const bool marked = ask.marks && marks_hold == 2;       // (the pair before's marks)
        for (int way = 0; way < 2; ++way)
        {
            Pass p;
            p.pipe = t_mesh;
            p.read[0] = &tri_field[way][tri_now[way]]; p.read[1] = &bright[way == 0 ? set_before : set_after][1];
            p.read[2] = &tri_field[1 - way][tri_now[1 - way]];
            p.write = &tri_mesh[way];
            p.w = tgw; p.h = tgh;
            p.k[0] = 2.0f * full_w / 2560.0f + 0.5f; p.k[1] = 0.05f; p.k[2] = 0.02f; p.k[3] = tri_home * full_w / 1920.0f;
            p.n[0] = 1.0f / full_w; p.n[1] = 1.0f / full_h; p.n[2] = static_cast<float>(tri_pitch);
            p.m[2] = static_cast<float>(tgw - 1); p.m[3] = static_cast<float>(tgh - 1);
            if (marked)
            {
                p.reached[0] = &marks[marks_now]; p.read[3] = &large[0];
                p.q[1] = 1.0f; p.q[2] = per_x; p.q[3] = per_y; p.o[1] = way == 0 ? 1.0f : -1.0f;
            }
            Record(cb, p);
        }
        tri_kept = true;
        // The marks, from the mesh's motion as SMFG's blocks' words (msm_fg.h: MsmMarksFromWords).
        if (!ask.marks) { marks_hold = 0; return; }
        {
            Pass p;
            p.pipe = t_words;
            p.read[0] = &tri_field[0][tri_now[0]]; p.read[1] = &tri_field[1][tri_now[1]];
            p.write = &tri_words;
            p.w = bw[0]; p.h = bh[0];
            p.k[0] = static_cast<float>(full_w) / tri_pitch; p.k[1] = static_cast<float>(full_h) / tri_pitch;
            p.k[2] = per_x; p.k[3] = per_y;
            p.m[0] = static_cast<float>(tgw); p.m[1] = static_cast<float>(tgh);
            Record(cb, p);
        }
        if (marks_hold == 0)
        {
            Pass wipe;
            wipe.pipe = clear; wipe.reach = &marks[marks_now]; wipe.w = full_w; wipe.h = full_h;
            Record(cb, wipe);
            marks_hold = 1;
            hud_pending = !hud_cells.empty();
        }
        if (hud_pending && HudSeed(cb)) marks_hold = 2;
        {
            Pass p;
            p.pipe = mark;
            p.read[0] = &before; p.read[1] = &after; p.read[2] = &tri_words; p.read[3] = &tri_words; p.read[4] = &large[0];
            p.reached[0] = &marks[marks_now];
            marks_now = 1 - marks_now;
            p.reach = &marks[marks_now];
            p.inv_a[0] = 1.0f / full_w; p.inv_a[1] = 1.0f / full_h;
            p.w = full_w; p.h = full_h;
            p.k[0] = tune.mark_pairs; p.k[1] = per_x; p.k[2] = per_y; p.k[3] = tune.mark_most;
            p.n[0] = tune.same; p.n[1] = tune.differs;
            p.m[0] = tune.mark_moves;
            p.q[0] = 1.0f;
            Record(cb, p);
            marks_hold = 2;
        }
    }

    // One frame drawn at the moment: the mesh's triangles, moved, with the frame as their texture.
    void TriDraw(VkCommandBuffer cb, int way, const MsmImage &frame, float part, bool kept)
    {
        if (pass >= kPasses) return;
        ++pass;
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pools[pair]; ai.descriptorSetCount = 1; ai.pSetLayouts = &tri_set_layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (f.vkAllocateDescriptorSets(f.device, &ai, &set) != VK_SUCCESS) return;
        VkDescriptorImageInfo images[11] = {};
        VkWriteDescriptorSet writes[11] = {};
        for (uint32_t i = 0; i < 11; ++i)
        {
            const MsmImage *image = &dummy_f;
            uint32_t binding = i;
            VkDescriptorType type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            if (i == 0) image = &tri_mesh[way];
            else if (i == 1) image = &frame;
            else if (i == 6) image = kept ? &marks[marks_now] : &dummy_u;
            else if (i == 7) image = &dummy_u;
            else if (i == 8) { binding = 16; type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; }
            else if (i == 9) { binding = 17; type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; image = &dummy_u; }
            else if (i == 10) { binding = 32; type = VK_DESCRIPTOR_TYPE_SAMPLER; image = nullptr; }
            images[i].sampler = sampler;
            images[i].imageView = image ? image->view : VK_NULL_HANDLE;
            images[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[i].dstSet = set; writes[i].dstBinding = binding; writes[i].descriptorCount = 1;
            writes[i].descriptorType = type; writes[i].pImageInfo = &images[i];
        }
        f.vkUpdateDescriptorSets(f.device, 11, writes, 0, nullptr);
        float numbers[28] = {};
        numbers[4] = part;                                                                      // k.x
        numbers[5] = kept ? 1.0f : 0.0f;                                                        // k.y
        numbers[6] = 1.0f;                                                                      // k.z: the frame read sharply
        numbers[7] = 0.05f;                                                                     // k.w: only where the triangle kept its shape (round 112, as Windows' sharp_stretch)
        numbers[8] = static_cast<float>(tgw - 1); numbers[9] = static_cast<float>(tgh - 1);     // m.xy
        numbers[10] = static_cast<float>(full_w); numbers[11] = static_cast<float>(full_h);     // m.zw
        numbers[14] = static_cast<float>(tri_pitch);                                            // n.z
        VkClearValue clears[2] = {};
        clears[1].depthStencil = {1.0f, 0};
        VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        bi.renderPass = tri_pass; bi.framebuffer = tri_target[way]; bi.renderArea = {{0, 0}, {full_w, full_h}};
        bi.clearValueCount = 2; bi.pClearValues = clears;
        f.vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport view = {0.0f, 0.0f, static_cast<float>(full_w), static_cast<float>(full_h), 0.0f, 1.0f};
        const VkRect2D all = {{0, 0}, {full_w, full_h}};
        f.vkCmdSetViewport(cb, 0, 1, &view);
        f.vkCmdSetScissor(cb, 0, 1, &all);
        f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, t_draw);
        f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, tri_layout, 0, 1, &set, 0, nullptr);
        f.vkCmdPushConstants(cb, tri_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(numbers), numbers);
        f.vkCmdDraw(cb, (tgw - 1) * (tgh - 1) * 6, 1, 0, 0);
        f.vkCmdEndRenderPass(cb);
    }

    // A frame in between of the pair TriPair was last called for (msm_tri.h: TriFrame).
    void TriFrame(VkCommandBuffer cb, const MsmImage &before, const MsmImage &after, const MsmImage &into, float moment)
    {
        const bool kept = marks_hold == 2;
        // What the passes wrote (the mesh, the marks) is read by the drawing ...
        VkMemoryBarrier seen = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        seen.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT; seen.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &seen, 0, nullptr, 0, nullptr);
        TriDraw(cb, 0, before, moment, kept);
        // (The two drawings share the depth picture: the second clears it only once the first is done testing against it.)
        VkMemoryBarrier depth_done = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        depth_done.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        depth_done.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                               0, 1, &depth_done, 0, nullptr, 0, nullptr);
        TriDraw(cb, 1, after, 1.0f - moment, kept);
        // ... and what was drawn by the pass that puts the frame together.
        VkMemoryBarrier drawn = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        drawn.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; drawn.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &drawn, 0, nullptr, 0, nullptr);
        Pass p;
        p.pipe = t_blend;
        p.read[0] = &before; p.read[1] = &after; p.read[2] = &tri_drawn[0]; p.read[3] = &tri_drawn[1];
        if (kept) p.reached[0] = &marks[marks_now];
        p.write = &into;
        p.w = full_w; p.h = full_h;
        p.k[0] = moment; p.k[1] = kept ? 1.0f : 0.0f; p.k[2] = 0.0f; p.k[3] = 1.0f;
        p.m[0] = static_cast<float>(full_w); p.m[1] = static_cast<float>(full_h);
        Record(cb, p);
    }
