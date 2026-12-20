#pragma once
namespace Filmmaker::Environment {
inline constexpr char NativeSmokeLightingShader[]=R"HLSL(
struct Light {float4 rows[30];};
StructuredBuffer<Light> lights:register(t120);
Texture2D<float> shadowAtlas:register(t121);
Texture3D<float4> irradiance:register(t122);
SamplerState volumeSampler:register(s14);
SamplerComparisonState shadowSampler:register(s15);
cbuffer SmokeLighting:register(b12){uint lightCount;float shadowBias;float2 reserved;}
cbuffer SmokeProbes:register(b13){float4 probe[8];}
float3 main(float3 world:TEXCOORD0,float3 normal:TEXCOORD1):SV_Target {
    float3 n=normalize(normal+float3(0,0,.00001));
    float3 uv=world*probe[0].xyz+probe[1].xyz;
    uv=clamp(uv,probe[2].xyz,probe[3].xyz);
    uv=uv*probe[6].xyz+probe[7].xyz;uv.z/=6;
    // Multiple scattering is less directional than an opaque surface. Blend the
    // six directional bands so voxel-gradient changes cannot split a puff.
    float3 weights=.25+.25*n*n;
    float3 ambient=irradiance.SampleLevel(volumeSampler,uv+float3(0,0,n.x<0?.5:0),0).rgb*weights.x;
    ambient+=irradiance.SampleLevel(volumeSampler,uv+float3(0,0,n.y<0?4./6:1./6),0).rgb*weights.y;
    ambient+=irradiance.SampleLevel(volumeSampler,uv+float3(0,0,n.z<0?5./6:2./6),0).rgb*weights.z;
    float3 result=ambient*probe[4].xyz;
    [loop]for(uint i=0;i<lightCount;++i){
        Light light=lights[i];float4 p=float4(world,1);
        float4 clip=float4(dot(light.rows[0],p),dot(light.rows[1],p),dot(light.rows[2],p),dot(light.rows[3],p));
        if(clip.w<=0)continue;clip.xyz/=clip.w;
        if(any(abs(clip.xy)>1)||clip.z<0||clip.z>1)continue;
        float4 source=light.rows[8];bool local=source.w>0;
        float3 delta=local?source.xyz-world:source.xyz;
        float distanceSquared=max(dot(delta,delta),.0001),distance=sqrt(distanceSquared);
        float falloff=local?source.w/max(source.w,distanceSquared):1;
        float curve=saturate(light.rows[9].x+light.rows[9].y*distance);curve=curve*curve*(3-2*curve);
        if(curve<=0)continue;
        if(light.rows[9].z>0)curve*=smoothstep(0,1,clip.z*light.rows[9].z);
        if(light.rows[9].w>0)curve*=smoothstep(0,1,(1-clip.z)*light.rows[9].w);
        if(local&&light.rows[12].y!=0){
            float4 q=light.rows[11];
            float3 forward=float3(1-2*(q.y*q.y+q.z*q.z),2*(q.x*q.y+q.w*q.z),2*(q.x*q.z-q.w*q.y));
            float3 axis=float3(2*(q.x*q.y-q.w*q.z),1-2*(q.x*q.x+q.z*q.z),2*(q.y*q.z+q.w*q.x));
            float halfLength=light.rows[12].z;
            float3 closest=delta-axis*clamp(dot(delta,axis),-halfLength,halfLength);
            curve*=saturate(light.rows[12].x+light.rows[12].y*dot(forward,closest*rsqrt(max(dot(closest,closest),1e-5))));
        }
        if(light.rows[20].x>0){
            float2 edge=light.rows[14].xy,a=abs(clip.xy);float roundness=light.rows[14].z;
            if(roundness<=0)curve*=smoothstep(0,1,saturate((1-a.x)/max(1-edge.x,1e-6)))*smoothstep(0,1,saturate((1-a.y)/max(1-edge.y,1e-6)));
            else{
                float power=2/roundness,exponent=-.5*roundness;
                float inside=edge.x*edge.y*pow(max(pow(edge.y*a.x,power)+pow(edge.x*a.y,power),1e-30),exponent);
                float outside=pow(max(pow(a.x,power)+pow(a.y,power),1e-30),exponent);
                curve*=inside<outside?smoothstep(0,1,saturate((1-outside)/(inside-outside))):float(outside>1);
            }
        }
        // Match native cube-face energy normalization in overlapping omni-light face wedges.
        if(light.rows[21].w==-12346){
            float3 axis=abs(float3(clip.xy*1.111111111,1));axis/=max(axis.x,max(axis.y,axis.z));
            float3 w=smoothstep(.9,1,axis);curve*=w.z/max(dot(w,float3(1,1,1)),1e-6);
        }
        if(curve<=0)continue;
        float visibility=1;
        if(light.rows[16].y>0){
            float2 atlas=clip.xy*light.rows[13].zw+light.rows[13].xy;
            uint width,height;shadowAtlas.GetDimensions(width,height);
            float2 t1=5.5/float2(width,height),t2=12.5/float2(width,height);
            // Wide volumetric shadow filter (explicit taps: no indexable temps for NativeSmokeProgram).
            // Blurs the shadow edge wider than a coarse raymarch step to remove vertical cuts/slabs.
            // Local lamps behind solid walls must go fully to 0 so indoor lights do not glow through
            // walls onto night smokes; sunlight/moonlight keeps a tiny multi-scatter wrap.
            float z=clip.z-shadowBias;
            float vis=shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas,z)*2.0
                +(shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(1,0)*t1,z)
                 +shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(-.5,.866)*t1,z)
                 +shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(-.5,-.866)*t1,z)
                 +shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(0,1)*t1,z)
                 +shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(.866,-.5)*t1,z)
                 +shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(-.866,-.5)*t1,z))*1.2
                +(shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(.707,.707)*t2,z)
                 +shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(-.707,.707)*t2,z)
                 +shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(-.707,-.707)*t2,z)
                 +shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(.707,-.707)*t2,z)
                 +shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(1,0)*t2,z)
                 +shadowAtlas.SampleCmpLevelZero(shadowSampler,atlas+float2(-1,0)*t2,z))*.75;
            float v=vis/13.7;
            float soft=v*v*(3.-2.*v);
            visibility=local?soft:lerp(.04,1.,soft);
        }
        // Smoke scatters into the camera on both sides of its density gradient.
        float phase=.35+.65*saturate(dot(n,delta/distance));
        result+=light.rows[10].rgb*(falloff*curve*visibility*phase);
    }
    return max(result,0);
}
)HLSL";
}
