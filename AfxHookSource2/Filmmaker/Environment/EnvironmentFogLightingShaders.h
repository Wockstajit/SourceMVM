R"HLSL(
StructuredBuffer<float4> fogLampRows : register(t58);
StructuredBuffer<uint> fogLampCells : register(t59);
StructuredBuffer<float4> fogEffectRows : register(t60);

struct FogLights { float4 origin; uint4 grid; uint effects; };
FogLights ReadFogLights() {
    FogLights lights;
    lights.origin=0;lights.grid=0;lights.effects=(uint)climateClock.w;
    [branch]if(climateClock.z>.5) {
        lights.origin=fogLampRows[0];
        lights.grid=(uint4)fogLampRows[1];
    }
    return lights;
}
float4 FogLampRow(uint index,bool effect) {
    [branch]if(effect)return fogEffectRows[index];
    return fogLampRows[index];
}

// Intersect a ray step with the authored fixture frustum in homogeneous coordinates.
bool ClipFogBeam(float a,float b,inout float first,inout float last) {
    if(a<0&&b<0)return false;
    if(a<0)first=max(first,a/(a-b));
    if(b<0)last=min(last,a/(a-b));
    return first<last;
}

float3 FogLampScatter(uint base,bool effect,float3 middle,float3 ray,float stepLength,bool alyx,float gain) {
    float4 at=FogLampRow(base,effect),color=FogLampRow(base+1,effect);
    float4 a=FogLampRow(base+2,effect),b=FogLampRow(base+3,effect);
    float3 delta=at.xyz-middle;
    float halfStep=stepLength*.5,along=dot(delta,ray);
    float3 closest=delta-ray*clamp(along,-halfStep,halfStep);
    if(dot(closest,closest)>=b.w*b.w)return 0;
    float3 toward;
    float attenuation;
    if(color.w>.5) {
        float4 r0=FogLampRow(base+4,effect),r1=FogLampRow(base+5,effect);
        float4 r2=FogLampRow(base+6,effect),r3=FogLampRow(base+7,effect);
        float4 p=float4(middle,1);
        float4 clip=float4(dot(r0,p),dot(r1,p),dot(r2,p),dot(r3,p));
        float4 depth=float4(dot(r0.xyz,ray),dot(r1.xyz,ray),dot(r2.xyz,ray),dot(r3.xyz,ray))*halfStep;
        float4 lo=clip-depth,hi=clip+depth;
        float first=0,last=1;
        if(!ClipFogBeam(lo.w+lo.x,hi.w+hi.x,first,last)||!ClipFogBeam(lo.w-lo.x,hi.w-hi.x,first,last)||
           !ClipFogBeam(lo.w+lo.y,hi.w+hi.y,first,last)||!ClipFogBeam(lo.w-lo.y,hi.w-hi.y,first,last)||
           !ClipFogBeam(lo.z,hi.z,first,last)||!ClipFogBeam(lo.w-lo.z,hi.w-hi.z,first,last))return 0;
        float fraction=(first+last)*.5;
        clip=lerp(lo,hi,fraction);
        if(clip.w<=0)return 0;
        float3 ndc=clip.xyz/clip.w;
        float2 edge=smoothstep(0,1,(1-abs(ndc.xy))/max(1-b.yz,1e-6));
        attenuation=edge.x*edge.y*(last-first);
        if(a.w>0)attenuation*=smoothstep(0,1,ndc.z*a.w);
        if(b.x>0)attenuation*=smoothstep(0,1,(1-ndc.z)*b.x);
        toward=a.xyz;
        if(at.w>0) {
            delta=a.xyz-(middle+ray*((fraction-.5)*stepLength));
            float d2=max(dot(delta,delta),1e-5);
            toward=delta*rsqrt(d2);
            attenuation*=at.w/max(at.w,d2);
        }
    } else {
        // Integrate the bounded inverse-square core along the step. Looking past a tiny
        // candle must give the same contribution even if neither end samples the bulb.
        float3 offAxis=delta-ray*along;
        float perpendicular=dot(offAxis,offAxis);
        float span=sqrt(max(0,b.w*b.w-perpendicular));
        float first=max(-halfStep-along,-span),last=min(halfStep-along,span);
        if(last<=first)return 0;
        float core=sqrt(max(perpendicular+at.w,1e-5));
        attenuation=at.w*(atan(last/core)-atan(first/core))/(core*stepLength);
        // Use the centre of the light integral for the range window and angular phase.
        float sampleT=core*tan((atan(first/core)+atan(last/core))*.5);
        float3 towardOffset=offAxis-ray*sampleT;
        float d=sqrt(max(dot(towardOffset,towardOffset),1e-5));
        toward=towardOffset/d;
        attenuation*=smoothstep(0,1,b.x+a.w*d);
        if(b.z!=0)attenuation*=saturate(b.y+b.z*dot(a.xyz,toward));
    }
    float phase=alyx?AlyxPhase(dot(ray,toward))*.20:Phase(dot(ray,toward))*.12;
    return color.rgb*(attenuation*phase*gain);
}

float3 FogLocalScatter(FogLights lights,float3 middle,float3 ray,float stepLength,bool alyx,float gain) {
    float3 light=0;
    uint lampBegin=0,lampCount=0;
    float3 index=floor((middle-lights.origin.xyz)*lights.origin.w);
    [branch]if(lights.grid.w>0&&all(index>=0)&&all(index<float3(lights.grid.xyz))) {
        uint3 cell=(uint3)index;
        uint i=(cell.z*lights.grid.y+cell.y)*lights.grid.x+cell.x;
        lampBegin=fogLampCells[i];
        lampCount=fogLampCells[i+1]-lampBegin;
    }
    // Single loop over lamps + effects so FXC inlines FogLampScatter once per march instead of twice.
    uint total=lampCount+lights.effects;
    [loop]for(uint n=0;n<total;++n){
        bool effect=n>=lampCount;
        uint base=effect?8*(n-lampCount):2+8*fogLampCells[lights.grid.w+lampBegin+n];
        light+=FogLampScatter(base,effect,middle,ray,stepLength,alyx,gain);
    }
    return light;
}

struct HeightFogIntervals { float enter,split,end; int detailed,tail; };
HeightFogIntervals HeightFogSpan(float distance,float3 ray,int steps,bool alyx) {
    HeightFogIntervals s;
    s.enter=min(distance,CL_fogStart);s.end=distance;
    if(CL_localFogRadius>0) {
        float3 offset=camera.xyz-float3(CL_fogX,CL_fogY,CL_fogZ);
        float along=dot(offset,ray),disc=along*along-dot(offset,offset)+CL_localFogRadius*CL_localFogRadius;
        if(disc>0) {
            float root=sqrt(disc);
            s.enter=max(s.enter,-along-root);
            s.end=min(s.end,-along+root);
        }else s.end=s.enter;
    }
    s.split=CL_localFogRadius>0?s.end:min(s.end,CL_fogStart+(alyx?max(800.,CL_fogRange):CL_fogRange));
    s.detailed=s.split>s.enter?steps:0;
    s.tail=min(steps,(int)ceil(max(0.,s.end-s.split)/128.));
    return s;
}
// x = distance at the step's start, y = step length.
float2 HeightFogStep(HeightFogIntervals s,int i,bool alyx) {
    if(i>=s.detailed) {
        float dt=(s.end-s.split)/s.tail;
        return float2(s.split+(i-s.detailed)*dt,dt);
    }
    float a=float(i)/s.detailed,b=float(i+1)/s.detailed;
    if(alyx){a=pow(a,1.35);b=pow(b,1.35);}
    return float2(s.enter+(s.split-s.enter)*a,(s.split-s.enter)*(b-a));
}
)HLSL"
