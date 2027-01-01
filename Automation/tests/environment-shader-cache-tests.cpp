#define NOMINMAX
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentShaderPrograms.h"
#include <wrl/client.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_map>
using namespace Filmmaker::Environment;
using Microsoft::WRL::ComPtr;
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
int wmain(int argc,wchar_t** argv){
    try {
        if(argc==2){
            EnvironmentShaderCachePaths bundlePaths{{},argv[1]};
            const auto started=GetTickCount64();unsigned count=0;
            std::unordered_map<std::string,unsigned> pixelVariants;   // bit ms*2+cm per pixel entry
            for(const auto r:EnvironmentShaderRequests()){
                if(std::string(r.profile)=="ps_5_0")pixelVariants[r.entry]|=1u<<(r.ms*2+r.cm);
                D3D_SHADER_MACRO macros[]={{"DEPTH_MS",r.ms?"1":"0"},{"COLOR_MS",r.cm?"1":"0"},{nullptr,nullptr}};
                ComPtr<ID3DBlob> code,error;bool hit=false,bundled=false;
                const auto& source=EnvironmentShaderProgramSource(r.entry);
                require(SUCCEEDED(CompileEnvironmentShader(source.data(),source.size(),"EnvironmentShaders",macros,r.entry,r.profile,
                    EnvironmentShaderFlags,&code,&error,&hit,&bundlePaths,&bundled))&&hit&&bundled,"Production bundle miss");
                ++count;
            }
            // Every pixel entry is requested and bundled in its exact required MSAA variants
            // (shared mask in EnvironmentShaderPrograms.h), and no legacy monolithic entries remain.
            const auto allPixelEntries = EnvironmentAllPixelEntries();
            require(allPixelEntries.size() == EnvironmentMultiVariantPixelCount +
                    sizeof(EnvironmentPixelRateMsaaEntries) / sizeof(EnvironmentPixelRateMsaaEntries[0]) +
                    sizeof(EnvironmentSingleVariantPixelEntries) / sizeof(EnvironmentSingleVariantPixelEntries[0]),
                    "Pixel entry tables out of sync");
            for (const char* entry : allPixelEntries) {
                const unsigned expected = EnvironmentExpectedPixelVariantMask(entry);
                require(expected != 0u && pixelVariants[entry] == expected,
                        "A pixel entry does not match its expected MSAA variant mask");
            }
            for (const char* retired : {"AtmospherePS", "AtmospherePixelPS", "MeshPS", "MaterialMeshPS", "MeshSnowWetPS",
                                        "VolumePS", "AlyxVolumePS", "SkyVolumePS", "AlyxSkyVolumePS",
                                        "ExactWalkPS", "AlyxExactWalkPS", "ExactListPS",
                                        "CompositePS", "CompositePixelPS", "AlyxCompositePS", "AlyxCompositePixelPS"}) {
                require(pixelVariants.find(retired) == pixelVariants.end(),
                        "A retired monolithic pixel entry is still requested");
            }
            std::cout<<"Production bundle: "<<count<<" exact-input hits, no writable cache, "<<GetTickCount64()-started<<" ms\n";
            return 0;
        }
        // Every program compiles from the text its own entry reaches (EnvironmentShaderReachMath.h). If
        // an edit lays the source out in a way the reach parser does not understand, every program would
        // quietly compile the whole source again and any edit would rebuild all of them.
        require(ParseShaderReach(EnvironmentShaderSource()).understood,"Environment shader source not understood by the reach parser");
        for(const auto r:EnvironmentShaderRequests()){
            const auto& program=EnvironmentShaderProgramSource(r.entry);
            require(&program!=&EnvironmentShaderSource()&&program.find(r.entry)!=std::string::npos,"An environment program compiles the whole source");
        }
        const auto root=std::filesystem::temp_directory_path()/(
            L"mvm-shader-cache-test-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
        EnvironmentShaderCachePaths paths{root/L"writable",root/L"bundled"};
        std::filesystem::create_directories(paths.bundled);
        const std::string source="float4 Main():SV_Target{return float4(VALUE,0,0,1);}";
        D3D_SHADER_MACRO macros[]={{"VALUE","0.5"},{nullptr,nullptr}};
        const UINT flags=D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_OPTIMIZATION_LEVEL3;
        bool hit=false,bundled=false;
        auto compile=[&](const std::string& input){
            ComPtr<ID3DBlob> result,error;
            require(SUCCEEDED(CompileEnvironmentShader(input.data(),input.size(),"test",macros,"Main","ps_5_0",flags,&result,&error,&hit,&paths,&bundled)),"Compile failed");
            return std::string(static_cast<const char*>(result->GetBufferPointer()),result->GetBufferSize());
        };
        const auto original=compile(source);require(!hit&&!bundled,"Cold compile unexpectedly cached");
        require(compile(source)==original&&hit&&!bundled,"Writable cache failed");
        const auto keyA = EnvironmentShaderKey(source.data(),source.size(),"test",macros,"Main","ps_5_0",flags,nullptr);
        const auto keyB = EnvironmentShaderKey(source.data(),source.size(),"test",macros,"Main","ps_5_0",flags,EnvironmentShaderCompiler());
        require(keyA == keyB, "Shader cache key must be portable across compiler DLL handles");
        const auto filename=EnvironmentShaderFilename(keyA);
        const auto packaged=paths.bundled/filename;
        std::filesystem::rename(paths.writable/filename,packaged);
        // A read-only install must still work when no user cache can be created.
        paths.writable=root/L"not-a-directory";std::ofstream(paths.writable)<<"blocked";
        require(compile(source)==original&&hit&&bundled,"Bundle failed without writable cache");
        auto readFile=[&]{std::ifstream in(packaged,std::ios::binary);return std::string(std::istreambuf_iterator<char>(in),{});};
        auto writeFile=[&](const std::string& bytes){std::ofstream out(packaged,std::ios::binary|std::ios::trunc);out.write(bytes.data(),bytes.size());};
        const auto valid=readFile();
        auto corrupt=valid;corrupt.back()^=1;writeFile(corrupt);
        require(compile(source)==original&&!hit&&!bundled,"Corrupt bytecode was accepted");
        require(readFile()==corrupt,"Runtime overwrote packaged bytecode");
        corrupt=valid;corrupt[40]^=1;writeFile(corrupt);
        require(compile(source)==original&&!hit,"Mismatched exact inputs were accepted");
        writeFile(valid+"trailing");require(compile(source)==original&&!hit,"Trailing data accepted");
        writeFile(valid.substr(0,valid.size()-1));require(compile(source)==original&&!hit,"Truncated data accepted");
        writeFile(valid);
        macros[0].Definition="0.75";require(compile(source)!=original&&!hit,"Changed macros reused stale bytecode");
        macros[0].Definition="0.5";
        require(compile(source+"\n")==original&&!hit,"Changed source reused cache");
        require(compile(source)==original&&hit&&bundled,"Valid bundle did not recover");
        std::filesystem::remove(packaged);
        require(compile(source)==original&&!hit,"Missing bundle fallback failed");
        // Only delete the exact files/directories this test created; no recursive cleanup.
        std::filesystem::remove(paths.writable);
        std::filesystem::remove(root/L"writable");std::filesystem::remove(root/L"bundled");std::filesystem::remove(root);
        std::cout<<"Shader cache: writable, bundled, unavailable user cache, corruption, exact inputs, truncation and fallback passed\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
