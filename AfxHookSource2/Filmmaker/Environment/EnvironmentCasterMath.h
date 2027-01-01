#pragma once
#include "EnvironmentMath.h"
#include "../MapData/MapCasterLimits.h"
#include "../RtLighting/RtLightingAbi.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <istream>
#include <initializer_list>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>
#include <string>
#include <cstring>
namespace Filmmaker::Environment {
// Separate from collision: a cutout leaf must never become a solid rain/surface ray hit.
struct CasterVertex { Vec3 position; float u=0, v=0; Vec3 animationColor{}; };
struct CasterAnimation {
    // amount, speed, noise scale, falloff, in the native material's units.
    float sway[4]{0,0,1,1}, flutter[4]{0,0,1,1};
    bool Active() const { return sway[0]>0 || flutter[0]>0; }
};
// Read-shared cutout alpha mask storage: batches referencing identical alpha textures share one
// immutable backing buffer in RAM (saving ~200+ MiB on dense foliage maps) while remaining
// drop-in source-compatible with `const std::vector<unsigned char>&` consumers and test literals.
class SharedAlphaMask {
    std::shared_ptr<const std::vector<unsigned char>> storage;
    static const std::vector<unsigned char> &Empty() {
        static const std::vector<unsigned char> empty;
        return empty;
    }
    const std::vector<unsigned char> &Ref() const { return storage ? *storage : Empty(); }
public:
    using value_type = unsigned char;
    using const_iterator = std::vector<unsigned char>::const_iterator;
    SharedAlphaMask() = default;
    SharedAlphaMask(std::initializer_list<unsigned char> init)
        : storage(init.size() ? std::make_shared<std::vector<unsigned char>>(init) : nullptr) {}
    SharedAlphaMask(std::vector<unsigned char> pixels)
        : storage(pixels.empty() ? nullptr : std::make_shared<std::vector<unsigned char>>(std::move(pixels))) {}
    static SharedAlphaMask FromShared(std::shared_ptr<const std::vector<unsigned char>> shared) {
        SharedAlphaMask mask;
        mask.storage = std::move(shared);
        return mask;
    }
    SharedAlphaMask &operator=(std::initializer_list<unsigned char> init) {
        storage = init.size() ? std::make_shared<std::vector<unsigned char>>(init) : nullptr;
        return *this;
    }
    operator const std::vector<unsigned char> &() const { return Ref(); }
    const std::vector<unsigned char> &Vector() const { return Ref(); }
    const std::shared_ptr<const std::vector<unsigned char>> &Shared() const { return storage; }
    const unsigned char *data() const { return Ref().data(); }
    size_t size() const { return Ref().size(); }
    bool empty() const { return !storage || storage->empty(); }
    const_iterator begin() const { return Ref().begin(); }
    const_iterator end() const { return Ref().end(); }
    const_iterator cbegin() const { return Ref().cbegin(); }
    const_iterator cend() const { return Ref().cend(); }
    unsigned char operator[](size_t i) const { return Ref()[i]; }
    void clear() { storage.reset(); }
    bool operator==(const SharedAlphaMask &other) const { return storage == other.storage || Ref() == other.Ref(); }
    bool operator!=(const SharedAlphaMask &other) const { return !(*this == other); }
    bool operator==(const std::vector<unsigned char> &other) const { return Ref() == other; }
    bool operator!=(const std::vector<unsigned char> &other) const { return Ref() != other; }
};
struct CutoutCaster {
    std::vector<CasterVertex> vertices;
    std::vector<uint32_t> indices;
    SharedAlphaMask alpha;
    uint32_t alphaIndex=0; // index into VisualCasters::alphaMasks when loaded via ReadVisualCasters
    uint32_t width=0, height=0;
    float cutoff=.5f;
    CasterAnimation animation;
    uint32_t addressU=0,addressV=0;
    uint32_t albedo=0x808080; // linear material reflectance, R8G8B8 (bounce lighting)
};
// Stained glass: an opaque caster that also transmits coloured sunlight. Its triangles and
// colour image (sRGB RGBA8) are projected along the sun into the rooms behind it.
struct GlassVertex { Vec3 position; float u=0, v=0; };
static_assert(sizeof(GlassVertex)==20,"stained glass vertex layout");
struct StainedGlass {
    std::vector<GlassVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<unsigned char> rgba;
    uint32_t width=0, height=0;
};
// MVMCAST8 RT PBR Scene Extension: preserves FP32 UVs, smooth octahedral normals, multi-layer
// blend weights/metadata, semantic material classes, non-shadow-casting emissives, architectural
// glass/water, and mip-capped GPU-compressed (BC1-BC7/RGBA8) textures for DX12/DXR bindless tracing.
enum class RtMeshCategory : uint32_t {
    StaticOpaque = 0,    // RT_MASK_STATIC_OPAQUE (0x01)
    StaticCutout = 1,    // RT_MASK_CUTOUT_FOLIAGE (0x02), static fences/grates
    AnimFoliage = 2,     // RT_MASK_CUTOUT_FOLIAGE (0x02), wind-deformed via RtDeformFoliage.hlsl
    StainedGlass = 3,    // RT_MASK_STAINED_GLASS (0x20)
    ClearGlassWater = 4, // RT_MASK_CLEAR_GLASS_WATER (0x40)
    EmissiveOnly = 5,    // RT_MASK_EMISSIVE_AND_FX (0x80), INST_EMISSIVE_ONLY
    Count = 6
};
struct RtMeshPartition {
    std::vector<RtLighting::RayVertex> vertices; // 28 B/vert (pos, fp32 uv, octNormal, colorBlend)
    std::vector<uint32_t> indices;
    std::vector<uint16_t> triMaterialIds;        // 1 per triangle (indices.size() / 3)
};
enum class RtTextureFormat : uint32_t {
    BC1 = 0,
    BC3 = 1,
    BC4 = 2,
    BC5 = 3,
    BC7 = 4,
    RGBA8 = 5,
    BGRA8 = 6,
};
struct RtPackedTexture {
    RtTextureFormat format = RtTextureFormat::RGBA8;
    uint32_t width = 0, height = 0;
    uint32_t srgb = 1; // 1 = albedo/emissive/stained glass, 0 = normal/roughness/alpha mask
    std::vector<std::vector<uint8_t>> mips; // [0] is largest (<= mip cap)
};
struct RtMaterialMeta {
    std::string name;
    std::string shader;
    std::string surfaceProp;
    uint32_t materialClass = RtLighting::RT_MAT_CLASS_DEFAULT;
    float porosity = 0.5f;
    float anisotropy = 0.0f;
};
struct RtVolumeNoise {
    uint32_t width = 0, height = 0, depth = 0;
    std::vector<uint8_t> rgba; // width * height * depth * 4
};
struct RtVisualScene {
    std::array<RtMeshPartition, size_t(RtMeshCategory::Count)> partitions;
    std::vector<RtLighting::RayMaterial> materials;
    std::vector<RtMaterialMeta> materialMeta;
    std::vector<RtLighting::BlendMaterialMeta> blendMeta;
    std::vector<RtLighting::FoliageAnimBatchParams> foliageBatches;
    std::vector<RtPackedTexture> textures;
    RtVolumeNoise foliageNoise;
};
struct VisualCasters {
    std::vector<CutoutCaster> batches;
    std::vector<std::shared_ptr<const std::vector<unsigned char>>> alphaMasks; // deduplicated backing masks
    std::vector<StainedGlass> glass;
    bool renderGeometry=false;
    std::vector<Vec3> rigidPositions;
    std::vector<uint32_t> rigidIndices;
    std::vector<uint32_t> rigidAlbedo; // one linear R8G8B8 material albedo per rigid triangle
    std::vector<Vec3> water;           // water surface triangles, three corners each (no casters)
    Vec3 low{1e20f,1e20f,1e20f}, high{-1e20f,-1e20f,-1e20f};
    bool hasRtScene=false;
    std::shared_ptr<RtVisualScene> rt;
};
inline bool ReadVisualCasters(std::istream &in, VisualCasters &out, std::string &error) {
    VisualCasters result;
    auto fail=[&](const char *message){error=message;return false;};
    auto read=[&](void *p,size_t n){in.read(static_cast<char*>(p),n);return bool(in);};
    auto hashAlpha=[](uint32_t width, uint32_t height, const std::vector<unsigned char> &pixels) {
        uint64_t h = 14695981039346656037ull;
        auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
        mix((uint64_t(width) << 32) | height);
        const unsigned char *p = pixels.data();
        const size_t n = pixels.size();
        size_t i = 0;
        for (; i + 8 <= n; i += 8) {
            uint64_t word = 0;
            std::memcpy(&word, p + i, 8);
            mix(word);
        }
        if (i < n) {
            uint64_t tail = 0;
            std::memcpy(&tail, p + i, n - i);
            mix(tail ^ (uint64_t(n - i) << 56));
        }
        return h;
    };
    char magic[8];uint32_t count=0;
    // Version 7 (legacy shadow/relight casters) and version 8 (MVMCAST7 payload + MVM8RT01 PBR/RT scene).
    if(!read(magic,8))return fail("Invalid visual caster header");
    const bool isV7=memcmp(magic,"MVMCAST7",8)==0;
    const bool isV8=memcmp(magic,"MVMCAST8",8)==0;
    if((!isV7&&!isV8)||!read(&count,4)||count>4096)
        return fail("Invalid visual caster header");
    uint64_t bytes=0;
    {
        uint32_t flags=0,nv=0,ni=0;
        if(!read(&flags,4)||flags!=1||!read(&nv,4)||!read(&ni,4)||
           nv<3||nv>MapData::kVisualCasterMaxVertices||ni<3||ni>MapData::kVisualCasterMaxIndices||ni%3)return fail("Invalid render geometry coverage");
        result.renderGeometry=true;
        bytes=uint64_t(nv)*sizeof(Vec3)+uint64_t(ni)*4+uint64_t(ni/3)*4;
        result.rigidPositions.resize(nv);result.rigidIndices.resize(ni);result.rigidAlbedo.resize(ni/3);
        if(!read(result.rigidPositions.data(),size_t(nv)*sizeof(Vec3))||!read(result.rigidIndices.data(),size_t(ni)*4)||
           !read(result.rigidAlbedo.data(),size_t(ni/3)*4))
            return fail("Truncated rigid render geometry");
        for(auto p:result.rigidPositions){
            if(!Finite(p)||std::abs(p.x)>100000||std::abs(p.y)>100000||std::abs(p.z)>100000)
                return fail("Invalid rigid render vertex");
            result.low={(std::min)(result.low.x,p.x),(std::min)(result.low.y,p.y),(std::min)(result.low.z,p.z)};
            result.high={(std::max)(result.high.x,p.x),(std::max)(result.high.y,p.y),(std::max)(result.high.z,p.z)};
        }
        for(auto i:result.rigidIndices)if(i>=nv)return fail("Invalid rigid render index");
    }
    result.batches.reserve(count);
    std::vector<unsigned char> alphaScratch;
    std::vector<std::pair<uint32_t,uint32_t>> alphaDims;
    std::unordered_map<uint64_t,std::vector<uint32_t>> alphaBuckets;
    for(uint32_t b=0;b<count;++b){
        CutoutCaster c;uint32_t nv=0,ni=0;
        if(!read(&nv,4)||!read(&ni,4)||!read(&c.width,4)||!read(&c.height,4)||!read(&c.cutoff,4)||
           nv<3||nv>2000000||ni<3||ni>6000000||ni%3||!c.width||c.width>8192||!c.height||c.height>8192||
           !std::isfinite(c.cutoff)||c.cutoff<0||c.cutoff>1)
            return fail("Invalid visual caster batch");
        if(!read(&c.animation,sizeof(c.animation)))return fail("Truncated caster animation");
        if(!read(&c.addressU,4)||!read(&c.addressV,4)||c.addressU>4||c.addressV>4)
            return fail("Invalid caster texture addressing");
        if(!read(&c.albedo,4)||(c.albedo>>24))return fail("Invalid caster albedo");
        for(auto values:{c.animation.sway,c.animation.flutter})
            for(int i=0;i<4;++i)if(!std::isfinite(values[i])||values[i]<0||values[i]>100)
                return fail("Invalid caster animation");
        const size_t alphaSize=size_t(c.width)*c.height;
        bytes+=uint64_t(nv)*sizeof(CasterVertex)+uint64_t(ni)*4+uint64_t(alphaSize);
        if(bytes>MapData::kVisualCasterMemoryLimit)return fail("Visual caster cache exceeds memory limit");
        c.vertices.resize(nv);c.indices.resize(ni);alphaScratch.resize(alphaSize);
        if(!read(c.vertices.data(),nv*sizeof(CasterVertex))||!read(c.indices.data(),ni*4)||!read(alphaScratch.data(),alphaSize))
            return fail("Truncated visual caster cache");
        const uint64_t fp=hashAlpha(c.width,c.height,alphaScratch);
        auto &bucket=alphaBuckets[fp];
        uint32_t matched=UINT32_MAX;
        for(uint32_t idx:bucket){
            if(alphaDims[idx].first==c.width&&alphaDims[idx].second==c.height&&*result.alphaMasks[idx]==alphaScratch){
                matched=idx;
                break;
            }
        }
        if(matched==UINT32_MAX){
            matched=uint32_t(result.alphaMasks.size());
            result.alphaMasks.push_back(std::make_shared<std::vector<unsigned char>>(alphaScratch));
            alphaDims.push_back({c.width,c.height});
            bucket.push_back(matched);
        }
        c.alphaIndex=matched;
        c.alpha=SharedAlphaMask::FromShared(result.alphaMasks[matched]);
        for(const auto &v:c.vertices){
            const auto p=v.position;
            if(!Finite(p)||std::abs(p.x)>100000||std::abs(p.y)>100000||std::abs(p.z)>100000||
               !std::isfinite(v.u)||!std::isfinite(v.v)||std::abs(v.u)>10000||std::abs(v.v)>10000||
               !Finite(v.animationColor)||v.animationColor.x<0||v.animationColor.x>1||
               v.animationColor.y<0||v.animationColor.y>1||v.animationColor.z<0||v.animationColor.z>1)
                return fail("Invalid visual caster vertex");
            result.low={(std::min)(result.low.x,p.x),(std::min)(result.low.y,p.y),(std::min)(result.low.z,p.z)};
            result.high={(std::max)(result.high.x,p.x),(std::max)(result.high.y,p.y),(std::max)(result.high.z,p.z)};
        }
        for(auto i:c.indices)if(i>=nv)return fail("Invalid visual caster index");
        result.batches.push_back(std::move(c));
    }
    alphaScratch={};
    uint32_t glassCount=0;
    if(!read(&glassCount,4)||glassCount>256)return fail("Invalid stained glass count");
    result.glass.reserve(glassCount);
    for(uint32_t g=0;g<glassCount;++g){
        StainedGlass glass;uint32_t nv=0,ni=0;
        if(!read(&nv,4)||!read(&ni,4)||!read(&glass.width,4)||!read(&glass.height,4)||nv<3||nv>2000000||ni<3||ni>6000000||ni%3||
           !glass.width||glass.width>512||!glass.height||glass.height>512)return fail("Invalid stained glass batch");
        bytes+=uint64_t(nv)*sizeof(GlassVertex)+uint64_t(ni)*4+uint64_t(glass.width)*glass.height*4;
        if(bytes>MapData::kVisualCasterMemoryLimit)return fail("Visual caster cache exceeds memory limit");
        glass.vertices.resize(nv);glass.indices.resize(ni);glass.rgba.resize(size_t(glass.width)*glass.height*4);
        if(!read(glass.vertices.data(),nv*sizeof(GlassVertex))||!read(glass.indices.data(),ni*4)||!read(glass.rgba.data(),glass.rgba.size()))
            return fail("Truncated stained glass");
        for(const auto &v:glass.vertices)
            if(!Finite(v.position)||std::abs(v.position.x)>100000||std::abs(v.position.y)>100000||std::abs(v.position.z)>100000||
               !std::isfinite(v.u)||!std::isfinite(v.v)||std::abs(v.u)>10000||std::abs(v.v)>10000)return fail("Invalid stained glass vertex");
        for(auto i:glass.indices)if(i>=nv)return fail("Invalid stained glass index");
        result.glass.push_back(std::move(glass));
    }
    uint32_t waterCount=0;
    if(!read(&waterCount,4)||waterCount>MapData::kWaterTrianglesMax)return fail("Invalid water surface count");
    result.water.resize(size_t(waterCount)*3);
    if(waterCount&&!read(result.water.data(),result.water.size()*sizeof(Vec3)))return fail("Truncated water surfaces");
    for(const auto &p:result.water)
        if(!Finite(p)||std::abs(p.x)>100000||std::abs(p.y)>100000||std::abs(p.z)>100000)return fail("Invalid water surface vertex");
    if(isV8){
        char rtMagic[8];
        if(!read(rtMagic,8)||memcmp(rtMagic,"MVM8RT01",8))return fail("Invalid MVMCAST8 RT extension header");
        uint32_t matCount=0,blendCount=0,foliageBatchCount=0,texCount=0;
        if(!read(&matCount,4)||!read(&blendCount,4)||!read(&foliageBatchCount,4)||!read(&texCount,4)||
           matCount>8192||blendCount>4096||foliageBatchCount>4096||texCount>4096)
            return fail("Invalid MVMCAST8 RT counts");
        auto rt=std::make_shared<RtVisualScene>();
        for(size_t cat=0;cat<size_t(RtMeshCategory::Count);++cat){
            uint32_t nv=0,ni=0;
            if(!read(&nv,4)||!read(&ni,4)||nv>MapData::kVisualCasterMaxVertices||ni>MapData::kVisualCasterMaxIndices||(ni%3)!=0)
                return fail("Invalid MVMCAST8 partition header");
            if((nv==0)!=(ni==0))return fail("Inconsistent MVMCAST8 partition counts");
            const uint32_t nt=ni/3;
            bytes+=uint64_t(nv)*sizeof(RtLighting::RayVertex)+uint64_t(ni)*4+uint64_t(nt)*2;
            if(bytes>MapData::kVisualCasterMemoryLimit)return fail("MVMCAST8 RT geometry exceeds memory limit");
            auto &part=rt->partitions[cat];
            part.vertices.resize(nv);
            part.indices.resize(ni);
            part.triMaterialIds.resize(nt);
            if(nv&&(!read(part.vertices.data(),size_t(nv)*sizeof(RtLighting::RayVertex))||
                    !read(part.indices.data(),size_t(ni)*4)||
                    !read(part.triMaterialIds.data(),size_t(nt)*2)))
                return fail("Truncated MVMCAST8 partition data");
            for(const auto &v:part.vertices){
                if(!std::isfinite(v.pos.x)||!std::isfinite(v.pos.y)||!std::isfinite(v.pos.z)||
                   std::abs(v.pos.x)>100000.f||std::abs(v.pos.y)>100000.f||std::abs(v.pos.z)>100000.f||
                   !std::isfinite(v.uv.x)||!std::isfinite(v.uv.y)||
                   std::abs(v.uv.x)>100000.f||std::abs(v.uv.y)>100000.f)
                    return fail("Invalid MVMCAST8 vertex");
            }
            for(uint32_t idx:part.indices)if(idx>=nv)return fail("Invalid MVMCAST8 triangle index");
            for(uint16_t mid:part.triMaterialIds)if(mid>=matCount)return fail("Invalid MVMCAST8 triangle material ID");
        }
        bytes+=uint64_t(matCount)*sizeof(RtLighting::RayMaterial)+
               uint64_t(blendCount)*sizeof(RtLighting::BlendMaterialMeta)+
               uint64_t(foliageBatchCount)*sizeof(RtLighting::FoliageAnimBatchParams);
        if(bytes>MapData::kVisualCasterMemoryLimit)return fail("MVMCAST8 RT tables exceed memory limit");
        rt->materials.resize(matCount);
        if(matCount&&!read(rt->materials.data(),size_t(matCount)*sizeof(RtLighting::RayMaterial)))
            return fail("Truncated MVMCAST8 materials");
        auto readStr=[&](std::string &s,uint32_t maxLen)->bool{
            uint32_t len=0;
            if(!read(&len,4)||len>maxLen)return false;
            bytes+=len;
            if(bytes>MapData::kVisualCasterMemoryLimit)return false;
            s.resize(len);
            return len==0||read(s.data(),len);
        };
        rt->materialMeta.resize(matCount);
        for(uint32_t m=0;m<matCount;++m){
            auto &meta=rt->materialMeta[m];
            if(!readStr(meta.name,512)||!readStr(meta.shader,256)||!readStr(meta.surfaceProp,256)||
               !read(&meta.materialClass,4)||!read(&meta.porosity,4)||!read(&meta.anisotropy,4)||
               meta.materialClass>15u||!std::isfinite(meta.porosity)||!std::isfinite(meta.anisotropy))
                return fail("Invalid MVMCAST8 material metadata");
        }
        rt->blendMeta.resize(blendCount);
        if(blendCount&&!read(rt->blendMeta.data(),size_t(blendCount)*sizeof(RtLighting::BlendMaterialMeta)))
            return fail("Truncated MVMCAST8 blend metadata");
        for(const auto &mat:rt->materials){
            if(mat.blendMetaIdx!=RtLighting::RT_INVALID_INDEX&&mat.blendMetaIdx>=blendCount)
                return fail("Invalid MVMCAST8 blendMetaIdx");
            const uint32_t t0=RtLighting::RtUnpackLo16(mat.albedo_normalTex);
            const uint32_t t1=RtLighting::RtUnpackHi16(mat.albedo_normalTex);
            const uint32_t t2=RtLighting::RtUnpackLo16(mat.roughMetal_emissiveTex);
            const uint32_t t3=RtLighting::RtUnpackHi16(mat.roughMetal_emissiveTex);
            const uint32_t t4=RtLighting::RtUnpackLo16(mat.albedo2_overrideIdx);
            for(uint32_t tid:{t0,t1,t2,t3,t4})
                if(tid!=RtLighting::RT_INVALID_TEX16&&tid>=texCount)
                    return fail("Invalid MVMCAST8 texture index");
        }
        rt->foliageBatches.resize(foliageBatchCount);
        if(foliageBatchCount&&!read(rt->foliageBatches.data(),size_t(foliageBatchCount)*sizeof(RtLighting::FoliageAnimBatchParams)))
            return fail("Truncated MVMCAST8 foliage batches");
        const uint32_t animVertCount=uint32_t(rt->partitions[size_t(RtMeshCategory::AnimFoliage)].vertices.size());
        for(const auto &fb:rt->foliageBatches){
            if(uint64_t(fb.vertRange.x)+uint64_t(fb.vertRange.y)>animVertCount||
               (fb.vertRange.z!=RtLighting::RT_INVALID_INDEX&&fb.vertRange.z>=matCount))
                return fail("Invalid MVMCAST8 foliage batch range");
        }
        rt->textures.resize(texCount);
        for(uint32_t t=0;t<texCount;++t){
            auto &tex=rt->textures[t];
            uint32_t fmt=0,mipCount=0;
            if(!read(&fmt,4)||!read(&tex.width,4)||!read(&tex.height,4)||!read(&tex.srgb,4)||!read(&mipCount,4)||
               fmt>uint32_t(RtTextureFormat::BGRA8)||tex.width==0||tex.width>4096||tex.height==0||tex.height>4096||
               mipCount==0||mipCount>13)
                return fail("Invalid MVMCAST8 texture header");
            tex.format=static_cast<RtTextureFormat>(fmt);
            tex.mips.resize(mipCount);
            for(uint32_t l=0;l<mipCount;++l){
                uint32_t mipBytes=0;
                if(!read(&mipBytes,4)||mipBytes==0||mipBytes>64u*1024u*1024u)
                    return fail("Invalid MVMCAST8 texture mip header");
                bytes+=mipBytes;
                if(bytes>MapData::kVisualCasterMemoryLimit)return fail("MVMCAST8 textures exceed memory limit");
                tex.mips[l].resize(mipBytes);
                if(!read(tex.mips[l].data(),mipBytes))return fail("Truncated MVMCAST8 texture mip");
            }
        }
        uint32_t nw=0,nh=0,nd=0;
        if(!read(&nw,4)||!read(&nh,4)||!read(&nd,4)||nw>256||nh>256||nd>256)
            return fail("Invalid MVMCAST8 foliage noise header");
        if(nw&&nh&&nd){
            const uint64_t noiseBytes=uint64_t(nw)*nh*nd*4;
            bytes+=noiseBytes;
            if(bytes>MapData::kVisualCasterMemoryLimit)return fail("MVMCAST8 foliage noise exceeds memory limit");
            rt->foliageNoise.width=nw;
            rt->foliageNoise.height=nh;
            rt->foliageNoise.depth=nd;
            rt->foliageNoise.rgba.resize(size_t(noiseBytes));
            if(!read(rt->foliageNoise.rgba.data(),size_t(noiseBytes)))return fail("Truncated MVMCAST8 foliage noise");
        }
        result.hasRtScene=true;
        result.rt=std::move(rt);
    }
    if(in.peek()!=std::char_traits<char>::eof())return fail("Unexpected visual caster data");
    out=std::move(result);error.clear();return true;
}
} // namespace Filmmaker::Environment
