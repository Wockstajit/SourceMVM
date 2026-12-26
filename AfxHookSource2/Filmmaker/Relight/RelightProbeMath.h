#pragma once
#include "RelightMath.h"
#include <limits>
#include <vector>
#include <cmath>
namespace Filmmaker::Relight {
using ProbeRow=std::array<float,4>;
using AmbientCube=std::array<Vec3,6>; // +X,+Y,+Z,-X,-Y,-Z, packed along texture W
struct ProbePacking {
    std::array<ProbeRow,6> probe{}; // cb3[1177..1182]
    std::array<ProbeRow,9> volume{}; // cb2[0..8], remaining buffer rows are owned zeros
};
inline AmbientCube HemisphereCube(Vec3 sky,Vec3 ground) {
    const auto side=(sky+ground)*.5f;return {side,side,sky,side,side,ground};
}
// The map-wide ambient the lit programs read when no bounce is traced. Full lighting: the sky
// above and nothing below, as before. Lite: the sky's share on top, half of it on the sides, and
// the bounce stand-in (LiteGround) underneath, on the sides and a little on top. Traced bounce
// lights a shaded wall mostly from the sunlit surfaces across from it, not from the sky, so the
// sides carry more bounce than sky; a plain sky-over-ground hemisphere came out blue and flat
// beside the traced picture. Weights set by eye on Inferno (2026-11-13).
inline constexpr float LiteSideBounce=.6f,LiteTopBounce=.2f;
inline AmbientCube AmbientFill(const Scene& scene) {
    if(!scene.lite)return HemisphereCube(SkyAmbient(scene,scene.indirect),{});
    const Vec3 sky=LiteSky(scene),bounce=LiteGround(scene);
    const Vec3 side=sky*.5f+bounce*LiteSideBounce,top=sky+bounce*LiteTopBounce;
    return {side,side,top,side,side,bounce};
}
// Lite reflections. The traced capture is marched through the bounce volume, which Lite does not
// keep, and with nothing bound metal reflects black. Lite binds one small cube for the whole map
// instead: the sky above (with the traced capture's own horizon falloff), the bounce stand-in
// below and up to where rooftops usually end, about 35 degrees. It shows no buildings; it gives
// metal and wet ground the colour and brightness of the day. A real capture has walls in most
// directions, and at full strength this open one washed the ground out, so it is applied at
// LiteReflectionStrength (set by eye against the traced capture on Inferno, 2026-11-13).
inline constexpr unsigned LiteReflectionSize=16;
inline constexpr float LiteReflectionStrength=.5f,LiteReflectionRoofline=.6f;
// Direction through a cube face texel, D3D face order (the same mapping ReflectionCS uses).
inline Vec3 CubeFaceDirection(unsigned face,float u,float v) {
    const float x=u*2-1,y=v*2-1;
    const Vec3 d=face==0?Vec3{1,-y,-x}:face==1?Vec3{-1,-y,x}:face==2?Vec3{x,1,y}:
                 face==3?Vec3{x,-1,-y}:face==4?Vec3{x,-y,1}:Vec3{-x,-y,-1};
    return d*(1/std::sqrt(Dot(d,d)));
}
inline Vec3 LiteReflectionRadiance(const Scene& scene,Vec3 direction) {
    const float up=std::clamp(direction.z/LiteReflectionRoofline,0.f,1.f);
    const Vec3 sky=SkyAmbient(scene,scene.indirect)*(.3f+.7f*up);
    const float blend=up*up*(3-2*up);
    return LiteGround(scene)*(1-blend)+sky*blend;
}
// The ambient a reflection capture point receives, as the material expects it for normalization
// (dp4(float4(n,1),row)): mean luminance in w, the per-axis half difference in xyz, kept inside
// the mean so no normal divides by zero. Mirrors ReflectionNormCS.
inline ProbeRow AmbientNormalizationRow(const AmbientCube& cube) {
    float band[6];
    for(unsigned i=0;i<6;++i)band[i]=.2125f*cube[i].x+.7154f*cube[i].y+.0721f*cube[i].z;
    ProbeRow row{(band[0]-band[3])*.5f,(band[1]-band[4])*.5f,(band[2]-band[5])*.5f,
        (std::max)((band[0]+band[1]+band[2]+band[3]+band[4]+band[5])/6,1e-3f)};
    const float length=std::sqrt(row[0]*row[0]+row[1]*row[1]+row[2]*row[2]);
    const float scale=(std::min)(1.f,.8f*row[3]/(std::max)(length,1e-6f));
    row[0]*=scale;row[1]*=scale;row[2]*=scale;
    return row;
}
// How much the Lite reflection cube and its normalization row are lifted together, so that the
// capture point's ambient is never below LiteReflectionFloor.
inline constexpr float LiteReflectionFloor=.25f;
inline float LiteReflectionLift(float ambient) {return ambient<LiteReflectionFloor?LiteReflectionFloor/(std::max)(ambient,1e-4f):1.f;}
// A lifted texel loses its colour as it is lifted: what a dark sky leaves for metal to reflect is
// the room's own light, and a night sky's blue on a lamp-lit barrel hoop was wrong.
inline Vec3 LiteReflectionLifted(Vec3 radiance,float lift) {
    const float grey=.2125f*radiance.x+.7154f*radiance.y+.0721f*radiance.z,keep=1/(std::max)(lift,1.f);
    return (radiance*keep+Vec3{grey,grey,grey}*(1-keep))*lift;
}
inline Vec3 DecodeAmbientCube(const AmbientCube& cube,Vec3 n) {
    return cube[n.x<=0?3:0]*(n.x*n.x)+cube[n.y<=0?4:1]*(n.y*n.y)+cube[n.z<=0?5:2]*(n.z*n.z);
}
// A volume of nx by ny by nz probes (six bands stacked along W, so nz*6 slices) over a box.
inline ProbePacking PackProbe(Vec3 low,Vec3 high,unsigned nx,unsigned ny,unsigned nz) {
    ProbePacking out;
    const float lo[3]{low.x,low.y,low.z},hi[3]{high.x,high.y,high.z};
    const unsigned resolution[3]{nx,ny,nz};
    for(unsigned axis=0;axis<3;++axis) {
        const float half=.5f/(std::max)(1u,resolution[axis]);
        const float extent=(std::max)(1.f,hi[axis]-lo[axis]);
        out.probe[axis][axis]=1/extent;out.probe[axis][3]=-lo[axis]/extent;
        out.volume[axis]=out.probe[axis];
        out.probe[3][axis]=0;out.probe[4][axis]=1;out.probe[5][axis]=10000;
        out.volume[3][axis]=axis==2?half/6:half;
        out.volume[4][axis]=axis==2?(1-half)/6:1-half;
        out.volume[5][axis]=out.volume[6][axis]=1;
    }
    // cb3[1182].w is a raw integer volume index, zero for our single owned volume.
    out.probe[5][3]=0;
    return out;
}
inline ProbePacking PackProbe(Vec3 low,Vec3 high,unsigned resolution) {return PackProbe(low,high,resolution,resolution,resolution);}
inline ProbeRow ProbeSampleCoordinates(Vec3 uvw,const ProbePacking& p,unsigned band) {
    float q[3]{uvw.x,uvw.y,uvw.z/6};
    for(unsigned i=0;i<3;++i)q[i]=std::clamp(q[i],p.volume[3][i],p.volume[4][i]);
    q[2]*=6;
    for(unsigned i=0;i<3;++i)q[i]=q[i]*p.volume[6][i]+p.volume[7][i];
    return {q[0],q[1],q[2]/6+float(band)/6,0};
}
inline constexpr Vec3 ProbeNeutral{.125f,.25f,.375f};

// Runtime bounce volume. It follows the camera instead of stretching over the whole map: fitted
// to Inferno's extent, 32 probes were ~250 units apart and 128 voxels ~64 units wide, far coarser
// than a room or an alley, so bounce smeared through walls. 2560 units at 128 voxels and 64
// probes is 20-unit voxels and 40-unit probes. The shader clamps positions outside the volume to
// its border probes, so distant surfaces keep the edge value rather than losing ambient.
inline constexpr unsigned GiVoxelResolution=128,GiProbeResolution=64,GiBrickResolution=16;
// Live reflection cube face size (texels), marched from the camera through the region.
inline constexpr unsigned GiReflectionSize=128;
inline constexpr float GiRegionSize=2560,GiCell=GiRegionSize/GiVoxelResolution,GiProbeSpacing=GiRegionSize/GiProbeResolution;
struct GiRegion {Vec3 low{};float size=0;
    bool operator==(const GiRegion& o)const{return low.x==o.low.x&&low.y==o.low.y&&low.z==o.low.z&&size==o.size;}};
// Moves in single probe steps, so the history shifts by whole probes and keeps everything it
// already knows; a coarser snap made each move discard the volume and "flip" a new one in.
inline GiRegion CameraGiRegion(Vec3 camera,float size=GiRegionSize) {
    const float step=size/GiProbeResolution;
    const Vec3 centre{std::round(camera.x/step)*step,std::round(camera.y/step)*step,std::round(camera.z/step)*step};
    return {centre-Vec3{size*.5f,size*.5f,size*.5f},size};
}
// Reserve three quarters of the region ahead of the viewer, keeping a quarter
// behind for recursive transport. Snap the final origin, preserving world history.
inline GiRegion ViewGiRegion(Vec3 camera,Vec3 forward) {
    const float length=std::sqrt(forward.x*forward.x+forward.y*forward.y+forward.z*forward.z);
    if(!std::isfinite(length)||length<1e-6f)return CameraGiRegion(camera);
    return CameraGiRegion(camera+forward*(GiRegionSize*.25f/length));
}
// Whole probes the history moves when the region moves (new texel = old texel + shift).
inline std::array<int,3> GiProbeShift(const GiRegion& from,const GiRegion& to) {
    const float step=to.size/GiProbeResolution;
    return {int(std::lround((to.low.x-from.low.x)/step)),int(std::lround((to.low.y-from.low.y)/step)),int(std::lround((to.low.z-from.low.z)/step))};
}
// Lights reaching each 8-voxel brick of the region, so injection tests a handful of records
// per voxel instead of every record in the map. Directional records reach every brick; a
// local record reaches the bricks its attenuation sphere touches (unbounded falloff: all).
struct GiBricks {std::vector<uint32_t> offsets,records;};
inline float GiRecordRange(const LightRecord& r) {
    if(!(r[35]>0))return std::numeric_limits<float>::infinity();
    return r[37]<0?(std::max)(0.f,-r[36]/r[37]):std::numeric_limits<float>::infinity();
}
// Spatial hash of only the fields that affect brick membership in BinGiLights.
// Color/intensity/sky/sun-angle edits leave brick membership identical, avoiding CPU rebinning
// and GPU buffer churn on slider drags.
inline uint64_t GiLightSpatialKey(const std::vector<LightRecord>& records,const GiRegion& region) {
    uint64_t hash=1469598103934665603ull;
    auto add=[&](const void* p,size_t bytes){const auto* b=static_cast<const unsigned char*>(p);
        for(size_t i=0;i<bytes;++i)hash=(hash^b[i])*1099511628211ull;};
    add(&region.low,sizeof(region.low));add(&region.size,sizeof(region.size));
    const uint64_t count=records.size();add(&count,sizeof(count));
    for(const auto& r:records){
        const bool fixture=r[80]>0;add(&fixture,sizeof(fixture));
        if(fixture){add(r.data(),16*sizeof(float));}
        else{
            const bool local=r[35]>0;add(&local,sizeof(local));
            if(local){
                add(&r[32],3*sizeof(float));add(&r[36],2*sizeof(float));
                // Include perspective face projection rows when present so cube-face cone bounds track changes.
                const bool hasPersp=r[12]!=0||r[13]!=0||r[14]!=0;add(&hasPersp,sizeof(hasPersp));
                if(hasPersp){add(&r[0],8*sizeof(float));add(&r[12],4*sizeof(float));}
            }
        }
    }
    return hash;
}
inline GiBricks BinGiLights(const std::vector<LightRecord>& records,const GiRegion& region) {
    constexpr unsigned n=GiBrickResolution;constexpr size_t totalBricks=n*n*n;
    const float brick=region.size/n;
    const float pad=region.size/GiVoxelResolution;
    const float low[3]{region.low.x,region.low.y,region.low.z};
    struct Span {uint8_t lo[3],hi[3];bool active;};
    std::vector<Span> spans(records.size());
    std::vector<uint32_t> counts(totalBricks+1,0);
    for(uint32_t i=0;i<records.size();++i){
        const auto& r=records[i];const float range=GiRecordRange(r);
        unsigned lo[3]{0,0,0},hi[3]{n-1,n-1,n-1};
        bool outside=false;
        if(r[80]>0){
            Environment::Matrix projection{},inverse{};std::copy_n(r.begin(),16,projection.begin());
            if(Environment::Inverse(projection,inverse)){
                Vec3 a{INFINITY,INFINITY,INFINITY},b{-INFINITY,-INFINITY,-INFINITY};
                for(unsigned v=0;v<8;++v){
                    const float x=(v&1)?1.f:-1.f,y=(v&2)?1.f:-1.f,z=(v&4)?1.f:0.f;
                    const float w=inverse[12]*x+inverse[13]*y+inverse[14]*z+inverse[15];
                    const Vec3 p{(inverse[0]*x+inverse[1]*y+inverse[2]*z+inverse[3])/w,
                        (inverse[4]*x+inverse[5]*y+inverse[6]*z+inverse[7])/w,
                        (inverse[8]*x+inverse[9]*y+inverse[10]*z+inverse[11])/w};
                    a={(std::min)(a.x,p.x),(std::min)(a.y,p.y),(std::min)(a.z,p.z)};
                    b={(std::max)(b.x,p.x),(std::max)(b.y,p.y),(std::max)(b.z,p.z)};
                }
                // Injection biases a voxel receiver toward its normal.
                const float minB[3]{a.x-pad,a.y-pad,a.z-pad},maxB[3]{b.x+pad,b.y+pad,b.z+pad};
                for(unsigned axis=0;axis<3;++axis){
                    const float x=std::floor((minB[axis]-low[axis])/brick),y=std::floor((maxB[axis]-low[axis])/brick);
                    if(y<0||x>=float(n)){outside=true;break;}
                    lo[axis]=unsigned((std::max)(0.f,x));hi[axis]=unsigned((std::min)(float(n-1),y));
                }
            }
        }else if(std::isfinite(range)){
            const Vec3 c{r[32],r[33],r[34]};
            float minB[3]{c.x-range,c.y-range,c.z-range};
            float maxB[3]{c.x+range,c.y+range,c.z+range};
            // A verified perspective shadow face only illuminates inside its 90-degree cone
            // (mirrors LightClusterHull). Intersect its padded cone AABB with the range box so
            // six face records do not over-bin every brick of the full sphere.
            const Vec3 x{r[0],r[1],r[2]},y{r[4],r[5],r[6]},f{r[12],r[13],r[14]};
            const float xx=Dot(x,x),yy=Dot(y,y),ff=Dot(f,f);
            if(r[35]>0&&std::isfinite(xx+yy+ff)&&xx>=1e-4f&&yy>=1e-4f&&std::abs(ff-1)<=1e-4f&&
               std::abs(Dot(x,y))<=1e-4f*std::sqrt(xx*yy)&&std::abs(Dot(x,f))<=1e-4f*std::sqrt(xx)&&
               std::abs(Dot(y,f))<=1e-4f*std::sqrt(yy)&&std::abs(Dot(x,c)+r[3])<=.25f&&
               std::abs(Dot(y,c)+r[7])<=.25f&&std::abs(Dot(f,c)+r[15])<=.25f){
                const float cpad=1+range*.001f;
                const Vec3 side=x*(1/xx),up=y*(1/yy),farCenter=c+f*(range+cpad);
                Vec3 a=c-f*cpad,b=a;
                for(unsigned corner=0;corner<4;++corner){
                    const Vec3 p=farCenter+side*((corner&1)?range+3*cpad:-range-3*cpad)+up*((corner&2)?range+3*cpad:-range-3*cpad);
                    a={(std::min)(a.x,p.x),(std::min)(a.y,p.y),(std::min)(a.z,p.z)};
                    b={(std::max)(b.x,p.x),(std::max)(b.y,p.y),(std::max)(b.z,p.z)};
                }
                const float ca[3]{a.x-pad,a.y-pad,a.z-pad},cb[3]{b.x+pad,b.y+pad,b.z+pad};
                for(unsigned axis=0;axis<3;++axis){
                    minB[axis]=(std::max)(minB[axis],ca[axis]);
                    maxB[axis]=(std::min)(maxB[axis],cb[axis]);
                    if(minB[axis]>maxB[axis]){outside=true;break;}
                }
            }
            if(!outside)for(unsigned axis=0;axis<3;++axis){
                const float a=std::floor((minB[axis]-low[axis])/brick),b=std::floor((maxB[axis]-low[axis])/brick);
                if(b<0||a>=float(n)){outside=true;break;}
                lo[axis]=unsigned((std::max)(0.f,a));hi[axis]=unsigned((std::min)(float(n-1),b));
            }
        }
        if(outside){spans[i].active=false;continue;}
        spans[i]={{uint8_t(lo[0]),uint8_t(lo[1]),uint8_t(lo[2])},{uint8_t(hi[0]),uint8_t(hi[1]),uint8_t(hi[2])},true};
        for(unsigned z=lo[2];z<=hi[2];++z)for(unsigned y=lo[1];y<=hi[1];++y)for(unsigned x=lo[0];x<=hi[0];++x)
            ++counts[(z*n+y)*n+x];
    }
    GiBricks out;out.offsets.resize(totalBricks+1);
    uint32_t running=0;
    for(size_t b=0;b<totalBricks;++b){out.offsets[b]=running;running+=counts[b];}
    out.offsets[totalBricks]=running;
    out.records.resize(running?running:1u,0);
    if(running){
        std::copy(out.offsets.begin(),out.offsets.end(),counts.begin());
        for(uint32_t i=0;i<records.size();++i){
            const auto& s=spans[i];if(!s.active)continue;
            for(unsigned z=s.lo[2];z<=s.hi[2];++z)for(unsigned y=s.lo[1];y<=s.hi[1];++y)for(unsigned x=s.lo[0];x<=s.hi[0];++x)
                out.records[counts[(z*n+y)*n+x]++]=i;
        }
    }
    return out;
}
// Native clustered reflection record, cb3[25+9n .. 33+9n] (decoded from the shipped material
// loop): rows 0-2 world->box 3x4 (the capture sits at the box origin), 3 box min + raw cube index
// in w, 4 box max, 5 inverse edge feather, 6 unread, 7 tint, 8 ambient normalization (written
// on the GPU). The ray is parallax-corrected against the box; a box far larger than the map
// makes that a plain direction lookup, and the whole map lies inside the full-weight interior.
// Retain a valid capture point during small movements instead of marching
// camera-dependent voxel silhouettes and changing the normalization every step.
inline constexpr float ReflectionCaptureTravel=GiCell*2;
inline Vec3 StableReflectionOrigin(Vec3 camera,Vec3 previous,bool ready) {
    const auto d=camera-previous;
    return ready&&Dot(d,d)<ReflectionCaptureTravel*ReflectionCaptureTravel?previous:camera;
}
struct ReflectionUpdate {Vec3 origin;float historyWeight;};
inline ReflectionUpdate PlanReflectionUpdate(Vec3 camera,Vec3 previous,bool ready,bool edited,bool responsive) {
    const auto d=camera-previous;
    if(!responsive)return {StableReflectionOrigin(camera,previous,ready),
        ready&&!edited&&Dot(d,d)<GiProbeSpacing*GiProbeSpacing*16?.8f:0.f};
    // Cube texels encode directions from their capture origin. Blending another origin
    // without reprojection leaves stale silhouettes in puddles after movement/cuts.
    // A small stationary history damps transport changes without the old long trail.
    return {camera,ready&&!edited&&Dot(d,d)<1e-6f?.2f:0.f};
}
inline constexpr float ReflectionBoxHalfExtent=1e7f;
inline std::array<ProbeRow,8> ReflectionRecordRows(Vec3 origin,float strength) {
    std::array<ProbeRow,8> rows{};
    const float o[3]{origin.x,origin.y,origin.z},b=ReflectionBoxHalfExtent;
    for(unsigned axis=0;axis<3;++axis){
        rows[axis][axis]=1;rows[axis][3]=-o[axis];
        rows[3][axis]=-b;rows[4][axis]=b;rows[5][axis]=1.f/64;
        rows[7][axis]=strength;
    }
    rows[3][3]=0; // cube 0 of the bound array (read as a raw integer)
    return rows;
}
// cb3[6].xy scale the cap on local/captured ambient: cap = max(roughness*x + y, 1). (0, 1)
// caps it at 1, so a reflection is only ever dimmed where the surface is darker than the
// capture point, never brightened past what was captured.
inline constexpr std::array<float,2> ReflectionNormalizationCap{0.f,1.f};
// The viewer's own body, excluded from the weapon's direct sun shadow: a capsule around the camera (eye) this
// wide, reaching this far above and below it. A standing player is 72 units tall with the eye at 64.
inline constexpr float ViewerShadowRadius=24,ViewerShadowAbove=16,ViewerShadowBelow=80;
// Recursive transport loses a small amount of energy on each bounce. The user's
// display boost is applied only at composition, never fed back into this solution.
inline constexpr float GiFeedbackGain=.95f;
// CPU mirror of the shader voxel word (PackVoxel in RelightProbeGiShaders.h): octahedral normal
// in bits 0-13, and bit 14 for a cell that holds faces on opposite sides.
inline constexpr uint32_t GiVoxelTwoSided=0x4000u;
// A cloth cell (VOXEL_CLOTH in the shader): the porous and two-sided bits together.
inline constexpr uint32_t GiVoxelCloth=0x40004000u;
// The share of the light on one face of a cloth sheet that its other face sends on. One, because
// that is how the game draws it: a light-transmitting material's shaded face is lit by the light
// on its lit face, at full strength, through the material's own colour. The shader's CLOTH_PASS
// must equal it (checked by RelightProbeGpuTests).
inline constexpr float GiClothPass=1.f;
inline uint32_t PackGiVoxel(Vec3 n,Vec3 color,bool porous) {
    const float sum=(std::max)(std::abs(n.x)+std::abs(n.y)+std::abs(n.z),1e-6f);
    float x=n.x/sum,y=n.y/sum;
    if(n.z<0){const float foldedX=(1-std::abs(y))*(x>=0?1.f:-1.f),foldedY=(1-std::abs(x))*(y>=0?1.f:-1.f);x=foldedX;y=foldedY;}
    auto q=[](float v){return uint32_t(std::lround(std::clamp(v*.5f+.5f,0.f,1.f)*126));};
    auto c=[](float v){return uint32_t(std::lround(std::sqrt(std::clamp(v,0.f,1.f))*31));};
    return 0x80000000u|(porous?0x40000000u:0u)|q(x)|(q(y)<<7)|(c(color.x)<<15)|(c(color.y)<<20)|(c(color.z)<<25);
}

// Transport depends on world-space emitters, never camera-relative GPU records.
// Sky edits also affect recursive transport. Display-only bounce strength is excluded.
inline uint64_t ProbeLightingKey(const Scene& scene,unsigned residentStaticLights=0) {
    uint64_t hash=1469598103934665603ull;
    auto add=[&](const auto& value){const auto* bytes=reinterpret_cast<const unsigned char*>(&value);
        for(size_t i=0;i<sizeof(value);++i)hash=(hash^bytes[i])*1099511628211ull;};
    add(scene.intensity);add(scene.localLights);add(scene.sun);add(scene.hasSun);
    add(scene.indirect);add(scene.skyColor);add(scene.skyIntensity);
    add(scene.sunAngles);add(scene.sunColor);add(scene.sunBrightness);
    add(scene.shadows);add(scene.sunShadows);add(scene.staticShadows);
    add(scene.albedo);add(scene.probeRebuild);add(residentStaticLights);
    add(scene.stainedGlass);
    for(const auto& light:scene.lights){
        add(light.position);add(light.angles);add(light.color);add(light.lumens);
        add(light.brightnessScale);add(light.range);add(light.sizeX);add(light.sizeY);
        add(light.sourceRadius);add(light.enabled);add(light.castShadows);add(light.bounceOnly);add(light.bounceScale);
        add(light.innerAngle);add(light.outerAngle);add(light.hoodedEmitter);add(light.sceneObject);add(light.runtimeShadows);
        add(light.skirtNear);add(light.skirtFar);
    }
    return hash;
}
}
