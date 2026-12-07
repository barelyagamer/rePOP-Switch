// reSOT (Switch): port/render/shader_compiler.h without SPIRV-Tools.
//
// resot_compile_vertex compiles the renderer's translated vertex programs
// (GLSL) to SPIR-V with glslang, as port/render/shader_compiler.cpp does, but
// without its SPIRV-Tools performance passes: on the Switch the SPIR-V is only
// an intermediate (sdl_gpu_deko3d.cpp makes GLSL of it again with SPIRV-Cross
// and DKSH with uam, whose nv50 backend optimises), and the DKSH is what is
// cached on the SD card. resot_optimize_fragment returns NULL, which the
// header documents as "leaves the reference path": the renderer then uses
// its specialisation-constant SPIR-V as it is, and SPIRV-Cross turns those
// constants into plain GLSL constants.
#include "shader_compiler.h"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace {
std::mutex g_lock;  // glslang's front end is not reentrant across first use
}

extern "C" void resot_shader_cache_init(const char *directory) { (void)directory; }

extern "C" uint32_t *resot_compile_vertex(const char *glsl, size_t *bytes) {
    *bytes = 0;
    if (!glsl) return nullptr;
    std::lock_guard<std::mutex> hold(g_lock);
    static const bool initialized = glslang::InitializeProcess();
    if (!initialized) return nullptr;
    glslang::TShader shader(EShLangVertex);
    shader.setStrings(&glsl, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, EShLangVertex, glslang::EShClientVulkan, 450);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    auto messages = EShMessages(EShMsgSpvRules | EShMsgVulkanRules);
    if (!shader.parse(GetDefaultResources(), 450, false, messages)) {
        std::fprintf(stderr, "[Shader translator] vertex parse: %s\n", shader.getInfoLog());
        return nullptr;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages)) {
        std::fprintf(stderr, "[Shader translator] vertex link: %s\n", program.getInfoLog());
        return nullptr;
    }
    std::vector<uint32_t> spirv;
    glslang::SpvOptions options;
    options.disableOptimizer = true;
    glslang::GlslangToSpv(*program.getIntermediate(EShLangVertex), spirv, &options);
    auto *out = static_cast<uint32_t *>(std::malloc(spirv.size() * 4));
    if (!out) return nullptr;
    std::memcpy(out, spirv.data(), spirv.size() * 4);
    *bytes = spirv.size() * 4;
    return out;
}

extern "C" uint32_t *resot_optimize_fragment(const uint32_t *spirv, size_t input_bytes, size_t *bytes) {
    (void)spirv; (void)input_bytes;
    *bytes = 0;
    return nullptr;
}
