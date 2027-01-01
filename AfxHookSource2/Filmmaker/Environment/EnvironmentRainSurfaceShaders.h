// Original implementation of water-film Fresnel and timed normal impulses; see the research
// references in the environment contract. No external shader source or Valve assets are copied.
R"HLSL(
float RainExposure(float3 p,float3 normal) {
    if(weatherParams.z!=1||weatherColor.w<=0)return 0;
    // An unread map may draw falling rain, but cannot assert a surface is exposed.
    if(shelterInfo.x<0)return 0;
    // Graded, not a cut: open ground is wet, and the wet reaches a short way in under cover.
    return WetReach(WeatherCover(p,normal))*saturate(weatherColor.w*2);
}
// Scene radiance is already lit by CS2, including colored map lights and camera exposure.
// Broad taps avoid coloring each drop with one sharp background texel. This is a local
// illumination estimate, not access to the engine's material buffers or reflection probes.
float3 RainSceneRadiance(float2 pixel,uint sample) {
    float3 sum=ReadSource(pixel,sample)*2;
    sum+=ReadSource(pixel+float2(-24,-18),sample)+ReadSource(pixel+float2(24,-18),sample);
    sum+=ReadSource(pixel+float2(-24,18),sample)+ReadSource(pixel+float2(24,18),sample);
    return max(sum/6,0);
}
float3 RainLighting(float3 p,float2 pixel,uint sample) {
    float3 scene=RainSceneRadiance(pixel,sample);
    // Keep native fixture illumination and hue when the sky changes to night.
    // Replacing it with the sky/flat ambient erased lamps from rain lighting.
    float3 ambient=scene*CL_ambient;
    float visibility=WorldSunShadowQuick(p,float3(0,0,1));
    float3 illumination=ambient+SunColor()*visibility*CL_sunRelight*.3;
    float3 view=normalize(camera.xyz-p);
    // Isotropic plus forward-scattered light, with the same light-space shadows as props.
    [loop]for(int l=0;l<(int)lighting.x;++l){
        float3 dir;float atten=StudioAttenuation(l,0,p,dir);
        if(atten>0)atten*=WorldLightShadowSample(l,p,0);
        float phase=.25+.75*pow(saturate(dot(-view,dir)),8);
        illumination+=lightColorIntensity[l].rgb*lightColorIntensity[l].w*atten*phase*CL_particleLight;
    }
    return illumination;
}
// WHAT A WET SURFACE MIRRORS when neither the world trace nor the procedural sky is on. Without
// this the wet film reflected the surface's own colour, so wetness only ever read as darkening.
//
// A SCREEN-SPACE MARCH, done properly. The first version stepped through WORLD space with steps that
// grew with distance and accepted any hit up to 16+ units behind a surface. That produced the two
// misalignments that were visible on wet ground: (1) the reflected image landed a whole step away
// from where a mirror puts it, because a hit was never refined; (2) any silhouette the ray slid
// behind was smeared into a streak, because "up to 16 units behind" is not a thin surface.
//
// This one walks the reflected ray in SCREEN space (perspective-correct: 1/w is linear on screen),
// one stride of a few pixels at a time, compares the ray's view depth against the scene's view depth
// at that pixel, accepts a hit where the ray crossed the surface between two steps (in front at the
// one, behind at the next), then bisects between the last miss and the hit so the reflection sits on
// the surface it came from. Edges and grazing hits fade out instead of cutting.
float SceneViewDepth(float2 pixel,float d) {
    float2 ndc=pixel/dimensions.xy*float2(2,-2)+float2(-1,1);
    float hw=dot(inverseViewProjection[3],float4(ndc,d,1));
    return abs(1/max(abs(hw),1e-9));
}
float2 ClipPixel(float4 c) { return (c.xy/c.w*float2(.5,-.5)+.5)*dimensions.xy; }
// One depth sample per march step. ReadScene takes the nearest of every MSAA sample (four loads at
// 4x), and this pass itself runs per sample, so the full-quality read made each wet pixel issue
// several hundred loads; a reflection lookup does not need sub-pixel depth.
float ReadSceneMarch(float2 pixel) {
    int2 p=clamp(int2(pixel*dimensions.zw/dimensions.xy),int2(0,0),int2(dimensions.zw)-1);
#if DEPTH_MS
    return NormalizeDepth(sceneDepth.Load(p,0));
#else
    return NormalizeDepth(sceneDepth.Load(int3(p,0)));
#endif
}
// THE TILT A WET FILM MIRRORS WITH. Map ground is flat triangles a few dozen units across, a few degrees
// apart, and the depth buffer gives back exactly that. Mirrored off each triangle, the picture jumped at
// every triangle edge: a gate's reflection stopped along a ruled line and started again further on. A plane
// fitted to the ground around the point still bent at those edges. So ground a person can stand on mirrors
// as if level, and a lamp stays one unbroken streak. Steeper than about 37 degrees keeps its own tilt.
float3 WetFilmNormal(float3 normal) {
    return normalize(lerp(normal,float3(0,0,1),smoothstep(.8,.93,normal.z)));
}
// Water lies only where the ground is nearly level: full under about 4 degrees, none past 13.
float LevelGround(float up) { return smoothstep(.975,.9975,up); }
// WHAT A ROUGH FILM MIRRORS around a hit: sharp where the mirrored thing meets the ground, softer the
// further the ray went, and drawn out along the ray, as wet ground draws out a lamp. travel is the ray's
// length on screen. A bright speck counts for less, so it cannot sparkle on its own.
float3 RoughReflection(float2 pixel,float2 along,float travel,float roughness) {
    float reach=min(travel*roughness*.55,dimensions.y*.045);
    if(reach<.75)return ReadSource(pixel,0);
    float2 across=float2(-along.y,along.x);
    float3 sum=0;float total=0;
    [loop]for(int k=0;k<16;++k){
        float angle=k*2.39996323,r=sqrt((k+.5)/16.);
        float2 tap=pixel+(along*cos(angle)+across*sin(angle)*.4)*r*reach;
        if(any(tap<0)||any(tap>dimensions.xy-1))continue;
        float3 c=max(ReadSource(tap,0),0);
        float weight=(1-.6*r*r)/(1+dot(c,float3(.2126,.7152,.0722)));
        sum+=c*weight;total+=weight;
    }
    return total>0?sum/total:ReadSource(pixel,0);
}
// How much of the picture around a hit is really there to mirror, 0..1. Next to something that stands
// nearer than the wet ground itself, the ray one pixel on is hidden behind it and finds nothing: a lamp's
// streak ended in a ragged black bite. It fades out over the last few percent of the frame instead.
float HiddenEdgeFade(float2 pixel,float surfaceDepth) {
    float seen=0;
    [loop]for(int k=0;k<12;++k){
        float angle=k*2.39996323,r=dimensions.y*.032*sqrt((k+.5)/12.);
        float2 tap=pixel+float2(cos(angle),sin(angle))*r;
        if(any(tap<0)||any(tap>dimensions.xy-1)){seen+=1;continue;}
        float d=ReadSceneMarch(tap);
        seen+=IsSky(d)||SceneViewDepth(tap,d)>=surfaceDepth?1:0;
    }
    return smoothstep(.5,.96,seen/12.);
}
float3 WetScreenReflection(float3 p,float3 normal,float3 reflected,float3 fallback,float roughness=0) {
    float3 res=fallback;
    float3 origin=p+normal*1.5;
    float4 c0=mul(viewProjection,float4(origin,1));
    [branch]if(c0.w>1){
        float dw=mul(viewProjection,float4(reflected,0)).w;
        // A ray heading back at the camera runs out where it reaches the near plane.
        float maxT=2600;
        if(dw<0)maxT=min(maxT,(c0.w-2)/-dw);
        [branch]if(maxT>=8){
            float4 c1=mul(viewProjection,float4(origin+reflected*maxT,1));
            float2 p0=ClipPixel(c0),p1=ClipPixel(c1);
            float k0=1/c0.w,k1=1/c1.w;
            float2 delta=p1-p0;
            float lenPix=length(delta);
            // Straight along the view axis: the mirrored point is directly behind the surface point, so
            // there is nothing on screen to find.
            [branch]if(lenPix>=2){
                // Only march the part of the segment that is on screen.
                float tClip=1;
                if(delta.x>0)tClip=min(tClip,(dimensions.x-1-p0.x)/delta.x);else if(delta.x<0)tClip=min(tClip,-p0.x/delta.x);
                if(delta.y>0)tClip=min(tClip,(dimensions.y-1-p0.y)/delta.y);else if(delta.y<0)tClip=min(tClip,-p0.y/delta.y);
                tClip=saturate(tClip);
                // Strides grow along the ray (fine near the surface, where a reflection's contact is seen,
                // coarse far out), and bisection restores the precision a long stride gives up.
                const int steps=24;
                // No per-pixel jitter: started at a random offset in each pixel, neighbouring pixels found the
                // wall or missed it at random, and the wet walls and ground were covered in white grain where
                // the mirrored sky came through. The bisection below gives back the precision a fixed start loses.
                float pixelWorldScale=2/max(1,dimensions.y*length(viewProjection[1].xyz));
                float lastT=0,lastW=c0.w,hitT=-1;
                [loop]for(int k=0;k<steps;++k){
                    float u=(k+.5)/steps;
                    float t=tClip*u*u;
                    if(max(t-lastT,0)*lenPix<1&&k<steps-1)continue; // sub-pixel step: nothing new to read
                    float stridePix=max((t-lastT)*lenPix,1.5);
                    float2 pix=p0+delta*t;
                    float d=ReadSceneMarch(pix);
                    float rayW=1/lerp(k0,k1,t);
                    if(!IsSky(d)){
                        float diff=rayW-SceneViewDepth(pix,d);
                        // A HIT IS THE RAY CROSSING THE SURFACE during this step: behind it now, and at the step
                        // before in front of it (or no more than a stride's width behind). Tested on this point
                        // alone ("at most a stride behind"), a ray that met a wall at a slant usually landed
                        // further behind than that, was refused, and so was every step after it: the wall came
                        // out as stripes of hit and miss, one stripe a step. A ray that passed BEHIND something
                        // nearer (a pole, a crate edge) was already far behind it at the step before, so it is
                        // still refused and carries on.
                        float margin=rayW*pixelWorldScale*stridePix*1.4+2;
                        float before=diff-(rayW-lastW);
                        if(diff>.02&&before<margin){
                            // Refine: bisect between the last miss and this hit. The same rule: a midpoint counts
                            // as behind only while it is no further behind than this whole step went, so the
                            // bisection cannot settle on a nearer silhouette it happens to sample.
                            float lo=lastT,hi=t,reach=abs(rayW-lastW)+margin;
                            [loop]for(int r=0;r<5;++r){
                                float mid=(lo+hi)*.5;
                                float2 mp=p0+delta*mid;
                                float md=ReadSceneMarch(mp);
                                float mdiff=1/lerp(k0,k1,mid)-SceneViewDepth(mp,md);
                                bool behind=!IsSky(md)&&mdiff>.02&&mdiff<reach;
                                if(behind)hi=mid;else lo=mid;
                            }
                            hitT=hi;
                            break;
                        }
                    }
                    lastT=t;lastW=rayW;
                }
                [branch]if(hitT>=0){
                    float2 pix=p0+delta*hitT;
                    float2 ndc=pix/dimensions.xy*2-1;
                    // Fade toward the frame edge (the truthful answer there is "unknown") and for hits that took
                    // most of the march to find.
                    float edge=saturate((1-max(abs(ndc.x),abs(ndc.y)))*6);
                    float travel=1-saturate(hitT/max(tClip,1e-4)*.5);
                    float3 seen=RoughReflection(pix,delta/lenPix,lenPix*hitT,roughness);
                    res=lerp(fallback,seen,edge*(.35+.65*travel)*HiddenEdgeFade(pix,c0.w));
                }else{
                    // Nothing on screen: if the ray leaves through open sky and the sky is visible where it points,
                    // take the frame's own sky there.
                    float4 far=mul(viewProjection,float4(origin+reflected*20000,1));
                    if(far.w>1){
                        float2 ndc=far.xy/far.w;
                        if(all(abs(ndc)<1)){
                            float2 pixel=(ndc*float2(.5,-.5)+.5)*dimensions.xy;
                            if(IsSky(ReadSceneMarch(pixel)))res=lerp(fallback,ReadSource(pixel,0),saturate((1-max(abs(ndc.x),abs(ndc.y)))*5));
                        }
                    }
                }
            }
        }
    }
    return res;
}
)HLSL"
R"HLSL(
// WHAT WET GROUND MIRRORS OFF SCREEN (EnvironmentReflectionProbes.h). The trace above finds only what
// is on screen: looking down at a puddle, the buildings it should hold are above the frame and it
// showed its own colour. They come from CS2's own reflection probes (the map's baked 360 captures,
// the ray corrected against each probe's box) under the map's lighting, or from the live capture
// through the bounce volume under Environment lighting. Both hold raw scene light, and the tone
// curve measured from CS2's own post-process each frame puts that into the finished frame's colours.
float3 ProbeToFrame(float3 light) {
    float3 u=saturate((log2(max(light,1e-7))+12)/24);
    return float3(reflectionTone.SampleLevel(windSampler,u.r,0).r,reflectionTone.SampleLevel(windSampler,u.g,0).g,
                  reflectionTone.SampleLevel(windSampler,u.b,0).b);
}
// found is how much of the mirror the probes cover at p, 0..1 (the caller blends in its own fallback).
float3 OffScreenReflection(float3 p,float3 r,float roughness,out float found) {
    found=0;
    float3 res=0;
    const int mode=(int)reflectionInfo.x;
    [branch]if(mode!=0&&reflectionInfo.w>=.5){
        float mip=saturate(roughness*2)*reflectionInfo.y;
        // The live capture sits at the camera in a box far larger than the map: a plain direction lookup.
        [branch]if(mode==2){
            found=1;res=ProbeToFrame(reflectionCubes.SampleLevel(gameTextureSampler,float4(r,0),mip).rgb);
        }else{
            // CS2's probes, smallest box first: the first box that holds p is the most local capture, and
            // near its edge it is feathered into the next box out, as the game blends an interior probe into
            // the street's.
            // Past the last box the caller's own fallback takes over by the same feather (found), so the
            // mirror never ends in a line across a puddle.
            float left=1;
            [loop]for(int k=0;k<(int)reflectionInfo.z;++k){
                int b=25+9*(int)reflectionIndex[k>>2][k&3];
                float4 r0=reflectionProbeRows[b],r1=reflectionProbeRows[b+1],r2=reflectionProbeRows[b+2];
                float4 lo=reflectionProbeRows[b+3],hi=reflectionProbeRows[b+4];
                float3 q=float3(dot(r0.xyz,p)+r0.w,dot(r1.xyz,p)+r1.w,dot(r2.xyz,p)+r2.w);
                if(any(q<lo.xyz)||any(q>hi.xyz))continue;
                float3 edge=min(q-lo.xyz,hi.xyz-q)*reflectionProbeRows[b+5].xyz;
                float weight=saturate(min(edge.x,min(edge.y,edge.z)));
                // Where the ray leaves the box, seen from the capture at the box origin.
                float3 d=float3(dot(r0.xyz,r),dot(r1.xyz,r),dot(r2.xyz,r));
                float3 safe=d+(d>=0?1e-5:-1e-5);
                float3 leave=max((lo.xyz-q)/safe,(hi.xyz-q)/safe);
                float3 look=q+d*max(min(leave.x,min(leave.y,leave.z)),0);
                float3 c=reflectionCubes.SampleLevel(gameTextureSampler,float4(look,(float)asuint(lo.w)),mip).rgb*reflectionProbeRows[b+7].rgb;
                res+=c*(left*weight);left*=1-weight;
                if(left<.001)break;
            }
            found=1-left;
            if(found>0)res=ProbeToFrame(res/found);
        }
    }
    return res;
}
// WHERE THE DROPS LAND AND HOW THEY RUN DOWN WALLS IS DRAWN ONCE A FRAME, into two small tiling images
// (RainMapCS), and every wet pixel looks it up. Each pixel used to search the nine nearest drops itself,
// for each of its samples.
//   t67  the ground: RAIN_CELLS x RAIN_CELLS drops. rg how the water leans, b the pale rim of a fresh hit.
//   t68  a wall, 128 units wide and 256 tall. rg how the water leans, b the drops, a the wet runs they leave.
Texture2D<float4> rainGround : register(t67);
Texture2D<float4> rainRuns : register(t68);
SamplerState rainMapSampler : register(s13); // trilinear, wrapping
RWTexture2D<float4> rainGroundOut : register(u6);
RWTexture2D<float4> rainRunsOut : register(u7);
// Rings that are not quite round, with broken crests. uv in cells; the cells repeat every RAIN_CELLS.
float3 RainGroundTexel(float2 uv,float time) {
    const float footprint=1.5*RAIN_CELLS/(float)RAIN_MAP_SIZE;
    float2 base=floor(uv),gradient=0;float dab=0;
    [loop]for(int k=0;k<9;++k){
        float2 at=base+float2(k%3,k/3)-1,cell=at-RAIN_CELLS*floor(at/RAIN_CELLS);
        float seed=Hash31(float3(cell,weatherParams.w));
        float speed=.68+.38*Hash31(float3(cell+19.3,weatherParams.w+3.1));
        float cycle=time*speed*1.35+seed*19.;
        float age=frac(cycle),event=floor(cycle);
        float chance=Hash31(float3(cell,event*1.73+11.7));
        if(chance<.3)continue;
        float2 center=at+.18+.64*float2(Hash31(float3(cell,event)),Hash31(float3(cell+47.,event)));
        float2 q=uv-center;float r=length(q);
        float ang=atan2(q.y,q.x);
        float s1=seed*6.2831853,s2=Hash31(float3(cell+31.,event))*6.2831853;
        float wob=1.+.14*sin(2.*ang+s1)+.11*sin(3.*ang-s2)+.07*cos(5.*ang+s1*1.7);
        // Most drops only show as a thin torn rim that spreads and is gone in a fifth of a second. Drawn as a
        // filled soft spot, each one read as a small lamp under the floor.
        float rim=(r*wob-(.07+.5*age))/max(.04,footprint*.9);
        dab+=exp(-rim*rim)*exp(-age*8.)*(.4+.6*seed)*(.55+.45*sin(4.*ang+s2));
        if(chance<.68)continue;
        float rw=r*wob,wave=rw-age*.68;
        float envelope=(1.-smoothstep(.26,.72,age))*smoothstep(0.,.035,age);
        float band=max(.045,footprint*.7);
        float arcBreak=smoothstep(.16,.84,.52+.48*sin(3.*ang+s2+age*4.));
        float ring=-wave/band*exp(-wave*wave/(band*band))*envelope*arcBreak;
        float bead=exp(-dot(q,q)/.005)*exp(-age*11.);
        gradient+=q/max(r,.001)*(ring*.22+bead*.28);
    }
    return float3(gradient,min(dab,1));
}
// Water running down a wall. x and y in units, y up. Each 8-unit lane has a fixed winding path; drops
// creep and slip down it and leave a thin wet run that breaks up and dries behind them.
float4 RainRunTexel(float2 p,float time) {
    float lane=floor(p.x/8);
    float h1=Hash31(float3(lane,3.7,weatherParams.w)),h2=Hash31(float3(lane,9.1,weatherParams.w));
    float turn=p.y*(6.2831853/256);
    float dx=p.x-(lane+.5)*8-1.5*sin(turn*2+h1*6.28)-.8*sin(turn*7+h2*6.28)-.25*sin(turn*19+h1*17);
    float2 lean=0;float drop=0,run=0;
    [unroll]for(int k=0;k<2;++k){
        float h3=Hash31(float3(lane,21.3+k*7.7,weatherParams.w)),h4=Hash31(float3(lane,45.9+k*3.1,weatherParams.w));
        if(h3<(k==0?.25:.55))continue;
        float turns=time*lerp(26,85,h4)/256+h3*13.7;
        float fallen=turns+.03*sin(6.2831853*(turns*3+h1));
        float above=frac(p.y/256+fallen)*256; // over this lane's drop, wrapping
        float under=above>128?above-256:above;
        float2 e=float2(dx/(.5+.25*h3),under/(under>0?2.4:1.));
        float head=saturate(1.25-dot(e,e));
        float behind=above/lerp(45,150,h4);
        float tail=pow(saturate(1-behind),1.3)*smoothstep(0,2,above)*(1-smoothstep(.15,.6,abs(dx)));
        tail*=lerp(1,smoothstep(.35,.75,Noise3(float3(p.y*.35,lane*7.3,k))),saturate(behind*1.6));
        lean+=float2(e.x,e.y*.6)*head+float2(dx/.6,0)*tail*.6;
        drop=max(drop,head);run=max(run,tail);
    }
    return float4(lean,drop,run);
}
[numthreads(8,8,1)]
void RainMapCS(uint3 id:SV_DispatchThreadID) {
    float2 uv=(id.xy+.5)/RAIN_MAP_SIZE;
    rainGroundOut[id.xy]=float4(RainGroundTexel(uv*RAIN_CELLS,climateClock.x),0);
    rainRunsOut[id.xy]=RainRunTexel(uv*float2(128,256),climateClock.x);
}
// The drops at uv (in cells), a pixel spanning `footprint` cells: rg how the water leans, b fresh hits.
// The image's mips average the rings away with distance. Two reads of different size and turn, so the
// tile never shows.
float3 RainRipple(float2 uv,float footprint) {
    float lod=log2(max(footprint*RAIN_MAP_SIZE/RAIN_CELLS,1));
    float3 a=rainGround.SampleLevel(rainMapSampler,uv/RAIN_CELLS,lod).xyz;
    float2 turned=float2(uv.x*.8-uv.y*.6,uv.x*.6+uv.y*.8)*.73+5.3;
    float3 b=rainGround.SampleLevel(rainMapSampler,turned/RAIN_CELLS,lod).xyz;
    b.xy=float2(b.x*.8+b.y*.6,-b.x*.6+b.y*.8);
    return float3(a.xy+b.xy*.6,max(a.z,b.z));
}
// Continuous metaball droplet-to-clump coalescence at eaves, doorways and drying edges (strictly
// gated to transition band localWet in (0.02, 0.90) and dist < 700 HU).
float RainDropCoalesce(float3 p,float localWet,float clumpBias,float dist) {
    float res=localWet;
    [branch]if(localWet>.02&&localWet<.90&&dist<700.){
        float fade=1.-smoothstep(460.,700.,dist);
        float2 u=p.xy*.24,base=floor(u);
        float metaball=0;
        [loop]for(int idx=0;idx<9;++idx){
            int x=(idx%3)-1,y=(idx/3)-1;
            float2 cell=base+float2(x,y);
            float h1=Hash31(float3(cell,17.3)),h2=Hash31(float3(cell+29.1,5.7));
            float arrival=lerp(h1,1.-clumpBias,.44)*.72;
            float growth=saturate((localWet-arrival)/max(1.-arrival,.15));
            if(growth<=0)continue;
            float2 ctr=cell+.16+.68*float2(h1,h2);
            float2 d=u-ctr;float r=length(d);
            float ang=atan2(d.y,d.x);
            float wob=1.+.16*sin(3.*ang+h1*19.)+.08*cos(5.*ang-h2*13.);
            float rad=lerp(.14,.74,pow(growth,.85));
            float wick=1.-smoothstep(rad*.35,rad,r*wob);
            metaball+=wick*(.68+.55*growth);
        }
        float2 su=p.xy*.55,sc=floor(su);
        float sh1=Hash31(float3(sc,41.2)),sh2=Hash31(float3(sc+13.7,9.4));
        float sArr=lerp(sh1,1.-clumpBias,.35)*.8;
        float sGrow=saturate((localWet-sArr)/.35);
        float speck=(1.-smoothstep(.08,.32*sGrow+.05,length(su-(sc+.2+.6*float2(sh1,sh2)))))*sGrow;
        float coal=smoothstep(.42,.92,metaball+speck*.5);
        res=lerp(localWet,coal,fade);
    }
    return res;
}
// The water running down a wall at p (see RainMapCS): xy how it leans, z the drops, w the wet runs.
float4 RainWallRuns(float3 p,float3 normal,float wet,float dist) {
    float2 at=float2(abs(normal.x)>abs(normal.y)?p.y:p.x,p.z)/float2(128,256);
    float unit=2*dist/max(1,dimensions.y*length(viewProjection[1].xyz)); // a pixel, in units
    float lod=log2(max(unit*3,1));
    float4 runs=rainRuns.SampleLevel(rainMapSampler,at,lod)
        +rainRuns.SampleLevel(rainMapSampler,at*float2(1.7,1.4)+float2(.31,.57),lod+.6)*.6;
    return float4(runs.xy,saturate(runs.zw))*(1-smoothstep(1200,1900,dist))*smoothstep(.05,.25,wet);
}
float3 ActiveRainImpactsWithCover(float3 color,float3 p,float3 normal,float2 pixel,uint sample,float3 sharedCover,bool hasCover) {
    float distance=length(camera.xyz-p);
    float exposure=(weatherParams.z!=1||weatherColor.w<=0||shelterInfo.x<0)?0:
        WetReach(hasCover?sharedCover:WeatherCover(p,normal))*saturate(weatherColor.w*2);
    if(exposure<=0)return color;
    float3 source=normalize(float3(-weatherVelocity.xy,max(1,-weatherVelocity.z)));
    float facing=smoothstep(-.12,.65,dot(normal,source));
    float3 axis=abs(normal.z)>.65?float3(1,0,0):normalize(cross(float3(0,0,1),normal));
    float3 bitangent=cross(normal,axis);
    // ONE impact field at every distance, anchored to the world. A near-camera variant built from the
    // camera's right/up axes read as a second, screen-space set of rings that stretched as it moved.
    float3 local=p;
    float2 uv=abs(normal.z)>.65?local.xy:float2(dot(local,axis),local.z);
    float scale=.13;
    float2 q=uv*scale;
    float footprint=max(length(ddx(q)),length(ddy(q)));
    float3 hits=RainRipple(q,footprint)*exposure*facing;
    float2 slope=hits.xy;
    // The crowns that stand up off the ground are splash geometry (SplashVS). This is the pale rim each
    // drop makes where it lands: hard rain covers the street in them. Ground only. The Ripples slider can
    // take them away but never makes them brighter.
    float dab=hits.z*smoothstep(.6,.9,normal.z)*saturate(CL_ripple/.35);
    float activity=saturate(length(slope)*6);
    if(max(activity,dab)<.004)return color;
    float3 n=normalize(normal+axis*slope.x+bitangent*slope.y);
    float3 view=normalize(camera.xyz-p),halfVector=normalize(view+source);
    float f=.0204+.9796*pow(1-saturate(dot(n,view)),5);
    float highlight=pow(saturate(dot(n,halfVector)),72);
    float3 light=RainLighting(p,pixel,sample);
    // Refraction taps are accepted only on this surface: never drag a bright silhouette
    // across a player edge, or sample a background through the weapon.
    float2 offset=float2(dot(axis*slope.x+bitangent*slope.y,cameraRight.xyz),-dot(axis*slope.x+bitangent*slope.y,cameraUp.xyz))*3;
    float2 tap=pixel+offset;
    float tapDepth=ReadSampleDepth(tap,sample);
    float3 refracted=color;
    if(!IsSky(tapDepth)&&length(World(tap,tapDepth)-p)<max(1,distance*.002))refracted=ReadSource(tap,sample);
    // The rim is a share of the floor's own shade, never light added to it: added, it glowed on sunlit stone.
    float3 floorShade=max(lerp(color,refracted,activity*.18),0);
    return floorShade*(1+dab*.3)+light*(f*.7+highlight*.28)*activity;
}
float3 ActiveRainImpacts(float3 color,float3 p,float3 normal,float2 pixel,uint sample) {
    return ActiveRainImpactsWithCover(color,p,normal,pixel,sample,0,false);
}
)HLSL"
