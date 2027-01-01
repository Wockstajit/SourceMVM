#pragma once
namespace Filmmaker::Environment {
inline constexpr char kGiShader[]=R"HLSL(
cbuffer GiBuild:register(b0) {
    float4 gridLowSize;
    float4 gridInfo; // resolution, cell size, light count, sun enabled
    float4 sunDirection, sunRadiance;
    float4 lightPositionRange[16],lightColorIntensity[16],lightDirectionCone[16];
    float4 lightRightWidth[16],lightUpHeight[16],lightStudio[16],lightPatternTime[16];
};
cbuffer GiObject:register(b1) { row_major float4x4 model; float4 albedo; };
RWTexture3D<uint> voxelOutput:register(u0);
RWTexture3D<uint> emissionOutput:register(u3);
Texture3D<uint> emissionInput:register(t4);
Texture3D<uint> voxelInput:register(t0);
RWTexture3D<float4> radianceOutput:register(u1);
RWTexture3D<float4> directionOutput:register(u2);
)HLSL"
#include "EnvironmentStudioShaders.h"
#include "EnvironmentShadowShaders.h"
R"HLSL(
)HLSL"
#include "EnvironmentGiVoxelShaders.h"
R"HLSL(
float VoxelVisibility(float3 start,float3 end) {
    float3 delta=end-start;float extent=length(delta);float3 ray=delta/max(extent,1e-5);
    float vis=0;
    // Half-cell steps cover diagonal blockers. Outside the prepared volume the result is unknown.
    [loop]for(int i=2;i<448;++i){
        float distance=i*gridInfo.y*.5;
        if(distance>=extent){vis=1;break;}
        int3 cell=(int3)floor((start+ray*distance-gridLowSize.xyz)/gridInfo.y);
        if(any((uint3)cell>=(uint)gridInfo.x)){vis=1;break;}
        if(voxelInput.Load(int4(cell,0))!=0){vis=0;break;}
    }
    return vis;
}
[numthreads(4,4,4)]
void InjectCS(uint3 cell:SV_DispatchThreadID) {
    uint v=voxelInput.Load(int4(cell,0));
    if(v==0){radianceOutput[cell]=0;directionOutput[cell]=0;return;}
    float3 n=float3(v&63,(v>>6)&63,(v>>12)&63)/63*2-1;n=normalize(n);
    float3 color=float3((v>>18)&15,(v>>22)&15,(v>>26)&15)/15;
    float3 p=gridLowSize.xyz+(cell+.5)*gridInfo.y;
    float3 energy=0,bestNormal=0;float strongest=0;
    // Collision meshes can have inconsistent winding. Evaluate the side facing each emitter.
    if(gridInfo.w>.5){
        float sunDot=dot(n,sunDirection.xyz);
        float3 faceN=n*(sunDot>=0?1:-1);
        float3 offset=faceN*gridInfo.y;
        float3 contribution=sunRadiance.rgb*abs(sunDot)*WorldSunShadow(p+offset+sunDirection.xyz*gridInfo.y);
        energy+=contribution;strongest=dot(contribution,float3(.2126,.7152,.0722));bestNormal=faceN;
    }
    int lightCount=(int)gridInfo.z;
    int l=0,sample=0;
    float cachedPattern=0;
    [loop]while(l<lightCount){
        float intensity=lightColorIntensity[l].w;
        if(intensity<=0){++l;sample=0;continue;}
        if(sample==0){
            cachedPattern=StudioPattern(l,p);
            if(cachedPattern<=0){++l;sample=0;continue;}
        }
        int samples=StudioSamples(l);
        float3 lightPos=StudioPosition(l,sample);
        float3 delta=lightPos-p;
        float distance=length(delta);
        float3 dir=delta/max(distance,.001);
        float attenuation=saturate(1-distance/lightPositionRange[l].w);attenuation*=attenuation;
        float cone=lightDirectionCone[l].w;
        if(cone>-1)attenuation*=smoothstep(cone,min(.9999,cone+.12),dot(-dir,lightDirectionCone[l].xyz));
        if(lightStudio[l].x>.5)attenuation*=saturate(dot(-dir,lightDirectionCone[l].xyz));
        attenuation=attenuation*cachedPattern/samples;
        if(attenuation>.001){
            float nd=dot(n,dir);
            float3 faceN=n*(nd>=0?1:-1);
            float3 offset=faceN*gridInfo.y;
            float visibility=lightShadowInfo[l].x>=0?WorldLightShadowSample(l,p+offset,sample):
                VoxelVisibility(p+offset,lightPos);
            float3 contribution=lightColorIntensity[l].rgb*(intensity*attenuation*abs(nd)*visibility);
            energy+=contribution;float strength=dot(contribution,float3(.2126,.7152,.0722));
            if(strength>strongest){strongest=strength;bestNormal=faceN;}
        }
        ++sample;if(sample>=samples){++l;sample=0;}
    }
    uint encodedEmission=emissionInput.Load(int4(cell,0));
    float3 emitted=float3(encodedEmission&255,(encodedEmission>>8)&255,(encodedEmission>>16)&255)/255*((encodedEmission>>24)/255.*16);
    if(dot(emitted,emitted)>0)bestNormal=0; // emission radiates from both sides of the coarse voxel
    radianceOutput[cell]=float4(color*energy+emitted,1);
    directionOutput[cell]=float4(bestNormal,encodedEmission>0?1:0);
}
)HLSL";
}
