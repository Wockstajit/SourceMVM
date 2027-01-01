#define NOMINMAX
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentShaderReachMath.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentShaderPrograms.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentGroundFogShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentAmbientOcclusionShaders.h"
#include <iostream>
#include <stdexcept>
#include <string>

using namespace Filmmaker::Environment;

namespace {
void require(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}
} // namespace

int main() {
    try {
        // 1. Explicit-register cbuffers and resources are pruned when unreferenced, while keeping
        //    the entire cbuffer whenever any of its fields is used.
        const std::string sample = R"HLSL(
cbuffer FrameConstants : register(b0) {
    float4 usedField;
    float4 unusedSibling;
};
cbuffer UnusedConstants : register(b1) {
    float4 deadField;
};
Texture2D<float4> usedTex : register(t0);
Texture2D<float4> unusedTex : register(t1);
Texture2DMS<float, MSAA_SAMPLES> msaaDepth : register(t2);
SamplerState usedSamp : register(s0);
SamplerState unusedSamp : register(s1);
float Helper(float x) { return x + usedField.x; }
float DeadHelper(float x) { return x + deadField.x; }
float4 MainA() : SV_Target { return usedTex.Sample(usedSamp, float2(0, 0)) + Helper(1.0); }
float4 MainB() : SV_Target { return float4(1, 0, 0, 1); }
float4 MainMsaa() : SV_Target { return msaaDepth.Load(int2(0, 0), 0).xxxx; }
)HLSL";
        const auto parsed = ParseShaderReach(sample);
        require(parsed.understood, "Sample HLSL should be understood by ParseShaderReach");

        const auto textA = ShaderReachText(parsed, "MainA");
        require(textA.find("FrameConstants") != std::string::npos, "MainA must keep used cbuffer");
        require(textA.find("unusedSibling") != std::string::npos, "MainA must keep whole used cbuffer layout");
        require(textA.find("UnusedConstants") == std::string::npos, "MainA must prune unused cbuffer");
        require(textA.find("usedTex") != std::string::npos, "MainA must keep used texture");
        require(textA.find("unusedTex") == std::string::npos, "MainA must prune unused texture");
        require(textA.find("usedSamp") != std::string::npos, "MainA must keep used sampler");
        require(textA.find("unusedSamp") == std::string::npos, "MainA must prune unused sampler");
        require(textA.find("msaaDepth") == std::string::npos, "MainA must not pull msaaDepth via template arg");
        require(textA.find("DeadHelper") == std::string::npos, "MainA must prune dead helper");

        const auto textB = ShaderReachText(parsed, "MainB");
        require(textB.find("FrameConstants") == std::string::npos, "MainB must prune unused FrameConstants");
        require(textB.find("usedTex") == std::string::npos, "MainB must prune unused textures");

        const auto textMsaa = ShaderReachText(parsed, "MainMsaa");
        require(textMsaa.find("msaaDepth") != std::string::npos, "MainMsaa must keep Texture2DMS resource");
        require(textMsaa.find("usedTex") == std::string::npos, "MainMsaa must prune unrelated texture");

        // 2. Implicit-register uniforms remain always-kept to preserve register ordering.
        const std::string implicitSample = R"HLSL(
Texture2D<float4> implicitTex;
float4 MainC() : SV_Target { return float4(0, 0, 0, 1); }
)HLSL";
        const auto parsedImplicit = ParseShaderReach(implicitSample);
        require(parsedImplicit.understood, "Implicit-register sample must be understood");
        const auto textC = ShaderReachText(parsedImplicit, "MainC");
        require(textC.find("implicitTex") != std::string::npos, "Implicit-register uniform must stay always-kept");

        // 3. Real production shaders: ScreenVS must prune unused cbuffers/resources dramatically,
        //    and GroundFog + AmbientOcclusion headers must parse cleanly.
        const auto &screenVs = EnvironmentShaderProgramSource("ScreenVS");
        require(screenVs.size() < 2048, "ScreenVS reach text should prune unused explicit-register uniforms");

        const auto gfParsed = ParseShaderReach(std::string_view(GroundFogShader, sizeof(GroundFogShader) - 1));
        require(gfParsed.understood, "GroundFogShader must be understood by ParseShaderReach");
        const auto gfOverlayVs = ShaderReachText(gfParsed, "OverlayVS");
        require(!gfOverlayVs.empty() && gfOverlayVs.size() < 4096, "GroundFog OverlayVS should be reach-pruned");

        const auto aoParsed = ParseShaderReach(std::string_view(AmbientOcclusionShader, sizeof(AmbientOcclusionShader) - 1));
        require(aoParsed.understood, "AmbientOcclusionShader must be understood by ParseShaderReach");
        const auto aoFilter = ShaderReachText(aoParsed, "Filter");
        require(!aoFilter.empty() && aoFilter.size() < 3000, "AO Filter should be reach-pruned");

        std::cout << "Shader reach math: explicit-register pruning, MSAA templates, implicit safety, ScreenVS ("
                  << screenVs.size() << " B), GroundFog & AO passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
