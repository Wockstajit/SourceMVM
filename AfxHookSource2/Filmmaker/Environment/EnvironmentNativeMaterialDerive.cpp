#define NOMINMAX
#include "EnvironmentNativeMaterialDetail.h"
// Deriving the owned variants of CS2's lit material shaders, on worker threads.
namespace Filmmaker::Environment {
using Microsoft::WRL::ComPtr;
using namespace NativeDetail;
namespace {
// Set while this thread creates one of our derived programs: that creation passes through the
// CreatePixelShader detour again and must not be derived from.
thread_local bool creatingCoverage=false;
struct ScopedCreatingCoverage {
    const bool previous=creatingCoverage;
    ScopedCreatingCoverage(){creatingCoverage=true;}
    ~ScopedCreatingCoverage(){creatingCoverage=previous;}
};
struct ScopedOwnShaderWork {
    ScopedOwnShaderWork(){RenderShaderCost_OwnWork(true);}
    ~ScopedOwnShaderWork(){RenderShaderCost_OwnWork(false);}
};
bool NativeSmokeAbi(const NativeSunAbiInfo& info){return info.cb3Count==1990&&!info.lightSlot&&info.flags==31;}
std::mutex& LazyCompileMutex(){static std::mutex lock;return lock;}
HRESULT CreateDerivedPixelShader(ID3D11Device* device,const std::vector<uint8_t>& bytecode,ComPtr<ID3D11PixelShader>& out){
    ScopedCreatingCoverage guard;
    return device->CreatePixelShader(bytecode.data(),bytecode.size(),nullptr,&out);
}
void AttachSharedLighting(ID3D11Device* device,ID3D11PixelShader* original,const std::vector<uint8_t>& program){
    auto create=[&](const std::vector<uint8_t>& candidate,ComPtr<ID3D11PixelShader>& shared){
        std::vector<uint8_t> sharedCode;NativeSharedLightingInfo layout;
        if(!NativeSharedLightingProgram(candidate.data(),candidate.size(),sharedCode,layout))return false;
        const auto hr=CreateDerivedPixelShader(device,sharedCode,shared);
        if(FAILED(hr))return false;shared->SetPrivateData(SharedLightingInfoTag,sizeof(layout),&layout);return true;
    };
    ComPtr<ID3D11PixelShader> shared;
    if(create(program,shared))::Filmmaker::SetOwnedInterface(original,SharedLightingShaderTag,shared.Get());
    std::vector<uint8_t> sparseCode;
    if(NativeSparseClusterProgram(program.data(),program.size(),sparseCode)){
        shared.Reset();if(create(sparseCode,shared)){
            const UINT enabled=1;shared->SetPrivateData(SparseClusterInfoTag,sizeof(enabled),&enabled);
            ::Filmmaker::SetOwnedInterface(original,SparseClusterShaderTag,shared.Get());
        }
    }
}
void AttachSharedAo(ID3D11Device* device,ID3D11PixelShader* original,const std::vector<uint8_t>& program){
    std::vector<uint8_t> sharedCode;
    bool unchanged=false;
    if(!NativeSharedAoProgram(program.data(),program.size(),sharedCode,&unchanged)){
        if(unchanged){const UINT valid=1;original->SetPrivateData(UnchangedAoViewTag,sizeof(valid),&valid);}
        AttachSharedLighting(device,original,program);return;
    }
    ComPtr<ID3D11PixelShader> shared;
    const auto hr=CreateDerivedPixelShader(device,sharedCode,shared);
    if(SUCCEEDED(hr)){AttachSharedLighting(device,shared.Get(),sharedCode);::Filmmaker::SetOwnedInterface(original,SharedAoShaderTag,shared.Get());}
}
// The lighting variants of one CS2 material program: dynamic irradiance first, with atmosphere
// and coverage variants built lazily on demand when dynamic irradiance already covers live draws.
// Runs on the derivation worker below.
void DeriveNativeMaterialShaders(ID3D11PixelShader* shader,const void* code,size_t bytes,const bool sunAbi,NativeSunAbiInfo info){
    if(sunAbi||info.lightSlot){
        std::vector<uint8_t> atmosphereCode;
        bool ownedCascades=false;uint32_t screenShadowSlot=0;
        bool lampCube=false;
        const bool atmosphere=NativeAtmosphereProgram(code,bytes,atmosphereCode,true,sunAbi?&ownedCascades:nullptr,&screenShadowSlot,&lampCube);
        // One owned program that cannot read cube shadow records keeps every light on face records.
        if(atmosphere&&!lampCube&&!g_cubeShadowUnsupported.exchange(true))
            MvmDebugLog_LinefAlways("relight.cube.unsupported","hash=%016llx: lights stay six face records",info.programHash);
        ComPtr<ID3D11Device> device;shader->GetDevice(&device);
        bool dynamicCreated=false;
        if((info.lightmapArrayMask&2)||info.probeSlot){
            std::vector<uint8_t> dynamicCode;Relight::IrradianceProgramInfo query;
            if(Relight::DynamicIrradianceProgram(atmosphere?atmosphereCode.data():code,
                atmosphere?atmosphereCode.size():bytes,dynamicCode,&query,info.probeSlot)){
                ComPtr<ID3D11PixelShader> dynamic;
                const auto hr=CreateDerivedPixelShader(device.Get(),dynamicCode,dynamic);
                if(SUCCEEDED(hr)){
                    info.ownedCascades=ownedCascades;info.screenShadowSlot=screenShadowSlot;
                    AttachSharedAo(device.Get(),dynamic.Get(),dynamicCode);
                    dynamic->SetPrivateData(SunAbiInfoTag,sizeof(info),&info);
                    ::Filmmaker::SetOwnedInterface(::Filmmaker::RawOwner(shader),DynamicIrradianceTag,dynamic.Get());
                    dynamicCreated=true;
                }
                MvmDebugLog_LinefAlways("relight.irradiance.shader","hash=%016llx queries=%u evaluations=%u position=%u normal=%u valid=%d hr=%08x",
                    info.programHash,query.queries,query.evaluations,query.position,query.normal,SUCCEEDED(hr),unsigned(hr));
            }else MvmDebugLog_LinefAlways("relight.irradiance.shader","hash=%016llx unsupported=1 bakedFallback=0",info.programHash);
        }
        if(atmosphere){
            if(!dynamicCreated||atmosphereCode.size()>512*1024){
                ComPtr<ID3D11PixelShader> owned;
                const auto hr=CreateDerivedPixelShader(device.Get(),atmosphereCode,owned);
                if(SUCCEEDED(hr)){AttachSharedAo(device.Get(),owned.Get(),atmosphereCode);::Filmmaker::SetOwnedInterface(::Filmmaker::RawOwner(shader),NativeAtmosphereTag,owned.Get());info.ownedCascades=ownedCascades;info.screenShadowSlot=screenShadowSlot;}
                MvmDebugLog_LinefAlways("relight.atmosphere.shader","hash=%016llx valid=%d hr=%08x",info.programHash,SUCCEEDED(hr),unsigned(hr));
            }else{
                // DynamicIrradiance already covers normal live draws; keep atmosphere DXBC on the
                // shader so EnsureNativeAtmosphereShader compiles it on demand if !probe.irradiance.
                shader->SetPrivateData(LazyAtmosphereCodeTag,UINT(atmosphereCode.size()),atmosphereCode.data());
                info.ownedCascades=ownedCascades;info.screenShadowSlot=screenShadowSlot;
            }
        }
        std::vector<uint8_t> coverageCode;
        if(NativeCoverageProgram(code,bytes,coverageCode)){
            if(bytes<=512*1024){
                uint8_t flags=1u;
                std::vector<uint8_t> blackCode;
                if(NativeCoverageProgram(code,bytes,blackCode,true))flags|=2u;
                shader->SetPrivateData(LazyCoverageFlagsTag,sizeof(flags),&flags);
                shader->SetPrivateData(LazyCoverageSourceTag,UINT(bytes),code);
                const UINT valid=1;shader->SetPrivateData(SunAbiTag,sizeof(valid),&valid);
            }else{
                ComPtr<ID3D11PixelShader> coverage;
                const auto hr=CreateDerivedPixelShader(device.Get(),coverageCode,coverage);
                if(SUCCEEDED(hr)){
                    ::Filmmaker::SetOwnedInterface(::Filmmaker::RawOwner(shader),CoverageShaderTag,coverage.Get());
                    const UINT valid=1;shader->SetPrivateData(SunAbiTag,sizeof(valid),&valid);
                }
                if(NativeCoverageProgram(code,bytes,coverageCode,true)){
                    coverage.Reset();
                    const auto blackHr=CreateDerivedPixelShader(device.Get(),coverageCode,coverage);
                    if(SUCCEEDED(blackHr))::Filmmaker::SetOwnedInterface(::Filmmaker::RawOwner(shader),BlackCoverageShaderTag,coverage.Get());
                }
            }
        }
    }
    shader->SetPrivateData(SunAbiInfoTag,sizeof(info),&info);
    if(NativeSmokeAbi(info)){
        // One compile serves every smoke program; D3DCompile per program cost up to hundreds of ms
        // each. Never released, so nothing calls into the compiler module during process exit.
        static std::once_flag compiled;static ID3DBlob* kernel=nullptr;static ID3DBlob* error=nullptr;
        std::call_once(compiled,[]{if(FAILED(CompileEnvironmentShader(NativeSmokeLightingShader,sizeof(NativeSmokeLightingShader)-1,
            "EnvironmentNativeSmoke",nullptr,"main","ps_5_0",D3DCOMPILE_ENABLE_STRICTNESS,&kernel,&error))&&kernel){kernel->Release();kernel=nullptr;}});
        if(kernel){
            std::vector<uint8_t> patched;unsigned queries=0;
            if(NativeSmokeProgram(code,bytes,kernel->GetBufferPointer(),kernel->GetBufferSize(),patched,&queries)){
                ComPtr<ID3D11Device> device;shader->GetDevice(&device);ComPtr<ID3D11PixelShader> smoke;
                const auto hr=CreateDerivedPixelShader(device.Get(),patched,smoke);
                if(SUCCEEDED(hr))::Filmmaker::SetOwnedInterface(::Filmmaker::RawOwner(shader),NativeSmokeTag,smoke.Get());
                MvmDebugLog_LinefAlways("environment.smoke.shader","hash=%016llx queries=%u hr=%08x",info.programHash,queries,unsigned(hr));
            }
        }else MvmDebugLog_LinefAlways("environment.smoke.shader","compile=%s",error?static_cast<const char*>(error->GetBufferPointer()):"failed");
    }
    // Development aid: keep the bytecode of every clustered-light program only while mvm_debug is
    // recording, so normal sessions never hold up to 512 MiB of raw DXBC in RAM for dumpprograms.
    if(info.lightSlot&&MvmDebugLog_Active()){
        std::lock_guard<std::mutex> guard(programRecordMutex());
        static size_t total=0;
        if(programRecord().size()<8192&&total<512u*1024*1024&&!programRecord().count(info.programHash)){
            programRecord()[info.programHash]=std::vector<uint8_t>(static_cast<const uint8_t*>(code),static_cast<const uint8_t*>(code)+bytes);
            total+=bytes;
        }
    }
}

// CS2 creates its shaders on loader threads while the main menu or a map loads, and waits for them.
// Deriving the variants there (up to eight more programs per material, each compiled by the driver)
// cost those threads 19-50 s per load on a 9800X3D, against 3 s for CS2's own 5240 shaders
// (measured 2026-10-15). Player reports from that day show 70 s and 18 s frames at startup and
// sessions that ended at the main menu without a clean exit. The variants are built here instead,
// below normal priority. Until its turn a program carries no SunAbiInfoTag, so its draws take CS2's
// own path, exactly as an unsupported program's do.
//
// The driver's compile of the variants is nearly all the work: about 0.8 s a program when its
// shader cache has none of them (the first launch after the patched code changes), 1,650 programs
// on de_ancient. One worker took over 20 minutes to light the whole map (2026-10-18). Several
// workers compile at once, and a program a lit draw is waiting for jumps the queue
// (PrioritizeNativeMaterial), so what is on screen is lit first.
struct DerivationJob {
    ComPtr<ID3D11PixelShader> shader;
    std::vector<uint8_t> code;
    bool sunAbi=false;
    NativeSunAbiInfo info{};
    bool scaledColor=false; // only the scaled-colour variant (QueueScaledColorVariant)
};
// The scaled-colour variant of an unlit effect program (EnvironmentNativeScaledColorMath.h).
void DeriveScaledColor(ID3D11PixelShader* shader,const std::vector<uint8_t>& code){
    std::vector<uint8_t> scaled;
    const bool patched=NativeScaledColorProgram(code.data(),code.size(),scaled);
    HRESULT hr=E_FAIL;
    if(patched){
        ComPtr<ID3D11Device> device;shader->GetDevice(&device);ComPtr<ID3D11PixelShader> variant;
        {ScopedCreatingCoverage guard;hr=device->CreatePixelShader(scaled.data(),scaled.size(),nullptr,&variant);}
        if(SUCCEEDED(hr))::Filmmaker::SetOwnedInterface(::Filmmaker::RawOwner(shader),ScaledColorShaderTag,variant.Get());
    }
    shader->SetPrivateData(ScaledColorCodeTag,0,nullptr);
    MvmDebugLog_LinefAlways("environment.skybox.unlit.shader","bytes=%zu patched=%d hr=%08x",code.size(),patched?1:0,unsigned(hr));
}
struct DerivationQueue {
    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable idle;
    std::deque<DerivationJob> jobs;
    bool started=false;
    std::atomic<bool> stopping{false};
    unsigned activeWorkers=0;
    std::atomic<unsigned long long> done{0};
    std::atomic<long long> ticks{0};
};
// Never destroyed: the workers are still parked on it while statics are torn down at exit.
DerivationQueue& Derivations(){static auto* queue=new DerivationQueue();return *queue;}
// Quarter of logical processors, at most four: limits peak concurrent driver compiler memory and
// CPU contention during CS2's own startup shader compilation (prevents commit-exhaustion SIGABRT).
unsigned DerivationWorkers(){return std::clamp(std::thread::hardware_concurrency()/4,1u,4u);}
bool WaitForCommitHeadroom(const std::atomic<bool>& stopping){
    MEMORYSTATUSEX mem{};mem.dwLength=sizeof(mem);
    if(!GlobalMemoryStatusEx(&mem))return true;
    unsigned waited=0;
    // Check available commit charge (ullAvailPageFile), not physical RAM load (dwMemoryLoad):
    // a busy workstation commonly sits at 93%+ physical RAM with gigabytes of commit headroom,
    // whereas std::bad_alloc happens when commit charge approaches zero.
    while(!stopping.load(std::memory_order_acquire)
          &&mem.ullAvailPageFile<512ull*1024*1024
          &&waited<20){
        Sleep(250);
        ++waited;
        if(!GlobalMemoryStatusEx(&mem))return true;
    }
    if(stopping.load(std::memory_order_acquire))return false;
    return mem.ullAvailPageFile>=256ull*1024*1024;
}
void DerivationWorker(){
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    auto& queue=Derivations();
    for(;;){
        DerivationJob job;
        {
            std::unique_lock<std::mutex> lock(queue.mutex);
            queue.wake.wait(lock,[&]{return queue.stopping.load(std::memory_order_acquire)||!queue.jobs.empty();});
            if(queue.stopping.load(std::memory_order_acquire))break;
            job=std::move(queue.jobs.front());queue.jobs.pop_front();
            ++queue.activeWorkers;
        }
        struct ActiveGuard {
            DerivationQueue& q;
            ~ActiveGuard(){
                std::lock_guard<std::mutex> lock(q.mutex);
                if(q.activeWorkers>0)--q.activeWorkers;
                if(q.activeWorkers==0)q.idle.notify_all();
            }
        } activeGuard{queue};
        try {
            if(!queue.stopping.load(std::memory_order_acquire)&&job.shader){
                // Our reference is the last one: CS2 released the program while it waited (a map unloaded).
                job.shader->AddRef();
                if(job.shader->Release()>1&&WaitForCommitHeadroom(queue.stopping)){
                    LARGE_INTEGER t0,t1;QueryPerformanceCounter(&t0);
                    {
                        ScopedOwnShaderWork ownWork;
                        if(job.scaledColor)DeriveScaledColor(job.shader.Get(),job.code);
                        else DeriveNativeMaterialShaders(job.shader.Get(),job.code.data(),job.code.size(),job.sunAbi,job.info);
                    }
                    QueryPerformanceCounter(&t1);queue.ticks.fetch_add(t1.QuadPart-t0.QuadPart,std::memory_order_relaxed);
                }
            }
        } catch(const std::bad_alloc&) {
            MvmDebugLog_LinefAlways("relight.derive.oom","skipped shader hash=%016llx due to low commit memory",job.info.programHash);
            Sleep(250);
        } catch(...) {
            MvmDebugLog_LinefAlways("relight.derive.error","skipped shader hash=%016llx after exception",job.info.programHash);
        }
        job.shader.Reset();
        queue.done.fetch_add(1,std::memory_order_relaxed);
    }
}
}
void NoteNativeMaterialPixelShader(ID3D11PixelShader* shader,const void* code,size_t bytes){
    auto& queue=Derivations();
    if(!shader||creatingCoverage||queue.stopping.load(std::memory_order_acquire))return;
    try {
        NativeSunAbiInfo info{};
        if(NativePostUsesCompressedHdr(code,bytes)){const UINT encoded=1;shader->SetPrivateData(PostCompressionTag,sizeof(encoded),&encoded);nativePostCompressedHdr.store(true,std::memory_order_relaxed);}
        const bool sunAbi=HasNativeSunMaterialAbi(code,bytes,&info);
        if(!sunAbi&&!info.lightSlot&&!NativeSmokeAbi(info)){
            shader->SetPrivateData(SunAbiInfoTag,sizeof(info),&info);
            // Keep the bytecode on unlit/effect shaders (so it frees with the program) for
            // alpha-blended 3D skybox unlit cards and world haze cards (QueueScaledColorVariant);
            // freed in DeriveScaledColor once derived. Nothing is compiled until such a card draws.
            if(bytes<=256*1024)shader->SetPrivateData(ScaledColorCodeTag,UINT(bytes),code);
            return;
        }
        DerivationJob job;
        job.shader=shader;job.sunAbi=sunAbi;job.info=info;
        job.code.assign(static_cast<const uint8_t*>(code),static_cast<const uint8_t*>(code)+bytes);
        {
            std::lock_guard<std::mutex> lock(queue.mutex);
            if(queue.stopping.load(std::memory_order_acquire))return;
            queue.jobs.push_back(std::move(job));
            if(!queue.started){queue.started=true;
                for(unsigned i=0;i<DerivationWorkers();++i)std::thread(DerivationWorker).detach();}
        }
        queue.wake.notify_one();
    } catch(...) {}
}
void PrioritizeNativeMaterial(ID3D11PixelShader* shader){
    auto& queue=Derivations();
    if(!shader||queue.stopping.load(std::memory_order_acquire))return;
    UINT wanted=1,size=sizeof(wanted);
    if(SUCCEEDED(shader->GetPrivateData(DerivationWantedTag,&size,&wanted)))return;
    shader->SetPrivateData(DerivationWantedTag,sizeof(wanted),&wanted);
    std::lock_guard<std::mutex> lock(queue.mutex);
    for(auto job=queue.jobs.begin();job!=queue.jobs.end();++job)if(job->shader.Get()==shader){
        if(job!=queue.jobs.begin()){auto moved=std::move(*job);queue.jobs.erase(job);queue.jobs.push_front(std::move(moved));}
        break;
    }
}
bool QueueScaledColorVariant(ID3D11PixelShader* shader){
    auto& queue=Derivations();
    if(!shader||queue.stopping.load(std::memory_order_acquire))return false;
    try {
        UINT wanted=1,size=sizeof(wanted);
        if(SUCCEEDED(shader->GetPrivateData(ScaledColorWantedTag,&size,&wanted)))return true;
        UINT bytes=0;
        if(shader->GetPrivateData(ScaledColorCodeTag,&bytes,nullptr)!=S_OK||!bytes)return false;
        DerivationJob job;job.shader=shader;job.scaledColor=true;job.code.resize(bytes);
        if(FAILED(shader->GetPrivateData(ScaledColorCodeTag,&bytes,job.code.data())))return false;
        shader->SetPrivateData(ScaledColorWantedTag,sizeof(wanted),&wanted);
        {
            std::lock_guard<std::mutex> lock(queue.mutex);
            if(queue.stopping.load(std::memory_order_acquire))return false;
            queue.jobs.push_front(std::move(job));
            if(!queue.started){queue.started=true;
                for(unsigned i=0;i<DerivationWorkers();++i)std::thread(DerivationWorker).detach();}
        }
        queue.wake.notify_one();
        return true;
    } catch(...) {
        return false;
    }
}
void ShutdownNativeMaterialDerivation(){
    auto& queue=Derivations();
    queue.stopping.store(true,std::memory_order_release);
    std::deque<DerivationJob> pending;
    {
        std::lock_guard<std::mutex> lock(queue.mutex);
        pending.swap(queue.jobs);
    }
    pending.clear(); // release queued shader COM refs while D3D11 is still alive
    queue.wake.notify_all();
    {
        std::unique_lock<std::mutex> lock(queue.mutex);
        queue.idle.wait_for(lock,std::chrono::milliseconds(1500),[&]{return queue.activeWorkers==0;});
    }
    {
        std::lock_guard<std::mutex> guard(programRecordMutex());
        programRecord().clear();
    }
}
NativeMaterialDerivation NativeMaterialDerivationStatus(){
    auto& queue=Derivations();
    NativeMaterialDerivation out;
    {std::lock_guard<std::mutex> lock(queue.mutex);out.queued=queue.jobs.size();}
    LARGE_INTEGER frequency;QueryPerformanceFrequency(&frequency);
    out.done=queue.done.load(std::memory_order_relaxed);
    out.workMs=queue.ticks.load(std::memory_order_relaxed)*1000.0/double(frequency.QuadPart);
    return out;
}
unsigned DumpNativePrograms(const char* directory){
    unsigned written=0;
    std::lock_guard<std::mutex> guard(programRecordMutex());
    for(const auto& entry:programRecord()){
        char path[512];sprintf_s(path,"%s/%016llx.dxbc",directory,static_cast<unsigned long long>(entry.first));
        FILE* file=nullptr;if(fopen_s(&file,path,"wb")||!file)continue;
        fwrite(entry.second.data(),1,entry.second.size(),file);fclose(file);++written;
    }
    return written;
}
namespace NativeDetail {
ComPtr<ID3D11PixelShader> EnsureNativeAtmosphereShader(ID3D11PixelShader* ps){
    ComPtr<ID3D11PixelShader> owned;
    if(!ps)return owned;
    UINT bytes=sizeof(ID3D11PixelShader*);
    if(SUCCEEDED(::Filmmaker::GetOwnedInterface(::Filmmaker::RawOwner(ps),NativeAtmosphereTag,&bytes,(void**)owned.GetAddressOf()))&&owned)return owned;
    std::lock_guard<std::mutex> lock(LazyCompileMutex());
    bytes=sizeof(ID3D11PixelShader*);
    if(SUCCEEDED(::Filmmaker::GetOwnedInterface(::Filmmaker::RawOwner(ps),NativeAtmosphereTag,&bytes,(void**)owned.GetAddressOf()))&&owned)return owned;
    UINT codeBytes=0;
    if(ps->GetPrivateData(LazyAtmosphereCodeTag,&codeBytes,nullptr)!=S_OK||!codeBytes)return owned;
    std::vector<uint8_t> atmosphereCode(codeBytes);
    if(FAILED(ps->GetPrivateData(LazyAtmosphereCodeTag,&codeBytes,atmosphereCode.data())))return owned;
    ComPtr<ID3D11Device> device;ps->GetDevice(&device);
    if(!device)return owned;
    ScopedOwnShaderWork ownWork;
    const auto hr=CreateDerivedPixelShader(device.Get(),atmosphereCode,owned);
    if(SUCCEEDED(hr)&&owned){
        AttachSharedAo(device.Get(),owned.Get(),atmosphereCode);
        ::Filmmaker::SetOwnedInterface(::Filmmaker::RawOwner(ps),NativeAtmosphereTag,owned.Get());
        ps->SetPrivateData(LazyAtmosphereCodeTag,0,nullptr);
    }
    return owned;
}
ComPtr<ID3D11PixelShader> EnsureCoverageShader(ID3D11PixelShader* ps,bool black){
    ComPtr<ID3D11PixelShader> coverage;
    if(!ps)return coverage;
    const auto& tag=black?BlackCoverageShaderTag:CoverageShaderTag;
    UINT bytes=sizeof(ID3D11PixelShader*);
    if(SUCCEEDED(::Filmmaker::GetOwnedInterface(::Filmmaker::RawOwner(ps),tag,&bytes,(void**)coverage.GetAddressOf()))&&coverage)return coverage;
    std::lock_guard<std::mutex> lock(LazyCompileMutex());
    bytes=sizeof(ID3D11PixelShader*);
    if(SUCCEEDED(::Filmmaker::GetOwnedInterface(::Filmmaker::RawOwner(ps),tag,&bytes,(void**)coverage.GetAddressOf()))&&coverage)return coverage;
    uint8_t flags=0;UINT flagBytes=sizeof(flags);
    if(FAILED(ps->GetPrivateData(LazyCoverageFlagsTag,&flagBytes,&flags))||flagBytes!=sizeof(flags))return coverage;
    const uint8_t wantBit=black?2u:1u;
    if(!(flags&wantBit))return coverage;
    UINT srcBytes=0;
    if(ps->GetPrivateData(LazyCoverageSourceTag,&srcBytes,nullptr)!=S_OK||!srcBytes)return coverage;
    std::vector<uint8_t> source(srcBytes),coverageCode;
    if(FAILED(ps->GetPrivateData(LazyCoverageSourceTag,&srcBytes,source.data()))||!NativeCoverageProgram(source.data(),source.size(),coverageCode,black))return coverage;
    ComPtr<ID3D11Device> device;ps->GetDevice(&device);
    if(!device)return coverage;
    ScopedOwnShaderWork ownWork;
    if(SUCCEEDED(CreateDerivedPixelShader(device.Get(),coverageCode,coverage))&&coverage){
        ::Filmmaker::SetOwnedInterface(::Filmmaker::RawOwner(ps),tag,coverage.Get());
        flags&=~wantBit;
        ps->SetPrivateData(LazyCoverageFlagsTag,sizeof(flags),&flags);
        if(!flags)ps->SetPrivateData(LazyCoverageSourceTag,0,nullptr);
    }
    return coverage;
}
} // namespace NativeDetail
} // namespace Filmmaker::Environment
