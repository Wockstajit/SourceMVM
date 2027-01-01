#pragma once
R"HLSL(
cbuffer ShadowConstants : register(b2) {
    row_major float4x4 localShadowMatrix[24];
    row_major float4x4 sunShadowMatrix;
    float4 lightShadowInfo[16]; // x = first slice (-1 disabled), y = point light
    float4 shadowInfo; // sun available, world-space bias, local resolution, sun resolution
    row_major float4x4 shelterMatrix;
    float4 shelterInfo; // -1 unavailable, 0 off, 1 ready; resolution; world lift; soft radius in texels
    float4 shelterDirection; // xyz straight up, w world units per texel
    row_major float4x4 nearSunShadowMatrix;
    float4 nearSunShadowInfo;
    row_major float4x4 closeSunShadowMatrix;
    float4 closeSunShadowInfo;
    row_major float4x4 detailSunShadowMatrix;
    float4 detailSunShadowInfo;
    float4 viewmodelShadowInfo;
    // x = sun shadow filter radius in shadow-map texels. It arrives as a constant rather than as
    // a CL_ macro on purpose: this header is compiled standalone by the shadow probe test and
    // must not depend on the climate defines.
    float4 sunFilterInfo;
    // The weather cover volume (EnvironmentWeatherCoverMath.h).
    float4 coverLow;   // xyz world corner, w = 1 when the volume is ready
    float4 coverScale; // xyz voxels per world unit
    float4 coverSize;  // xyz voxel counts
    float4 coverWind;  // xyz unit vector toward where the weather comes from, w its lean (0 straight down)
};
Texture3D<float4> coverTexture:register(t30);
SamplerComparisonState shelterCmpSampler:register(s11);
SamplerState coverLinearSampler:register(s12);
Texture2DArray<float> localShadowTexture : register(t5);
Texture2D<float> sunShadowTexture : register(t6);
Texture2D<float> shelterTexture:register(t13);
Texture2D<float> nearSunShadowTexture:register(t15);
Texture2D<float> closeSunShadowTexture:register(t16);
Texture2D<float> detailSunShadowTexture:register(t18);
// First-person receiver policy: world/editor geometry, native wind foliage and
// no synthetic self-shadow casters. Captured characters and weapons remain
// only in the normal world maps, where their complete shadows are kept.
Texture2DArray<float> viewmodelSunShadowTexture:register(t19);
Texture2DArray<float> viewmodelLocalShadowTexture:register(t20);
Texture2D<float> viewmodelSelfShadowTexture:register(t21);
float ShadowDepth(int2 q,int slice,bool sun,bool nearSun,bool closeSun,bool detailSun,bool viewmodel){
    float environment=1;
    [branch]if((sun?viewmodelShadowInfo.x:viewmodelShadowInfo.y)>.5)
        environment=sun?viewmodelSunShadowTexture.Load(int4(q,detailSun?3:closeSun?2:nearSun?1:0,0)):viewmodelLocalShadowTexture.Load(int4(q,slice,0));
    float res=environment;
    [branch]if(viewmodel){
        if(sun&&closeSun&&viewmodelShadowInfo.z>.5)res=min(environment,viewmodelSelfShadowTexture.Load(int3(q,0)));
    }else{
        float actors=detailSun?detailSunShadowTexture.Load(int3(q,0)):closeSun?closeSunShadowTexture.Load(int3(q,0)):nearSun?nearSunShadowTexture.Load(int3(q,0)):sun?sunShadowTexture.Load(int3(q,0)):localShadowTexture.Load(int4(q,slice,0));
        // Unsplit frames keep the complete scene in the normal maps. In split
        // frames the nearest blocker from either layer is the same world shadow.
        res=min(environment,actors);
    }
    return res;
}
// THE SKY MAP. One depth map looks straight down on the playable map (a few units per texel) and
// answers "is the sky open straight above this point". Twelve bilinear comparisons over a small
// fixed disc soften its edge. Fixed taps, no noise: stills and seeks are repeatable.
static const float2 kSoftTaps[12]={
    float2(-.326,-.406),float2(-.840,-.074),float2(-.696,.457),float2(-.203,.621),
    float2(.962,-.195),float2(.473,-.480),float2(.519,.767),float2(.185,-.893),
    float2(.507,.064),float2(.896,.412),float2(-.322,-.933),float2(-.792,-.598)};
float ShelterCompareUv(float2 uv,float z){
    return shelterTexture.SampleCmpLevelZero(shelterCmpSampler,uv,z-.000001);
}
float ShelterCompare(float2 texel,float z,int resolution){
    return ShelterCompareUv((texel+.5)/max((float)resolution,1.),z);
}
// Open sky straight above a surface, 0..1, plus exact overhead roof clearance in world units
// (0 when open to the sky). Uses hardware SampleCmpLevelZero with a 5-tap early-out (~95% of
// pixels exit in 5-6 hardware ops); only the roof-eave/gap transition fringe runs the soft
// clearance-scaled penumbra disc. FAILS OPEN when shelterInfo.x <= 0.
float SkyOpenEx(float3 world,float slope,out float roofClearance){
    roofClearance=0;
    float res=1;
    [branch]if(shelterInfo.x>0){
        float radius=max(shelterInfo.w,1);
        world.z+=shelterInfo.z+min(slope,2)*radius*shelterDirection.w;
        float4 clip=mul(shelterMatrix,float4(world,1));
        float3 ndc=clip.xyz/clip.w;float2 uv=ndc.xy*float2(.5,-.5)+.5;
        [branch]if(all(uv>=0)&&all(uv<=1)&&ndc.z>=0){
            float resolution=max(shelterInfo.y,1.);
            float rFast=max(radius*2.4,2.5)/resolution;
            float fast=ShelterCompareUv(uv,ndc.z)
                +ShelterCompareUv(uv+float2( rFast, rFast),ndc.z)
                +ShelterCompareUv(uv+float2(-rFast, rFast),ndc.z)
                +ShelterCompareUv(uv+float2( rFast,-rFast),ndc.z)
                +ShelterCompareUv(uv+float2(-rFast,-rFast),ndc.z);
            [branch]if(fast<4.99){
                int resI=(int)resolution;
                float zPerDepth=1./max(abs(shelterMatrix[2].z),1e-6);
                float rawD=shelterTexture.Load(int3(clamp(int2(uv*resolution),0,resI-1),0));
                if(rawD<ndc.z)roofClearance=max(0.,(ndc.z-rawD)*zPerDepth)+shelterInfo.z;
                res=0;
                // Fringe pixel on a roof eave or open-top gap edge: if centre was open, sample the nearest
                // diagonal occluder depth so clearance-scaled penumbra softens smoothly on both sides of the edge.
                [branch]if(fast>.01){
                    if(roofClearance<=0){
                        float dMin=rawD;
                        dMin=min(dMin,shelterTexture.Load(int3(clamp(int2((uv+float2( rFast, rFast))*resolution),0,resI-1),0)));
                        dMin=min(dMin,shelterTexture.Load(int3(clamp(int2((uv+float2(-rFast, rFast))*resolution),0,resI-1),0)));
                        dMin=min(dMin,shelterTexture.Load(int3(clamp(int2((uv+float2( rFast,-rFast))*resolution),0,resI-1),0)));
                        dMin=min(dMin,shelterTexture.Load(int3(clamp(int2((uv+float2(-rFast,-rFast))*resolution),0,resI-1),0)));
                        if(dMin<ndc.z)roofClearance=max(0.,(ndc.z-dMin)*zPerDepth)+shelterInfo.z;
                    }
                    float rWorld=lerp(6.,22.,saturate((roofClearance-80.)/240.));
                    float rUv=clamp(rWorld/max(shelterDirection.w,.25),radius,14.)/resolution;
                    float lit=0;
                    [loop]for(int i=0;i<12;++i)lit+=ShelterCompareUv(uv+kSoftTaps[i]*rUv,ndc.z);
                    res=smoothstep(.24,.88,lit/12.);
                }
            }
        }
    }
    return res;
}
float SkyOpen(float3 world,float slope){
    float clearance;
    return SkyOpenEx(world,slope,clearance);
}
// One comparison against the sky map: is this point in the air under open sky.
float SkyTap(float3 world){
    float res=1;
    [branch]if(shelterInfo.x>0){
        float4 clip=mul(shelterMatrix,float4(world,1));
        float3 ndc=clip.xyz/clip.w;float2 uv=ndc.xy*float2(.5,-.5)+.5;
        if(all(uv>=0)&&all(uv<=1)&&ndc.z>=0)res=ShelterCompareUv(uv,ndc.z);
    }
    return res;
}
// The world height of the highest map geometry at world.xy, from the sky map (world.z only has to lie
// inside the map). -1e6 without a map or outside it.
float SkyGroundHeight(float3 world){
    float height=-1e6;
    [branch]if(shelterInfo.x>0){
        float4 clip=mul(shelterMatrix,float4(world,1));
        float3 ndc=clip.xyz/clip.w;float2 uv=ndc.xy*float2(.5,-.5)+.5;
        if(all(uv>=0)&&all(uv<1)){
            float raw=shelterTexture.Load(int3(int2(uv*shelterInfo.y),0));
            if(raw<.99999)height=world.z+(ndc.z-raw)/max(abs(shelterMatrix[2].z),1e-6);
        }
    }
    return height;
}
// 2-slab RGBA8 cover volume (Width = 2*nx, Height = ny, Depth = nz) via hardware 3D trilinear
// SampleLevel with slab-safe X clamping so Slab 0 and Slab 1 never bleed across their shared seam.
// Slab 0: (exposure [8th-root], traffic [8th-root], wallProx [linear], cornerConc [linear]).
// Slab 1: (slantN, slantE, slantS, slantW [all linear]).
void CoverReach8(float3 world,out float4 slab0,out float4 slab1){
    slab0=0;slab1=float4(1,1,1,1);
    float3 g=(world-coverLow.xyz)*coverScale.xyz-.5,top=coverSize.xyz-1;
    const bool over=coverLow.w>.5&&all(g.xy>=-1)&&all(g.xy<=top.xy+1)&&g.z>=-1;
    [branch]if(over){
        float3 uvw=(world-coverLow.xyz)*coverScale.xyz/max(coverSize.xyz,1.);
        float hx=.5/max(coverSize.x,1.);
        float uc=clamp(uvw.x,hx,1.-hx);
        float2 yz=saturate(uvw.yz);
        float4 s0=coverTexture.SampleLevel(coverLinearSampler,float3(uc*.5,yz),0);
        float4 s1=coverTexture.SampleLevel(coverLinearSampler,float3(.5+uc*.5,yz),0);
        s0.xy*=s0.xy;s0.xy*=s0.xy;s0.xy*=s0.xy;
        // Above the volume there is nothing but open sky.
        const bool above=g.z>top.z+1;
        slab0=above?float4(1,0,0,0):s0;slab1=above?float4(1,1,1,1):s1;
    }
}
float2 CoverReach(float3 world){
    float4 s0,s1;CoverReach8(world,s0,s1);
    return s0.xy;
}
struct WeatherCoverData {
    float3 cover;        // x = skyOpen, y = openAir, z = traffic
    float wallProx;      // 0..1 3D solid-wall proximity
    float cornerConc;    // 0..1 3D concave inner-corner pocket
    float skyHemisphere; // 0..1 mean 4-bearing slant sky (roof ~0.95 vs courtyard ~0.2-0.6)
    float windSlant;     // 0..1 slant sky along oncoming coverWind.xy
    float roofClearance; // world units to overhead roof (0 if open sky)
};
WeatherCoverData WeatherCoverFull(float3 world,float3 normal,float lee=1){
    WeatherCoverData d;
    d.cover=float3(1,0,0);d.wallProx=0;d.cornerConc=0;
    d.skyHemisphere=1;d.windSlant=1;d.roofClearance=0;
    // KEEP THIS FLAT: one exit, and no `if` inside another here. With the wind's step written as an `if`
    // on `openAir` inside `if(coverLow.w>.5)`, any caller that itself stood in a branch sent the HLSL
    // compiler (d3dcompiler_47) round in circles until its thread's stack was gone, whatever its size,
    // and CS2 went with it (2026-12-26). Without a cover volume CoverReach8 answers 0 and 1, which
    // leaves every line below without effect, so no test for it is needed.
    [branch]if(shelterInfo.x>0){
        float up=saturate(normal.z);
        float slope=sqrt(saturate(1-up*up))/max(up,.35);
        float3 q=world+normal*(6*(1-up));
        float sky=SkyOpenEx(q,up>.35?slope:0,d.roofClearance);
        float lean=saturate(coverWind.w),blown=smoothstep(.1,.55,lean)*lee;
        float3 half=.5/max(coverScale.xyz,1e-4);
        float3 at=world+normal*half.x+float3(0,0,half.z);
        // Three places in the volume: here, close to the wall, and upwind.
        // Close to the wall: a half-voxel probe off a wall's normal is held against one 4 units out, so
        // doorway jambs and thin partition walls never bleed street snow indoors.
        float4 here0,here1,near0,near1,wind0,wind1;
        CoverReach8(at,here0,here1);
        CoverReach8(world+normal*4.+float3(0,0,4.),near0,near1);
        CoverReach8(at+float3(coverWind.xy,0)*(lean*72.),wind0,wind1);
        float openAir=abs(normal.z)<.7?min(lerp(near0.x,here0.x,.5),near0.x*2.5):here0.x;
        openAir=lerp(openAir,min(wind0.x,openAir*4+.02),openAir>.002&&openAir<.995?blown:0);
        d.wallProx=here0.z;
        d.cornerConc=here0.w;
        d.skyHemisphere=.25*(here1.x+here1.y+here1.z+here1.w);
        float2 wd=normalize(coverWind.xy+float2(1e-5,0));
        float wSlant=(max(wd.y,0.)*here1.x+max(wd.x,0.)*here1.y+max(-wd.y,0.)*here1.z+max(-wd.x,0.)*here1.w)
                    /max(abs(wd.x)+abs(wd.y),1e-4);
        d.windSlant=saturate(wSlant);
        sky*=lerp(1.,d.windSlant,blown);
        d.cover=float3(sky,openAir,here0.y);
    }
    return d;
}
float3 WeatherCover(float3 world,float3 normal,float lee=1){
    return WeatherCoverFull(world,normal,lee).cover;
}
// Rain wets what it lands on and a little further: water runs, splashes and is walked in.
float WetReach(float3 cover){return max(cover.x,smoothstep(.03,.3,cover.y));}
)HLSL"
R"HLSL(
float CompareMapSoftware(float3 ndc,float2 uv,int slice,bool sun,float bias,bool nearSun,bool closeSun,bool detailSun,bool viewmodel) {
    int resolution=(int)(sun?shadowInfo.w:shadowInfo.z);
    float2 texel=uv*resolution-.5;int2 base=(int2)floor(texel);float2 blend=frac(texel);
    float result=0;
    [loop]for(int tap=0;tap<4;++tap){
        int x=tap&1,y=tap>>1;
        int2 q=clamp(base+int2(x,y),0,resolution-1);
        float d=ShadowDepth(q,slice,sun,nearSun,closeSun,detailSun,viewmodel);
        result+=(ndc.z<=d+bias?1:0)*(x?blend.x:1-blend.x)*(y?blend.y:1-blend.y);
    }
    return result;
}
float CompareMapBias(float4 clip,int slice,bool sun,float bias,bool nearSun=false,bool closeSun=false,bool detailSun=false,bool viewmodel=false) {
    float result=1;
    bool vmSkip=viewmodel&&(sun?viewmodelShadowInfo.x:viewmodelShadowInfo.y)<.5;
    float3 ndc=clip.xyz/(clip.w>0?clip.w:1);
    float2 uv=ndc.xy*float2(.5,-.5)+.5;
    bool inside=!vmSkip&&clip.w>0&&all(uv>=0)&&all(uv<=1)&&ndc.z>=0&&ndc.z<=1;
    [branch]if(inside){
#ifdef DEPTH_MS
        // EnvironmentShaders passes bind s11 (shelterCmpSampler, LESS_EQUAL CLAMP); use hardware
        // bilinear PCF on unsplit frames and fall back to the 4-tap software loop only for split viewmodels.
        [branch]if(!viewmodel&&(sun?viewmodelShadowInfo.x:viewmodelShadowInfo.y)<=.5){
            float cmp=ndc.z-bias;
            if(!sun)result=localShadowTexture.SampleCmpLevelZero(shelterCmpSampler,float3(uv,slice),cmp);
            else if(detailSun)result=detailSunShadowTexture.SampleCmpLevelZero(shelterCmpSampler,uv,cmp);
            else if(closeSun)result=closeSunShadowTexture.SampleCmpLevelZero(shelterCmpSampler,uv,cmp);
            else if(nearSun)result=nearSunShadowTexture.SampleCmpLevelZero(shelterCmpSampler,uv,cmp);
            else result=sunShadowTexture.SampleCmpLevelZero(shelterCmpSampler,uv,cmp);
        }else{
            result=CompareMapSoftware(ndc,uv,slice,sun,bias,nearSun,closeSun,detailSun,viewmodel);
        }
#else
        result=CompareMapSoftware(ndc,uv,slice,sun,bias,nearSun,closeSun,detailSun,viewmodel);
#endif
    }
    return result;
}
float CompareMap(float4 clip,int slice,bool sun,bool viewmodel=false) { return CompareMapBias(clip,slice,sun,.000005,false,false,false,viewmodel); }
float WorldSunShadow(float3 p) {
    float res=1;
    [branch]if(shadowInfo.x>=.5)res=CompareMap(mul(sunShadowMatrix,float4(p,1)),0,true);
    return res;
}
// Hardware 2x2 PCF comparison for unsplit sun cascades in surface/coating shaders (where s11 is
// bound). Split viewmodel frames fall back to the 4-tap software loop to preserve exact min(env, actors).
float CompareSunFast(float4 clip,float bias,bool nearSun,bool closeSun,bool detailSun,bool viewmodel){
    return CompareMapBias(clip,0,true,bias,nearSun,closeSun,detailSun,viewmodel);
}
// Surface receivers use a compact filtered comparison with a slope-scaled depth allowance.
// Fog and GI deliberately keep the full-map lookup so their cached radiance is camera-independent.
float SurfaceSunShadow(float3 p,float3 n,float4x4 lightProjection,bool nearSun,bool closeSun=false,bool detailSun=false,bool viewmodel=false) {
    float resolution=max(shadowInfo.w,1);
    float texelWorld=2/max(length(lightProjection[0].xyz)*resolution,1e-6);
    float depthPerUnit=length(lightProjection[2].xyz);
    float3 away=normalize(lightProjection[2].xyz); // from the sun into the scene
    float facing=saturate(dot(n,-away));
    float slope=min(sqrt(max(0,1-facing*facing))/max(facing,.15),6);
    // One bilinear comparison preserves coverage at the edge without a broad blur disc.
    // The near map has a half-unit footprint; bias scales with that footprint too.
    p+=n*texelWorld*.5;
    float bias=(texelWorld*slope+texelWorld*.25)*depthPerUnit+.000005;
    float4 clip=mul(lightProjection,float4(p,1));
    // Keep sun shadow softness consistent in world space across cascades (so close cascades are
    // not razor-sharp while coarse cascades are blurry), clamped in texels to avoid aliasing.
    // Filter radius 0 is one comparison, unshifted. (The same loop, once round: a second written-out
    // comparison for it nearly doubled every program that asks for the sun's shadow.)
    const int taps=sunFilterInfo.x>0?12:1;
    float worldSoft=sunFilterInfo.x*.45;
    float radius=taps>1?clamp(worldSoft/max(texelWorld,1e-4),.85,4.5):0;
    float lit=0;
    // [loop], not [unroll]: each tap expands to CompareMapBias's own unrolled 2x2, and
    // WorldSunShadowSoft can call this for two cascades, so unrolling twelve taps multiplies into
    // hundreds of inlined fetches and the compiler gives up on whole entry points.
    [loop]for(int i=0;i<taps;++i){
        float4 shifted=clip;
        shifted.xy+=kSoftTaps[i]*(radius/resolution)*float2(2,-2)*clip.w;
        lit+=CompareSunFast(shifted,bias,nearSun,closeSun,detailSun,viewmodel);
    }
    return lit/taps;
}
float SunRegionWeight(float3 p,float4x4 projection,float available,float start) {
    float3 clip=mul(projection,float4(p,1)).xyz;
    bool ok=available>=.5&&clip.z>=0&&clip.z<=1;
    return ok?1-smoothstep(start,.98,max(abs(clip.x),abs(clip.y))):0;
}
// Which cascade a point's shadow lookup lands in, and whether one covers it at all. Returns the
// finest tier that claims the point: 1 close, 2 detail, 3 middle, 4 outer, 0 none. A 0 is the
// interesting answer -- it means no cascade projects this surface, so it can never be shadowed
// however good the caster geometry is.
int SunCascadeAt(float3 p) {
    if(shadowInfo.x<.5)return 0;
    if(SunRegionWeight(p,closeSunShadowMatrix,closeSunShadowInfo.x,.8)>0)return 1;
    if(SunRegionWeight(p,detailSunShadowMatrix,detailSunShadowInfo.x,.75)>0)return 2;
    if(SunRegionWeight(p,nearSunShadowMatrix,nearSunShadowInfo.x,.85)>0)return 3;
    // The outer tier has no region weight of its own: it is the fallback the others blend to,
    // so it covers a point exactly when the point projects inside its clip volume.
    float3 clip=mul(sunShadowMatrix,float4(p,1)).xyz;
    if(clip.z<0||clip.z>1)return 0;
    return max(abs(clip.x),abs(clip.y))<=1?4:0;
}
float WorldSunShadowSoft(float3 p,float3 n,bool viewmodel=false) {
    float accum=1;
    [branch]if(shadowInfo.x>=.5){
        // Select finest first. Only blend two adjacent levels at a boundary; don't sample
        // every wider map for the common interior case. The bridge avoids a 16:1 detail cliff.
        accum=0;
        float rem=1;
        [loop]for(int c=0;c<4;++c){
            float4x4 m=c==0?closeSunShadowMatrix:c==1?detailSunShadowMatrix:c==2?nearSunShadowMatrix:sunShadowMatrix;
            float w=c==3?1:SunRegionWeight(p,m,c==0?closeSunShadowInfo.x:c==1?detailSunShadowInfo.x:nearSunShadowInfo.x,c==0?.8:c==1?.75:.85);
            [branch]if(w>0){
                float vis=SurfaceSunShadow(p,n,m,c<3,c==0,c==1,viewmodel);
                accum+=rem*w*vis;
                rem*=1-w;
                if(rem<=0)break;
            }
        }
    }
    return accum;
}
// THE CHEAP SUN LOOKUP for coatings: the finest cascade that covers the point, one bilinear
// comparison, no disc filter and no cross-cascade blend. The soft version is up to ~96 loads and the
// coating pass runs per MSAA sample on every wet or snowy pixel, which made wetness cost more than
// the rest of the environment together. A wet highlight or a snow tint does not show a penumbra.
float WorldSunShadowQuick(float3 p,float3 n,bool viewmodel=false) {
    if(shadowInfo.x<.5)return 1;
    bool close=SunRegionWeight(p,closeSunShadowMatrix,closeSunShadowInfo.x,.8)>0;
    bool detail=!close&&SunRegionWeight(p,detailSunShadowMatrix,detailSunShadowInfo.x,.75)>0;
    bool nearSun=!close&&!detail&&SunRegionWeight(p,nearSunShadowMatrix,nearSunShadowInfo.x,.85)>0;
    float4x4 m=close?closeSunShadowMatrix:detail?detailSunShadowMatrix:nearSun?nearSunShadowMatrix:sunShadowMatrix;
    float resolution=max(shadowInfo.w,1);
    float texelWorld=2/max(length(m[0].xyz)*resolution,1e-6);
    float3 away=normalize(m[2].xyz);
    float facing=saturate(dot(n,-away));
    float slope=min(sqrt(max(0,1-facing*facing))/max(facing,.15),6);
    p+=n*texelWorld*.5;
    float bias=(texelWorld*slope+texelWorld*.25)*length(m[2].xyz)+.000005;
    return CompareSunFast(mul(m,float4(p,1)),bias,close||detail||nearSun,close,detail,viewmodel);
}
// Fixed light-space disk taps: no screen-space noise or camera-dependent history.
float SoftLocalShadow(float4 clip,int slice,float sourceRadius,float range,bool viewmodel=false) {
    float outVis=1;
    float3 ndc=clip.xyz/(clip.w>0?clip.w:1);float2 uv=ndc.xy*float2(.5,-.5)+.5;
    bool valid=!(viewmodel&&viewmodelShadowInfo.y<.5)&&clip.w>0&&all(uv>=0)&&all(uv<=1)&&ndc.z>=0&&ndc.z<=1;
    [branch]if(valid){
        int taps=1;float radius=0;bool doFilter=true;
        [branch]if(sourceRadius>0){
            float resolution=shadowInfo.z;
            float4x4 m=localShadowMatrix[slice];
            float projectionScale=length(m[0].xyz);
            float searchRadius=clamp(sourceRadius*projectionScale*.5/max(clip.w,1),1/resolution,32/resolution);
            float blockers=0,blockerDistance=0;
            [loop]for(int j=0;j<16;++j){
                float angle=j*2.39996323;float2 tap=float2(cos(angle),sin(angle))*sqrt((j+.5)/16.);
                int2 q=clamp((int2)((uv+tap*searchRadius)*resolution),0,(int)resolution-1);
                float d=ShadowDepth(q,slice,false,false,false,false,viewmodel);
                bool hit=d<ndc.z-.000005;
                blockerDistance+=hit?range/max(.0001,range-d*(range-1)):0;
                blockers+=hit?1:0;
            }
            if(blockers>0){
                blockerDistance/=blockers;
                float penumbra=sourceRadius*max(0,clip.w-blockerDistance)/max(blockerDistance,1);
                radius=clamp(penumbra*projectionScale*.5/max(clip.w,1),.5/resolution,32/resolution);
                taps=16;
            }else doFilter=false;
        }
        [branch]if(doFilter){
            float visibility=0;
            [loop]for(int k=0;k<taps;++k){
                float angle=k*2.39996323;float2 tap=float2(cos(angle),sin(angle))*sqrt((k+.5)/16.);
                float4 shifted=clip;shifted.xy+=tap*radius*float2(2,-2)*clip.w;
                visibility+=CompareMap(shifted,slice,false,viewmodel);
            }
            outVis=visibility/taps;
        }
    }
    return outVis;
}
float WorldLightShadowSample(int light,float3 p,int sample,bool viewmodel=false) {
    float res=1;
    int slice=(int)lightShadowInfo[light].x;
    [branch]if(shadowInfo.z>=1&&slice>=0){
        float3 delta=p-StudioPosition(light,sample);
        p-=normalize(delta+float3(1e-8,0,0))*shadowInfo.y;
        if(lightShadowInfo[light].y>1.5)slice+=sample;
        else if(lightShadowInfo[light].y>.5){
            float3 a=abs(delta);
            slice+=a.x>=a.y&&a.x>=a.z?(delta.x>=0?0:1):a.y>=a.z?(delta.y>=0?2:3):(delta.z>=0?4:5);
        }
        res=SoftLocalShadow(mul(localShadowMatrix[slice],float4(p,1)),slice,lightShadowInfo[light].z,lightShadowInfo[light].w,viewmodel);
    }
    return res;
}
float WorldLightShadow(int light,float3 p,bool viewmodel=false) {
    float visibility=0;int count=StudioSamples(light);
    [loop]for(int sample=0;sample<count;++sample)visibility+=WorldLightShadowSample(light,p,sample,viewmodel);
    return visibility/count;
}
)HLSL"
