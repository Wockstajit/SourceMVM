#pragma once
namespace Filmmaker::Relight {
inline constexpr char ClusterShader[]=R"HLSL(
struct Light {float4 rows[30];};
struct Extent {uint4 xy;uint4 z;};
StructuredBuffer<Light> lights:register(t0);
StructuredBuffer<Extent> extents:register(t1);
// One row per record (RelightLitBoundsMath.h): the box a shadowed lamp's static depth lets it reach.
struct LitBound {float4 low;float4 high;}; // high.w > 0: valid
StructuredBuffer<LitBound> litBounds:register(t2);
RWStructuredBuffer<Extent> outputExtent:register(u0);
RWStructuredBuffer<uint> masks:register(u1);
RWStructuredBuffer<uint4> constants:register(u2);
cbuffer Params:register(b0) {
    uint4 grid; // shift, tilesX, tilesY, slices
    uint4 list; // recordCount, words, tileBase, sliceBase
    float4 depth; // scale, maxSlice, viewport width, viewport height
    uint4 control; // mode, ones base, require world-position projection, occupancy mirror offset
    float4 nearby; // first-person eye (world), reach
    uint4 nearbyList; // first-person list base (0: use the full list)
    float4 reach; // x: radiance cutoff for visible reach (0: authored ranges), y: tight sphere bounds, z: lit bounds bound
}
cbuffer NativeViewport:register(b1) {float4 viewport[21];}
cbuffer NativeView:register(b4) {float4 view[36];}
float3 Project(float3 p) {
    return p.x*view[12].xyw+p.y*view[13].xyw+p.z*view[14].xyw+view[15].xyw;
}
// Mirrors RelightClusterMath.h LightVisibleReach: where the light, at its brightest, falls to
// the cutoff. Never beyond the authored radius.
float VisibleReach(Light light,float radius) {
    float result=radius;
    if(reach.x>0&&radius>0&&isfinite(radius)&&light.rows[8].w>0){
        float peak=max(light.rows[10].x,max(light.rows[10].y,light.rows[10].z));
        float soft=light.rows[8].w;
        if(peak>0&&isfinite(peak*soft)){
            float low=0,high=radius;
            [loop]for(uint i=0;i<24;++i){
                float d=(low+high)*.5;
                float t=saturate(light.rows[9].x+light.rows[9].y*d);
                float c=peak*soft/max(soft,d*d)*(t*t*(3-2*t));
                if(c>reach.x)low=d;else high=d;
            }
            result=high;
        }
    }
    return result;
}
groupshared float3 s_clips[512];
// Clip the convex hull against positive W before projecting. All vertex pairs
// include every true edge, so additional diagonal intersections only enlarge it.
void TileBoundsFromClips(uint clipBase,uint count,inout Extent e) {
    float2 lo=depth.zw,hi=0;bool visible=false,allFinite=true,anyFront=false,anyBack=false;
    const float nearW=1e-4;
    [loop]for(uint i=0;i<count;++i){
        float3 c=s_clips[clipBase+i];
        if(!all(isfinite(c))){allFinite=false;break;}
        if(c.z>=nearW){
            float2 p=clamp((float2(c.x,-c.y)/c.z+1)*depth.zw*.5,0,depth.zw-1);
            lo=min(lo,p);hi=max(hi,p);visible=true;anyFront=true;
        }else anyBack=true;
    }
    if(allFinite){
        [branch]if(anyFront&&anyBack){
            [loop]for(uint pair=0;pair<count;++pair){
                float3 a=s_clips[clipBase+pair];
                bool aFront=a.z>=nearW;
                [loop]for(uint j=pair+1;j<count;++j){
                    float3 b=s_clips[clipBase+j];
                    if(aFront==(b.z>=nearW))continue;
                    float t=(nearW-a.z)/(b.z-a.z);float2 q=a.xy+(b.xy-a.xy)*t;
                    float2 p=clamp((float2(q.x,-q.y)/nearW+1)*depth.zw*.5,0,depth.zw-1);
                    lo=min(lo,p);hi=max(hi,p);visible=true;
                }
            }
        }
        if(!visible){e.xy=uint4(grid.y,0,0,0);e.z.z=0;}
        else{
            uint2 a=(uint2)lo>>grid.x,b=(uint2)hi>>grid.x;
            a=max(a,1)-1;b=min(b+1,grid.yz-1);e.xy=uint4(a.x,b.x,a.y,b.y);e.z.z=0;
        }
    }
}
void TightenSphere(float3 c,float radius,inout Extent e){
    if(reach.y==0)return;
    float3 b=float3(view[12].w,view[13].w,view[14].w);
    float w=dot(b,c)+view[15].w,bb=dot(b,b),rr=radius*radius;
    if(!(w>radius*sqrt(bb)+max(1e-4,abs(w)*1e-4)))return;
    float denominator=w*w-rr*bb;if(!(denominator>0)||!isfinite(denominator))return;
    float2 lo=0,hi=0;bool ok=true;
    [unroll]for(uint axis=0;axis<2;++axis){
        float3 a=float3(view[12][axis],view[13][axis],view[14][axis]);
        float x=dot(a,c)+view[15][axis],aa=dot(a,a),ab=dot(a,b);
        float3 tangent=a*w-b*x;
        float discriminant=rr*(dot(tangent,tangent)-rr*(aa*bb-ab*ab));
        if(!isfinite(discriminant)||discriminant<0)ok=false;
        else{
            float centre=(x*w-rr*ab)/denominator,half=sqrt(discriminant)/denominator;
            float l=centre-half,h=centre+half;
            if(!isfinite(l)||!isfinite(h))ok=false;
            else{
                float pad=1e-4*(1+max(abs(l),abs(h)));
                lo[axis]=l-pad;hi[axis]=h+pad;
            }
        }
    }
    if(ok){
        uint2 a=(uint2)clamp((float2(lo.x,-hi.y)+1)*depth.zw*.5,0,depth.zw-1)>>grid.x;
        uint2 bTile=(uint2)clamp((float2(hi.x,-lo.y)+1)*depth.zw*.5,0,depth.zw-1)>>grid.x;
        a=max(a,1)-1;bTile=min(bTile+1,grid.yz-1);
        e.xy=uint4(max(e.xy.x,a.x),min(e.xy.y,bTile.x),max(e.xy.z,a.y),min(e.xy.w,bTile.y));
    }
}
bool GlassBasis(Light light,out float3 ix,out float3 iy,out float3 iz,out float3 rad) {
    ix=0;iy=0;iz=0;rad=0;
    if(light.rows[8].w!=0||!(light.rows[10].w>0)||any(light.rows[3]!=float4(0,0,0,1)))return false;
    float3 x=light.rows[0].xyz,y=light.rows[1].xyz,z=light.rows[2].xyz;
    float xx=dot(x,x),yy=dot(y,y),zz=dot(z,z);
    float3 yz=cross(y,z),zx=cross(z,x),xy=cross(x,y);float determinant=dot(x,yz);
    if(!isfinite(xx+yy+zz)||min(xx,min(yy,zz))<1e-14||
        !isfinite(light.rows[0].w+light.rows[1].w+light.rows[2].w)||
        abs(determinant)<1e-4*sqrt(xx*yy*zz))return false;
    ix=yz/determinant;iy=zx/determinant;iz=xy/determinant;
    rad=float3(sqrt(xx),sqrt(yy),sqrt(zz));
    return true;
}
float3 GlassCorner(Light light,float3 ix,float3 iy,float3 iz,float3 rad,uint i) {
    float u=((i&1)?1:-1)*(1+rad.x),v=((i&2)?1:-1)*(1+rad.y);
    float w=(i&4)?1+rad.z:-rad.z;
    return ix*(u-light.rows[0].w)+iy*(v-light.rows[1].w)+iz*(w-light.rows[2].w);
}
bool HasGlassHull(Light light) {
    float3 ix,iy,iz,rad;
    if(!GlassBasis(light,ix,iy,iz,rad))return false;
    bool ok=true;
    [loop]for(uint i=0;i<8;++i){
        if(!all(isfinite(GlassCorner(light,ix,iy,iz,rad,i)))){ok=false;break;}
    }
    return ok;
}
)HLSL"
R"HLSL(
[numthreads(64,1,1)] void Bounds(uint3 id:SV_DispatchThreadID,uint3 gtid:SV_GroupThreadID) {
    if(id.x>=list.x)return;
    Extent e;e.xy=uint4(0,grid.y-1,0,grid.z-1);e.z=uint4(0,grid.w-1,1,0);
    Light light=lights[id.x];
    const bool litBoundsEnabled=reach.z!=0;
    // First-person raster coordinates use a different projection/depth interval.
    // Native direct lighting instead projects its world position with rows 12..15
    // when cb4[2].x is set. Only that branch can use these world-light bounds.
    // The separate shifted position used by native probes does not index lights.
    bool viewportSafe=all(viewport[20].xy==0)&&all(viewport[20].zw==depth.zw)&&
        (!control.z||asuint(view[2].x)!=0);
    if(id.x==0) {
        uint mode=viewportSafe?control.x:0;
        // First-person pixels that cannot use tiles read the lights near the eye (Fill).
        uint flat=control.z&&nearbyList.x?nearbyList.x:control.y;
        constants[0]=uint4(mode?list.w:flat,mode==1?list.z:flat,list.y,0);
        constants[1]=constants[2]=0;
        constants[3]=mode==1?uint4(grid.xy,0,0):uint4(31,0,0,0);
        constants[4]=mode?asuint(float4(depth.xy,0,0)):uint4(0,0,0,0);
        constants[5]=asuint(float4(view[12].w,view[13].w,view[14].w,view[15].w));
    }
    uint clipBase=gtid.x*8;
    bool hasHull=false,doTighten=false;
    uint count=8;
    float3 sphereC=0;float sphereR=0;
    if(viewportSafe&&light.rows[20].x>0&&light.rows[8].w>0){
        float3 x=light.rows[0].xyz,y=light.rows[1].xyz,f=light.rows[3].xyz,c=light.rows[8].xyz;
        float near=sqrt(light.rows[8].w),far=near+light.rows[20].y;
        float3 side=x/dot(x,x),up=y/dot(y,y);
        float2 interval=float2(3.402823e38,-3.402823e38);
        [loop]for(uint i=0;i<8;++i){
            float d=(i&4)?far:near;
            float3 clip=Project(c+f*d+side*((i&1)?d:-d)+up*((i&2)?d:-d));
            s_clips[clipBase+i]=clip;
            interval.x=min(interval.x,clip.z);interval.y=max(interval.y,clip.z);
        }
        e.z.xy=(uint2)clamp(floor(interval*depth.x)+float2(-1,1),0,depth.y);
        hasHull=true;
    }
    if(!hasHull&&viewportSafe){
        float3 ix,iy,iz,rad;
        if(GlassBasis(light,ix,iy,iz,rad)){
            float2 interval=float2(3.402823e38,-3.402823e38);bool finite=true,ok=true;
            [loop]for(uint i=0;i<8;++i){
                float3 pt=GlassCorner(light,ix,iy,iz,rad,i);
                if(!all(isfinite(pt))){ok=false;break;}
                float3 clip=Project(pt);
                s_clips[clipBase+i]=clip;
                finite=finite&&all(isfinite(clip));
                interval.x=min(interval.x,clip.z);interval.y=max(interval.y,clip.z);
            }
            if(ok){
                if(finite)e.z.xy=(uint2)clamp(floor(interval*depth.x)+float2(-1,1),0,depth.y);
                hasHull=true;
            }
        }
    }
    if(!hasHull&&viewportSafe&&light.rows[9].y<0&&all(isfinite(light.rows[9].xy))) {
        float r=-light.rows[9].x/light.rows[9].y;
        float3 c=light.rows[8].xyz;
        if(r>=0&&isfinite(r)&&all(isfinite(c))) {
            r=VisibleReach(light,r);
            float3 x=light.rows[0].xyz,y=light.rows[1].xyz,f=light.rows[3].xyz;
            float xx=dot(x,x),yy=dot(y,y),ff=dot(f,f);
            bool cone=light.rows[8].w>0&&isfinite(xx+yy+ff)&&xx>=1e-4&&yy>=1e-4&&abs(ff-1)<=1e-4&&
                abs(dot(x,y))<=1e-4*sqrt(xx*yy)&&abs(dot(x,f))<=1e-4*sqrt(xx)&&abs(dot(y,f))<=1e-4*sqrt(yy)&&
                abs(dot(x,c)+light.rows[0].w)<=.25&&abs(dot(y,c)+light.rows[1].w)<=.25&&abs(dot(f,c)+light.rows[3].w)<=.25;
            float pad=1+r*.001;count=cone?5:8;
            // Lit bounds: the range box cut down to what the lamp's static shadow depth lets it reach.
            float3 boxLow=c-r,boxHigh=c+r;bool lit=false;
            if(litBoundsEnabled&&!cone){LitBound bound=litBounds[id.x];
                if(bound.high.w>0&&all(isfinite(bound.low.xyz))&&all(isfinite(bound.high.xyz))){
                    boxLow=max(boxLow,bound.low.xyz);boxHigh=min(boxHigh,bound.high.xyz);lit=true;}}
            if(lit&&any(boxLow>boxHigh)){ // nothing inside its reach is lit
                e.xy=uint4(grid.y,0,0,0);e.z=uint4(1,0,0,0);
            }else{
                float w=Project(c).z;
                float reachZ=r*length(float3(view[12].w,view[13].w,view[14].w));
                float2 interval=float2(w-reachZ,w+reachZ);
                float2 hullInterval=float2(3.402823e38,-3.402823e38);
                float3 side=x/max(xx,1e-30),up=y/max(yy,1e-30);
                float3 farCenter=c+f*(r+pad);
                float spread=r+3*pad;
                [loop]for(uint vertex=0;vertex<count;++vertex){
                    float3 pt;
                    if(cone){uint corner=vertex-1;
                        pt=vertex==0?c-f*pad:farCenter+side*((corner&1)?spread:-spread)+up*((corner&2)?spread:-spread);
                    }else pt=float3((vertex&1)?boxHigh.x:boxLow.x,(vertex&2)?boxHigh.y:boxLow.y,(vertex&4)?boxHigh.z:boxLow.z);
                    float3 clip=Project(pt);
                    s_clips[clipBase+vertex]=clip;
                    hullInterval.x=min(hullInterval.x,clip.z);hullInterval.y=max(hullInterval.y,clip.z);
                }
                if(cone)interval=hullInterval;
                if(lit&&all(isfinite(hullInterval)))interval=float2(max(interval.x,hullInterval.x),min(interval.y,hullInterval.y));
                if(all(isfinite(interval))) {
                    e.z.xy=(uint2)clamp(floor(interval*depth.x)+float2(-1,1),0,depth.y);
                }
                hasHull=true;doTighten=true;sphereC=c;sphereR=r;
            }
        }
    }
    if(hasHull){
        TileBoundsFromClips(clipBase,count,e);
        if(doTighten)TightenSphere(sphereC,sphereR,e);
    }
    outputExtent[id.x]=e;
}
// Mirrors RelightClusterMath.h FirstPersonLight.
bool FirstPersonLight(Light light) {
    if(light.rows[20].x>0)return true;
    if(light.rows[8].w==0&&light.rows[10].w>0&&HasGlassHull(light))return true;
    if(!(light.rows[9].y<0)||!all(isfinite(light.rows[9].xy)))return true;
    float radius=-light.rows[9].x/light.rows[9].y;
    if(!(radius>=0)||!isfinite(radius))return true;
    float3 delta=light.rows[8].xyz-nearby.xyz;float distance=dot(delta,delta);
    if(!isfinite(distance))return true;
    float maxReach=radius+nearby.w;
    if(distance>maxReach*maxReach)return false;
    radius=VisibleReach(light,radius);
    float visReach=radius+nearby.w;
    return distance<=visReach*visReach;
}
groupshared Extent s_extents[32];
groupshared uint s_fpBits[32];
[numthreads(64,1,1)] void Fill(uint3 id:SV_DispatchThreadID,uint3 gtid:SV_GroupThreadID,uint3 gid:SV_GroupID) {
    uint tiles=grid.y*grid.z;
    uint total=tiles+grid.w;
    if(nearbyList.x&&gid.x==(total>>6)) {
        uint listed=0;
        for(uint word=0;word<list.y;++word) {
            uint record=word*32+gtid.x;
            uint hit=(gtid.x<32&&record<list.x&&FirstPersonLight(lights[record]))?(1u<<gtid.x):0u;
            if(gtid.x<32)s_fpBits[gtid.x]=hit;
            GroupMemoryBarrierWithGroupSync();
            if(gtid.x==0) {
                uint bits=0;
                [loop]for(uint b=0;b<32;++b)bits|=s_fpBits[b];
                masks[nearbyList.x+word]=bits;
                if(bits&&word<32)listed|=1u<<word;
            }
            GroupMemoryBarrierWithGroupSync();
        }
        if(control.w&&gtid.x==0)for(uint w2=0;w2<list.y;++w2)masks[control.w+nearbyList.x+w2]=listed;
    }
    bool active=id.x<total;
    bool tile=id.x<tiles;
    uint x=id.x%grid.y,y=id.x/grid.y,z=id.x-tiles;
    uint base=tile?list.z+id.x*list.y:list.w+z*list.y;
    uint occupied=0;
    for(uint word=0;word<list.y;++word) {
        uint count=min(32u,list.x>word*32?list.x-word*32:0u);
        if(gtid.x<count)s_extents[gtid.x]=extents[word*32+gtid.x];
        GroupMemoryBarrierWithGroupSync();
        if(active) {
            uint bits=0;
            [loop]for(uint bit=0;bit<count;++bit) {
                Extent e=s_extents[bit];
                bool inside=tile?(e.z.z!=0||(x>=e.xy.x&&x<=e.xy.y&&y>=e.xy.z&&y<=e.xy.w)):(z>=e.z.x&&z<=e.z.y);
                if(inside)bits|=1u<<bit;
            }
            masks[base+word]=bits;
            if(bits&&word<32)occupied|=1u<<word;
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if(active&&control.w)for(uint w3=0;w3<list.y;++w3)masks[control.w+base+w3]=occupied;
}
)HLSL";
}
