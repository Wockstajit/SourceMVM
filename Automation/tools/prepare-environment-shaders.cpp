#define NOMINMAX
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentShaderPrograms.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentAmbientOcclusionShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentCasterBoundsShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentIndirectCasterShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentParticleShadowShaders.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentGroundFogShaders.h"
#include <wrl/client.h>
#include <future>
#include <atomic>
#include <thread>
#include <functional>
#include <process.h>
#include <cstdlib>
#include <mutex>
#include <set>
#include <iostream>
#include <algorithm>

using namespace Filmmaker::Environment;
using Microsoft::WRL::ComPtr;
int wmain(int argc,wchar_t** argv){
    if(argc!=2){std::cerr<<"Usage: EnvironmentShaderBuilder <output-directory>\n";return 1;}
    try {
        const auto folder=std::filesystem::absolute(argv[1]).lexically_normal();
        std::filesystem::create_directories(folder);
        EnvironmentShaderCachePaths paths{folder,{}};
        const auto& source=EnvironmentShaderSource();const auto requests=EnvironmentShaderRequests();
        // MVM_SHADER_DUMP=<file> writes the whole program text there and stops: for timing one
        // entry with fxc by hand when the bundle gets slow.
        if(const char* dump=std::getenv("MVM_SHADER_DUMP")){
            std::ofstream out(dump,std::ios::binary|std::ios::trunc);out.write(source.data(),std::streamsize(source.size()));
            return out?0:1;
        }
        struct ShaderJob {
            const char* sourceName = nullptr;
            const char* data = nullptr;
            size_t size = 0;
            const char* entry = nullptr;
            const char* profile = nullptr;
            UINT flags = 0;
            int ms = -1, cm = -1;
            std::string msaaSamples;
            bool allowWholeFallback = false;
            int weight = 0;
        };
        // Pre-warm the reach map and compiler DLL once on the main thread before spawning workers.
        const HMODULE compilerMod = EnvironmentShaderCompiler();
        if (!requests.empty()) (void)EnvironmentShaderProgramSource(requests[0].entry);

        std::vector<ShaderJob> jobsSpec;
        jobsSpec.reserve(requests.size() + 32);
        const auto mainWeight = [](const std::string& entry) {
            if (entry == "AtmospherePS" || entry == "AtmospherePixelPS") return 5;
            if (entry == "CompositePS" || entry == "AlyxCompositePS") return 4;
            if (entry == "MaterialMeshPS" || entry == "MeshPS" || entry == "CompositePixelPS" || entry == "AlyxCompositePixelPS") return 3;
            if (entry == "SkyVolumePS" || entry == "VolumePS" || entry == "ExactWalkPS" ||
                entry == "AlyxSkyVolumePS" || entry == "AlyxVolumePS" || entry == "AlyxExactWalkPS") return 2;
            return 0;
        };
        for (const auto& r : requests) {
            const auto& program = EnvironmentShaderProgramSource(r.entry);
            jobsSpec.push_back({"EnvironmentShaders", program.data(), program.size(), r.entry, r.profile,
                EnvironmentShaderFlags, r.ms, r.cm, {}, true, mainWeight(r.entry)});
        }
        // AO, caster bounds, indirect caster args, particle shadow, and ground fog fluid shaders
        // now run in the same parallel worker pool instead of serially on the main thread.
        for (unsigned i = 0; i < 5; ++i) {
            jobsSpec.push_back({"EnvironmentAmbientOcclusion", AmbientOcclusionShader, sizeof(AmbientOcclusionShader) - 1,
                i < 4 ? "Horizon" : "Filter", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, -1, -1,
                std::to_string(i < 4 ? 1u << i : 1u), false, 1});
        }
        jobsSpec.push_back({"EnvironmentCasterBounds", CasterBoundsShader, sizeof(CasterBoundsShader) - 1,
            "Main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, -1, -1, {}, false, 0});
        jobsSpec.push_back({"EnvironmentIndirectCasterArguments", IndirectCasterArgumentsShader, sizeof(IndirectCasterArgumentsShader) - 1,
            "Main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, -1, -1, {}, false, 0});
        for (const auto* entry : {"VS", "PS"}) {
            jobsSpec.push_back({"ParticleShadow", ParticleShadowShader, strlen(ParticleShadowShader),
                entry, entry[0] == 'V' ? "vs_5_0" : "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS, -1, -1, {}, false, 0});
        }
        constexpr UINT kGroundFogFlags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
        jobsSpec.push_back({"EnvironmentGroundFog", GroundFogShader, sizeof(GroundFogShader) - 1, "OverlayVS", "vs_5_0", kGroundFogFlags, -1, -1, {}, false, 0});
        jobsSpec.push_back({"EnvironmentGroundFog", GroundFogShader, sizeof(GroundFogShader) - 1, "OverlayPS", "ps_5_0", kGroundFogFlags, -1, -1, {}, false, 1});
        for (const auto* entry : GroundFogShaderEntries) {
            jobsSpec.push_back({"EnvironmentGroundFog", GroundFogShader, sizeof(GroundFogShader) - 1, entry, "cs_5_0", kGroundFogFlags, -1, -1, {}, false, 1});
        }

        std::vector<std::string> filenames(jobsSpec.size());
        std::atomic<size_t> next{0},completed{0};std::atomic<unsigned> failures{0},reused{0};std::mutex output;
        const auto started=GetTickCount64();
        DWORD priority=NORMAL_PRIORITY_CLASS;
        if(const char* asked=std::getenv("MVM_SHADER_PRIORITY")){
            const std::string level=asked;
            priority=level=="idle"?IDLE_PRIORITY_CLASS:level=="below"?BELOW_NORMAL_PRIORITY_CLASS:level=="high"?HIGH_PRIORITY_CLASS:NORMAL_PRIORITY_CLASS;
        }
        SetPriorityClass(GetCurrentProcess(),priority);
        const unsigned cores=std::thread::hardware_concurrency();
        unsigned wanted=(std::min)(8u,(std::max)(2u,cores>2?cores-2:cores));
        if(const char* asked=std::getenv("MVM_SHADER_WORKERS"))wanted=(std::max)(1u,unsigned(std::atoi(asked)));
        const unsigned workers=(std::max)(1u,(std::min)(unsigned(jobsSpec.size()),wanted));
        std::cout<<"Environment shader bundle: starting "<<jobsSpec.size()<<" programs on "<<workers<<" workers"<<std::endl;
        std::vector<size_t> order(jobsSpec.size());
        for(size_t i=0;i<order.size();++i)order[i]=i;
        std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b){return jobsSpec[a].weight>jobsSpec[b].weight;});
        // The compiler recurses deeply on the largest programs. On a default one-megabyte thread
        // stack it overflowed inside D3DCompile and the worker stopped for good, with no error and
        // no CPU use, so the build hung. The workers get 256 MB of stack each.
        const std::function<void()> work=[&]{
            for(;;){
                const auto turn=next.fetch_add(1);if(turn>=jobsSpec.size())break;
                const auto i=order[turn];const auto& j=jobsSpec[i];
                D3D_SHADER_MACRO macros[3]{};
                const D3D_SHADER_MACRO* macroPtr=nullptr;
                if(j.ms>=0){
                    macros[0]={"DEPTH_MS",j.ms?"1":"0"};
                    macros[1]={"COLOR_MS",j.cm?"1":"0"};
                    macroPtr=macros;
                }else if(!j.msaaSamples.empty()){
                    macros[0]={"MSAA_SAMPLES",j.msaaSamples.c_str()};
                    macroPtr=macros;
                }
                const auto key=EnvironmentShaderKey(j.data,j.size,j.sourceName,macroPtr,j.entry,j.profile,j.flags,compilerMod);
                const auto filename=EnvironmentShaderFilename(key);
                ComPtr<ID3DBlob> code,error;bool cached=false;const auto began=GetTickCount64();
                auto hr=CompileEnvironmentShader(j.data,j.size,j.sourceName,macroPtr,j.entry,j.profile,
                    j.flags,&code,&error,&cached,&paths);
                const auto done=completed.fetch_add(1)+1;
                if(FAILED(hr)){
                    ComPtr<ID3DBlob> wholeCode,wholeError;
                    if(j.allowWholeFallback&&j.data!=source.data()){
                        if(const auto compile=compilerMod?reinterpret_cast<pD3DCompile>(GetProcAddress(compilerMod,"D3DCompile")):nullptr)
                            CompileOnDeepStack(compile,source.data(),source.size(),j.sourceName,macroPtr,j.entry,j.profile,j.flags,&wholeCode,&wholeError);
                    }
                    const auto& shown=wholeError?wholeError:error;
                    ++failures;std::lock_guard<std::mutex> lock(output);std::cerr<<"["<<done<<"/"<<jobsSpec.size()<<"] FAILED "<<j.entry<<": "<<(shown?static_cast<const char*>(shown->GetBufferPointer()):"compile failed")<<std::endl;
                    if(wholeCode)std::cerr<<j.entry<<": compiles from the whole source but not from the text it reaches; see EnvironmentShaderReachMath.h"<<std::endl;
                    continue;
                }
                if(cached)++reused;
                if(!cached){
                    std::lock_guard<std::mutex> lock(output);
                    std::cout<<"["<<done<<"/"<<jobsSpec.size()<<"] compiled "<<j.entry;
                    if(j.ms>=0)std::cout<<" (ms="<<j.ms<<",cm="<<j.cm<<")";
                    else if(!j.msaaSamples.empty())std::cout<<" (msaa="<<j.msaaSamples<<")";
                    std::cout<<" in "<<(GetTickCount64()-began)<<" ms"<<std::endl;
                }
                filenames[i]=filename;
                const auto expected=32+key.size()+code->GetBufferSize();
                if(!std::filesystem::is_regular_file(folder/filename)||std::filesystem::file_size(folder/filename)!=expected)++failures;
            }
        };
        std::vector<HANDLE> jobs;
        for(unsigned worker=0;worker<workers;++worker)
            if(const auto thread=_beginthreadex(nullptr,256u<<20,[](void* run)->unsigned{(*static_cast<const std::function<void()>*>(run))();return 0;},
                const_cast<std::function<void()>*>(&work),STACK_SIZE_PARAM_IS_A_RESERVATION,nullptr))jobs.push_back(reinterpret_cast<HANDLE>(thread));
        if(jobs.empty())work();
        for (const auto job : jobs) {
            while (WaitForSingleObject(job, 10000) == WAIT_TIMEOUT) {
                std::lock_guard<std::mutex> lock(output);
                std::cout << "  ... " << completed.load() << "/" << jobsSpec.size()
                          << " done (" << reused.load() << " cached), "
                          << (GetTickCount64() - started) / 1000 << "s elapsed" << std::endl;
            }
            CloseHandle(job);
        }
        if(failures){std::cerr<<"Shader bundle preparation failed: "<<failures<<" entries\n";return 1;}
        // Remove obsolete hash-named .cso files in this bundle folder not in the current manifest.
        // Non-recursive, regular files only, strict hex-name check: never touches unrelated files.
        const std::set<std::string> current(filenames.begin(),filenames.end());
        if(!current.empty()){
            std::error_code iterEc;
            for(const auto& entry:std::filesystem::directory_iterator(folder,iterEc)){
                std::error_code ec;
                if(!entry.is_regular_file(ec))continue;
                const std::string name=entry.path().filename().string();
                if(name.size()<=4||name.size()>20||name.substr(name.size()-4)!=".cso")continue;
                if(name.substr(0,name.size()-4).find_first_not_of("0123456789abcdef")!=std::string::npos)continue;
                if(!current.count(name))std::filesystem::remove(entry.path(),ec);
            }
        }
        std::ofstream manifest(folder/"manifest.txt",std::ios::trunc);
        for(const auto& file:filenames)manifest<<file<<'\n';manifest.close();
        if(!manifest)throw std::runtime_error("Could not write shader manifest");
        std::ofstream stamp(folder/"ready.stamp",std::ios::trunc);stamp<<filenames.size()<<'\n';stamp.close();
        if(!stamp)throw std::runtime_error("Could not write shader completion stamp");
        std::cout<<"Environment shader bundle: "<<filenames.size()<<" programs, "<<reused<<" reused, "<<GetTickCount64()-started<<" ms\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
