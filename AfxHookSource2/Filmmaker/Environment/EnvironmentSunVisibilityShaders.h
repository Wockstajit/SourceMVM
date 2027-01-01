#pragma once
namespace Filmmaker::Environment {
// Per-pixel sun visibility with a physically sized penumbra (PCSS).
//
// The engine's own cascade loop filters the sun shadow with one fixed 9-tap kernel, so its
// penumbra has the same width at a contact point and under a ten-metre eave. This pass replaces
// that term (the material samples the result where its screen-space shadow hook would read) with:
//
//   1. a blocker search over the cone the sun disc subtends from the receiver, giving the average
//      distance d from the receiver to whatever shades it;
//   2. a filter whose radius is d * tan(A / 2) for a sun of angular diameter A.
//
// Contact points are therefore sharp and a shadow softens with distance from its caster, as in
// life. Cascade selection and the 12% blend between cascades follow the native loop exactly.
// Everything is deterministic (no temporal noise): a still frame is repeatable.
inline constexpr char SunVisibilityShader[]=R"HLSL(
cbuffer Parameters:register(b0) {
    row_major float4x4 clipToWorld;
    row_major float4x4 cascade[4]; // world -> sun clip (orthographic); z is normalized depth
    float4 rect[4];                // atlas uv = clip.xy * rect.zw + rect.xy (rect.w is negative)
    float4 thresholds;             // per cascade: max(|clip.x|,|clip.y|) below this selects it
    float4 camera;                 // xyz
    float4 viewport;               // origin xy, size zw
    float4 depthInfo;              // viewport depth minimum, span, reversed (1 or 0), levels of the sun summary (0: none)
    float4 sun;                    // x tan(half angle), y normalized depth bias, z tile size in texels, w max search distance
    float4 atlas;                  // width, height, 1/width, 1/height
    float4 searchDisk[24];          // xy fixed unit-disc offset, z radial distance
    float4 filterDisk[32];
}
#if MSAA_SAMPLES > 1
Texture2DMS<float,MSAA_SAMPLES> sourceDepth:register(t0);
#else
Texture2D<float> sourceDepth:register(t0);
#endif
Texture2D<float> atlasDepth:register(t1);
// Nearest and farthest stored depth of blocks of sun-tile texels (EnvironmentShadowPyramid.h): mip m
// texel (x, y) covers atlas texels (x, y) << (m + 2) and the 4 << m beside them, bit-inverted.
Texture2D<uint2> sunSummary:register(t2);
SamplerComparisonState atlasCompare:register(s0);
// Which shortcut answered the last CascadeVisibility call (tests only): 0 none, 1 proven lit,
// 2 sharp contact, 3 proven shadowed.
static uint summaryOutcome=0;
RWTexture2D<float4> result:register(u0);
static const uint kSearchTaps=24;
static const uint kFilterTaps=32;
bool DepthValid(float z) {
    return depthInfo.z>0?z>depthInfo.x+.000001:z<depthInfo.x+depthInfo.y-.000001;
}
bool ReconstructWorld(int2 pixel,float2 sampleOffset,float z,out float3 p) {
    // Match the selected depth sample's location; the pixel centre can lie across a thin edge.
    float2 ndc=(float2(pixel)+.5+sampleOffset-viewport.xy)*(float2(2,-2)/viewport.zw)+float2(-1,1);
    float4 h=mul(clipToWorld,float4(ndc,(z-depthInfo.x)/depthInfo.y,1));
    p=h.xyz/h.w;
    return DepthValid(z)&&abs(h.w)>1e-8&&all(isfinite(p));
}
float ReadSurfaceDepth(int2 pixel,out float farthest,out float2 sampleOffset,out float2 farOffset) {
    sampleOffset=float2(0,0);farOffset=float2(0,0);
    pixel=clamp(pixel,int2(0,0),int2(viewport.zw)-1);
#if MSAA_SAMPLES > 1
    float z=sourceDepth.Load(pixel,0);farthest=z;uint nearestSample=0,farthestSample=0;
    bool rev=depthInfo.z>0;
    [unroll]for(uint s=1;s<MSAA_SAMPLES;++s){
        float v=sourceDepth.Load(pixel,s);
        if(rev?v>z:v<z){z=v;nearestSample=s;}
        if(rev?v<farthest:v>farthest){farthest=v;farthestSample=s;}
    }
    sampleOffset=sourceDepth.GetSamplePosition(nearestSample);
    farOffset=sourceDepth.GetSamplePosition(farthestSample);return z;
#else
    farthest=sourceDepth.Load(int3(pixel,0));return farthest;
#endif
}
float ReadNearestDepthClamped(int2 pixel,out float2 sampleOffset) {
    sampleOffset=float2(0,0);
#if MSAA_SAMPLES > 1
    float z=sourceDepth.Load(pixel,0);uint nearestSample=0;
    bool rev=depthInfo.z>0;
    [unroll]for(uint s=1;s<MSAA_SAMPLES;++s){
        float v=sourceDepth.Load(pixel,s);
        if(rev?v>z:v<z){z=v;nearestSample=s;}
    }
    sampleOffset=sourceDepth.GetSamplePosition(nearestSample);return z;
#else
    return sourceDepth.Load(int3(pixel,0));
#endif
}
float ReadNearestDepthOnly(int2 pixel) {
    pixel=clamp(pixel,int2(0,0),int2(viewport.zw)-1);
#if MSAA_SAMPLES > 1
    float z=sourceDepth.Load(pixel,0);
    bool rev=depthInfo.z>0;
    [unroll]for(uint s=1;s<MSAA_SAMPLES;++s){
        float v=sourceDepth.Load(pixel,s);
        if(rev?v>z:v<z)z=v;
    }
    return z;
#else
    return sourceDepth.Load(int3(pixel,0));
#endif
}
float ReadDepth(int2 pixel,out float farthest) {
    float2 sampleOffset,farOffset;return ReadSurfaceDepth(pixel,farthest,sampleOffset,farOffset);
}
bool SurfacePosition(int2 pixel,out float3 p,out float z,out float farthest) {
    float2 sampleOffset,farOffset;z=ReadSurfaceDepth(pixel,farthest,sampleOffset,farOffset);
    return ReconstructWorld(pixel,sampleOffset,z,p);
}
bool NeighborSurfacePosition(int2 pixel,out float3 p) {
    float2 sampleOffset;
    float z=ReadNearestDepthClamped(clamp(pixel,int2(0,0),int2(viewport.zw)-1),sampleOffset);
    return ReconstructWorld(pixel,sampleOffset,z,p);
}
bool Position(int2 pixel,out float3 p) {
    float2 sampleOffset,farOffset;float farthest;
    float z=ReadSurfaceDepth(pixel,farthest,sampleOffset,farOffset);
    bool ok=ReconstructWorld(pixel,sampleOffset,z,p);
#if MSAA_SAMPLES > 1
    // Clear samples and genuinely separate surfaces still need native per-sample
    // shadows. A sloped plane, however, naturally spans depth within one pixel:
    // rejecting that span made distant ground revert to a sharp fixed filter.
    if(ok){
        float3 farP;
        ok=ReconstructWorld(pixel,farOffset,farthest,farP);
        if(ok&&length(farP-p)>max(.5,length(p-camera.xyz)*.001)){
            static const int2 kGradOff[4]={int2(-1,0),int2(1,0),int2(0,-1),int2(0,1)};
            float zl=0,zr=0,zu=0,zd=0;
            [loop]for(uint g=0;g<4;++g){
                float nz=ReadNearestDepthOnly(pixel+kGradOff[g]);
                if(g==0)zl=nz;else if(g==1)zr=nz;else if(g==2)zu=nz;else zd=nz;
            }
            // Use the smaller gradient on each side, so a silhouette cannot inflate the
            // tolerance with the unrelated background depth.
            // An isolated thin foreground sample has background on both sides. Its
            // opposing slopes must not be mistaken for a continuous receiver plane.
            float span=min(abs(z-zl),abs(zr-z))+min(abs(z-zu),abs(zd-z));
            ok=!((z-zl)*(zr-z)<0)&&!((z-zu)*(zd-z)<0)&&abs(farthest-z)<=span*1.1+1e-7;
        }
    }
#endif
    return ok;
}
// Atlas uv of a cascade's clip position, kept one texel inside the cascade's own tile so a wide
// filter never reads a neighbouring cascade.
float2 AtlasUv(uint i,float2 clipXy) {
    float2 uv=clipXy*rect[i].zw+rect[i].xy;
    float2 reach=abs(rect[i].zw);
    return clamp(uv,rect[i].xy-reach+atlas.zw,rect[i].xy+reach-atlas.zw);
}
// Compare each bilinear texel against the receiver plane at that texel's centre.
// One reference for all four texels requires a slope bias; that bias and the old
// normal offset moved contact receivers through adjacent walls and ledges.
float ReceiverDepth(uint i,float2 uv,int2 texel,float z,float2 gradient,float2 clipPerWorld) {
    float2 offset=((float2(texel)+.5)*atlas.zw-uv)/(rect[i].zw*clipPerWorld);
    return z+dot(offset,gradient);
}
float BlockerDistance(uint i,float2 clipXy,float z,float2 gradient,float2 clipPerWorld,float depthPerUnit) {
    float2 uv=AtlasUv(i,clipXy);int2 texel=int2(uv*atlas.xy);
    float receiver=ReceiverDepth(i,uv,texel,z,gradient,clipPerWorld);
    return (receiver-atlasDepth.Load(int3(texel,0)))/depthPerUnit;
}
float FilterVisibilityFast(float2 uv,float z,float2 gradPerUv,float2 stepZ) {
    float2 pixel=uv*atlas.xy-.5;
    int2 base=int2(floor(pixel));float2 fraction=frac(pixel);
    float r00=z+dot((float2(base)+.5)*atlas.zw-uv,gradPerUv);
    int3 base3=int3(base,0);
    float v00=r00<=atlasDepth.Load(base3)?1:0;
    float v10=(r00+stepZ.x)<=atlasDepth.Load(base3,int2(1,0))?1:0;
    float v01=(r00+stepZ.y)<=atlasDepth.Load(base3,int2(0,1))?1:0;
    float v11=(r00+stepZ.x+stepZ.y)<=atlasDepth.Load(base3,int2(1,1))?1:0;
    return lerp(lerp(v00,v10,fraction.x),lerp(v01,v11,fraction.x),fraction.y);
}
float FilterVisibility(uint i,float2 clipXy,float z,float2 gradient,float2 clipPerWorld) {
    float2 uv=AtlasUv(i,clipXy);
    float2 gradPerUv=gradient/(rect[i].zw*clipPerWorld);
    return FilterVisibilityFast(uv,z,gradPerUv,atlas.zw*gradPerUv);
}
// The closest covered texel in the contact footprint must retain its narrow
// penumbra even if the wider cone also sees a distant roof or another wall.
float ContactVisibilityFast(float2 uv,float z,float2 gradPerUv,float2 stepZ,float invDepthPerUnit,out float distanceWorld) {
    float2 pixel=uv*atlas.xy-.5;
    int2 base=int2(floor(pixel));float2 fraction=frac(pixel);
    float r00=z+dot((float2(base)+.5)*atlas.zw-uv,gradPerUv);
    int3 base3=int3(base,0);
    float d00=r00-atlasDepth.Load(base3);
    float d10=(r00+stepZ.x)-atlasDepth.Load(base3,int2(1,0));
    float d01=(r00+stepZ.y)-atlasDepth.Load(base3,int2(0,1));
    float d11=(r00+stepZ.x+stepZ.y)-atlasDepth.Load(base3,int2(1,1));
    float4 delta=float4(d00,d10,d01,d11);
    float4 covered=delta>0?float4(1,1,1,1):float4(0,0,0,0);
    float4 positive=delta>0?delta:float4(1e30,1e30,1e30,1e30);
    float closest=min(1e30,min(min(positive.x,positive.y),min(positive.z,positive.w)));
    distanceWorld=closest*invDepthPerUnit;
    // Retain opaque contact at the receiver's own texel. Neighbouring blockers
    // contribute their coverage, rather than blackening the entire footprint.
    float centreCovered=fraction.y>=.5?(fraction.x>=.5?covered.w:covered.z):(fraction.x>=.5?covered.y:covered.x);
    return centreCovered>0?0:1-lerp(lerp(covered.x,covered.y,fraction.x),lerp(covered.z,covered.w,fraction.x),fraction.y);
}
float ContactVisibility(uint i,float2 clipXy,float z,float2 gradient,float2 clipPerWorld,float depthPerUnit,out float distanceWorld) {
    float2 uv=AtlasUv(i,clipXy);
    float2 gradPerUv=gradient/(rect[i].zw*clipPerWorld);
    return ContactVisibilityFast(uv,z,gradPerUv,atlas.zw*gradPerUv,1/depthPerUnit,distanceWorld);
}
)HLSL" // One literal holds about 16 KB: the source continues in a second one.
R"HLSL(
// The nearest and farthest stored depth over every atlas texel a tap within `radiusWorld` of the
// receiver can read, and the smallest and largest depth those texels are compared against (the
// receiver plane at their centres, with room for rounding). False when the summary cannot answer:
// a tap would be clamped at the tile edge, or the footprint is wider than a tile.
bool SummaryFootprint(uint i,float2 clipXy,float zr,float2 gradient,float2 clipPerWorld,float radiusWorld,
                      out float nearest,out float farthest,out float lowCompare,out float highCompare) {
    nearest=0;farthest=0;lowCompare=0;highCompare=0;
    float2 scale=rect[i].zw*clipPerWorld,reach=abs(rect[i].zw); // uv per world unit; half a tile in uv
    float2 uv=clipXy*rect[i].zw+rect[i].xy,span=abs(scale)*radiusWorld;
    float2 lowUv=uv-span,highUv=uv+span;
    // Point taps read int(uv * size); bilinear ones floor(uv * size - .5) and the texel after it.
    int2 lo=int2(floor(lowUv*atlas.xy-.5))-1,hi=int2(floor(highUv*atlas.xy-.5))+2;
    int2 tileLow=int2(round((rect[i].xy-reach)*atlas.xy)),tileHigh=int2(round((rect[i].xy+reach)*atlas.xy))-1;
    int extent=max(hi.x-lo.x,hi.y-lo.y)+1;
    uint levels=uint(depthInfo.w);
    uint maxLevel=levels>0?levels-1u:0u;
    uint level=min(extent>4?firstbithigh(uint(extent-1))-1u:0u,maxLevel);
    // AtlasUv would move a tap this close to the tile edge; its compare depth then leaves the plane.
    bool valid=all(isfinite(lowUv))&&all(isfinite(highUv))&&
               !any(lowUv<rect[i].xy-reach+atlas.zw)&&!any(highUv>rect[i].xy+reach-atlas.zw)&&
               !any(lo<tileLow)&&!any(hi>tileHigh)&&(4<<level)>=extent;
    if(valid){
        int shift=int(level)+2;int2 a=lo>>shift,b=hi>>shift;
        int2 c0=min(a,b),c1=min(a+int2(1,1),b);
        uint2 s0=~sunSummary.Load(int3(c0.x,c0.y,int(level)));
        uint2 s1=~sunSummary.Load(int3(c1.x,c0.y,int(level)));
        uint2 s2=~sunSummary.Load(int3(c0.x,c1.y,int(level)));
        uint2 s3=~sunSummary.Load(int3(c1.x,c1.y,int(level)));
        nearest=min(min(asfloat(s0.x),asfloat(s1.x)),min(asfloat(s2.x),asfloat(s3.x)));
        farthest=max(max(asfloat(s0.y),asfloat(s1.y)),max(asfloat(s2.y),asfloat(s3.y)));
        // The plane is linear across the footprint: its extremes are at the corners.
        float2 invScale=1/scale;
        float2 cornerLow=((float2(lo)+.5)*atlas.zw-uv)*invScale,cornerHigh=((float2(hi)+.5)*atlas.zw-uv)*invScale;
        float2 planeLow=min(cornerLow*gradient,cornerHigh*gradient),planeHigh=max(cornerLow*gradient,cornerHigh*gradient);
        // A tap's own uv and reference depth are rounded differently from this bound.
        float2 worldError=4e-7*abs(invScale);
        float margin=1e-6+dot(abs(gradient),worldError)+abs(zr)*4e-7;
        lowCompare=zr+planeLow.x+planeLow.y-margin;highCompare=zr+planeHigh.x+planeHigh.y+margin;
        valid=isfinite(lowCompare)&&isfinite(highCompare);
    }
    return valid;
}
float CascadeVisibility(uint i,float3 p,float3 n) {
    float4x4 m=cascade[i];
    float3 u=m[0].xyz,v=m[1].xyz,w=m[2].xyz;
    float lu=length(u),lv=length(v),depthPerUnit=length(w);
    float3 ud=u/lu,vd=v/lv,wd=w/depthPerUnit; // wd points from the sun into the scene
    float texelWorld=2/(lu*sun.z);
    // The opaque receiver itself blocks sun arriving behind its geometric plane.
    // A positive slope floor on a back face reverses the plane and can look through contact edges.
    // Only clearly back-facing geometry: the normal is rebuilt from depth, and on a surface the sun
    // grazes its sign flips pixel to pixel, which returned black speckle across sunlit walls and
    // steps (report 2026-10-13). The material's own N.L already darkens a surface turning away.
    float resultVis=0;
    if(dot(n,wd)<=.2){
        // Preserve the receiver plane at grazing angles. Clamping its cosine to .2
        // flattens curved tanks and valves, making their own depth texels block them.
        // Keep the sign for slightly back-facing reconstructed normals; only bound
        // the singular tangent. Bias below remains limited independently.
        float cosine=-dot(n,wd);
        float facing=(cosine<0?-1:1)*max(abs(cosine),.001);
        float3 c=mul(m,float4(p,1)).xyz; // keep the receiver on its actual surface
        // Receiver-plane depth: a tap offset (a,b) across the shadow map sees the receiver surface at
        // this depth, so a wide filter does not shadow slanted ground against itself.
        float2 gradient=float2(dot(n,ud),dot(n,vd))/facing*depthPerUnit;
        // The plane removes first-order slope, but a curved receiver can depart from
        // that plane within the bilinear footprint. Bound the remaining comparison
        // tolerance to 1-2 shadow texels, independent of the grazing slope.
        // Five percent of a texel made rough ground shadow its own curved facets.
        float zr=c.z-max(sun.y,texelWorld*(.75+.25/max(abs(facing),.2))*depthPerUnit); // ~1 texel, 2 at grazing: half a texel still speckled bumpy stone (2026-10-13)
        float tanHalf=sun.x;
        float2 clipPerWorld=float2(lu,lv);
        float invDepthPerUnit=1/depthPerUnit;
        float distanceToNear=max(c.z*invDepthPerUnit,0);
        summaryOutcome=0;
        bool done=false;
        if(depthInfo.w>0){
            // Exact shortcuts. None changes a result: each returns what the search and filter below
            // would return, without their up to 150 atlas reads.
            // Pass 0 checks the full search disc; pass 1 checks the tighter reachable disc implied
            // by the nearest blocker inside the sun's cone.
            float searchWorld=tanHalf>1e-5?min(distanceToNear,sun.w)*tanHalf:0;
            float testRadius=searchWorld;
            [loop]for(uint litStep=0;litStep<2;++litStep){
                float nearest,farthest,lowCompare,highCompare;
                if(!SummaryFootprint(i,c.xy,zr,gradient,clipPerWorld,testRadius,nearest,farthest,lowCompare,highCompare))break;
                if(highCompare<=nearest){summaryOutcome=1;resultVis=1;done=true;break;}
                if(litStep==0){
                    float reachable=(highCompare-nearest)*invDepthPerUnit*tanHalf*1.01+texelWorld*.01;
                    if(!(reachable<searchWorld))break;
                    testRadius=reachable;
                }
            }
        }
        if(!done){
            float4 cr=rect[i];
            float2 reach=abs(cr.zw);
            float2 uvMin=cr.xy-reach+atlas.zw,uvMax=cr.xy+reach-atlas.zw;
            float2 scale=cr.zw*clipPerWorld;
            float2 gradPerUv=gradient/scale;
            float2 stepZ=atlas.zw*gradPerUv;
            float2 centerUv=c.xy*cr.zw+cr.xy;
            // Preserve contact grounding while keeping a consistent slight softness across surfaces and
            // cascades (avoids razor-sharp vs blurry splits across curbs/material boundaries).
            float contactDistance;
            float contact=ContactVisibilityFast(clamp(centerUv,uvMin,uvMax),zr,gradPerUv,stepZ,invDepthPerUnit,contactDistance);
            // Keep a subtle minimum softness floor proportional to sun angular size so shadows do not
            // snap to a 1-texel razor edge on close/bumpy surfaces while staying crisp at sunAngle == 0.
            float minPenumbra=tanHalf>1e-5?max(texelWorld*1.15,tanHalf*55.):0;
            float contactRadius=max(contactDistance*tanHalf,minPenumbra);
            if(contactRadius<=texelWorld*.2499){
                if(depthInfo.w>0)summaryOutcome=2;
                resultVis=contact;done=true;
            }else if(depthInfo.w>0&&contact==0){
                // Every texel the filter can read is in front of every tap: all 32 taps are shadowed, and
                // a covered contact texel makes the blend of the two zero as well.
                float nearest,farthest,lowCompare,highCompare;
                if(SummaryFootprint(i,c.xy,zr,gradient,clipPerWorld,max(contactRadius,texelWorld*.75),
                                    nearest,farthest,lowCompare,highCompare)&&lowCompare>farthest){
                    summaryOutcome=3;resultVis=0;done=true;
                }
            }
            if(!done){
                float radiusWorld=0;
                if(tanHalf>1e-5){
                    // Blocker search. Offsets are spaced quadratically so contact blockers, which can only
                    // lie a few texels away, are found as reliably as distant ones.
                    // Include the centre (j == 0): a wide sparse search can miss a thin blocker directly
                    // over the receiver and incorrectly erase its entire shadow.
                    float searchRadius=min(distanceToNear,sun.w)*tanHalf;
                    float distanceSum=0,found=0;
                    [loop]for(uint j=0;j<=kSearchTaps;++j){
                        float3 tap=j==0?float3(0,0,0):searchDisk[j>0?j-1:0].xyz;
                        float r=searchRadius*tap.z;
                        float2 offset=tap.xy*searchRadius;
                        float receiver=zr+dot(offset,gradient);
                        float2 tapUv=clamp(centerUv+offset*scale,uvMin,uvMax);
                        int2 texel=int2(tapUv*atlas.xy);
                        float recvAtTexel=receiver+dot((float2(texel)+.5)*atlas.zw-tapUv,gradPerUv);
                        float distanceWorld=(recvAtTexel-atlasDepth.Load(int3(texel,0)))*invDepthPerUnit;
                        // A blocker hides part of the sun only inside the cone the disc subtends from here.
                        if(distanceWorld>0&&r<=distanceWorld*tanHalf){distanceSum+=distanceWorld;found+=1;}
                    }
                    // No sampled blocker is not proof of open sky: retain the small PCF footprint.
                    if(found>0)radiusWorld=distanceSum/found*tanHalf;
                }
                radiusWorld=max(min(radiusWorld,contactDistance*tanHalf),minPenumbra);
                float contactWeight=1-smoothstep(.25,1.15,radiusWorld/texelWorld);
                if(contactWeight>=1){
                    resultVis=contact;
                }else{
                    radiusWorld=max(radiusWorld,texelWorld*.9);
                    float lit=0;
                    [loop]for(uint k=0;k<kFilterTaps;++k){
                        float2 offset=filterDisk[k].xy*radiusWorld;
                        float reference=zr+dot(offset,gradient);
                        float2 tapUv=clamp(centerUv+offset*scale,uvMin,uvMax);
                        lit+=FilterVisibilityFast(tapUv,reference,gradPerUv,stepZ);
                    }
                    resultVis=lerp(lit/kFilterTaps,contact,contactWeight);
                }
            }
        }
    }
    return resultVis;
}
)HLSL"
R"HLSL(
float SurfaceSunVisibility(float3 p,float3 n) {
    // Finest cascade that contains the point, as the native loop picks it.
    uint pick=4;float2 edge=float2(0,0);
    [loop]for(uint i=0;i<4;++i){
        float4 clip=mul(cascade[i],float4(p,1));
        float extent=max(abs(clip.x),abs(clip.y));
        float thresh=i==3?thresholds.w:(i==2?thresholds.z:(i==1?thresholds.y:thresholds.x));
        if(extent<thresh){pick=i;edge=abs(clip.xy);break;}
    }
    float visibility=1;
    if(pick<4){
        // Fade into the next, coarser cascade over the outer 12% of this one (the native blend), so a
        // moving camera never shows a seam between cascades; the last cascade fades to lit.
        float2 fade=saturate(edge*8.3333333-7.3333333);
        float weight=(1-fade.x)*(1-fade.y);
        uint passes=(weight<1&&pick<3)?2u:1u;
        [loop]for(uint step=0;step<passes;++step){
            float v=CascadeVisibility(pick+step,p,n);
            visibility=step==0?v:lerp(v,visibility,weight);
        }
        if(weight<1&&pick==3)visibility=lerp(1,visibility,weight);
    }
    return visibility;
}
#if MSAA_SAMPLES > 1
bool SamplePosition(int2 pixel,uint sample,out float3 p) {
    pixel=clamp(pixel,int2(0,0),int2(viewport.zw)-1);
    float z=sourceDepth.Load(pixel,sample);
    return ReconstructWorld(pixel,sourceDepth.GetSamplePosition(sample),z,p);
}
bool FullyOccludedFootprint(int2 pixel) {
    // An ambiguous edge can share zero visibility only when every covered MSAA
    // sample is independently shadowed. Sky and differently lit surfaces keep
    // their native per-material fallback; this never spreads foreground shade
    // onto an exposed background silhouette.
    [loop]for(uint sample=0;sample<MSAA_SAMPLES;++sample){
        float3 p,l,r,u,d;
        if(!SamplePosition(pixel,sample,p))return false;
        bool vl=SamplePosition(pixel+int2(-1,0),sample,l),vr=SamplePosition(pixel+int2(1,0),sample,r);
        bool vu=SamplePosition(pixel+int2(0,-1),sample,u),vd=SamplePosition(pixel+int2(0,1),sample,d);
        if(!(vl||vr)||!(vu||vd))return false;
        float3 dx=vr&&(!vl||length(r-p)<length(p-l))?r-p:p-l;
        float3 dy=vd&&(!vu||length(d-p)<length(p-u))?d-p:p-u;
        float3 n=cross(dx,dy);float n2=dot(n,n);
        if(n2<1e-12||!all(isfinite(n)))return false;
        n*=rsqrt(n2);if(dot(n,camera.xyz-p)<0)n=-n;
        if(SurfaceSunVisibility(p,n)>.001)return false;
    }
    return true;
}
#endif
[numthreads(8,8,1)] void Visibility(uint3 id:SV_DispatchThreadID) {
    if(any(id.xy>=uint2(viewport.zw)))return;
    int2 pixel=int2(id.xy);
    float3 p;
    bool sharedFootprint=Position(pixel,p);
#if MSAA_SAMPLES > 1
    // Evaluate both shared-footprint pixels (1 pass) and ambiguous MSAA edges (up to MSAA_SAMPLES
    // passes, matching FullyOccludedFootprint) through one SurfaceSunVisibility site so edge warps
    // execute sample 0 in lockstep with interior pixels and the shader keeps a single copy of PCSS.
    float4 output=float4(0,0,0,1);
    uint evalCount=sharedFootprint?1u:uint(MSAA_SAMPLES);
    static const int2 kOffsets[4]={int2(-1,0),int2(1,0),int2(0,-1),int2(0,1)};
    [loop]for(uint iter=0;iter<evalCount;++iter){
        float3 evalP=p;
        bool ok=sharedFootprint||SamplePosition(pixel,iter,evalP);
        float3 dx=0,dy=0;
        if(ok){
            bool v0=false,v1=false,v2=false,v3=false;
            float3 p0=0,p1=0,p2=0,p3=0;
            [loop]for(uint dir=0;dir<4;++dir){
                int2 np=pixel+kOffsets[dir];
                int2 cp=clamp(np,int2(0,0),int2(viewport.zw)-1);
                float2 off;float nz;
                if(sharedFootprint){
                    nz=ReadNearestDepthClamped(cp,off);
                }else{
                    nz=sourceDepth.Load(cp,iter);
                    off=sourceDepth.GetSamplePosition(iter);
                }
                float3 q;
                bool vq=ReconstructWorld(sharedFootprint?np:cp,off,nz,q);
                if(dir==0){v0=vq;p0=q;}
                else if(dir==1){v1=vq;p1=q;}
                else if(dir==2){v2=vq;p2=q;}
                else{v3=vq;p3=q;}
            }
            if(!sharedFootprint&&(!(v0||v1)||!(v2||v3)))ok=false;
            dx=v1&&(!v0||length(p1-evalP)<length(evalP-p0))?p1-evalP:evalP-p0;
            dy=v3&&(!v2||length(p3-evalP)<length(evalP-p2))?p3-evalP:evalP-p2;
        }
        float3 evalN=cross(dx,dy);float n2=dot(evalN,evalN);
        if(ok){
            if(n2<1e-12||!all(isfinite(evalN))){
                if(sharedFootprint)evalN=normalize(camera.xyz-evalP);
                else ok=false;
            }else{
                evalN*=rsqrt(n2);if(dot(evalN,camera.xyz-evalP)<0)evalN=-evalN;
            }
        }
        if(!ok){output=float4(1,1,1,0);break;}
        // A fixed light-space disc follows the world under camera motion. Pixel-hashed
        // rotation resamples a receiver whenever it moves on screen, causing shimmer.
        float vis=SurfaceSunVisibility(evalP,evalN);
        if(sharedFootprint){output=float4(vis.xxx,1);}
        else if(vis>.001){output=float4(1,1,1,0);break;}
    }
    result[id.xy]=output;
#else
    if(!sharedFootprint){result[id.xy]=float4(1,1,1,0);return;}
    float3 l,r,u,d;
    bool vl=NeighborSurfacePosition(pixel+int2(-1,0),l),vr=NeighborSurfacePosition(pixel+int2(1,0),r);
    bool vu=NeighborSurfacePosition(pixel+int2(0,-1),u),vd=NeighborSurfacePosition(pixel+int2(0,1),d);
    float3 dx=vr&&(!vl||length(r-p)<length(p-l))?r-p:p-l;
    float3 dy=vd&&(!vu||length(d-p)<length(p-u))?d-p:p-u;
    float3 n=cross(dx,dy);float n2=dot(n,n);
    if(n2<1e-12||!all(isfinite(n)))n=normalize(camera.xyz-p);
    else{n*=rsqrt(n2);if(dot(n,camera.xyz-p)<0)n=-n;}
    // A fixed light-space disc follows the world under camera motion. Pixel-hashed
    // rotation resamples a receiver whenever it moves on screen, causing shimmer.
    float visibility=SurfaceSunVisibility(p,n);
    result[id.xy]=float4(visibility.xxx,1);
#endif
}
)HLSL";
}
