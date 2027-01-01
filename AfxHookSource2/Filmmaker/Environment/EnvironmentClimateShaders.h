// Included inside kShader. This is HLSL, kept separate from the scene/mesh plumbing.
#include "EnvironmentStormShaders.h"
R"HLSL(
float Hash31(float3 p) { p=frac(p*.1031); p+=dot(p,p.yzx+33.33); return frac((p.x+p.y)*p.z); }
void Noise3Slabs(float3 a,out float4 h0,out float4 h1) {
    float4 px=frac((a.x+float4(0,1,0,1))*.1031);
    float4 py=frac((a.y+float4(0,0,1,1))*.1031);
    float4 pxy=px*(py+33.33),px33=px+33.33,pxpy=px+py;
    float pz0=frac(a.z*.1031);
    float4 d0=pxy+py*(pz0+33.33)+pz0*px33;
    h0=frac((pxpy+2*d0)*(pz0+d0));
    float pz1=frac((a.z+1)*.1031);
    float4 d1=pxy+py*(pz1+33.33)+pz1*px33;
    h1=frac((pxpy+2*d1)*(pz1+d1));
}
float Noise3(float3 p) {
    float3 a=floor(p),f=frac(p); f=f*f*(3-2*f);
    float4 h0,h1; Noise3Slabs(a,h0,h1);
    float4 hz=lerp(h0,h1,f.z);
    float2 hy=lerp(hz.xy,hz.zw,f.y);
    return lerp(hy.x,hy.y,f.x);
}
// The same noise with how it slopes across x and y, from the one set of eight corners. (Grain and
// bumps used to take three evaluations to difference it.)
float Noise3Slope(float3 p,out float2 slope) {
    float3 a=floor(p),f=frac(p),u=f*f*(3-2*f),du=6*f*(1-f);
    float4 h0,h1; Noise3Slabs(a,h0,h1);
    float4 hz=lerp(h0,h1,u.z);
    float2 hx=lerp(hz.xz,hz.yw,u.x);
    float2 dxy=hz.yw-hz.xz;
    slope=float2(lerp(dxy.x,dxy.y,u.y)*du.x,(hx.y-hx.x)*du.y);
    return lerp(hx.x,hx.y,u.y);
}
float Fbm(float3 p) {
    static const float3 kFbm[3]={float3(1,0,.57),float3(2.03,17,.29),float3(4.11,-9,.14)};
    float sum=0;
    [loop]for(int i=0;i<3;++i)sum+=Noise3(p*kFbm[i].x+kFbm[i].y)*kFbm[i].z;
    return sum;
}

// WIND GUSTS: THE AIR, AS EVERY PASS READS IT. The air is a fluid over the whole map
// (EnvironmentWindFluid.h, bound at t42 for the composite, the particles and the veil): gust fronts
// sweep downwind through it, it squeezes down streets and curls round buildings.
// IT IS SHOWN AS A PATTERN CARRIED BY THE AIR, at the air's own velocity (flow
// mapping), so what the wind carries streams down a street at the speed the air moves there, bends
// round a corner and curls in the lee of a house. In the air it is a sheen of streaks (white in snow,
// grey in rain, dark in ash); on the ground it is what the gust does to the surface: wavelets that
// rough up the wet film and the puddles, and snow scoured into streamers.
float2 GustAlong(){float2 w=weatherVelocity.xy;float s=length(w);return s>1?w/s:float2(1,0);}
// The air at a place: its velocity (xy, units a second), how much it carries (z), and 1 inside a
// building (w). The steady wind, carrying nothing, where the fluid does not reach.
float4 WindAt(float3 p){
    float4 air=float4(weatherVelocity.xy,0,1);
    float2 uv=(p.xy-windFluidWindow.xy)*windFluidWindow.zw;
    [branch]if(windFluidWindow.z>0&&all(uv>=0)&&all(uv<=1)){
        air=windFluid.SampleLevel(windSampler,uv,0);
        // AGAINST A WALL. The fluid's wall cells are a band a few cells deep (the cover volume blurs a
        // wall's foot over its own voxel), and read there the air was still and held nothing: the drift
        // and the streamers stopped in a ruled line a pace short of every wall, as if the wall were
        // thicker than it is (reported 2026-11-18). There the air is taken from the open side, the most
        // open of four reads 24 units round, so what the gust carries runs on to the wall and the wall
        // hides it, as the ground fog does.
        [branch]if(air.w>.01){
            float2 reach=24*windFluidWindow.zw;
            [loop]for(int k=0;k<4;++k){
                float2 dir=float2(k==0?1:(k==1?-1:0),k==2?1:(k==3?-1:0));
                float4 near=windFluid.SampleLevel(windSampler,uv+dir*reach,0);
                air=near.w<air.w?near:air;
            }
        }
    }
    return air;
}
// How much blown mist or snow that air holds, 0..1: none inside a wall, and thinning against one.
float GustCarried(float4 air){return saturate(air.z)*(1-saturate(air.w*2));}
// How gusty the air is at a place, 0..1: how far it surges over the steady wind (a front runs at
// about 1.7 x (140 + the wind) over it, the air between fronts a third of that), shaded by what the
// fluid carries there, drawn out along its flow. None inside a wall, thinning against one. The
// fronts decide where: the carried load is spread over most of the map, and taken as the amount on
// its own it made every street equally gusty, a flat grey.
float GustAmount(float4 air){
    float steady=length(weatherVelocity.xy);
    float surge=(length(air.xy)-steady)/((140+steady)*1.7);
    return smoothstep(.15,.85,surge)*(.6+.4*saturate(air.z*1.3))*(1-saturate(air.w*2));
}
// How strongly the Gusts control shows it: 0.67 and over is a full storm.
float GustShown(){return saturate(CL_gusts*1.5);}
// A PATTERN CARRIED BY THE AIR. All of it rides downwind together at the speed the gust fronts
// travel: a rigid slide, which never tears it. Where the air at a place moves otherwise (squeezed
// down a street, turned at a corner, curling in an eddy) the pattern is bent that way by flow
// mapping, two copies half a period apart cross-faded so the restart never shows, but only by a
// couple of the pattern's own widths. (Carried the whole way by the local velocity, the eddies wound
// the pattern into marbled stripes across the floor.) `scale`: its size along the steady wind,
// across it and in height, in units. Returns 0..1.
float GustFlow(float3 p,float2 velocity,float3 scale,float period){
    float2 d=GustAlong(),n=float2(-d.y,d.x);
    const float fronts=220+1.5*length(weatherVelocity.xy);
    float2 rest=velocity-d*fronts;
    float restSpeed=length(rest);
    float2 bend=restSpeed>1e-3?rest*(min(restSpeed*period,scale.y*2.5)/restSpeed):float2(0,0);
    float t=climateClock.x/period;
    float a=frac(t),b=frac(t+.5),wa=1-abs(2*a-1);
    float ca=floor(t),cb=floor(t+.5),slide=climateClock.x*fronts;
    float2 pa=p.xy-bend*a,pb=p.xy-bend*b;
    float na=Noise3(float3((dot(pa,d)-slide)/scale.x+ca*7.31,dot(pa,n)/scale.y+ca*3.17,p.z/scale.z));
    float nb=Noise3(float3((dot(pb,d)-slide)/scale.x+cb*7.31+13.7,dot(pb,n)/scale.y+cb*3.17+5.3,p.z/scale.z+9.1));
    // Two noises blended are flatter than one: the contrast is put back.
    return saturate(.5+(na*wa+nb*(1-wa)-.5)/sqrt(wa*wa+(1-wa)*(1-wa)));
}
// HOW FAR THE LOCAL AIR MAY DRAG A FLOW-MAPPED PATTERN: its speed off the steady wind, held to what
// moves the pattern seven tenths of its own size in a cycle. Unheld, a gust's air (hundreds of units a
// second, turning every frame) dragged the pattern hundreds of units and back as it flickered, and it
// shook instead of flowing.
float2 GustDragRest(float2 rest,float period,float cycle){
    float m=length(rest),most=period*.7/cycle;
    return m>most?rest*(most/m):rest;
}
// LOOSE SNOW OVER THE CRUST (ApplyCoatings): the billow noise the drift is torn by (GustNoiseVolume),
// read at the ground at a third of the drift's size, sliding with the steady wind and dragged by the
// air at that place (flow mapping: two copies half a cycle apart, cross-faded), so it turns down a
// street with the air and has no grain of its own. 0..1.
float GustPowder(float3 p,float2 air){
    const float period=160,cycle=2.4;
    float2 steady=weatherVelocity.xy;
    float3 at=float3(p.xy-steady*climateClock.x,p.z*.25)/period;
    float t=climateClock.x/cycle;
    float a=frac(t)-.5,b=frac(t+.5)-.5,w=abs(a*2);
    float3 drag=float3(GustDragRest(air-steady,period,cycle)*cycle,0)/period;
    return lerp(gustNoise.SampleLevel(gustNoiseSampler,at-drag*a,0),gustNoise.SampleLevel(gustNoiseSampler,at-drag*b,0),w);
}
// The wavelets a gust raises on water: cat's paws. Three trains of crests, fanned round the STEADY
// wind (straight on and about 28 and 31 degrees either side), each running at its own speed and
// strong only in its own drifting patches, so the water is broken several ways at once and the
// pattern changes as the gust moves over it. (One train straight across the wind read as flat ruled
// lines.) The directions are fixed: the crests were first turned with the local air, and since a
// crest's place is measured from the map's origin thousands of units off, the gust's every flicker
// of direction swept them across the street each frame and the water shook (reported 2026-11-18).
// Crests some 14 to 22 units apart: at 4 to 10 they read as a fine fizz. They are the water's; the
// gust only raises them where it runs (gustRough). Returns how the surface slopes across x and y.
float2 GustRipples(float3 p){
    float2 base=GustAlong();
    static const float3 kTrains[3]={float3(0,16,.55),float3(-.49,22,.4),float3(.54,13,.35)}; // turn (rad), size, share
    float2 total=0;
    [loop]for(int k=0;k<3;++k){
        float c=cos(kTrains[k].x),s=sin(kTrains[k].x);
        float2 d=float2(base.x*c-base.y*s,base.x*s+base.y*c),n=float2(-d.y,d.x);
        float2 q=p.xy-d*(climateClock.x*(26+10*k));
        float2 slope;Noise3Slope(float3(dot(q,d)/kTrains[k].y,dot(q,n)/(kTrains[k].y*2.2),climateClock.x*(.45+.15*k)+k*5.3),slope);
        float patch=smoothstep(.3,.75,Noise3(float3((p.xy-base*climateClock.x*40)/(220+80*k),k*3.7+climateClock.x*.08)));
        total+=(d*slope.x+n*(slope.y*.45))*kTrains[k].z*patch;
    }
    return total*1.3;
}

float3 TrueSunDirection() {
    float a=radians(CL_sunAzimuth),e=radians(CL_sunElevation);
    return float3(cos(e)*cos(a),cos(e)*sin(a),sin(e));
}
float3 MoonDirection() {
    float a=radians(CL_moonAzimuth),e=radians(CL_moonElevation);
    return float3(cos(e)*cos(a),cos(e)*sin(a),sin(e));
}
// THE KEY LIGHT. The map is lit and shadowed by the sun while it is up and by the moon once it has
// set; at the hand-over both are dark, so the change of direction never shows. SunDirection() and
// SunColor() are the key light everywhere; the sky draws the sun itself (TrueSun*) and the moon.
// C++ twin: ClimateMoonKey / ClimateMoonPower in EnvironmentClimateMath.h.
bool MoonKey() { return CL_sunElevation<0&&CL_moon>0; }
float MoonPower() {
    return max(CL_moon,0)*(.5-.5*cos(CL_moonPhase*6.2831853))*smoothstep(0,1,-CL_sunElevation/6)*
           smoothstep(0,1,CL_moonElevation)*.1;
}
float3 SunDirection() { return MoonKey()?MoonDirection():TrueSunDirection(); }
// The elevation ramp runs warm at the horizon and white overhead; the authored colour
// multiplies it, so 1,1,1 keeps the shipped look and anything else tints the surfaces, the
// sun disk and the sky glow together.
float3 SunTint() { return float3(CL_sunColorR,CL_sunColorG,CL_sunColorB); }
// The ambient fill is skylight plus one grey bounce, and it is the ONLY light most of the frame
// receives once the engine's own lighting is taken away. Leaving it colourless meant the sun
// colour reached the sky and the sun disk but never the light landing on the map. It carries the
// authored tint but NOT the elevation ramp or CL_sunPower, so it neither goes black at night nor
// changes a scene that has not been tinted.
float3 AmbientTint() { return SunTint(); }
float3 TrueSunColor() { return lerp(float3(1,.36,.12),float3(1,.94,.83),saturate((CL_sunElevation+4)/30))*SunTint()*CL_sunPower*smoothstep(0,1,CL_sunElevation); }
float3 SunColor() { return MoonKey()?float3(CL_moonColorR,CL_moonColorG,CL_moonColorB)*MoonPower():TrueSunColor(); }
)HLSL"
#include "EnvironmentSkyRadianceShaders.h"
R"HLSL(
SkyLights ClimateSkyLights(float sunVisibility) {
    SkyLights l;
    l.sun=TrueSunDirection();l.sunTint=SunTint();l.sunlight=TrueSunColor();
    l.sunElevation=CL_sunElevation;l.haze=CL_haze;l.stars=CL_stars;l.visibility=sunVisibility;
    l.moon=MoonDirection();l.moonRadius=radians(CL_moonSize*.5);
    l.moonTint=float3(CL_moonColorR,CL_moonColorG,CL_moonColorB);l.moonBrightness=CL_moon;l.moonPhase=CL_moonPhase;
    return l;
}
// The Environment sky toward a direction. Reflections and the light the fogs and clouds take from
// the sky use the half-step march; the backdrop itself passes fast=false.
float3 SkyColor(float3 ray,float sunVisibility=1,bool fast=true) {
    float3 color=SkyRadiance(ray,ClimateSkyLights(sunVisibility),fast);
    float3 flashDirection=normalize(stormSource.xyz-camera.xyz+float3(0,0,1e-4));
    color+=float3(.55,.7,1)*stormSource.w*.16*pow(saturate(dot(ray,flashDirection)*.5+.5),6);
    return max(color,0);
}
)HLSL"
#include "EnvironmentRainSurfaceShaders.h"
R"HLSL(
// Lighting uses persistent light-space shadow maps, including blockers outside the camera view.
// DOES THIS PIXEL BELONG TO A PLAYER? Players get no world coating (no snow, no wet film) and no
// rain impacts: the world's masks are keyed to map positions and would smear across a moving body.
// Reference implementation and tests: CoatingActorClaims in EnvironmentCoatingMath.h
// (environment-math-tests). Change both together.
//
// A point is body only if it is inside a body-sized capsule around a pawn and does not look like
// the ground (upward-facing below knee height) or like a wall or crate the player is touching
// (a vertical face turned back toward the body axis). The floor under the player sits inside a
// plain column around the pawn, which is why the test is not just a radius.
// EXACT PLAYER MASK. The native skinned player and world-weapon triangles (the same ones that cast
// shadows) are drawn from the camera into playerMask. A point belongs to a player when a texel of
// that mask (its own or a direct neighbour, so the anti-aliased silhouette is covered) holds a surface
// at the point's own position. This is what keeps snow, wet film and rain impacts off bodies, heads,
// gear, weapons and corpses whatever pose they are in; the capsule below stays as the fallback for
// the frame before the first capture. coatingActorCount.y is 1 when the mask holds this frame's players.
bool PlayerMaskClaims(float3 p) {
    bool hit=false;
    [branch]if(coatingActorCount.y>=.5){
        float4 h=mul(viewProjection,float4(p,1));
        if(h.w>1e-4){
            float3 ndc=h.xyz/h.w;
            if(abs(ndc.x)<=1&&abs(ndc.y)<=1){
                float2 px=(ndc.xy*float2(.5,-.5)+.5)*dimensions.xy;
                float tolerance=2.5+.004*length(p-camera.xyz);
                static const int2 taps[5]={int2(0,0),int2(1,0),int2(-1,0),int2(0,1),int2(0,-1)};
                [loop] for(int k=0;k<5;++k) {
                    int2 q=clamp(int2(px)+taps[k],int2(0,0),int2(dimensions.xy)-1);
                    float d=playerMask.Load(int3(q,0));
                    bool empty=camera.w>.5?d<=1e-7:d>=.9999999;
                    if(!empty&&length(World(float2(q)+.5,d)-p)<tolerance){hit=true;break;}
                }
            }
        }
    }
    return hit;
}
// Zero-reprojection variant for taps whose screen pixel `px` is already in registers (SnowLight).
bool PlayerMaskAtPixel(float2 px,float3 p) {
    bool hit=false;
    [branch]if(coatingActorCount.y>=.5){
        float tolerance=2.5+.004*length(p-camera.xyz);
        static const int2 taps[5]={int2(0,0),int2(1,0),int2(-1,0),int2(0,1),int2(0,-1)};
        [loop] for(int k=0;k<5;++k) {
            int2 q=clamp(int2(px)+taps[k],int2(0,0),int2(dimensions.xy)-1);
            float d=playerMask.Load(int3(q,0));
            bool empty=camera.w>.5?d<=1e-7:d>=.9999999;
            if(!empty&&length(World(float2(q)+.5,d)-p)<tolerance){hit=true;break;}
        }
    }
    return hit;
}
// The body's parts between its bones (actorBones), as kBodyParts in EnvironmentFootprintMath.h: from
// bone, to bone, how thick. Part 3 is the head, a ball a little above its bone (BodyPartEnds).
static const float3 kBodyPartsHlsl[16]={
    float3(0,1,6.5),float3(1,2,7),float3(2,3,5.5),float3(3,3,5),
    float3(2,4,5),float3(4,5,3.2),float3(5,6,3),float3(2,7,5),
    float3(7,8,3.2),float3(8,9,3),float3(0,10,5.5),float3(10,11,4.2),
    float3(11,12,3.4),float3(0,13,5.5),float3(13,14,4.2),float3(14,15,3.4)};
// THE BODY AS DRAWN THIS FRAME, from its bones, living or dead. Part of the test below: a point within a part's
// thickness plus a margin for clothes and gear (a little more far away, where a pixel is wider) is
// the player. It follows the pose exactly, whatever the player mask did; with the mask alone, bots
// came out snowed and wet over their shoulders and arms (reported 2026-11-17). The ground round the
// boots is ground: level surface at the height of the ankles is left to the coatings.
bool BonesClaim(float3 p,float3 geometric){
    bool hit=false;
    [branch]if(coatingActorCount.w>=.5){
        float margin=4+.004*length(p-camera.xyz);
        // Every body with bones: the living (as coatingActors) and then the dead.
        int count=(int)coatingActorCount.w;
        [loop]for(int i=0;i<count&&!hit;++i){
            int base=i*16;
            if(actorBones[base].w<.5)continue;
            float3 fromPelvis=p-actorBones[base].xyz;
            if(dot(fromPelvis,fromPelvis)>4900)continue;
            float feet=min(actorBones[base+12].w>.5?actorBones[base+12].z:1e9,actorBones[base+15].w>.5?actorBones[base+15].z:1e9);
            if(geometric.z>.6&&p.z<feet+3)continue;
            [loop]for(int k=0;k<16;++k){
                float3 part=kBodyPartsHlsl[k];
                float4 a=actorBones[base+(int)part.x],b=actorBones[base+(int)part.y];
                if(a.w<.5||b.w<.5)continue;
                float3 from=a.xyz,to=b.xyz;
                if(k==3){float3 up=from-actorBones[base+2].xyz;from+=(dot(up,up)>1?normalize(up):float3(0,0,1))*3.5;to=from;}
                float3 ab=to-from;float t=saturate(dot(p-from,ab)/max(dot(ab,ab),1e-4));
                if(length(p-from-ab*t)<part.z+margin){hit=true;break;}
            }
        }
    }
    return hit;
}
bool CoatingActor(float3 p,float3 geometric) {
    bool hit=PlayerMaskClaims(p)||BonesClaim(p,geometric);
    // Combine the first-person own-body check and the no-mask fallback column check into a single
    // loop over coatingActors[0..count-1] to reduce CFG and loop nesting across coating passes.
    [branch]if(!hit){
        int count=(int)coatingActorCount.x;
        bool checkCols=coatingActorCount.y<=.5;
        bool upward=geometric.z>.6;
        [loop]for(int i=0;i<count;++i){
            float3 o=coatingActors[i].xyz;float radius=coatingActors[i].w;
            if(radius<=0)continue;
            float2 offset=p.xy-o.xy;float over=p.z-o.z;
            float d2=dot(offset,offset);
            float2 eye=abs(camera.xy-o.xy);
            bool floor=geometric.z>.75&&(over<4.5||(over>8&&over<18));
            bool ownHit=!floor&&max(eye.x,eye.y)<14&&camera.z>o.z+24&&camera.z<o.z+80&&d2<196&&over>1.5&&p.z<camera.z+8;
            bool colHit=false;
            if(checkCols&&d2<=radius*radius&&over>=-8&&over<=80){
                float2 radial=d2>1e-4?offset*rsqrt(d2):float2(0,0);
                colHit=!(upward&&over<20)&&!(!upward&&abs(geometric.z)<.35&&d2>1e-4&&dot(geometric.xy,radial)<-.15);
            }
            if(ownHit||colHit){hit=true;break;}
        }
    }
    return hit;
}

// CLUMPS. One pattern, fixed to the map, that scattered snow and tracked-in water are both cut
// from: blobs a foot or two across with smaller ones between. 0..1, even enough that "more than
// 1 - c" covers about the share c of a floor.
float WeatherClumps(float3 world){
    float broad=saturate((Fbm(world*float3(.12,.12,.04))-.24)/.52);
    return saturate(broad*.8+Noise3(world*float3(.37,.37,.12)+7)*.2);
}
// SAND LIES THROUGH THE SNOW'S PATH (drifts, prints, the hole each foot sinks in, map lighting),
// with its own outdoor-and-fallout cover (SnowLies), Poly Haven texture pack (gameTextureInfo.w),
// colour harmonize / original mode and depth. Where both are set the larger one lies.
float GroundDeposit(){return max(CL_snow,CL_sand);}
bool SandLies(){return CL_sand>CL_snow;}
// HOW MUCH SNOW OR SAND LIES HERE, 0..1, and how trodden it is.
//  - Snow: full under open sky, trodden by doors, scattered clumps under cover, none indoors.
//  - Sand: full everywhere outdoors (including under awnings, balconies, eaves and open arches,
//    where open-air reach cover.y stays high and indoor doorway traffic cover.z stays low), with a
//    natural fringe of blown fallout inside building doorways tapering to zero inside closed rooms.
// Both share one WeatherClumps + edge-noise evaluation so fxc compiles one copy inside ApplyCoatings.
float SnowLiesEx(WeatherCoverData wcd,float3 world,float isRoof,out float trodden){
    const bool sand=SandLies();
    float3 cover=wcd.cover;
    float walked=smoothstep(sand?.08:.06,sand?.55:.5,cover.z);
    float clearanceT=saturate((wcd.roofClearance-80.)/240.);
    float windBoost=lerp(.85,1.28,wcd.windSlant)*lerp(.88,1.18,clearanceT);
    float inside=smoothstep(sand?.004:.09,sand?.06:lerp(.50,.36,clearanceT),cover.y*windBoost);
    float open=smoothstep(.02,lerp(.68,.92,clearanceT),cover.x);
    if(sand)open=max(open,smoothstep(.025,.085,cover.y));
    float share=lerp(inside*(sand?.92:.86),1.-(sand?0.:.18*walked*(1.-isRoof)),open);
    trodden=isRoof>.5?0.:saturate(lerp(1.-inside*(sand?.5:.6),walked*(sand?.35:1.),open));
    float res=share>=.995?1.:0.;
    [branch]if(share>.004&&share<.995){
        float2 wd=normalize(coverWind.xy+float2(1e-5,0)),wp=float2(-wd.y,wd.x);
        float3 windP=float3(dot(world.xy,wd)*.65,dot(world.xy,wp)*1.25,world.z);
        float wobble=(Fbm(windP*float3(.030,.030,.02)+13.7)-.5)*(sand?.26:lerp(.22,.34,clearanceT))
                    +(Noise3(world*float3(.26,.26,.12)+3.1)-.5)*.08;
        float smooth=saturate(share+wobble*smoothstep(0.,.28,share)*(1.-smoothstep(.72,1.,share)));
        res=smoothstep(.04,.84,smooth);
    }
    return res;
}
float SnowLies(float3 cover,float3 world,out float trodden){
    WeatherCoverData wcd;
    wcd.cover=cover;wcd.wallProx=0;wcd.cornerConc=0;
    wcd.skyHemisphere=1;wcd.windSlant=1;wcd.roofClearance=140.;
    return SnowLiesEx(wcd,world,0.,trodden);
}
// Sand at rest: a slope steeper than about 34 degrees (its angle of repose) sheds it, feathered
// softly along bevelled curbs and steps; snow clings to steeper tiled roofs.
float DepositSlope(float up,float edgeNoise=.5){
    return SandLies()?smoothstep(.58,.92,up+(edgeNoise-.5)*.14):smoothstep(.2,.65,up);
}
// Snow follows the luminance of the ground it covers, at most SNOW_MAX_LIFT times it, so night ground
// stays dark under snow (issue 135). Mirror of SnowCoverShade in EnvironmentCoatingMath.h.
float SnowCoverShade(float mapLuminance){
    return min(.03+.97*pow(saturate(mapLuminance),.28),SNOW_MAX_LIFT*max(mapLuminance,0));
}
// A lamp seen in water. Mirror of WaterLightGlint and WaterGlintExponent in EnvironmentCoatingMath.h.
float WaterFresnel(float cosine){float m=1-saturate(cosine);return .0204+.9796*m*m*m*m*m;}
float WaterLightGlint(float nDotH,float nDotL,float vDotH,float exponent){
    return nDotL>0&&nDotH>0?WaterFresnel(vDotH)*(exponent+2)/6.2831853*pow(nDotH,exponent)*nDotL*.25:0;
}
float WaterGlintExponent(float puddle,float porous,float detail){
    return lerp((28+72*detail)*(1-porous*.4),100+800*detail,saturate(puddle));
}

// FOOTPRINTS: x = how deep a print is here (thin snow), y = displaced berm height, z = how far down
// players' feet have pressed deep snow/sand (1 is to its bed), all 0..1, from the R16G16B16A16_UNORM
// image of marks around the camera (EnvironmentFootprintMath.h). Blue packs (layer << 8) | berm8.
#define FOOT_SAME_LEVEL 7. // see FootMarksNear
void FootUnpackBlue(float4 b,out float4 layers,out float4 berms){
    float4 raw=round(b*65535.);
    layers=floor(raw/256.);
    berms=saturate((raw-layers*256.)/255.);
}
float3 FootMarksAt(float2 xy,float z){
    float2 g=xy/FOOT_TEXEL-.5;int2 a=(int2)floor(g);float2 f=g-a;float3 sum=0;
    [unroll]for(int k=0;k<4;++k){
        int2 o=int2(k&1,k>>1);
        float4 t=footTexture.Load(int3((a+o)&(FOOT_SIZE-1),0));
        float raw=round(t.z*65535.),layer=floor(raw/256.),berm=saturate((raw-layer*256.)/255.);
        float apart=abs(frac((z/FOOT_LAYER-layer)/256+.5)-.5)*256*FOOT_LAYER;
        sum+=float3(t.x,berm,t.w)*step(apart,FOOT_SAME_LEVEL)*(o.x?f.x:1-f.x)*(o.y?f.y:1-f.y);
    }
    return sum;
}
float3 FootMarks(float3 p){
    if(footInfo.x<.5)return 0;
    float2 d=abs(p.xy-camera.xy);
    float fade=1-smoothstep(.8,.95,max(d.x,d.y)/(FOOT_SIZE*.5*FOOT_TEXEL));
    return fade>0?FootMarksAt(p.xy,p.z)*fade:0;
}
)HLSL"
R"HLSL(// THE LIGHT ON THE SNOW. Snow hides the ground, so it cannot take its shade from the ground's own
// pixel: cobble joints, tile seams and painted lines showed through the cover as if it were a thin
// frost. It takes the scene's light from a ring of taps around the pixel instead, which keeps the
// broad picture (sun and shade, a lamp's pool, the colour of the light) and loses the texture.
// Taps on another surface (a wall behind, the sky, a different height) are left out.
// The ring is tens of pixels wide, and averaged as it stands across a sun shadow's edge it smeared
// every shadow on the snow into a broad, grainy blur; see below for how the shadow is kept sharp.
// Single-pass rational-basis unshadowing of sum_j light_j * w_j / lerp(shadow, 1, seen_j)
// with zero local indexable-temp array spills: u = 1/lerp(.45, 1, s) - 1, exact at s in
// {0, .2, .55, 1} and at shadow = .45 (< 0.05% max relative error on shadow in [.33, 1], s in [0, 1]).
float3 SnowLightUnshadow(float shadow,float3 b0,float3 b1,float3 b2,float3 b3){
    float3 d=1./float3(shadow,lerp(shadow,1.,.2),lerp(shadow,1.,.55))-1.;
    float c1=dot(float3( 0.54223140,-2.56581818,  7.15489991),d);
    float c2=dot(float3(-2.33871525, 9.90042975,-14.96024526),d);
    float c3=dot(float3( 2.09822143,-6.38273779,  7.45055693),d);
    return b0+c1*b1+c2*b2+c3*b3;
}
float SnowSunSide(float3 w){return WorldSunShadowQuick(w+SunDirection()*shadowInfo.y,float3(0,0,1));}
float3 SnowLight(float3 p,float3 color,float sunSeen,float2 centerPixel=float2(-1,-1),float zReachMul=1.){
    float2 pixel=centerPixel;
    if(pixel.x<0){
        float4 h=mul(viewProjection,float4(p,1));
        if(h.w<=1e-4)return color;
        pixel=(h.xy/h.w*float2(.5,-.5)+.5)*dimensions.xy;
    }
    float3 here=ReadSource(pixel,0)/max(frontEffectLift,.02);
    float gain=clamp((dot(color,float3(.2126,.7152,.0722))+.002)/(dot(here,float3(.2126,.7152,.0722))+.002),.25,4);
    float spread=dimensions.y*.026,reach=clamp(6+.025*length(p-camera.xyz),6,26)*zReachMul;
    // The ring of taps is turned and sized differently at every spot on the ground (a pattern fixed
    // to the map, half a unit fine). With one fixed ring every tap carried a shifted copy of the
    // ground's seams, and eight shifted copies of a tiled floor drew a plaid of stripes on the snow.
    // The centre pixel counts for little: it is the one that holds the seam itself.
    // It turns smoothly from place to place (noise, not a hash per half-unit cell): with a ring that
    // jumped at every cell edge, each cell measured the frame's shadow from a different set of taps
    // and a shadow's edge on the snow came out as a staircase of half-unit blocks.
    float turn=Noise3(p*1.6)*12.566371,size=.55+.9*Noise3(p*1.6+19.7);
    float2 turnX=float2(cos(turn),sin(turn))*size,turnY=float2(-turnX.y,turnX.x);
    // THE FRAME'S OWN SHADOW IS TAKEN OUT OF EVERY TAP AND PUT BACK ONCE, AT THIS POINT. Each tap
    // knows whether the sun reaches it (SnowSunSide); the shadowed ones are lifted to what they would
    // be in the sun, all twelve are averaged, and the result is darkened by this point's own
    // filtered sun visibility (`sunSeen`; -1 with no sun or moon maps, which leaves the plain
    // average). A shadow's edge on the snow is then as sharp as the lit world's, and every tap still
    // counts. `shadow` is how dark the frame's shadow is here, shadowed over lit, measured from the
    // taps when both kinds are among them.
    const float3 kLuma=float3(.2126,.7152,.0722);
    float3 b0=0,b1=0,b2=0,b3=0;
    float weight=.25;
    float lit=0,litWeight=0,shade=0,shadeWeight=0;
    // (Loops, not unrolled: written out twelve times this was a quarter of the coatings' program, and
    // the compiler's time grows far faster than the program does.)
    [loop]for(int i=0;i<12;++i){
        float2 q=pixel+(turnX*kSoftTaps[i].x+turnY*kSoftTaps[i].y)*spread;
        if(any(q<0)||any(q>=dimensions.xy))continue;
        float d=ReadSampleDepth(q,0);
        if(IsSky(d)||IsViewmodelSample(q,0))continue;
        float3 w=World(q,d);
        if(PlayerMaskAtPixel(q,w))continue;
        float keep=saturate(2-abs(w.z-p.z)/reach)*saturate(3-length(w-p)/(reach*4));
        [branch]if(keep<=0)continue;
        float tapLift=fogAmbient.w>.5?clamp(fogFrontMask.Load(int3(int2(q),0)).b,.02,64):1;
        float3 light=ReadSource(q,0)/tapLift*gain;float sunlit=1;
        [branch]if(sunSeen>=0)sunlit=SnowSunSide(w);
        float u=1./(.45+.55*sunlit)-1.;
        float3 wk=light*keep;
        b0+=wk;float3 wu=wk*u;b1+=wu;wu*=u;b2+=wu;wu*=u;b3+=wu;
        weight+=keep;
        float l=dot(light,kLuma),inSun=keep*saturate(sunlit*5-4),inShade=keep*saturate(1-sunlit*5);
        lit+=l*inSun;litWeight+=inSun;shade+=l*inShade;shadeWeight+=inShade;
    }
    // Snow in shade is never near black: the sky and the sunlit snow round it light it. Measured from
    // the frame, a corner's own occlusion counted as shadow and the shade under a plank went almost
    // black, down to an eighth of the sunlit snow; a third is the least it takes.
    float shadow=litWeight>.5&&shadeWeight>.5?clamp((shade/shadeWeight)/max(lit/litWeight,1e-4),.33,1):.45;
    float own=sunSeen>=0?lerp(shadow,1,sunSeen):1;
    float3 sum=color/own*.25+SnowLightUnshadow(shadow,b0,b1,b2,b3);
    return sum/weight*own;
}

// DEEP SNOW TAKES EVERY FOOT. The ground the game drew is the BED of the snow; its surface lies
// `deep` units above it, and this is the height of that surface over the bed. Where nobody has
// walked it is level. Where a foot has been it is no higher than the foot's sole went (the image
// keeps how far down each texel was pressed), over a packed layer a fifth as deep where it was
// trodden right down. So a foot on the ground stands in a hole, a foot that swung low ploughed a
// groove, and holes close together are one hole.
float SnowHeight(float3 marks,float deep){
    float bermLift=marks.y*deep*(SandLies()?.34:.38);
    return max(min(deep,(1-marks.z)*SNOW_TOP+.2*deep*marks.z)+bermLift-min(deep,1.4)*marks.x,0);
}
// THE SNOW DOES NOT LIE AS ONE FLAT SHEET. It lies in mounds and hollows: broad swells several
// paces across, lumps a pace or two across on them and small ones on those, fixed to the map. This
// is how much of its depth lies at a spot, about 0.3 to SNOW_RELIEF_MOST. The surface really is that shape: the view ray is walked
// against it, so a mound hides what is behind its crest, a foot sinks deeper in a mound than in a
// hollow, and its slopes take the light.
// GLISTEN. Snow glitters because its top is a litter of ice crystals, each a tiny mirror: the few
// that happen to lie halfway between the eye and the light flash, and a different few flash as
// either moves. Drawn the way games do it (a stationary jittered grid of sparkles, after Shopf and
// Wang & Bowles 2016, "A Robust and Flexible Real-Time Sparkle Effect"): the ground is divided
// into cells fixed to the map, each holding one crystal at a random spot with a random tilt. A
// crystal is a ROUND point about a pixel across, never a whole cell (whole cells flashing showed
// as squares), and it flashes by how nearly its tilt lines up between eye and light, plus a
// fainter flash straight back at the eye so overcast and lamplit snow still twinkles. The cells
// are sized from how much ground a pixel covers, in doubling steps blended into each other, so
// none flickers smaller than a pixel.
// GLINTS ARE SMALL AND NEAR. Sized from the pixel alone, there were as many on screen across a far
// yard as at the feet, and a glint one pixel wide a thousand units off is a crystal the size of a
// plate: the far snow was strewn with big bright dots. A crystal's cell is never more than
// SNOW_GLINT_CELL across however far away it is, and the glints fade out with distance
// (SNOW_GLINT_NEAR to SNOW_GLINT_FAR from the eye), before a cell that size is too small to draw.
#define SNOW_GLINT_CELL 2.
#define SNOW_GLINT_NEAR 220.
#define SNOW_GLINT_FAR 700.
float SnowGlints(float3 p,float3 hv,float3 view,float footprint,float size){
    float2 u=float2(p.x*.83+p.y*.56,p.y*.83-p.x*.56)/size;
    float2 cell=floor(u);
    float3 key=float3(cell,size*37.1);
    float2 spot=.22+.56*float2(Hash31(key),Hash31(key+11.3));
    float3 tilt=normalize(float3(Hash31(key+23.7)-.5,Hash31(key+37.9)-.5,.25+.45*Hash31(key+51.1)));
    float wide=clamp(max(footprint*1.3,.05)/size,.02,.22);
    float point_=1-smoothstep(wide*.35,wide,length(u-cell-spot));
    return point_*(pow(saturate(dot(tilt,hv)),90)+.3*pow(saturate(dot(tilt,view)),220));
}
float SnowGlisten(float3 p,float3 hv,float3 view,float footprint){
    float near=1-smoothstep(SNOW_GLINT_NEAR,SNOW_GLINT_FAR,length(p-camera.xyz));
    [branch]if(near<=0)return 0;
    float level=clamp(log2(max(footprint,1e-3)*9/.25),0,log2(SNOW_GLINT_CELL/.25));
    float size=.25*exp2(floor(level));
    return lerp(SnowGlints(p,hv,view,footprint,size),SnowGlints(p,hv,view,footprint,min(size*2,SNOW_GLINT_CELL)),frac(level))*5*near;
}
// Value noise over the ground plane: four corners a look-up, where Noise3 reads eight.
float Noise2(float2 p){
    float2 a=floor(p),f=frac(p);f=f*f*(3-2*f);
    float4 h=frac(sin(float4(dot(a,float2(127.1,311.7)),dot(a+float2(1,0),float2(127.1,311.7)),dot(a+float2(0,1),float2(127.1,311.7)),dot(a+1,float2(127.1,311.7))))*43758.5453);
    return lerp(lerp(h.x,h.y,f.x),lerp(h.z,h.w,f.x),f.y);
}
// fBm over the ground plane with each octave rotated (iquilezles.org/articles/fbm). 0..1, mean .5.
float SnowFbm(float2 p,int octaves){
    float f=0,a=.5,total=0;
    [loop]for(int i=0;i<octaves;++i){f+=a*Noise2(p);total+=a;p=mul(float2x2(.8,.6,-.6,.8),p)*2.03+17.1;a*=.5;}
    return f/total;
}
// Summed value noise bunches round the middle; stretched to -1..1 with about the spread a product
// of two sines has, so the mounds keep their old height.
float SnowSigned(float n){return clamp((n-.5)*3.2,-1,1);}
float SnowRelief(float2 xy){
    // The mounds are waves, and waves repeat: the same ripple ran in rows across a yard. So the
    // ground they are laid on is first pushed about by slow noise, up to a few mounds' width and a
    // different way everywhere, and the same noise makes the lumps strong in one place and faint
    // in the next. No two stretches of a yard line up.
    // (The push is gentle for its size: one that moves the ground further than about half the
    // distance it changes over folds the waves onto themselves, which drew fine rings everywhere.)
    float2 push=float2(Noise2(xy/610),Noise2(xy.yx/530+31));
    float2 fine=float2(Noise2(xy/170+7),Noise2(xy.yx/190+19));
    xy+=(push-.5)*260+(fine-.5)*60;
    // NOISE, NOT WAVES. The mounds were products of sines, and however the ground was pushed about
    // under them a sine still repeats: from above, the small ripples ran in parallel rows every
    // twenty-odd units, and the whole yard read as one tile laid over and over. They are fBm now
    // (value noise summed over octaves, each octave turned against the last so no grid lines up;
    // after Inigo Quilez, "fBM", iquilezles.org/articles/fbm), at the same three sizes and with the
    // same spread as the waves had.
    float broad=SnowSigned(SnowFbm(xy/150,2));
    float lumps=SnowSigned(SnowFbm(xy/38+float2(5.2,1.3)+broad*.6,3));
    float small=SnowSigned(Noise2(mul(float2x2(.8,.6,-.6,.8),xy)/11+13.7+lumps));
    return min(.85+.25*broad+.2*lumps*(.35+1.3*fine.x)+.08*small*(.4+1.2*fine.y),SNOW_RELIEF_MOST);
}
// The marks at a point: one smoothed read (the sampler wraps and filters), with the height layer
// taken from the nearest texel, which must not be blended. No early exit: a lookup that returns
// early inside a branch sends the shader compiler into a stack overflow.
// A mark belongs to the level it was made on. One made in the street is not drawn on the kerb beside
)HLSL"
R"HLSL(// it, nor the other way: with marks shared across 28 units of height, a trampled patch ran up over a
// kerb as a slab hanging in the air, and its hollow was traced from the pavement as if the street's
// holes lay under it. Seven units takes in a slope under one boot and leaves out a kerb.
float3 FootMarksNear(float3 p){
    float2 uv=p.xy/(FOOT_TEXEL*FOOT_SIZE);
    float4 layers,berms;
    FootUnpackBlue(footTexture.GatherBlue(footSampler,uv),layers,berms);
    float4 same=step(abs(frac((p.z/FOOT_LAYER-layers)/256+.5)-.5)*256*FOOT_LAYER,FOOT_SAME_LEVEL);
    float2 f=frac(uv*FOOT_SIZE-.5);
    float4 share=float4((1-f.x)*f.y,f.x*f.y,f.x*(1-f.y),(1-f.x)*(1-f.y))*same;
    float3 m=float3(dot(share,footTexture.GatherRed(footSampler,uv)),dot(share,berms),dot(share,footTexture.GatherAlpha(footSampler,uv)));
    float2 d=abs(p.xy-camera.xy);
    return m*(1-smoothstep(.66,.97,max(d.x,d.y)/(FOOT_SIZE*.5*FOOT_TEXEL)));
}
float3 FootMarksRound(float3 p,out float melt){
    float2 g=p.xy/FOOT_TEXEL-.5,i=floor(g),t=g-i,s=1-t;
    float2 w0=s*s*s/6,w3=t*t*t/6,w1=(3*t*t*t-6*t*t+4)/6,w2=1-w0-w1-w3;
    float3 m=0;melt=0;
    [loop]for(int k=0;k<4;++k){
        int qx=k&1,qy=k>>1;
        float2 uv=(i+float2(qx,qy)*2)/FOOT_SIZE;
        float u0=qx?w2.x:w0.x,u1=qx?w3.x:w1.x,v0=qy?w2.y:w0.y,v1=qy?w3.y:w1.y;
        float4 weight=float4(u0*v1,u1*v1,u1*v0,u0*v0);
        float4 layers,berms;
        FootUnpackBlue(footTexture.GatherBlue(footSampler,uv),layers,berms);
        float4 apart=abs(frac((p.z/FOOT_LAYER-layers)/256+.5)-.5)*256*FOOT_LAYER;
        float4 share=weight*step(apart,FOOT_SAME_LEVEL);
        m+=float3(dot(share,footTexture.GatherRed(footSampler,uv)),dot(share,berms),dot(share,footTexture.GatherAlpha(footSampler,uv)));
        melt+=dot(weight*step(apart,FOOT_SAME_LEVEL*3),footTexture.GatherGreen(footSampler,uv));
    }
    float2 d=abs(p.xy-camera.xy);
    float fade=1-smoothstep(.66,.97,max(d.x,d.y)/(FOOT_SIZE*.5*FOOT_TEXEL));
    melt*=fade;
    return m*fade;
}
// MELTED: dedicated 8-Gather read (Blue layer + Green melt only), dropping the 8 wasted Red/Alpha
// gathers that FootMarksRound performs for footprint depth & berms (bit-exact, 2x faster).
float SnowMelted(float3 p){
    float2 g=p.xy/FOOT_TEXEL-.5,i=floor(g),t=g-i,s=1-t;
    float2 w0=s*s*s/6,w3=t*t*t/6,w1=(3*t*t*t-6*t*t+4)/6,w2=1-w0-w1-w3;
    float melt=0;
    [loop]for(int k=0;k<4;++k){
        int qx=k&1,qy=k>>1;
        float2 uv=(i+float2(qx,qy)*2)/FOOT_SIZE;
        float u0=qx?w2.x:w0.x,u1=qx?w3.x:w1.x,v0=qy?w2.y:w0.y,v1=qy?w3.y:w1.y;
        float4 weight=float4(u0*v1,u1*v1,u1*v0,u0*v0);
        float4 layers=floor(round(footTexture.GatherBlue(footSampler,uv)*65535.)/256.);
        float4 apart=abs(frac((p.z/FOOT_LAYER-layers)/256+.5)-.5)*256*FOOT_LAYER;
        melt+=dot(weight*step(apart,FOOT_SAME_LEVEL*3),footTexture.GatherGreen(footSampler,uv));
    }
    float2 d=abs(p.xy-camera.xy);
    return melt*(1-smoothstep(.66,.97,max(d.x,d.y)/(FOOT_SIZE*.5*FOOT_TEXEL)));
}
float3 FootMarksSmooth(float3 p){float melt;return FootMarksRound(p,melt);}

// What the eye meets looking at ground point p: the view ray is walked down through the snow from
// its level top until it goes under the surface, so the near wall of a hole hides its floor and the
// far wall stands up behind it. Everything is placed where it is in the world: a hole's floor is
// on the ground where the foot stood and its mouth is `deep` above that, exactly over it. `met` is
// the height at which the ray met the snow (ApplyCoatings hides a player's leg behind the snow
// with it); `marks` and `height` are the snow there, `slope` how its surface leans, and `shadow`
// how far the hole's own wall cuts the sun off. The snow pushed out of a hole is heaped round its
// mouth (the rim): pressed snow nearby, none here.
// The lie of the untrodden snow at a spot: how its mound leans (xy) and its height (z).
float3 SnowLie(float2 xy,float deep){
    static const float2 kAt[5]={float2(0,0),float2(-1,0),float2(1,0),float2(0,-1),float2(0,1)};
    float3 lie=0;
    [loop]for(int i=0;i<5;++i){float h=SnowRelief(xy+kAt[i]*5);lie+=float3(-kAt[i]*h*.1,i==0?h:0);}
    return lie*deep;
}
void SnowTrench(float3 p,float3 view,float3 sun,float deep,float2 tilt,out float3 marks,out float height,out float met,out float level,out float2 slope,out float shadow,out float2 where,float legHeight=-1){
    float down=max(view.z-dot(tilt,view.xy),.12),top=deep*(SNOW_RELIEF_MOST+.40);
    shadow=0;met=0;level=0;marks=0;height=0;slope=0;where=p.xy;
    bool fastUntrodden=false;
    [branch]if(legHeight<0&&footInfo.w>.5){
        float2 spanVec=view.xy*(top/down);
        float spanLen=length(spanVec);
        if(spanLen<=48.){
            float occ=footOccupancy.SampleLevel(footSampler,p.xy/(FOOT_TEXEL*FOOT_SIZE),0);
            int taps=(int)ceil(spanLen/12.);
            [loop]for(int s=1;s<=taps;++s)
                occ=max(occ,footOccupancy.SampleLevel(footSampler,(p.xy+spanVec*(s/(float)max(taps,1)))/(FOOT_TEXEL*FOOT_SIZE),0));
            fastUntrodden=occ<=0;
        }
    }
    // Unified single-SnowRelief loop covering SnowLie (stage 0, 5 taps), entry search (stage 1,
    // 11 taps, skipped if fastUntrodden), and hole walk + bisection (stage 2, skipped if nearby<=0).
    static const float2 kAt[5]={float2(0,0),float2(-1,0),float2(1,0),float2(0,-1),float2(0,1)};
    float3 lie=0;
    float air=top,snowed=0,entered=0,entry=0,nearby=0;
    float along=length(view.xy)/down,drop=1.1/max(along,.05);
    int count=0,stage=0,idx=0,phase=0;
    float above=0,below=0,hWalk=0,last=0,slack=.15;
    [loop]for(int guard=0;guard<72;++guard){
        float2 evalAt=p.xy;
        float curH=0;
        if(stage==0){
            evalAt=p.xy+kAt[min(idx,4)]*5;
        }else if(stage==1){
            curH=idx<6?top*(1-(idx+1)/6.):.5*(air+snowed);
            evalAt=p.xy+view.xy*(curH/down);
        }else{
            curH=phase==0?hWalk:.5*(above+below);
            evalAt=p.xy+view.xy*(curH/down);
        }
        float relRaw=SnowRelief(evalAt);
        if(stage==0){
            lie+=float3(-kAt[min(idx,4)]*relRaw*.1,idx==0?relRaw:0);
            if(++idx>=5){
                lie*=deep;
                if(fastUntrodden)break;
                stage=1;idx=0;
            }
        }else if(stage==1){
            float hit=step(curH,deep*relRaw);
            if(idx<6){float inside=hit*(1-entered);snowed=lerp(snowed,curH,inside);entered=max(entered,inside);air=lerp(curH,air,entered);}
            else{snowed=lerp(snowed,curH,hit);air=lerp(curH,air,hit);}
            if(++idx>=11){
                entry=.5*(air+snowed);
                float2 landing=p.xy+view.xy*(entry/down);
                nearby=footInfo.w>.5?footOccupancy.SampleLevel(footSampler,landing/(FOOT_TEXEL*FOOT_SIZE),0):1;
                if(nearby<=0)break;
                count=(int)min(ceil(entry/drop)+1,48);
                drop=max(drop,entry/47.);
                above=entry;below=0;hWalk=entry;last=entry;slack=.15;phase=0;
                stage=2;idx=0;
            }
        }else{
            float rel=deep*relRaw;
            if(phase==4){level=rel;break;}
            float sh=SnowHeight(FootMarksNear(float3(evalAt,p.z+dot(tilt,evalAt-p.xy))),rel);
            if(phase==0){
                if(sh>=hWalk-slack){above=last;below=hWalk;phase=1;}
                else{above=hWalk;last=hWalk;hWalk=max(hWalk-drop,0);slack=0;if(idx+1>=count)phase=1;}
            }else{
                float under=step(0,sh-curH);
                below=lerp(below,curH,under);above=lerp(curH,above,under);
                phase+=1;
            }
            if(++idx>=count+4)break;
        }
    }
    [branch]if(nearby<=0){
        met=entry;level=lie.z;marks=0;height=level;where=p.xy;
        slope=lie.xy;
    }else{
        met=.5*(above+below);
        float3 q=float3(p.xy+view.xy*(met/down),p.z);q.z+=dot(tilt,q.xy-p.xy);
        where=q.xy;
        // Evaluate centre mark (t=0), eight surrounding marks (t=1..8), and four sun-march walls
        // (t=9..12) through one FootMarksSmooth site instead of three inlined copies of FootMarksRound.
        static const float2 kRound[8]={float2(1,0),float2(-1,0),float2(0,1),float2(0,-1),float2(1,1),float2(-1,1),float2(1,-1),float2(-1,-1)};
        float2 lean=0,press=0;float beside=0,around=0,rim=0;
        float flat=max(length(sun.xy),.05);
        float2 toSun=sun.xy/flat;float rise=max(sun.z,.05)/flat;
        float sunStep=min(deep*.4,2.2)+.3;
        [loop]for(int t=0;t<13;++t){
            int r=min(max(t-1,0),7);
            float2 o=kRound[r];
            float2 off=t==0?float2(0,0):(t<=8?o*(r<4?1.6:3.4):toSun*(sunStep*(t-8)));
            float3 m=FootMarksSmooth(q+float3(off,0));
            if(t==0){
                marks=m;height=SnowHeight(marks,level);
            }else if(t<=8){
                if(r<4){lean-=o*SnowHeight(m,level);press+=o*m.z;beside+=.25*m.z;}else around+=.25*m.z;
                if(t==8){
                    slope=clamp(lean/3.2,-3,3)+lie.xy*(1-marks.z);
                    rim=smoothstep(.02,.45,max(around,beside)-marks.z)*(1-marks.z);
                    height+=.03*deep*rim;
                    slope+=press*rim*deep*.03;
                }
            }else{
                float reach=sunStep*(t-8);
                float wall=SnowHeight(m,level);
                shadow=max(shadow,saturate((wall-height-reach*rise)/(deep*.3+.2)));
            }
        }
        // UNTOUCHED SNOW IN A MARKED TILE IS UNTOUCHED SNOW.
        float touched=saturate(max(max(marks.x,marks.z),max(marks.y,rim))*12+shadow*6);
        where=lerp(p.xy,where,touched);level=lerp(lie.z,level,touched);height=lerp(lie.z,height,touched);
        slope=lerp(lie.xy,slope,touched);met=lerp(entry,met,touched);
    }
}
// The ground a player stands on, for a point on that player: the height of the nearest pawn's feet.
// The point must be on that pawn's own legs, from its feet up: a pawn overhead (one standing on
// another's head, or jumping over) is not the one a chest under its feet belongs to, and taking its
// feet for the ground painted that chest as snow. A pawn in the air (coatingActorCount.z, a bit a
// pawn) stands on nothing: its boots are not in the snow.
bool ActorGround(float3 p,out float ground){
    ground=0;float best=1e9;int count=(int)coatingActorCount.x;uint airborne=(uint)coatingActorCount.z;
    [loop]for(int i=0;i<count;++i){
        float2 o=p.xy-coatingActors[i].xy;float d=dot(o,o),above=p.z-coatingActors[i].z;
        if(coatingActors[i].w>0&&d<best&&above>-6&&above<40&&((airborne>>(uint)i)&1u)==0){best=d;ground=coatingActors[i].z;}
    }
    return best<1600;
}

// IS THE GROUND REALLY THERE? A hole is drawn at the bed under the point where the ray met the snow,
// which is not this pixel's ground point; it is taken to be the same floor carried on. At a step, a
// kerb or a drop it is not: the hole was drawn hanging in the air past the edge, or seen through
// the step. So the bed point is looked up on screen. If what the game drew there is another height
// (and is not something far in front, the gun, or a player standing in the hole) the depth is not
// drawn and the snow there is level. 1 = trust, 0 = do not.
float SnowBedTrust(float3 bed){
    float4 h=mul(viewProjection,float4(bed,1));
    float2 px=(h.xy/max(h.w,1e-4)*float2(.5,-.5)+.5)*dimensions.xy;
    bool on=h.w>1e-4&&all(px>=0)&&all(px<dimensions.xy);
    px=clamp(px,0,dimensions.xy-1);
    float d=ReadSampleDepth(px,0);
    float3 w=World(px,d);
    float off=smoothstep(2.5,6,abs(w.z-bed.z))*(1-smoothstep(16,32,abs(length(w-camera.xyz)-length(bed-camera.xyz))));
    off=IsSky(d)?1:off;
    [branch]if(on&&off>0){if(IsViewmodelSample(px,0)||PlayerMaskAtPixel(px,w))off=0;}
    return on?1-off:1;
}
// HOW WET OPEN GROUND IS where the sky reaches it only in part (the edge of a roof's shelter, the
// sheltered side of a wall in a wind): the share is turned into patches, many where most of the rain
)HLSL"
R"HLSL(// arrives and few where little does, the same clumps as everywhere else. Used as it was, a plain
// amount, the wet ended along the roof's outline in a ruled line, and the sheltered side of a wall
// was a dry rectangle.
float WetOpen(float open,float clumps){
    return open>=.995?1:smoothstep(1-open-.12,1-open+.12,clumps)*step(.004,open);
}
// STANDING WATER at a point on level ground, 0..1: the same pools ApplyCoatings draws, for the
// things that need to know whether a foot came down in one. Leaves snow out (snow has no pools).
float PuddleAt(float3 p){
    bool raining=weatherParams.z==1&&weatherColor.w>0;
    float local=CL_surfaceRadius>0?1-smoothstep(CL_surfaceRadius*.8,CL_surfaceRadius,length(p.xy-float2(CL_surfaceX,CL_surfaceY))):1;
    float3 cover=WeatherCover(p,float3(0,0,1));
    float clumps=WeatherClumps(p+float3(31,17,0));
    float carried=sqrt(smoothstep(.002,.3,cover.y))*(1-.3*smoothstep(.06,.5,cover.z)*(1-cover.x));
    float reached=max(WetOpen(cover.x,clumps),smoothstep(1-carried-.1,1-carried+.1,clumps)*step(.004,carried));
    float exposure=raining&&shelterInfo.x>=0?reached*saturate(weatherColor.w*2):0;
    float puddle=0;
    if(CL_puddles>0){
        float basin=Fbm(p*CL_maskScale)-(.8-.62*saturate(CL_puddles));
        float heightBand=CL_surfaceRadius>0?saturate(1-abs(p.z-CL_puddleHeight)/max(CL_puddleDepth,1)):1;
        puddle=smoothstep(-.02,.13,basin)*local*heightBand;
        if(raining)puddle*=smoothstep(.1,.45,exposure);
    }
    float pool=smoothstep(.78,.92,clumps+.25*smoothstep(.06,.5,cover.z))*local;
    return max(puddle,pool*exposure*step(.001,CL_wet+CL_puddles))*(1-saturate(GroundDeposit()*4));
}
// CS2'S OWN SNOW AND THE CC0 SAND PACKS (gameSnow*, EnvironmentGameTextures.h): laid top-down over
// the map, one repeat every gameTextureInfo.z units. The mip is picked from how many units a pixel
// covers (`footprint`, already stretched for a surface seen edge-on): the coatings run inside
// branches, where a lookup cannot work out its own derivatives.
float2 GameSnowUv(float3 p){return float2(p.x,-p.y)/gameTextureInfo.z;}
float GameTextureLod(float footprint,float texelsPerUnit){return max(log2(max(footprint*texelsPerUnit,1e-4)),0);}
// EVERYTHING CS2'S SNOW MATERIAL CARRIES at a ground point, as csgo_environment reads it:
//  colour (rgb) and its cavities (the colour map's alpha),
//  the normal (rg, hemi-octahedral: CS2's HemiOctAnisoRoughness) as its lean on level ground,
//  the roughness (the normal map's b: rough ridges, smooth specks that sparkle),
//  the height, which also offsets the lookup toward the eye (parallax), so the crust has depth and
//  its relief stays put on the ground as the camera moves.
// `view` points to the eye. v runs down the map's y.
struct GameSnowSample{float3 color;float cavity,rough,height;float2 lean;};
// THE REPEAT, BROKEN UP. One tile of CS2's snow laid over the whole map showed the same pattern every
// 128 units, everywhere (reported 2026-11-18). A smooth noise over the map picks, region by region (a
// couple of repeats across), one of eight offsets into the texture, and neighbouring regions blend
// into each other (Quilez's "texture repetition", technique 3), so no two stretches of snow read
// alike. Offsets only, never a turn, so the crust's normals stay right. `w`: how much of b.
void GameSnowVariant(float2 uv,out float2 a,out float2 b,out float w){
    float l=Noise3(float3(uv*.45,7.3))*8,ia=floor(l);
    a=frac(sin(float2(3,7)*ia)*43.7585);b=frac(sin(float2(3,7)*(ia+1))*43.7585);
    w=smoothstep(.2,.8,l-ia);
}
float4 GameSnowTexel(Texture2D<float4> map,float2 uv,float lod,float2 a,float2 b,float w){
    return lerp(map.SampleLevel(gameTextureSampler,uv+a,lod),map.SampleLevel(gameTextureSampler,uv+b,lod),w);
}
float2 GameSnowPlaneUv(float3 p,float3 surfNormal){
    if(surfNormal.z>=.65)return GameSnowUv(p);
    return (abs(surfNormal.x)>abs(surfNormal.y)?float2(p.y,-p.z):float2(p.x,-p.z))/gameTextureInfo.z;
}
float GameSnowHeightAt(float3 p,float lod,float3 surfNormal=float3(0,0,1)){
    float2 uv=GameSnowPlaneUv(p,surfNormal),a,b;float w;GameSnowVariant(uv,a,b,w);
    return GameSnowTexel(gameSnowHeight,uv,lod,a,b,w).r;
}
GameSnowSample GameSnowAtBank(float3 p,float3 view,float lod,float3 surfNormal,float3 bankUvPos,float bankWeight){
    GameSnowSample s;
    bool side=surfNormal.z<.65;
    float2 uv=bankWeight>.05?GameSnowUv(bankUvPos):GameSnowPlaneUv(p,surfNormal);
    float2 va,vb;float vw;
    GameSnowVariant(uv,va,vb,vw);
    if(!side){
        float h=GameSnowTexel(gameSnowHeight,uv,lod,va,vb,vw).r;
        float maxShift=gameTextureInfo.w>.5?1.0:2.0;
        float2 shift=view.xy/max(view.z,.35)*(h-.5)*(gameTextureInfo.w>.5?1.2:2.4);
        float shiftLen=length(shift);
        if(shiftLen>maxShift)shift*=maxShift/shiftLen;
        uv=GameSnowUv(p+float3(shift,0));
    }
    s.height=GameSnowTexel(gameSnowHeight,uv,lod,va,vb,vw).r;
    float4 c=GameSnowTexel(gameSnowColor,uv,lod,va,vb,vw);
    float4 n=GameSnowTexel(gameSnowNormal,uv,lod,va,vb,vw);
    s.color=c.rgb;s.cavity=c.a;s.rough=n.b;
    float2 t=float2(n.r+n.g-1,n.r-n.g);
    float3 m=normalize(float3(t,max(1-abs(t.x)-abs(t.y),.05)));
    float2 rawLean=float2(m.x,-m.y)/max(m.z,.2);
    s.lean=(side&&bankWeight<=.01)?float2(0,0):rawLean;
    return s;
}
GameSnowSample GameSnowAt(float3 p,float3 view,float lod,float3 surfNormal=float3(0,0,1)){
    return GameSnowAtBank(p,view,lod,surfNormal,p,0.);
}
// The height of the water surface over xy (waterHeightMap, t57: row 0 holds the grid's origin and cell,
// the heights follow), or -1e6 where there is no water or the map has none (no texture bound:
// GetDimensions gives 0).
float WaterLevelAt(float2 xy){
    uint w,h;waterHeightMap.GetDimensions(w,h);
    if(w<3||h<2)return -1e6;
    float3 grid=float3(waterHeightMap.Load(int3(0,0,0)),waterHeightMap.Load(int3(1,0,0)),waterHeightMap.Load(int3(2,0,0)));
    int2 q=int2(floor((xy-grid.xy)/max(grid.z,1e-3)));
    if(any(q<0)||q.x>=(int)w||q.y>=(int)h-1)return -1e6;
    float level=waterHeightMap.Load(int3(q.x,q.y+1,0));
    return level>-5e5?level:-1e6;
}
// Walkable floor height beneath or right in front of p (from groundFogFloorMap, t36), or -1e6
// when no walkable floor exists (building roofs and unplayable upper structures).
float CoatingFloorLayer(int2 q,float zMax){
    float h=-1e6;
    if(all(q>=0)&&all(q<int2(groundFogFloorSize.xy))){
        float4 l=groundFogFloorMap.Load(int3(q,0));
        bool4 ok=(l>-5e5)&&(l<=zMax);
        h=ok.w?l.w:h;
        h=ok.z?l.z:h;
        h=ok.y?l.y:h;
        h=ok.x?l.x:h;
    }
    return h;
}
float CoatingFloorTap(float2 xy,float zMax){
    float2 f=(xy-groundFogFloor.xy)/groundFogFloor.z-.5;
    int2 base=int2(floor(f));float2 t=f-float2(base);
    float4 hs=float4(CoatingFloorLayer(base,zMax),CoatingFloorLayer(base+int2(1,0),zMax),CoatingFloorLayer(base+int2(0,1),zMax),CoatingFloorLayer(base+int2(1,1),zMax));
    float4 ws=float4((1-t.x)*(1-t.y),t.x*(1-t.y),(1-t.x)*t.y,t.x*t.y)+1e-4;
    float best=-1,ref=-1e6;
    if(hs.x>-5e5&&ws.x>best){best=ws.x;ref=hs.x;}
    if(hs.y>-5e5&&ws.y>best){best=ws.y;ref=hs.y;}
    if(hs.z>-5e5&&ws.z>best){best=ws.z;ref=hs.z;}
    if(hs.w>-5e5&&ws.w>best){best=ws.w;ref=hs.w;}
    float4 ok=(hs>-5e5&&abs(hs-ref)<40)?ws:0;
    return best<0?-1e6:dot(hs,ok)/max(dot(ok,1),1e-6);
}
float CoatingFloorHeight(float3 p,float3 normal){
    if(groundFogFloor.w<.5)return -1e6;
    float z=CoatingFloorTap(p.xy,p.z+14);
    if(z<=-5e5&&abs(normal.z)<.75){
        float2 h=normal.xy;float hl=length(h);
        if(hl>.01)z=CoatingFloorTap(p.xy+h*(18/hl),p.z+14);
    }
    // Jumpable props (cars, crates, boxes) often carry their own small nav polygon on top.
    // Probe 44u out in 4 cardinal directions: require >= 3 lower surrounding walkable floors
    // (16..112u below) so continuous raised catwalks, staircases, bridges and balconies stay floors!
    [branch]if(z>-5e5){
        int2 c=int2(floor((p.xy-groundFogFloor.xy)/groundFogFloor.z));
        int stepCells=max(1,(int)round(44.0/max(groundFogFloor.z,1.0)));
        static const int2 kRing[4]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1)};
        float low1=1e6,low2=1e6;int lowerCount=0;
        [loop]for(int k=0;k<4;++k){
            int2 q=c+kRing[k]*stepCells;
            if(any(q<0)||any(q>=int2(groundFogFloorSize.xy)))continue;
            float4 layers=groundFogFloorMap.Load(int3(q,0));
            float nz=-1e6;
            [unroll]for(int j=3;j>=0;--j)if(layers[j]>-5e5&&layers[j]<=p.z+14)nz=layers[j];
            if(nz>-5e5&&nz<z-16&&nz>p.z-112){
                ++lowerCount;
                if(nz<low1){low2=low1;low1=nz;}else if(nz<low2){low2=nz;}
            }
        }
        if(lowerCount>=3)z=low2;
    }
    return z;
}

// IS A MAP LAMP IN SIGHT OF THIS WATER? Map lamps have no shadow map in this pass, so a lamp in the
// next room would shine in a puddle through the wall. The line from the water to the lamp is walked
// on screen, densest near the water: where two samples running lie well behind what the frame drew
// there, a wall or a ceiling is in the way. (One sample behind is a pole or a rail the line passes
// behind, not a wall.) What is off screen counts as clear. The walk stops short of the lamp by
// `stopShort` so the fixture's own shade does not hide its bulb.
float MapLampSeen(float3 origin,float3 lamp,float stopShort){
    float3 toward=lamp-origin;float length0=length(toward);
    float reach=max(length0-stopShort,0);
    toward/=max(length0,1e-4);
    float seen=1;int behind=0;
    [loop]for(int i=1;i<=16;++i){
        float u=i/16.;
        float4 c=mul(viewProjection,float4(origin+toward*(reach*u*u),1));
        if(c.w<=1){behind=0;continue;}
        float2 pixel=ClipPixel(c);
        if(any(pixel<0)||any(pixel>=dimensions.xy)){behind=0;continue;}
        float d=ReadSceneMarch(pixel);
        if(IsSky(d)){behind=0;continue;}
        float scene=SceneViewDepth(pixel,d);
        behind=c.w-scene>max(4,scene*.015)?behind+1:0;
        if(behind>=2){seen=0;break;}
    }
    return seen;
}


// WATER UNDER OUR LIGHTING. With the map's lighting taken over, the engine draws its water unlit: a
// flat dark sheet over the pool (the owner, 2026-11-23). Water writes no depth, so this pixel is the
// pool's bed (`bed`, already lit by us as `base`). It is shaded as the water the eye looks through:
// the bed seen darker and cooler through it, and over it what the surface mirrors at the point the
// view ray crosses it (the probes, the screen and the world trace, as the wet street does), by water's
// Fresnel. A slow, slight swell keeps the mirror alive.
float2 WaterPixel(float3 world){float4 c=mul(viewProjection,float4(world,1));return (c.xy/max(c.w,1e-4)*float2(.5,-.5)+.5)*dimensions.xy;}
float3 WaterLampGlints(float3 s,float3 n,float3 v,float2 pixel){
    const uint records=(uint)relightDebug.y;
    if(records==0||(relightDebug.w<=0&&records>192))return 0;
    uint tileRow=0,sliceRow=0;
    if(relightDebug.w>0){
        const float clipW=dot(float4(s,1),asfloat(relightClusterRows[5]));
        uint4 list=relightClusterRows[0],grid=relightClusterRows[3];
        float4 slices=asfloat(relightClusterRows[4]);
        uint2 tile=(uint2)pixel>>grid.x;
        tileRow=(tile.y*grid.y+tile.x)*list.z+list.y;
        sliceRow=(uint)clamp(clipW*slices.x,0,slices.y)*list.z+list.x;
    }
    float3 glint=0;
    // A tight highlight: the ripples, not the lobe, spread each light into its glints. A broad lobe
    // summed over hundreds of lamps washed the whole pool pale.
    const float a2=.00015;
    [loop]for(uint i=0;i<records;++i){
        if(relightDebug.w>0&&((relightMasks[tileRow+i/32]&relightMasks[sliceRow+i/32])&(1u<<(i%32)))==0)continue;
        const uint base=i*30;
        const float4 p=float4(s,1);
        float4 clip=float4(dot(relightRecords[base+0],p),dot(relightRecords[base+1],p),dot(relightRecords[base+2],p),dot(relightRecords[base+3],p));
)HLSL"
R"HLSL(        if(clip.w==0)continue;
        clip.xyz/=clip.w;
        if(abs(clip.x)>1||abs(clip.y)>1||clip.z<0||clip.z>1)continue;
        const float4 position=relightRecords[base+8];
        const float4 attenuation=relightRecords[base+9];
        const float3 radiance=relightRecords[base+10].rgb;
        const float3 delta=position.xyz-s;
        const float d2=max(dot(delta,delta),1e-6),d=sqrt(d2);
        const float3 l=delta/d;
        const float nl=saturate(dot(n,l));
        if(nl<=0)continue;
        const float falloff=position.w/max(position.w,d2)*saturate(attenuation.x+attenuation.y*d);
        const float3 h=normalize(l+v);
        const float nh=saturate(dot(n,h)),dd=nh*nh*(a2-1)+1;
        const float spec=a2/(3.14159*dd*dd)*(.02+.98*pow(1-saturate(dot(h,v)),5))/max(4*saturate(dot(n,v)),.05);
        glint+=radiance*falloff*spec*nl;
    }
    return glint;
}
float3 WaterSurfaceShade(float3 base,float3 bed,float level){
    float3 toEye=normalize(camera.xyz-bed);
    if(toEye.z<=.02)return base;
    float3 s=bed+toEye*max(0,(level-bed.z)/toEye.z);
    float t=climateClock.x*.6;
    float2 swell=float2(Noise3(float3(s.xy*.045,t))-.5,Noise3(float3(s.yx*.045+7.3,t))-.5)*.16
                +float2(Noise3(float3(s.xy*.16,t*1.7)+3.1)-.5,Noise3(float3(s.yx*.16,t*1.7)+9.4)-.5)*.05
                // Chop: small, quick ripples that break each lamp's reflection into separate glints.
                +float2(Noise3(float3(s.xy*.55,t*2.6)+5.7)-.5,Noise3(float3(s.yx*.55,t*2.6)+1.9)-.5)*.32;
    float3 n=normalize(float3(swell,1));
    float3 v=normalize(camera.xyz-s);
    float3 r=reflect(-v,n);
    float fresnel=.02+.98*pow(1-saturate(dot(n,v)),5);
    // Water swallows most of the light that comes up from its bed: a pool reads dark, its colour
    // carried by what it mirrors (a pale relit bed through it read as a flat blue-grey sheet).
    float3 seen=base*float3(.24,.28,.29)*(1-saturate((level-bed.z)/80)*.4);
    float3 mirrored=seen;
    [branch]if(reflectionInfo.x>0){float found;float3 probe=OffScreenReflection(s,r,.05,found);mirrored=lerp(mirrored,probe,found);}
    mirrored=WetScreenReflection(s,n,r,mirrored);
    mirrored=WorldReflectionRoughness(s,n,r,mirrored,.05);
    // Looking down, water mirrors little (Fresnel): what it shows there is the lamps' glints, not a
    // wash of whatever the trace found (a fixed share of it read as blue specks over the pool).
    float3 shaded=lerp(seen,mirrored,saturate(fresnel*1.6+.08));
    // GLINTS: every map light that reaches the surface leaves its own sharp highlight on the ripples,
    // from any angle, as the game's water does (the owner, 2026-11-23). Only the lights the frame's
    // clusters list for this pixel are visited.
    shaded+=WaterLampGlints(s,n,v,WaterPixel(s));
    return shaded;
}
// Fine distance-faded granular mineral/crumb relief across snow & sand surfaces, amplified on
// disturbed footprint troughs, walls, and displaced berms.
void GranularMicro(float3 p,bool sand,float disturbed,float footprint,out float2 grainLean,out float grainVal){
    float s1=sand?2.4:1.45,s2=sand?5.6:3.5;
    float fade1=CoatingDetailFade(footprint,s1),fade2=CoatingDetailFade(footprint,s2);
    float2 r1=float2(p.x*.866-p.y*.5,p.x*.5+p.y*.866)*s1;
    float2 r2=float2(p.x*.643+p.y*.766,-p.x*.766+p.y*.643)*s2;
    float g1=Noise2(r1)-.5,g2=Noise2(r2)-.5;
    float dx=0,dy=0;
    [branch]if(fade1>0){
        dx+=(Noise2(r1+float2(.28,0))-Noise2(r1-float2(.28,0)))*fade1*s1;
        dy+=(Noise2(r1+float2(0,.28))-Noise2(r1-float2(0,.28)))*fade1*s1;
    }
    [branch]if(fade2>0){
        dx+=(Noise2(r2+float2(.28,0))-Noise2(r2-float2(.28,0)))*fade2*s2*.55;
        dy+=(Noise2(r2+float2(0,.28))-Noise2(r2-float2(0,.28)))*fade2*s2*.55;
    }
    float strength=(sand?.12:.09)*(1+1.55*disturbed);
    grainLean=float2(-dx,-dy)*strength;
    grainVal=(g1*.65+g2*.35)*(fade1*.7+.3)*(1+1.3*disturbed);
}

// 3D WALL/CORNER DRIFT & OPEN-GAP CLASSIFICATION HELPERS (Track A).
// Which way the floor's drift leans away from the walls near it (xy) and how surely (z). Read between
// the cover volume's cells: from the nearest cell alone the lean was one value over a whole cell and
// turned at its border, and the floor by a wall was shaded in squares as wide as the cells.
float3 FloorWallGradient(float3 world){
    static const float2 kSide[4]={float2(1,0),float2(-1,0),float2(0,1),float2(0,-1)};
    float2 cell=1/max(coverScale.xy,1e-4),grad=0;
    [loop]for(int i=0;i<4;++i){
        float4 near0,slant;CoverReach8(world+float3(kSide[i]*cell,0),near0,slant);
        grad+=kSide[i]*(near0.z+near0.w);
    }
    float mag=length(grad);
    return float3(-grad/max(mag,1e-3),saturate(mag*1.6));
}
float2 DriftWindRipples(float3 p,float2 windDir,bool sand,float footprint){
    float freq=sand?.14:.06;
    float fade=CoatingDetailFade(footprint,freq);
    float2 res=0;
    [branch]if(fade>0){
        float2 wPerp=float2(-windDir.y,windDir.x);
        float along=dot(p.xy,windDir),across=dot(p.xy,wPerp);
        [branch]if(sand){
            float warp=(Fbm(float3(along*.028,across*.014,p.z*.02)+11.3)-.5)*3.4;
            float ph=along*.54+warp;
            float slope=(cos(ph)+.45*cos(ph)*cos(ph))*fade;
            float patch=.45+.55*Noise2(float2(along*.018,across*.012)+4.7);
            res=windDir*(slope*.16*patch);
        }else{
            float2 sp=float2(along*.032,across*.075);
            static const float2 kOff[4]={float2(.25,0),float2(-.25,0),float2(0,.25),float2(0,-.25)};
            float dx=0,dy=0;
            [loop]for(int k=0;k<4;++k){
                float n=Noise2(sp+kOff[k]);
                if(k==0)dx+=n;else if(k==1)dx-=n;else if(k==2)dy+=n;else dy-=n;
            }
            res=(windDir*(-dx*.06)+wPerp*(-dy*.11))*fade;
        }
    }
    return res;
}
struct SurfaceClass {
    float topMask;
    float isRoof;
    float roofMod;
};
SurfaceClass ClassifyCoatingSurface(float3 p,float3 coatingNormal,WeatherCoverData wcd,float floorZ,bool hasFloorMap,bool sand,float propsOn){
    SurfaceClass sc;sc.topMask=1;sc.isRoof=0;sc.roofMod=1;
    if(hasFloorMap){
        if(floorZ>-5e5){
            float aboveFloor=p.z-floorZ;
            float isGround=1-smoothstep(10,18,aboveFloor);
            float isProp=smoothstep(10,18,aboveFloor)*(1-smoothstep(86,104,aboveFloor));
            float isHighRoof=smoothstep(86,104,aboveFloor);
            sc.isRoof=isHighRoof;
            float roofSand=saturate(smoothstep(185.,72.,aboveFloor)*.55+.10);
            sc.topMask=saturate(isGround+isProp*propsOn+(sand?isHighRoof*roofSand:isHighRoof));
        }else if(coatingNormal.z>.35){
            int2 c=int2(floor((p.xy-groundFogFloor.xy)/groundFogFloor.z));
            int stepC=max(1,(int)round(96./max(groundFogFloor.z,1.)));
            static const int2 kOut[4]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1)};
            float nearFloor=-1e6;
            [loop]for(int k=0;k<4;++k){
                int2 q=c+kOut[k]*stepC;
                if(any(q<0)||any(q>=int2(groundFogFloorSize.xy)))continue;
                float4 ls=groundFogFloorMap.Load(int3(q,0));
                [unroll]for(int j=3;j>=0;--j)if(ls[j]>-5e5&&ls[j]<=p.z+24)nearFloor=max(nearFloor,ls[j]);
            }
            if(nearFloor>-5e5){
                float rel=p.z-nearFloor;
                float isGround=1-smoothstep(24,42,rel);
                float isMid=smoothstep(24,42,rel)*(1-smoothstep(68,88,rel));
                float isRoof=smoothstep(68,88,rel);
                sc.isRoof=isRoof;
                float roofSand=saturate(smoothstep(185.,72.,rel)*.55+.10);
                sc.topMask=saturate(isGround+isMid*lerp(.65,1.,propsOn)+(sand?isRoof*roofSand:isRoof));
            }else{
                sc.isRoof=smoothstep(.55,.85,wcd.skyHemisphere);
                sc.topMask=sand?lerp(.85,.18,sc.isRoof):1.;
            }
        }
    }else if(shelterInfo.x>0&&coatingNormal.z>.6){
        static const float2 kRaisedRing[4]={float2(.7071,.7071),float2(-.7071,.7071),float2(.7071,-.7071),float2(-.7071,-.7071)};
        float lowOpen=0,deepOpen=0;
        [loop]for(int k=0;k<4;++k){float2 at=p.xy+kRaisedRing[k]*56;lowOpen+=SkyTap(float3(at,p.z-14));deepOpen+=SkyTap(float3(at,p.z-110));}
        float raised=smoothstep(2.4,3.8,lowOpen),roof=raised*smoothstep(2.4,3.8,deepOpen);
        sc.isRoof=roof;
        sc.topMask=saturate(1-raised+(raised-roof)*propsOn+(sand?roof*.18:roof));
    }
    if(!sand&&sc.isRoof>.5){
        float pitched=smoothstep(.96,.62,coatingNormal.z);
        float slide=Fbm(p*float3(.022,.022,.035)+9.2);
        sc.roofMod=lerp(1.,.76+.28*smoothstep(.25,.75,slide),pitched*.75);
    }
    return sc;
}
struct WallDriftResult {
    float bankMask;
    float corner;
    float2 outDir;
    float above;
};
// Mirrors of WallStepFace and WallDustReach in EnvironmentCoatingMath.h.
float WallStepFace(float rise,float above){
    return smoothstep(2.,5.,rise)*(1.-smoothstep(12.,18.,rise))*(1.-smoothstep(rise,rise+4.,above));
}
float WallDustReach(float reach,float rise){return min(reach,max(rise*.6,4.));}
WallDriftResult ComputeWallDrift(float3 p,float3 coatingNormal,WeatherCoverData wcd,float amount,bool hasFloorMap,bool sand){
    WallDriftResult r;
    r.bankMask=0;r.corner=0;r.outDir=float2(1,0);r.above=1e4;
    [branch]if(hasFloorMap&&abs(coatingNormal.z)<.72){
        float2 h=coatingNormal.xy;float hl=max(length(h),1e-3);float2 outDir=h/hl;
        r.outDir=outDir;
        // THE WALL IS MEASURED ON THE MAP'S GEOMETRY: the ground just in front of the face and the top just
        // behind it, from the sky map. The walking map stands in only where a roof hides the ground.
        float probe=clamp(shelterDirection.w*1.5,4.,8.);
        float ground=SkyGroundHeight(float3(p.xy+outDir*probe,p.z));
        float top=SkyGroundHeight(float3(p.xy-outDir*probe,p.z));
        // Ground just above this point is a sheet over it (an awning), not what this wall stands on. The
        // walking map may hold that sheet too, so there it is asked only for a floor well below.
        const bool seen=ground>p.z-200.&&ground<=p.z+2.;
        float highest=ground>p.z+2.&&ground<=p.z+24.?p.z-24.:p.z+14.;
        float front=seen?ground:CoatingFloorTap(p.xy+outDir*18.,highest);
        [branch]if(front<=-5e5)front=CoatingFloorTap(p.xy+outDir*44.,highest);
        float above=max(p.z-front,0.); // under the map's floor is still the wall's foot
        r.above=front>-5e5?above:1e4;
        [branch]if(front>-5e5&&above<=32.){
            float4 f0=0,f1=float4(1,1,1,1);
            CoverReach8(float3(p.xy+outDir*14.,front+18.),f0,f1);
            // The cover volume is smooth. The sky map ends in squares, so it only stands in where there is no volume.
            float frontOpen=coverLow.w>.5?smoothstep(sand?.03:.10,sand?.16:.44,f0.x)
                                         :shelterInfo.x>0?SkyTap(float3(p.xy+outDir*18.,front+22.)):1.;
            [branch]if(frontOpen>.01){
                // WHAT LIES AT A WALL'S FOOT IS A DUSTING, thick at the floor and gone 8 to 20 units up. It has no
                // top edge, because the floor map is a few units out in places: a drift with an edge hung over the
                // floor there as a bright stripe, and stood in blocks where the map changes cell. Nothing here may
                // ask the walking map what the wall belongs to (a crate, a yard): each such guess is a yes or a no
                // per map cell, and drew its cells on the wall as squares.
                float rise=seen?top-front:CoatingFloorTap(p.xy-outDir*14.,p.z+14.)-front;
                r.corner=coverLow.w>.5?max(f0.w,wcd.cornerConc):0.;
                float reach=lerp(9.,17.,Fbm(float3(p.xy*.014,0)+41.7))*lerp(1.,1.35,r.corner)
                    *lerp(.55,1.35,saturate(sand?CL_sandDepth:CL_snowDepth))*saturate(amount*1.35);
                [flatten]if(seen)reach=WallDustReach(reach,rise);
                float left=saturate(1.-above/max(reach,1.));
                float dust=left*left*(.75+.5*Noise3(p*float3(.09,.09,.16)+11.9));
                // The upright face of a step is no taller than the dusting: bare at its lip, it drew a dark line along
                // every stair. It is dusted evenly instead.
                r.bankMask=max(saturate(dust),WallStepFace(rise,above)*.7)*.9*frontOpen;
            }
        }
    }
    return r;
}

struct CoatingContext {
    float3 sun,view;
    float local,distCam,footprint,rawNoise,noise,up;
    WeatherCoverData wcd;
    float gustAmount,gustLoad;
    float2 gustAir;
};
CoatingContext CoatingContextAt(float3 p,float3 coatingNormal,bool raining,out float3 sharedCover,out bool hasSharedCover) {
    CoatingContext ctx;
    ctx.sun=SunDirection();
    ctx.view=normalize(camera.xyz-p);
    float radius=CL_surfaceRadius;
    ctx.local=radius>0?1-smoothstep(radius*.8,radius,length(p.xy-float2(CL_surfaceX,CL_surfaceY))):1;
    ctx.distCam=length(p-camera.xyz);
    ctx.footprint=2*ctx.distCam/max(1,dimensions.y*length(viewProjection[1].xyz));
)HLSL"
R"HLSL(    ctx.footprint/=max(.2,abs(dot(coatingNormal,ctx.view)));
    ctx.rawNoise=Fbm(p*CL_maskScale);
    ctx.noise=lerp(.5,ctx.rawNoise,CoatingDetailFade(ctx.footprint,CL_maskScale));
    ctx.up=smoothstep(.35,.85,coatingNormal.z);
    ctx.wcd=WeatherCoverFull(p,coatingNormal,raining?1:.12);
    ctx.gustAmount=0;ctx.gustLoad=0;ctx.gustAir=0;
    [branch]if(CL_gusts>0&&windFluidWindow.z>0){
        float4 air=WindAt(p);
        ctx.gustAmount=GustAmount(air)*GustShown();
        ctx.gustAir=air.xy;
        ctx.gustLoad=GustCarried(air);
    }
    float3 cover=ctx.wcd.cover;
    [branch]if(shelterInfo.x>0&&coatingNormal.z>.6&&cover.x<.9&&(coverLow.w<.5||cover.y>.35)){
        static const float2 kFootRing[4]={float2(1,0),float2(-1,0),float2(0,1),float2(0,-1)};
        float ring=0;
        [loop]for(int k=0;k<4;++k)ring=max(ring,SkyTap(p+float3(kFootRing[k]*16,6)));
        cover.x=max(cover.x,ring*.9);
        cover.y=max(cover.y,ring*.6);
        ctx.wcd.cover=cover;
    }
    sharedCover=cover;hasSharedCover=true;
    return ctx;
}
// The snow or sand as a surface, before any light falls on it: what SnowSurfacePS hands to ray tracing.
static float3 snowSurfaceAlbedo=0,snowSurfaceNormal=float3(0,0,1);
static float snowSurfaceRough=1,snowSurfaceOpen=1;
// `surfaceOnly` stops once that surface is known and leaves the light to the caller.
float3 ApplyCoatingsSnowBody(float3 color,float3 p,float3 coatingNormal,float3 untouched,float legHeight,CoatingContext ctx,bool viewmodel,float2 screenPixel,out float snowOut,const bool surfaceOnly=false) {
    float3 sun=ctx.sun,view=ctx.view;
    float local=ctx.local,footprint=ctx.footprint,noise=ctx.noise,up=ctx.up;
    WeatherCoverData wcd=ctx.wcd;
    float gustAmount=ctx.gustAmount,gustLoad=ctx.gustLoad;
    float2 gustAir=ctx.gustAir;
    float2 windDir=gustAmount>.05?normalize(gustAir+float2(1e-5,0)):normalize(coverWind.xy+float2(1e-5,0));
    const bool sand=SandLies();
    float trodden=0,melted=0,buried=0;
    float drift=Fbm(p*CL_maskScale*.3+31);
    float amount=sand?saturate(CL_sand*lerp(.82,1.45,drift)+smoothstep(.85,1,CL_sand)*.35)
                     :saturate(GroundDeposit()*lerp(1,1.7,drift));
    bool hasFloorMap=groundFogFloor.w>.5;
    float floorZ=hasFloorMap?CoatingFloorHeight(p,coatingNormal):-1e6;
    float propsOn=sand?CL_sandProps:CL_snowProps;
    SurfaceClass sc=ClassifyCoatingSurface(p,coatingNormal,wcd,floorZ,hasFloorMap,sand,propsOn);
    float shelterFade=SnowLiesEx(wcd,p,sc.isRoof,trodden);
    [branch]if(footInfo.x>.5&&sc.isRoof<.5){melted=SnowMelted(p);shelterFade*=1-melted;}
    WallDriftResult wd=ComputeWallDrift(p,coatingNormal,wcd,amount,hasFloorMap,sand);
    float sideDeposit=wd.bankMask*saturate(amount*1.45)*(1.-melted);
    float bankCorner=wd.corner;
    float2 bankOutDir=wd.outDir;
    float topDeposit=DepositSlope(coatingNormal.z,noise)*sc.topMask*sc.roofMod;
    float topSnow=topDeposit*CoatingCoverage(amount,noise,sand?.24:.18)*shelterFade;
    float snow=local*max(topSnow,sideDeposit);
    float bankWeight=local*sideDeposit*smoothstep(.72,.30,coatingNormal.z);
    float3 bankUvPos=p;
    if(bankWeight>.01){
        float2 tangXY=float2(-wd.outDir.y,wd.outDir.x);
        bankUvPos=p+float3(wd.outDir*(wd.above*.68)+tangXY*(wd.above*.42),0);
    }
    float floorBank=0;
    if(coatingNormal.z>=.60&&coverLow.w>.5&&wcd.wallProx>.04){
        floorBank=saturate(wcd.wallProx*.65+wcd.cornerConc*.75)*smoothstep(.60,.82,coatingNormal.z);
        bankCorner=max(bankCorner,wcd.cornerConc);
    }
    {
        float level=WaterLevelAt(p.xy);
        [branch]if(level>-5e5&&p.z<level+3){
            float fleck=smoothstep(.7,.88,Fbm(p*float3(.08,.08,.08)+13.1)*.6+Noise3(p*float3(.45,.45,.45)+2.2)*.4);
            snow*=fleck*.28*(1-smoothstep(1.5,4,abs(p.z-level)));
        }
    }
    [branch]if(gameTextureInfo.x>.5&&snow>0&&snow<1){
        float lodH=GameTextureLod(footprint,(gameTextureInfo.w>.5?1024:2048)/gameTextureInfo.z);
        float hgt=bankWeight>.05?GameSnowHeightAt(bankUvPos,lodH,float3(0,0,1)):GameSnowHeightAt(p,lodH,coatingNormal);
        // Not on a wall: the texture is stretched up it there, and cut the dusting into teeth.
        snow=saturate(snow+(hgt-.5)*(sand?1.5:2.4)*smoothstep(.3,.72,coatingNormal.z)*snow*(1-snow));
    }
    snowLaid=saturate(snow);
    [branch]if(snow>0) {
        float3 snowNormal=bankWeight>.02
            ?normalize(lerp(coatingNormal,float3(bankOutDir*.6,.8),bankWeight))
            :normalize(lerp(coatingNormal,float3(0,0,1),snow*(coatingNormal.z>.5?.55:.12)));
        [branch]if(floorBank>.04&&coatingNormal.z>=.60){
            float3 wg=FloorWallGradient(p+float3(0,0,8.));
            if(wg.z>.02){
                float tiltMag=smoothstep(.15,.95,floorBank)*wg.z*(sand?.46:.54);
                snowNormal=normalize(snowNormal+float3(wg.xy*tiltMag,0.));
            }
        }
        float dent=0,sunk=0,berm=0,trenchLight=1;
        float3 onSnow=bankWeight>.05?bankUvPos:p;
        float driftSeen=drift;
        {
            float bankBoost=1.+floorBank*(sand?.75:1.15);
            float deep=max((SandLies()?SAND_DEPTH*CL_sandDepth:SNOW_DEPTH*CL_snowDepth)*snow*lerp(.3,1,smoothstep(.35,.7,drift))*(1-.5*trodden)*bankBoost,.6);
            float seen=CoatingDetailFade(footprint,.2)*(1-saturate(melted*4));
            [branch]if(footInfo.x>.5&&seen>0&&coatingNormal.z>.65){
                float3 m;float height,met,full,shadow;float2 slope,where;
                float2 tilt=coatingNormal.z>.5?clamp(-coatingNormal.xy/coatingNormal.z,-.5,.5):float2(0,0);
                SnowTrench(p,view,sun,deep,tilt,m,height,met,full,slope,shadow,where,legHeight);
                [branch]if(any(where!=p.xy))seen*=SnowBedTrust(float3(where,p.z+dot(tilt,where-p.xy)));
                buried=saturate((met-legHeight+.9)/1.4);
                float3 level=snowNormal;
                snowNormal=normalize(snowNormal+float3(slope,0)*seen);
                dent=m.x*seen;
                berm=m.y*seen;
                sunk=saturate(1-height/max(full,.1))*seen;
                trenchLight=(1+.9*(1-.6*CL_relight)*(dot(snowNormal,sun)-dot(level,sun)))*(1-.5*shadow*seen)*(1-.3*sunk*(.8+.4*Noise3(onSnow*.9)));
                snow*=1-m.x*(SandLies()?.12+.2*trodden:.3+.45*trodden)*seen*saturate(1.5-deep*.4);
            }
        }
        const bool gameSnow=gameTextureInfo.x>.5;
        float3 levelSnow=snowNormal;
        float2 gLean=0;float gVal=0;
        float disturbed=saturate(sunk*1.35+berm*1.7+dent*1.1);
        GranularMicro(onSnow,sand,disturbed,footprint,gLean,gVal);
        float2 rippleLean=DriftWindRipples(onSnow,windDir,sand,footprint)*saturate(max(up,bankWeight)*(.55+.65*max(floorBank,bankWeight)));
        GameSnowSample game=(GameSnowSample)0;
        game.color=1;game.cavity=1;game.rough=.75;game.height=.5;
        float reliefWeight=max(up,bankWeight);
        float2 totalLean=gLean+rippleLean;
        [branch]if(gameSnow){
            game=GameSnowAtBank(onSnow,view,GameTextureLod(footprint,(gameTextureInfo.w>.5?1024:2048)/gameTextureInfo.z),coatingNormal,bankUvPos,bankWeight);
            totalLean+=game.lean*(sand?1.15:1.);
        }
        if(bankWeight>.05){
            float3 tAxis=normalize(cross(float3(0,0,1),float3(bankOutDir,0)));
            float3 bAxis=normalize(cross(snowNormal,tAxis));
            snowNormal=normalize(snowNormal+(tAxis*totalLean.x+bAxis*totalLean.y)*snow*reliefWeight*.85);
        }else{
            snowNormal=normalize(snowNormal+float3(totalLean,0)*snow*up);
        }
        float snowLit=saturate(dot(snowNormal,sun));
        float sunSoft=shadowInfo.x>=.5?WorldSunShadowSoft(p+sun*shadowInfo.y,snowNormal,viewmodel):1;
        float visibility=CL_contactShadows>0?sunSoft:1;
        float3 sandTarget=float3(CL_sandColorR,CL_sandColorG,CL_sandColorB);
        float3 snowAlbedo=sand?sandTarget:float3(.94,.97,1);
        [branch]if(gameSnow){
            float4 mean=gameSnowColor.SampleLevel(gameTextureSampler,float2(.5,.5),16);
            if(sand){
                float3 harm=sandTarget*clamp(game.color/max(mean.rgb,.05),.42,1.6);
                float3 grain=lerp(game.color,harm,saturate(CL_sandHarmonize));
                snowAlbedo=grain*lerp(.84,1.04,game.cavity);
            }else{
                snowAlbedo=snowAlbedo*clamp(game.color/max(mean.rgb,.05),.4,1.25)*clamp(game.cavity/max(mean.a,.05),.5,1.1);
            }
        }
        snowAlbedo*=1+gVal*(sand?float3(.15,.13,.11):float3(.08,.07,.06));
        float crease=smoothstep(.65,1.,floorBank);
        if(crease>.01){
            float3 creaseTint=sand?float3(.96,.91,.83):float3(.88,.93,1.02);
            snowAlbedo*=lerp(float3(1,1,1),creaseTint,crease*.40);
            snowAlbedo*=1.-(sand?.14:.09)*bankCorner*crease;
        }
        if(surfaceOnly){
            // The same tints the lit path lays on below, without the sun and shade that rays work out.
            snowAlbedo*=lerp(float3(1,1,1),sand?float3(.84,.82,.8):float3(.8,.77,.74),trodden*(sand?.6:.75))
                *lerp(float3(1,1,1),sand?float3(.8,.75,.68):float3(.55,.61,.74),dent*.8)
                *lerp(float3(1,1,1),sand?float3(.88,.85,.8):float3(.74,.83,1),sunk)
                *lerp(.86,1.03,smoothstep(.15,.9,snow)*(.5+.5*driftSeen));
            snowSurfaceAlbedo=saturate(snowAlbedo);
            snowSurfaceNormal=snowNormal;
            // Mostly rough. The crust's smooth specks keep a little sheen, not a mirror's.
            snowSurfaceRough=clamp(game.rough,.5,1);
            snowSurfaceOpen=1-.35*sunk;
            snowOut=legHeight>=0?buried*step(.001,snow):snow;
            return color;
        }
        float3 light=SnowLight(p,color,shadowInfo.x>=.5?sunSoft:-1,screenPixel,bankWeight>.1?1.4:1.);
        float lightLuminance=dot(max(light,0),float3(.2126,.7152,.0722));
        float inheritedShade=SnowCoverShade(lightLuminance);
        float3 mappedSnow=snowAlbedo*lerp(float3(1,1,1),light/max(lightLuminance,1e-4),sand?.34:.22)*inheritedShade*(sand?1.24:1.02);
        mappedSnow*=1+SunColor()*snowLit*visibility*CL_sunRelight;
        float3 relitSnow=snowAlbedo*(CL_ambient+SunColor()*snowLit*visibility*CL_sunRelight);
        float3 snowColor=lerp(mappedSnow,relitSnow,CL_relight);
        snowColor+=snowAlbedo*(FillLights(p,snowNormal,viewmodel)+WorldBounce(p,snowNormal));
        float relief=1;
        float3 hv=normalize(sun+view+float3(1e-6,0,0));
        [branch]if(gameSnow){
            float flatSun=max(dot(levelSnow,sun),.12);
            float direct=clamp(saturate(dot(snowNormal,sun))/flatSun,0,1.7);
            float skyward=.68+.32*saturate(snowNormal.z);
            relief*=lerp(skyward,direct,visibility*saturate(sun.z*3)*.75);
        }
        relief*=lerp(.86,1.03,smoothstep(.15,.9,snow)*(.5+.5*driftSeen));
        [branch]if(gustAmount*gustLoad>.002){
            float powder=GustPowder(onSnow,gustAir);
            relief*=1+gustAmount*smoothstep(.08,.55,gustLoad)*CoatingDetailFade(footprint,.04)*(smoothstep(.35,.75,powder)*.07-.05)*CL_gustFloor;
        }
        snowColor=sand?lerp(snowColor,snowColor*float3(.84,.82,.8)+color*.12,trodden*.6):
                       lerp(snowColor,snowColor*float3(.8,.77,.74)+color*.1,trodden*.75);
        float3 sparkle=SnowGlisten(onSnow,hv,view,footprint)*(sand?float3(.22,.20,.16):float3(1,.98,.94))*(.3+1.7*lightLuminance)*max(snowLit*visibility,.3*(1-CL_relight))*saturate(trenchLight)*(1-.6*sunk)*(1+.5*berm);
        [branch]if(gameSnow){
            sparkle*=lerp(.25,2.2,saturate((.8-game.rough)*6));
            float a=max(game.rough*game.rough,.02),a2=a*a;
            float nh=saturate(dot(snowNormal,hv)),nl=saturate(dot(snowNormal,sun));
            float dd=nh*nh*(a2-1)+1;
            float sheen=a2/(3.14159*dd*dd)*nl*(.02+.98*pow(1-saturate(dot(hv,view)),5))*(sand?1.4:4);
            sparkle+=SunColor()*sheen*visibility*(1-.6*sunk)*saturate(trenchLight);
        }
        snowColor*=lerp(float3(1,1,1),sand?float3(.8,.75,.68):float3(.55,.61,.74),dent*.8)*clamp(trenchLight,.35,1.22)*lerp(float3(1,1,1),sand?float3(.88,.85,.8):float3(.74,.83,1),sunk);
        color=lerp(color,snowColor*relief+sparkle,legHeight>=0?1:snow);
        {
            float2 dpx=screenPixel;
            if(dpx.x<0){float4 dclip=mul(viewProjection,float4(p,1));dpx=(dclip.xy/max(dclip.w,1e-4)*float2(.5,-.5)+.5)*dimensions.xy;}
            color*=1+(frac(52.9829189*frac(dot(floor(dpx),float2(.06711056,.00583715))))-.5)*.012*snow;
        }
    }
    snowOut=snow;
    if(legHeight>=0)color=lerp(untouched,color,buried*step(.001,snow));
    return color;
}

float3 ApplyCoatingsWetBody(float3 color,float3 p,float3 coatingNormal,float mapLuminance,float snow,CoatingContext ctx,bool raining,bool viewmodel) {
    float distCam=ctx.distCam;
    float nearFade=smoothstep(18,44,distCam);
    [branch]if(nearFade>0 && snow<.999){
        float3 sun=ctx.sun,view=ctx.view,cover=ctx.wcd.cover;
        float local=ctx.local,footprint=ctx.footprint,noise=ctx.noise,up=ctx.up;
        float gustAmount=ctx.gustAmount,gustRun=0;
        [branch]if(gustAmount>.01)gustRun=GustFlow(p,ctx.gustAir,float3(180,20,40),1.8);
)HLSL"
R"HLSL(        float clumps=WeatherClumps(p+float3(31,17,0));
        float carried=sqrt(smoothstep(.002,.3,cover.y))*(1-.3*smoothstep(.06,.5,cover.z)*(1-cover.x));
        float reached=max(WetOpen(cover.x,clumps),smoothstep(1-carried-.1,1-carried+.1,clumps)*step(.004,carried));
        [branch]if(raining&&up>.35&&reached>.02&&reached<.90&&distCam<700.)
            reached=RainDropCoalesce(p,reached,clumps,distCam);
        float exposure=raining&&shelterInfo.x>=0?reached*saturate(weatherColor.w*2):0;
        float melt=0;
        if(CL_snow>0&&!SandLies()&&shelterInfo.x>0&&!viewmodel){
            float zone=lerp(smoothstep(.1,.45,cover.y)*(1-smoothstep(.75,1,cover.y)),smoothstep(.06,.5,cover.z),cover.x);
            melt=zone*saturate(CL_snow*1.5)*smoothstep(.2,.55,clumps)*up;
        }
        float crevice=1.-smoothstep(.08,.44,mapLuminance);
        float puddle=0,damp=0,meniscus=0;
        float3 filmNormal=WetFilmNormal(coatingNormal);
        float level=LevelGround(coatingNormal.z);
        [branch]if(CL_puddles>0){
            float basin=ctx.rawNoise+crevice*.12-(.8-.62*saturate(CL_puddles));
            float heightBand=CL_surfaceRadius>0?saturate(1-abs(p.z-CL_puddleHeight)/max(CL_puddleDepth,1)):1;
            float flat=level*local*(1-snow)*heightBand;
            puddle=smoothstep(-.02,.13,basin)*flat;
            damp=smoothstep(-.16,.02,basin)*flat*.7;
            meniscus=saturate(smoothstep(-.14,.01,basin)-puddle)*flat;
            if(raining){float collect=smoothstep(.1,.45,exposure);puddle*=collect;damp*=collect;meniscus*=collect;}
        }
        float pool=smoothstep(.78,.92,clumps+.25*smoothstep(.06,.5,cover.z))*level*local*(1-snow);
        puddle=max(puddle,pool*max(exposure*step(.001,CL_wet+CL_puddles),melt*.5));
        float wetBase=CL_wet*local*(raining?exposure:1);
        wetBase=saturate(wetBase+crevice*.10*smoothstep(.04,.35,wetBase)*(1.-wetBase));
        float wet=max(max(wetBase,melt*.5)*(1-snow),max(puddle,damp))*nearFade;
        puddle*=nearFade;
        meniscus*=nearFade;
        float4 wallBeads=0;
        [branch]if(raining&&abs(coatingNormal.z)<.6){
            float blot=Fbm(p*float3(.03,.03,.011)+71.3)*.65+Noise3(p*float3(.11,.11,.035)+8.1)*.35;
            wet*=lerp(.18,1,smoothstep(.42,.64,blot));
            [branch]if(wet>.05&&distCam<1900.)wallBeads=RainWallRuns(p,coatingNormal,wet,distCam);
        }
        [branch]if(wet>0){
            float porous=saturate(.3+noise*.35-crevice*.10);
            float fresnel=.0204+.9796*pow(1-saturate(dot(filmNormal,view)),5);
            porous*=1-puddle;
            float soak=wet*(.24+.38*porous)*(1-fresnel);
            color=max(lerp(dot(color,float3(.2126,.7152,.0722)).xxx,color,1+.2*wet),0)*(1-soak);
            color*=1.-meniscus*.18;
            color*=1.-wallBeads.w*.22;
            float mapLit=viewmodelInfo.z>.5?0:1-saturate(CL_relight);
            color*=1-puddle*(.3+.2*mapLit);
            float3 wetNormal=normalize(lerp(filmNormal,float3(0,0,1),puddle));
            if(wallBeads.z+wallBeads.w>.01){
                float3 wallSide=abs(coatingNormal.x)>abs(coatingNormal.y)?float3(0,1,0):float3(1,0,0); // the way RainWallRuns measures across
                wetNormal=normalize(wetNormal+(wallSide*wallBeads.x+float3(0,0,wallBeads.y))*.45);
            }
            float beadMask=0;float2 beadLean=0;
            [branch]if(gameTextureInfo.y>0&&up>0){
                float4 bead=gameDroplets.SampleLevel(gameTextureSampler,float2(p.x,-p.y)/32,GameTextureLod(footprint,256./32));
                beadLean=(bead.rg*2-1)*float2(1,-1);
                float beadZone=max(smoothstep(.01,.2,puddle)*(1-smoothstep(.45,.85,puddle)),smoothstep(.66,.82,WeatherClumps(p)+.3*(gameTextureInfo.y-1))*.8);
                beadMask=saturate(bead.a*4)*saturate(wet*1.5)*(1-puddle)*beadZone*up*CoatingDetailFade(footprint,.4)*saturate(gameTextureInfo.y);
                // Each bead's own mirror is drawn below. Leaned far here as well, it sent the film's reflection
                // to a random lit spot and covered wet ground in bright grain.
                wetNormal=normalize(wetNormal+float3(beadLean*beadMask*.3,0));
            }
            [branch]if(exposure>0&&up>0){
                float2 q=p.xy*.065;
                float2 slope=RainRipple(q,max(length(ddx(q)),length(ddy(q)))).xy;
                wetNormal=normalize(wetNormal+float3(slope*exposure*up*CL_ripple,0));
            }
            float gustRough=gustAmount*lerp(.35,1,smoothstep(.38,.72,gustRun))*CL_gustFloor;
            [branch]if(gustRough>.01&&up>0){
                float2 ripples=GustRipples(p)*CoatingDetailFade(footprint,.12);
                wetNormal=normalize(wetNormal+float3(ripples*gustRough*(.15+.55*puddle)*up,0));
            }
            [branch]if(footInfo.z>.5&&up>0){
                float2 push=0;
                [loop]for(int s=0;s<FOOT_STEPS;++s){
                    float age=climateClock.x-footSteps[s].w;
                    if(age<0||age>1.6||abs(p.z-footSteps[s].z)>24)continue;
                    float2 d=p.xy-footSteps[s].xy;float r=length(d);
                    if(r>64)continue;
                    float ring=r-(3+age*30)+1.0*sin(d.x*.31+s*1.7)*sin(d.y*.27+s);
                    float impact=footImpact[s>>2][s&3];
                    push+=d/max(r,.05)*sin(ring*.5)*exp(-ring*ring*.012)*pow(1-age/1.6,3)*.3*(impact>0?.45+.55*impact:1);
                }
                wetNormal=normalize(wetNormal+float3(push*up*(.25+2.2*puddle),0));
            }
            float3 reflected=reflect(-view,wetNormal);
            float sunVisibility=CL_contactShadows>0?WorldSunShadowQuick(p+sun*shadowInfo.y,coatingNormal,viewmodel):1;
            float film=saturate(max(max(wet*fresnel*(.45+.55*(1-porous))*(1-.5*mapLit),puddle*max(fresnel,.035+.06*mapLit)),max(wallBeads.z*.55,wallBeads.w*.28)));
            film*=1-.45*gustRough;
            float mirrorsSky=cover.x>=.995?1:smoothstep(1-cover.x-.3,1-cover.x+.3,clumps)*step(.004,cover.x);
            [branch]if(CL_sky>0&&mirrorsSky>0&&shelterInfo.x>0){
                static const float kOut[5]={40,100,220,420,760};
                float3 along=normalize(float3(reflected.xy,max(reflected.z,.03)));
                float clear=1;
                [loop]for(int k=0;k<5;++k)clear*=SkyTap(p+along*kOut[k]);
                mirrorsSky*=clear;
            }
            // (The sky is worked out once for both uses: every SkyColor is a whole copy of the sky here.)
            const float skyShare=CL_sky>0?CL_sky*mirrorsSky:0;
            float3 mirroredSky=0,environment=color;
            [branch]if(skyShare>0)mirroredSky=SkyColor(reflected,sunVisibility);
            [branch]if(reflectionInfo.x>0&&film>.015){
                float found;float3 probe=OffScreenReflection(p,reflected,.12+porous*.13+gustRough*.2,found);
                environment=lerp(environment,probe,found);
            }
            environment=lerp(environment,mirroredSky,skyShare);
            // Standing water mirrors sharply. A wet film takes the roughness of what it lies on.
            // Rain runs off a wall in a thin broken sheet, so a wall shows a glow and never a picture.
            float filmRough=lerp(.16+porous*.3,.02,puddle)+gustRough*.2+(1-up)*.5;
            // Ripples and beads bend the picture gently. At full tilt, one pixel in ten looked past the lamp at
            // the dark sky, and a lit puddle was peppered with black dots.
            float3 traceNormal=normalize(lerp(wetNormal,filmNormal,.75*up));
            [branch]if(film>.015)environment=WetScreenReflection(p,traceNormal,reflect(-view,traceNormal),environment,filmRough);
            environment=WorldReflectionRoughness(p,wetNormal,reflected,environment,.12+porous*.13+gustRough*.2);
            color=lerp(color,environment,film);
            color*=1-.14*gustRough*saturate(wet*1.5);
            float3 halfDir=normalize(sun+view+float3(1e-7,0,0));
            [branch]if(beadMask>.01){
                float tilt=saturate(length(beadLean));
                float3 dome=normalize(float3(beadLean*1.3,1));
                float3 bounce=reflect(-view,dome);
                float lum=max(dot(color,float3(.2126,.7152,.0722)),.02);
                float3 skyOver=CL_sky>0?SkyColor(bounce,sunVisibility):fogAmbient.rgb*lum*2.2;
                color*=1-.4*beadMask*tilt*tilt;
                color+=skyOver*beadMask*saturate(bounce.z*1.5)*(.25+.5*(1-tilt))*mirrorsSky;
                // The sun in a bead is at most as bright again as the ground it lies on. Unbounded, patches of
                // beads were white glitter on sunlit stone.
                float3 beadSun=SunColor()*sunVisibility*pow(saturate(dot(dome,halfDir)),240)*2.5;
                color+=beadSun*min(1,lum/max(dot(beadSun,float3(.2126,.7152,.0722)),1e-4))*beadMask;
            }
            float exponent=lerp(28,100,CoatingDetailFade(footprint,.12))*(1-porous*.4);
            color+=SunColor()*CL_sunRelight*sunVisibility*saturate(dot(wetNormal,sun))*pow(saturate(dot(wetNormal,halfDir)),exponent)*wet*.3;
            float glintExponent=WaterGlintExponent(max(puddle,max(wallBeads.z*.7,wallBeads.w*.5)),porous,CoatingDetailFade(footprint,.12));
            [loop]for(int l=0;l<(int)lighting.x;++l){
                float3 dir;float atten=StudioAttenuation(l,0,p,dir);
                if(atten<=0)continue;
                atten*=WorldLightShadowSample(l,p+wetNormal*shadowInfo.y,0,viewmodel);
                float3 h=normalize(view+dir);
                color+=lightColorIntensity[l].rgb*lightColorIntensity[l].w*atten*
                    WaterLightGlint(dot(wetNormal,h),dot(wetNormal,dir),dot(view,h),glintExponent)*wet;
            }
            [loop]for(int m=0;m<(int)mapLampInfo.x;++m){
                float4 at=mapLamps[m*4],shine=mapLamps[m*4+1],second=mapLamps[m*4+2],third=mapLamps[m*4+3];
                float3 delta=at.xyz-p;
                float d2=max(dot(delta,delta),1e-5),dist=sqrt(d2);
                float3 dir=delta/dist,h=normalize(view+dir);
                float glint=WaterLightGlint(dot(wetNormal,h),dot(wetNormal,dir),dot(view,h),glintExponent)*wet;
                if(glint<1e-3)continue;
                float fade;
                [branch]if(shine.w<.5){
                    fade=saturate(third.x+second.w*dist);
                    fade=fade*fade*(3-2*fade)*at.w/max(at.w,d2);
                    if(third.z!=0)fade*=saturate(third.y+third.z*dot(second.xyz,dir));
                }else{
                    float3 e=second.xyz-p;
                    fade=at.w/max(at.w,max(dot(e,e),1e-5))*smoothstep(0,.25,dot(third.xyz,-dir));
                }
                float3 lit=shine.rgb*fade*glint;
                if(max(lit.r,max(lit.g,lit.b))<1e-4)continue;
                color+=lit*MapLampSeen(p+wetNormal*2,at.xyz,sqrt(at.w)+12);
            }
        }
    }
    return color;
}

float3 ApplyCoatingsSnowOnlyEx(float3 color,float3 p,float3 normal,float3 coatingNormal,float mapLuminance,bool viewmodel,float2 screenPixel,out float snowLaidOut,out int actorState) {
    snowLaidOut=0;actorState=-1;
    [branch]if(!viewmodel && GroundDeposit()>0){
        bool raining=weatherParams.z==1&&weatherColor.w>0;
        float3 view=normalize(camera.xyz-p);
        float3 untouched=color;float legHeight=-1;
        bool isActor=CoatingActor(p,normal);
        actorState=isActor?1:0;
        bool runCoat=true;
        [branch]if(isActor){
            float ground;
            if(footInfo.x<.5||view.z<.06||length(p-camera.xyz)<100||!ActorGround(p,ground))runCoat=false;
            else{
                legHeight=max(p.z-ground,0);
                if(legHeight>SNOW_TOP)runCoat=false;
                else{p-=view*(legHeight/view.z);normal=coatingNormal=float3(0,0,1);}
            }
        }
        [branch]if(runCoat){
            float3 sc;bool hsc;
            CoatingContext ctx=CoatingContextAt(p,coatingNormal,raining,sc,hsc);
            float snow=0;
            color=ApplyCoatingsSnowBody(color,p,coatingNormal,untouched,legHeight,ctx,viewmodel,screenPixel,snow);
            snowLaidOut=saturate(snow);
        }
    }
    snowLaid=snowLaidOut;
    return color;
}
)HLSL"
R"HLSL(float3 ApplyCoatingsSnowOnly(float3 color,float3 p,float3 normal,float3 coatingNormal,float mapLuminance,bool viewmodel,float2 screenPixel,out float snowLaidOut) {
    int actorState;
    return ApplyCoatingsSnowOnlyEx(color,p,normal,coatingNormal,mapLuminance,viewmodel,screenPixel,snowLaidOut,actorState);
}
float3 ApplyCoatingsWetOnly(float3 color,float3 p,float3 normal,float3 coatingNormal,float mapLuminance,bool viewmodel,float2 screenPixel,float snowLaidIn,out float3 sharedCover,out bool hasSharedCover,out int actorState) {
    sharedCover=float3(1,0,0);hasSharedCover=false;actorState=-1;
    bool needWet=CL_wet>0||CL_puddles>0||(CL_snow>0&&!SandLies()&&shelterInfo.x>0);
    [branch]if(!viewmodel && needWet){
        bool raining=weatherParams.z==1&&weatherColor.w>0;
        bool isActor=CoatingActor(p,normal);
        actorState=isActor?1:0;
        [branch]if(!isActor){
            CoatingContext ctx=CoatingContextAt(p,coatingNormal,raining,sharedCover,hasSharedCover);
            color=ApplyCoatingsWetBody(color,p,coatingNormal,mapLuminance,snowLaidIn,ctx,raining,viewmodel);
        }
    }
    return color;
}
float3 ApplyCoatingsEx(float3 color,float3 p,float3 normal,float3 coatingNormal,float mapLuminance,bool viewmodel,float2 screenPixel,out float3 sharedCover,out bool hasSharedCover,out int actorState) {
    sharedCover=float3(1,0,0);hasSharedCover=false;actorState=-1;
    bool raining=weatherParams.z==1&&weatherColor.w>0;
    [branch] if(!viewmodel && (GroundDeposit()>0 || CL_wet>0 || CL_puddles>0)) {
        float3 view=normalize(camera.xyz-p);
        float3 untouched=color;float legHeight=-1;
        bool isActor=CoatingActor(p,normal);
        actorState=isActor?1:0;
        bool runCoat=true;
        [branch]if(isActor){
            float ground;
            if(GroundDeposit()<=0||footInfo.x<.5||view.z<.06||length(p-camera.xyz)<100||!ActorGround(p,ground))runCoat=false;
            else{
                legHeight=max(p.z-ground,0);
                if(legHeight>SNOW_TOP)runCoat=false;
                else{p-=view*(legHeight/view.z);normal=coatingNormal=float3(0,0,1);}
            }
        }
        [branch]if(runCoat){
            CoatingContext ctx=CoatingContextAt(p,coatingNormal,raining,sharedCover,hasSharedCover);
            float snow=0;
            [branch]if(GroundDeposit()>0){
                color=ApplyCoatingsSnowBody(color,p,coatingNormal,untouched,legHeight,ctx,viewmodel,screenPixel,snow);
            }
            snowLaid=saturate(snow);
            [branch]if(legHeight<0){
                color=ApplyCoatingsWetBody(color,p,coatingNormal,mapLuminance,snow,ctx,raining,viewmodel);
            }
        }
    }
    return color;
}
float3 ApplyCoatings(float3 color,float3 p,float3 normal,float3 coatingNormal,float mapLuminance,bool viewmodel=false) {
    float3 sc;bool hc;int ac;
    return ApplyCoatingsEx(color,p,normal,coatingNormal,mapLuminance,viewmodel,float2(-1,-1),sc,hc,ac);
}

// The lighting of a surface, without its coatings. Kept apart from Surface so the composite can
// run the coatings ONCE for both of its paths: the compiler expands every call in place, and two
// copies of ApplyCoatings in one program took it six minutes instead of three.
float3 SurfaceLight(float3 color,float3 p,float3 normal,bool viewmodel=false,float contactOcclusion=1,float3 nativeDirect=float3(-1,-1,-1),float3 nativeFixtures=0) {
    float3 receiverAlbedo=max(color,float3(.02,.02,.02));
    receiverAlbedo*=.55/max(.02,max(receiverAlbedo.r,max(receiverAlbedo.g,receiverAlbedo.b)));
    float3 sun=SunDirection(),view=normalize(camera.xyz-p);
    float lit=saturate(dot(normal,sun));
    // Bias toward the light, not sideways along a reconstructed/material normal.
    // The old two-unit normal offset bent shadow UVs across hands and rounded props.
    // SurfaceSunShadow supplies its own small, per-cascade texel-scale normal allowance.
    float visibility=1;
    [branch]if(CL_contactShadows>0&&CL_sunRelight>0)visibility=lerp(1,WorldSunShadowSoft(p+sun*(viewmodel?min(shadowInfo.y,.02):shadowInfo.y),normal,viewmodel),CL_contactShadows);
    lit*=visibility;
    float3 fill=FillLights(p,normal,viewmodel);
    float3 bounce=WorldBounce(p,normal);
    [branch]if(nativeDirect.x>=0){
        // Native roughness, metalness and normal maps already evaluated this
        // sunlight. Only its direct contribution receives sun visibility;
        // ambient detail survives. Do not reconstruct a BRDF from final color.
        color=max(color-nativeFixtures,0)*CL_ambient*AmbientTint()+nativeFixtures+nativeDirect*visibility+color*(fill+bounce);
    }else {
    // Keep the map's baked shading as AO instead of switching sc_disable_baked_lighting, which
    // blows every surface out to unlit white and wrecks lightmapped decals. Divide by a soft
    // luminance so painted/decal colour survives, rather than a full linear unbake.
    float luminance=max(dot(color,float3(.2126,.7152,.0722)),.02);
    // Native weapon colour is already material-shaded, not a lightmapped wall. Dividing it
    // by its own luminance erases dark metal, grip creases and native highlight contrast.
    // Keep a linear response for these pixels. The fixed gain normalizes the retained
    // native fill, without per-pixel "unbaking" or fabricating metallic/roughness values.
    float ao=viewmodel?contactOcclusion:saturate(pow(luminance,.55));
    float3 albedo=viewmodel?color*2:color/pow(luminance,.82);
    float3 hemi=CL_ambient*AmbientTint()*(.55+.45*saturate(normal.z*.5+.5));
    float3 direct=SunColor()*lit*CL_sunRelight;
    if(CL_relight>0) color=lerp(color*(1+fill),albedo*(hemi*ao+direct+fill),CL_relight);
    else {
        // Relight ambient has to reach this path too. The branch above scales the retained baked
        // contribution by CL_ambient; without the same scale here a surface the native replay does
        // not cover -- a tarp, an alpha-blended prop -- keeps its full baked brightness while
        // everything around it dims, which reads as "that object ignores the lighting". The tint
        // rides along for the same reason it does above. CL_ambient is 1 by default, so an
        // untouched scene is unchanged.
        color*=CL_ambient*AmbientTint();
        color*=1+fill;
        color+=color*direct;
    }
    color+=(viewmodel?albedo:receiverAlbedo)*bounce*(viewmodel?contactOcclusion:1);
    }
    return color;
}
float3 Surface(float3 color,float3 p,float3 normal,float3 coatingNormal,bool viewmodel=false,float contactOcclusion=1,float3 nativeDirect=float3(-1,-1,-1),float3 nativeFixtures=0) {
    float mapLuminance=dot(max(color,0),float3(.2126,.7152,.0722));
    return ApplyCoatings(SurfaceLight(color,p,normal,viewmodel,contactOcclusion,nativeDirect,nativeFixtures),p,normal,coatingNormal,mapLuminance,viewmodel);
}
// THE CLOUD LAYER. Shape after Schneider, "The Real-time Volumetric Cloudscapes of Horizon Zero Dawn"
// (SIGGRAPH 2015, GPU Pro 7): a cumulus height gradient (the profile fede-vaccaro/TerrainEngine-OpenGL
// uses, MIT), coverage applied as remap(base * gradient, 1 - coverage, 1, 0, 1) * coverage, and a
// high-frequency noise eroding the edges. Lighting after SebLague/Clouds (MIT): Beer's law toward the
// light with a darkness floor, and a dual-lobe Henyey-Greenstein phase.
//
// RAIN DARKENS THE CLOUDS (and nothing else): HZD's precipitation raises coverage and density and
// darkens the layer. Here it also absorbs more light on its way through and lowers the darkness floor,
// so a raining or storming sky turns heavy and grey. 0..1, scaled by the Rain darkening control.
float CloudPrecipitation() {
    float rain=weatherParams.z==1?saturate(weatherColor.w*1.5):0;
    return saturate(max(rain,CL_storm>0?1:0))*saturate(CL_cloudRain);
}
float CloudRemap(float v,float lo,float hi) { return saturate((v-lo)/max(hi-lo,1e-4)); }
float CloudDensity(float3 p,float precipitation=0,bool detail=true) {
    float h=(p.z-CL_cloudBase)/CL_cloudDepth;
    float res=0;
    [branch]if(h>0&&h<1){
        float3 q=p*CL_cloudScale+float3(climateClock.y*CL_cloudScale,climateClock.y*CL_cloudScale*.28,0);
        // Value-noise fBm sits close to 0.5; stretched as FogVariation does, so the remap can cut shapes.
        float base=saturate((Fbm(q)-.5)*2.6+.5);
        float gradient=smoothstep(0,.1625,h)-smoothstep(.88,.98,h);
        float coverage=saturate(CL_coverage+.35*precipitation);
        float cloud=CloudRemap(base*gradient,1-coverage,1)*coverage;
        [branch]if(detail&&cloud>0){
            // Wispy at the base, billowy toward the top (HZD's high-frequency modifier).
            float fine=0;
            [loop]for(int fi=0;fi<2;++fi)fine+=Noise3(fi==0?(q*5.3+float3(0,0,climateClock.x*.02)):(q*11.1-7))*(fi==0?.65:.35);
            fine=lerp(fine,1-fine,saturate(h*10));
            cloud=CloudRemap(cloud,fine*.2,1);
        }
        res=cloud*CL_density*(1+1.5*precipitation)*3;
    }
    return res;
}
// Dual-lobe Henyey-Greenstein (SebLague/Clouds defaults: forward .83, back .3, base .8, factor .15).
float CloudHg(float cosine,float g) { float g2=g*g;return (1-g2)/(12.566371*pow(max(1+g2-2*g*cosine,1e-4),1.5)); }
float CloudPhase(float cosine) { return .8+(CloudHg(cosine,.83)*.5+CloudHg(cosine,-.3)*.5)*.15; }
float Phase(float cosine) { float a=CL_scatter;return (1-a*a)/max(.08,pow(1+a*a-2*a*cosine,1.5)); }
// How far the medium reaches along a pixel's ray. The 3D skybox (distant town, hills) sits in a
// reserved depth band that does not unproject to a real distance; it stands beyond the map, so it
// takes the fog of a point a fixed distance out. It used to be skipped entirely, which left the
// background crisp inside fog that had swallowed the sky right behind it.
static const float kSkyboxFogDistance=9000;
float FogDistance(float2 pixel,float d){
    if(IsSky(d))return 24000;
    if(IsSkyboxGeometry(d))return kSkyboxFogDistance;
    return length(World(pixel,d)-camera.xyz);
}
// Fog variation: three octaves at map scale (features of several hundred units), contrast-stretched
// so Variation opens clear pockets and thick banks instead of a faint ripple that a long ray averages
// away. Drifts with the cloud wind. 0..1, mean about 0.5.
float FogVariation(float3 p){
    float3 q=p*.0014+float3(climateClock.y,climateClock.y*.28,0)*.0005+float3(0,0,climateClock.x*.012);
    return saturate((Fbm(q)-.5)*2.6+.5);
}
// Half-Life: Alyx fog helpers (lightweight for FXC loop compilation: zero SkyColor calls inside marches).
float AlyxFogNoise(float3 p){
    float t=climateClock.x;
    float3 qa=(p+float3(64,12,-8)*t*.35)*.0017;
    float3 qb=(p+float3(-14,48,-48)*t*.28)*.0028;
    float n=0;
    [loop]for(int ni=0;ni<4;++ni){
        float3 q=ni==0?qa:(ni==1?qa*2.03+17:(ni==2?qa*4.11-9:qb));
        float w=ni==0?(.65*.57):(ni==1?(.65*.29):(ni==2?(.65*.14):.35));
        n+=Noise3(q)*w;
    }
    return saturate((n-.5)*2.8+.5);
}
float FogPhase(float cosine,float alyxF){
    float a=lerp(CL_scatter,clamp(max(CL_scatter,.72),0,.86),alyxF);
    float hg=(1-a*a)/max(.06,pow(1+a*a-2*a*cosine,1.5));
    return lerp(hg,lerp(.35,hg,.72),alyxF);
}
float AlyxHG(float cosine,float g){
    return (1.-g*g)/max(.06,pow(1.+g*g-2.*g*cosine,1.5));
}
float AlyxPhase(float cosine){
    float g=lerp(.45,.82,saturate(CL_scatter));
    return lerp(.24,.82*AlyxHG(cosine,g)+.18*AlyxHG(cosine,-.25),.85);
}
float3 AlyxAmbient(float3 ray,float3 ambient){
    float horizon=1-saturate(abs(ray.z)*1.8);
    float sunGlow=pow(saturate(dot(ray,SunDirection())*.5+.5),3);
    return ambient*(.90+.35*horizon)+SunColor()*(.05*sunGlow*(1+.5*horizon));
}
// Interleaved gradient noise: a per-texel offset whose error a small blur removes, unlike white noise.
float InterleavedGradient(float2 p){return frac(52.9829189*frac(dot(p,float2(.06711056,.00583715))));}
// THE SKY LIGHT IN THE FOG: precomputed once per frame on CPU (matching zenith + away SkyColor).
float3 FogAmbient(){ return fogAmbient.rgb; }
)HLSL"
R"HLSL(// How much sunlight still reaches a point inside a fog: the fog between it and the sun dims it (so a
// thick bank is bright on top and grey underneath). A little light always gets through by bouncing
// around inside the fog, which a single exponential would black out.
float FogSunTransmittance(float opticalDepth){return exp(-opticalDepth)*.75+exp(-opticalDepth*.25)*.25;}


// GROUND FOG. A layer lying on the floor: its thickness is measured from the floor under each point
// (the floor map, EnvironmentGroundFogMath.h), the fluid (EnvironmentGroundFog.cpp) thins it where
// players walked, and drifting billows raise and lower its top.
static const float kGroundFogNoFloor=-5e5;
// The floor under p: the highest floor at or below it, blended over the four nearest texels that have
// one. Only texels near the closest one's height blend: a wall or ledge between two floors is a real
// jump, and averaging across it made a floor halfway up the wall with fog floating on it. Mirrors
// GroundFogFloorBelow. Without a floor map the floor is the fog's Base height.
// `held`: how much of the layer's depth that floor holds, thinning toward any drop.
float GroundFogFloor(float3 p,out float held){
    held=1;
    float result=CL_fogBase;
    [branch]if(groundFogFloor.w>=.5){
        float2 f=(p.xy-groundFogFloor.xy)/groundFogFloor.z-.5;
        int2 base=int2(floor(f));float2 t=f-float2(base);
        int2 sz=int2(groundFogFloorSize.xy);
        float4 ws=float4((1-t.x)*(1-t.y),t.x*(1-t.y),(1-t.x)*t.y,t.x*t.y)+1e-4;
        float4 hs=0,ts=0;float best=-1,reference=-1e6;
        float maxZ=p.z+8;
        [loop]for(int k=0;k<4;++k){
            int2 q=base+int2(k&1,k>>1);
            bool inB=all(q>=0)&&all(q<sz);
            float4 layers=groundFogFloorMap.Load(int3(q,0));
            float4 thick=groundFogThickness.Load(int3(q,0));
            bool4 ok=inB&&(layers>kGroundFogNoFloor)&&(layers<=maxZ);
            float hk=-1e6,tk=1;
            hk=ok.w?layers.w:hk; tk=ok.w?thick.w:tk;
            hk=ok.z?layers.z:hk; tk=ok.z?thick.z:tk;
            hk=ok.y?layers.y:hk; tk=ok.y?thick.y:tk;
            hk=ok.x?layers.x:hk; tk=ok.x?thick.x:tk;
            float wk=((k&1)?t.x:1-t.x)*((k>>1)?t.y:1-t.y)+1e-4;
            bool take=(hk>kGroundFogNoFloor)&&(wk>best);
            best=take?wk:best;
            reference=take?hk:reference;
            float4 lane=(k==int4(0,1,2,3))?1:0;
            hs+=lane*hk; ts+=lane*tk;
        }
        float4 uw=((hs>kGroundFogNoFloor)&&(abs(hs-reference)<40))?ws:0;
        float weight=max(dot(uw,1),1e-8);
        held=best<0?1:dot(ts,uw)/weight;
        result=best<0?-1e6:dot(hs,uw)/weight;
    }
    return result;
}
float GroundFogFloorHeightOnly(float3 p){
    float result=CL_fogBase;
    [branch]if(groundFogFloor.w>=.5){
        float2 f=(p.xy-groundFogFloor.xy)/groundFogFloor.z-.5;
        int2 base=int2(floor(f));float2 t=f-float2(base);
        int2 sz=int2(groundFogFloorSize.xy);
        float4 ws=float4((1-t.x)*(1-t.y),t.x*(1-t.y),(1-t.x)*t.y,t.x*t.y)+1e-4;
        float4 hs=0;float best=-1,reference=-1e6;
        float maxZ=p.z+8;
        [loop]for(int k=0;k<4;++k){
            int2 q=base+int2(k&1,k>>1);
            bool inB=all(q>=0)&&all(q<sz);
            float4 layers=groundFogFloorMap.Load(int3(q,0));
            bool4 ok=inB&&(layers>kGroundFogNoFloor)&&(layers<=maxZ);
            float hk=-1e6;
            hk=ok.w?layers.w:hk;
            hk=ok.z?layers.z:hk;
            hk=ok.y?layers.y:hk;
            hk=ok.x?layers.x:hk;
            float wk=((k&1)?t.x:1-t.x)*((k>>1)?t.y:1-t.y)+1e-4;
            bool take=(hk>kGroundFogNoFloor)&&(wk>best);
            best=take?wk:best;
            reference=take?hk:reference;
            hs+=((k==int4(0,1,2,3))?1:0)*hk;
        }
        float4 uw=((hs>kGroundFogNoFloor)&&(abs(hs-reference)<40))?ws:0;
        result=best<0?-1e6:dot(hs,uw)/max(dot(uw,1),1e-8);
    }
    return result;
}
// How much fog the fluid holds at a map point: 1 at rest, less where bodies thinned it, up to 1.3 in
// the rim they shove it into. Outside the grid (past the map) it is at rest.
float2 GroundFogUv(float2 xy){return (xy-groundFogWindow.xy)*groundFogWindow.zw;}
float GroundFogFluid(float2 xy){
    float2 uv=GroundFogUv(xy);
    bool inside=groundFogWindow.z>0&&all(uv>0)&&all(uv<1);
    return inside?clamp(groundFogState.SampleLevel(groundFogSampler,uv,0).z,0,1.3):1;
}
// The same field softened: the top of the layer follows this, so it stays a gentle dune.
float GroundFogSmoothed(float2 xy){
    float2 uv=GroundFogUv(xy);
    bool inside=groundFogWindow.z>0&&all(uv>0)&&all(uv<1);
    return inside?clamp(groundFogSmooth.SampleLevel(groundFogSampler,uv,0),0,1.3):1;
}
// The same field with the air's velocity in xy, which the wisps bend with.
float3 GroundFogFlow(float2 xy){
    float2 uv=GroundFogUv(xy);
    bool inside=groundFogWindow.z>0&&all(uv>0)&&all(uv<1);
    float3 s=inside?groundFogState.SampleLevel(groundFogSampler,uv,0).xyz:float3(0,0,1);
    return float3(s.xy,clamp(s.z,0,1.3));
}
// How dense the layer is at height h, for a local top. Softness 0 is full through most of the layer with
// a defined top; 1 thins all the way up from the floor and reaches higher, so there is no surface at all.
// Mirrors GroundFogProfile in EnvironmentGroundFogMath.h.
float GroundFogProfile(float h,float top){
    float soft=CL_groundFogSoftness,reach=max(top*(1+1.2*soft),1e-6);
    float start=.55*(1-soft);
    float t=saturate((h-start*reach)/((1-start)*reach));
    float val=pow(max(1-t*t*(3-2*t),0),1+1.5*soft);
    return (top<=0||h>=reach)?0:(h<=0?1:val);
}
// As high over its floor as this layer's fog can stand: the tallest top GroundFogAt makes (billows
// 1.28, heaped fluid 1.25^.8 = 1.195, wisps 1.21, so 1.85) with a little to spare. At 1.55 the heaped,
// wisped peaks were cut while still about a third dense: a flat lid across the top of the layer.
float GroundFogReach(){return CL_groundFogHeight*1.86*(1+1.2*CL_groundFogSoftness);}
// The field that tears the fog into wisps, 0 to 1. It is stretched along the drift and flattened into thin
// sheets of height: a ray near the horizon stays inside one sheet for a long way, and that is what reads as
// a long streak. Uniform noise in height averages away along such a ray and leaves smooth fog. `wave` (the
// billows, 0 to 1) bends the sheets, because flat ones draw ruler-straight bars across the screen. The moving
// air bends them as well, so a wake drags the streaks along.
float GroundFogWispField(float3 p,float2 air,float wave){
    float size=CL_groundFogWispSize,streak=CL_groundFogStreak;
    float angle=CL_groundFogWindAngle*.0174533,ca=cos(angle),sa=sin(angle);
    float2 bent=p.xy-groundFogFloorSize.zw-clamp(air*.35,-120,120);
    float2 w=float2((bent.x*ca+bent.y*sa)/(1+streak*8),bent.y*ca-bent.x*sa)/size;
    float layer=(p.z+(wave-.5)*size*3)/(size*lerp(1,.4,streak));
    float churn=climateClock.x*CL_groundFogChurn;
    float ws=0;
    [loop]for(int wi=0;wi<2;++wi)ws+=Noise3(wi==0?float3(w,layer+churn*.1):float3(w*2.3+3.7,layer*2.3+churn*.17))*(wi==0?.62:.38);
    return ws;
}
// The fluid decides how dense the fog is and how tall it stands, so the top of the layer is a surface
// the flow shapes. The top follows the softened field and stops at 1.25, because following the fine
// marbling directly made it spike wherever fog was pushed or heaped; the marbling shows in the density.
// Mirrors GroundFogDensityShare and GroundFogTopShare in the math header.
float GroundFogDensityShare(float fluid){float a=saturate(fluid);return a*a*(3-2*a)*(1+.4*max(fluid-1,0));}
float GroundFogTopShare(float smoothed){return pow(clamp(smoothed,0,1.25),.8);}
// Dense enough at Density 1 to hide the floor: about two optical depths straight down through the layer.
static const float kGroundFogExtinction=.045;
// Extinction per unit at p, with the layer's local top, p's height over its floor, and that floor.
float GroundFogAt(float3 p,out float top,out float h,out float floorZ,out float held){
    top=0;h=0;float sigma=0;
    floorZ=GroundFogFloor(p,held);
    h=p.z-floorZ;
    [branch]if(floorZ>kGroundFogNoFloor&&held>=.02&&h<=GroundFogReach()&&h>=-24){
        float3 flow=GroundFogFlow(p.xy);
        float fluid=flow.z;
        [branch]if(fluid>.005){
            float2 drifted=p.xy-groundFogFloorSize.zw;
            float churn=climateClock.x*CL_groundFogChurn;
            // Two octaves of slowly drifting billows, on top of the relief the flow carries.
            float2 q=drifted/CL_groundFogBillowSize;
            float billow=0;
            [loop]for(int bi=0;bi<2;++bi)billow+=Noise3(bi==0?float3(q,churn*.03):float3(q*2.3+7.1,churn*.05))*(bi==0?.62:.38);
            float wave=billow;
            billow=lerp(.5,billow,CL_groundFogDetail);
            top=CL_groundFogHeight*(.72+.56*billow)*GroundFogTopShare(GroundFogSmoothed(p.xy))*held;
            // Wisps tear the layer. They fade with distance, where they are finer than a march step can see.
            float away=saturate(length(p-camera.xyz)/5000);
            float tear=CL_groundFogWisps*(1-away*away);
            float wisp=1;
            [branch]if(tear>.001){
                float torn=smoothstep(.2,.8,GroundFogWispField(p,flow.xy,wave));
                wisp=lerp(1,torn*1.7,tear);
                top*=lerp(1,.65+.7*torn,tear*.6);
            }
            float profile=GroundFogProfile(h,top);
            sigma=CL_groundFog*kGroundFogExtinction*GroundFogDensityShare(fluid)*profile*wisp;
        }
    }
    return sigma;
}

// How much fog lies between a point and the sun: a short march through the fluid. This is what shades
// the layer, bright on sun-facing slopes and darker behind a heap, with the fog above dimming the fog
// below. The floor stays the sample's own: the fog above a point is measured from the same ground.
float GroundFogLightDepth(float3 q,float floorZ,float held,float3 sun){
    float ds=CL_groundFogHeight*.5/max(sun.z,.25),tau=0;
    [loop]for(int k=0;k<4;++k){
        float3 s=q+sun*ds*(k+.5);
        float fluid=GroundFogSmoothed(s.xy);
        tau+=GroundFogDensityShare(fluid)*GroundFogProfile(s.z-floorZ,CL_groundFogHeight*GroundFogTopShare(fluid)*held);
    }
    // Thin soft mist scatters light from all sides and barely shades itself. Counting all of it as blocking
    // the sun left only blue sky light in it.
    return tau*ds*CL_groundFog*kGroundFogExtinction*(1-.8*CL_groundFogSoftness);
}
// How close the ray q + r*s (s >= 0, r of unit length) comes to the segment a..b, and how far along
// the ray that is (`s`).
float RaySegmentGap(float3 q,float3 r,float3 a,float3 b,out float s){
    float3 ab=b-a,aq=q-a;
    float abab=max(dot(ab,ab),1e-4),abr=dot(ab,r),abaq=dot(ab,aq),raq=dot(r,aq);
    float denom=abab-abr*abr;
    float u=denom>1e-3?saturate((abaq-abr*raq)/denom):0;
    s=max(abr*u-raq,0);
    u=saturate(dot(aq+r*s,ab)/abab);
    return length(aq+r*s-ab*u);
}
// One part's shadow at q: soft by the sun's own size and the scattering, more the further it falls.
float FogBodyPartShadow(float3 q,float3 sun,float3 a,float3 b,float radius){
    float s;float gap=RaySegmentGap(q,sun,a,b,s);
    float soft=.8+s*.012;
    return smoothstep(radius-soft,radius+soft,gap);
}
// THE PLAYERS' SHADOWS ON THE FOG, shaped like them: each body is the capsules between its bones, as
// it is drawn this frame (actorBones), so the shadow walks, crouches and holds a gun with it. A body
// whose bones could not be read is a slim upright capsule. One upright capsule for every body was
// a pill laid along the sun (reported 2026-11-17). The sun's shadow map holds only the players CS2
// drew to the screen this frame, never the first-person player, and on opaque fog a body without a
// shadow seems to float above the layer.
float GroundFogBodyShadow(float3 q,float3 sun){
    float visible=1;
    int count=(int)coatingActorCount.x;
    [loop]for(int i=0;i<count;++i){
        if(coatingActors[i].w<=0)continue;
)HLSL"
R"HLSL(        float3 o=coatingActors[i].xyz;
        // Only where the line to the sun passes within a body's reach of its middle.
        float3 d=o+float3(0,0,36)-q;float along=dot(d,sun);
        if(along<-48||dot(d,d)-along*along>3600)continue;
        int base=i*16;
        [branch]if(actorBones[base].w>.5){
            [loop]for(int k=0;k<16;++k){
                float3 part=kBodyPartsHlsl[k];
                float4 a=actorBones[base+(int)part.x],b=actorBones[base+(int)part.y];
                if(a.w<.5||b.w<.5)continue;
                float3 from=a.xyz,to=b.xyz;
                if(k==3){float3 up=from-actorBones[base+2].xyz;from+=(dot(up,up)>1?normalize(up):float3(0,0,1))*3.5;to=from;}
                visible=min(visible,FogBodyPartShadow(q,sun,from,to,part.z));
            }
        }else visible=min(visible,FogBodyPartShadow(q,sun,o+float3(0,0,10),o+float3(0,0,60),8));
        if(visible<.01)break;
    }
    return visible;
}

// The ground layer, marched before the height fog (it lies nearest the floor, in front of most of
// it). Steps are fine inside the layer and long above it: the gap to the layer's highest possible top,
// over how steeply the ray descends, is how far the ray travels before it can meet fog. Inside the
// layer each step is a fixed share longer than the last, so the march reaches about 5500 units (9000
// in export). A slower growth stopped it near 400 units, and the fog then vanished in the distance
// whenever the camera stood in the layer and came back when it rose above it (reported 2026-11-08).
// Steps also shorten to the fog's own thickness: in dense fog a long step goes opaque in one sample, so
// the surface snapped to the step positions and showed as terraces.
// THIN LAYERS. In the layer, or about to enter it, no step crosses more than an eighth of its depth
// on the way up or down. A ray going down through a Depth 8 layer otherwise crossed all of it in one
// step, and whether a pixel saw any fog came down to where that one sample landed: the fog vanished
// at some view angles and came back at others, and crawled with grain (reported 2026-11-17).
static const float kGroundFogShadeFloor=.2;
// How much of the sky reaches the fog at q: open sky straight above it (the sky map), or open air
// that reaches in under cover (the cover volume, 1 beside open sky and falling with every step under
// a roof), with a little left for light bounced in off walls. Fog in a covered room or inside a stack
// of crates took the whole sky and glowed white in the dark (reported 2026-11-17). Fails open while
// the sky map is not drawn yet. The fog point is tested where it is: the sky map's thickness margin
// (shelterInfo.z) is for surfaces, and lifted by it a point under a plank tested above the plank and
// took the open sky. Air reaching in from the side counts as its square, so the inside of a stack of
// crates open toward the camera is dim rather than lit as if outside.
float GroundFogSkyOpen(float3 q){
    if(shelterInfo.x<=0)return 1;
    float reach=CoverReach(q).x;
    return lerp(.1,1,max(SkyTap(q),reach*reach));
}
void GroundFogMarch(float3 ray,float distance,float jitter,float3 ambient,inout float3 color,inout float trans){
    [branch] if(CL_groundFog<=0)return;
    float range=min(distance,9000),maxTop=GroundFogReach();
    float3 sun=SunDirection();
    float3 sunCol=SunColor();
    float raySunDot=dot(ray,sun);
    float raySunPhase=Phase(raySunDot);
    float3 sunLight=sunCol*(raySunPhase*.2+.5)*CL_groundFogSun;
    float3 sky=lerp(dot(ambient,float3(.2126,.7152,.0722)).xxx,ambient,.5)*.85*CL_groundFogShade*
               float3(CL_groundFogShadeR,CL_groundFogShadeG,CL_groundFogShadeB);
    float3 tint=float3(CL_groundFogColorR,CL_groundFogColorG,CL_groundFogColorB);
    bool exporting=volumeDimensions.z>40;
    int steps=exporting?160:96;
    float growth=exporting?.045:.07;
    float climb=max(abs(ray.z),.01),slab=maxTop*.125;
    float turn=jitter*6.2831853;
    float2 spin=float2(cos(turn),sin(turn));
    float spread=clamp(CL_groundFogHeight*.25,4,16);
    float camHeightExp=exp(-max(0,camera.z-CL_fogBase)/CL_fogHeight);
    float3 alyxFogLight=(AlyxAmbient(ray,ambient)+sunCol*FogPhase(raySunDot,1.)*.24*CL_fogLightIntensity)*fogColorDensity.rgb;
    float3 stdFogLight=(ambient+sunCol*raySunPhase*.25)*fogColorDensity.rgb;
    float t=0,limit=1e9;
    [loop]for(int i=0;i<steps&&t<range;++i){
        float3 p=camera.xyz+ray*t;
        float floorHere=GroundFogFloorHeightOnly(p);
        float over=floorHere<=kGroundFogNoFloor?1e4:p.z-floorHere,above=over-maxTop;
        float dt=clamp(3+t*growth,3,240);
        if(over<maxTop*2)dt=min(dt,max((max(above,0)+slab)/climb,1.5));
        if(above>0)dt=max(dt,min(above/max(-ray.z,.04)*.6,300));
        dt=min(min(dt,limit),range-t);
        float3 q=camera.xyz+ray*(t+dt*jitter);
        float top,h,floorZ,held;float sigma=GroundFogAt(q,top,h,floorZ,held);
        if(sigma<=0){t+=dt;limit*=1.6;continue;}
        float fine=clamp(.7/sigma,3,240);
        if(dt>fine*1.5){limit=fine;continue;}
        limit=fine*1.25;
        t+=dt;
        float shadow=1;
        [branch]if(CL_groundFogShadows>0){
            static const float2 kAcross[4]={float2(1,0),float2(0,1),float2(-1,0),float2(0,-1)};
            float lit=0;
            [loop]for(int k=0;k<4;++k){
                float2 o=float2(kAcross[k].x*spin.x-kAcross[k].y*spin.y,kAcross[k].x*spin.y+kAcross[k].y*spin.x)*spread*(.25+.25*k);
                lit+=WorldSunShadow(camera.xyz+ray*(t-dt*(k+.5)/4)+float3(o,0)+sun*shadowInfo.y);
            }
            lit/=4;
            if(sun.z>.02)lit=min(lit,GroundFogBodyShadow(q,sun));
            shadow=lerp(1,lerp(kGroundFogShadeFloor,1,lit),CL_groundFogShadows);
        }
        float3 light=sky*GroundFogSkyOpen(q)*lerp(.5+.35*CL_groundFogSoftness,1,saturate(h/max(top,1)))+
            sunLight*shadow*FogSunTransmittance(GroundFogLightDepth(q,floorZ,held,sun));
        [loop]for(int l=0;l<min((int)lighting.x,4);++l){
            float3 dir;float atten=StudioAttenuation(l,0,q,dir);
            if(atten<=.001)continue;
            if(CL_groundFogShadows>0)atten*=lerp(1,WorldLightShadowSample(l,q,0),CL_groundFogShadows);
            light+=lightColorIntensity[l].rgb*lightColorIntensity[l].w*atten*Phase(dot(ray,dir));
        }
        float a=1-exp(-sigma*dt);
        float3 lit=light*tint;
        [branch]if(CL_fogDensity>0&&CL_localFogRadius<=0){
            float along=max(0,t-CL_fogStart);
            [branch]if(CL_alyxFog>.5){
                // The medium AlyxHeightFogMarch draws behind the layer, at its mean noise, so the ground fog
                // hazes over by the same amount as the wall next to it.
                float hNorm=max(0,q.z-CL_fogBase)/max(CL_fogHeight,20.);
                float fadeStart=max(50.,CL_fogStart);
                float thick=CL_fogDensity*.00125*(depthRange.w>.5?.55:1.)*smoothstep(fadeStart,fadeStart+200.,t)*
                            exp(-pow(hNorm,1.65))*lerp(.55,.95,max(CL_fogNoise,.55));
                float seen=max(.18,exp(-thick*along));
                lit=lerp(alyxFogLight,lit,seen);
            }else{
                float thick=CL_fogDensity*.001*.5*(camHeightExp+exp(-max(0,q.z-CL_fogBase)/CL_fogHeight));
                float seen=exp(-thick*along);
                lit=lerp(stdFogLight,lit,seen);
            }
        }
        color+=trans*a*lit;trans*=1-a;
        if(trans<.01)break;
    }
}

// WHAT A GUST BLOWS ALONG THE GROUND: a thin volume lying on the floor, as thick at each place as the
// wind fluid's load there (GustCarried), eaten into lumps and wisps by a billow noise the air drags
// along, lit by the sun through itself. A surface-aligned smoke volume, sized against a box as wide
// as the simulated area (the values below are in CS2 inches):
//   snow  sun-lit, noisy, over a 50 m area  (a box 1968.5 units across),
//   ash   sun-lit, noisy, a sand storm's shape in ash's greys, over a 50 m area,
//   rain  is not a layer on the floor: see RainSheetAt.
// THE SHAPE. The layer is a slab round a plane `lift` over the floor. Where the load is d (raised to
// `power`), the slab's core reaches `extrude` x d out from the plane, `offset` further (negative:
// nearer), with a soft edge `soften` deep; a background layer as high as extrude + soften thins
// toward its top (to the power `falloff`) and carries a share `base` of it. The noise eats both: the
// core keeps 1 - erode x (1 - noise) of itself, the background only where noise beats base/baseNoise.
// It is a layer of the fog volume rather than a box of its own, so it
// takes the volume's temporal blend and its sun shadows.
float PrecipitationOpenSky(float3 world); // EnvironmentShaders.h, after this file
float PrecipitationRegion(float3 p);
struct GustLook{
    float extrude,soften,offset,lift; // units
    float sigma,power,gain,most;      // extinction per unit of a full sample; load exponent; load scale; the most it takes
    float base,baseNoise,falloff;     // the background layer
    float erode,period,cycle;         // noise: how hard it eats the core, its repeat (units), the flow map's cycle (s)
    float shadow;                     // how strongly it shades itself toward the sun
    float rampPow,rampMul,rampAdd;    // the colour ramp from thin to dense
    float3 thin,dense;                // colours at the two ends of the ramp
    float top;                        // the highest it can reach over its floor (units)
};
// WHOSE LOOK THE GUSTS' DRIFT TAKES: 0 none, else the weather type (1 rain, 2 snow, 3 ash, 7 sand).
// Sand blows whenever sandInfo.x says so: under the Sand weather, and off sand lying under Clear.
float GustLookType(){
    if(sandInfo.x>.5)return 7;
    return weatherParams.z>=1&&weatherParams.z<=3&&weatherColor.w>0?weatherParams.z:0;
}
GustLook GustLookFor(float type){
    GustLook g;
    if(type==7){ // sand
        // Blown sand travels low: most of it hops along within a hand or two of the ground (the
        // saltation layer), dense and fast, under a thinner dust carried higher. Heavier than snow and
        // denser than ash, lit as the sand on the ground is.
        g.extrude=17.5;g.soften=27.5;g.offset=-30;g.lift=0;
        g.sigma=800/1968.5*.55;g.power=1;g.gain=1.6;g.most=2.6;
        g.base=.3;g.baseNoise=.8;g.falloff=1.6;
        g.erode=2.6;g.period=1968.5/3.5;g.cycle=1/(1.2*.5);
        g.shadow=.35;g.rampPow=1.5;g.rampMul=.9;g.rampAdd=.1;
        // Blown sand colour: sunlit golden-yellow dust blended continuously with CL_sandHarmonize.
        float3 base=lerp(float3(.64,.53,.35),float3(CL_sandColorR,CL_sandColorG,CL_sandColorB),saturate(CL_sandHarmonize));
        g.thin=saturate(base*float3(.96,.94,.86));g.dense=saturate(base*float3(1.28,1.22,1.));
        g.top=90;
    }else if(type==2){ // snow
        g.extrude=29.5;g.soften=39.4;g.offset=-39.4;g.lift=0;
        // A bank stands about 70 units, a drift a hand. Half the reference's density: at its value a
        // bank filled a street like a solid grey bed (reported 2026-11-18).
        g.sigma=300/1968.5;g.power=2;g.gain=1.5;g.most=3.2;
        g.base=.25;g.baseNoise=.7;g.falloff=2;
        g.erode=2;g.period=1968.5/4;g.cycle=1/(.8*.5);
        g.shadow=.3;g.rampPow=1;g.rampMul=.9;g.rampAdd=.5;
        // A soft grey where thin to snow's white where dense: neutral, as the snow on the ground is.
        // (A cool blue-grey laid a blue film over the whole floor.)
        g.thin=float3(.82,.83,.86);g.dense=float3(.97,.97,.98);
        g.top=110;
    }else{ // ash: a sand storm's shape in ash's greys
        g.extrude=23.6;g.soften=29.5;g.offset=-39.4;g.lift=0;
        // A sand storm lifts about three times snow's load, but ash is lighter than sand: at sand's
        // density the densest banks stood as solid grey blocks (reported 2026-11-18).
        g.sigma=800/1968.5*.4;g.power=1;g.gain=1.4;g.most=2.5;
        g.base=.2;g.baseNoise=.8;g.falloff=2;
        g.erode=3;g.period=1968.5/3;g.cycle=1/(1*.5);
        g.shadow=.4;g.rampPow=2;g.rampMul=.9;g.rampAdd=0;
        // Warm greys: dark where thin, pale ash where dense.
        g.thin=float3(.26,.25,.24);g.dense=float3(.56,.54,.51);
        g.top=80;
    }
)HLSL"
R"HLSL(    // The Weather card's Ground drift rows scale each weather's own look: how dense it is, how high
    // it stands, how much the noise tears it (0 leaves an even sheet).
    g.sigma*=CL_gustDensity;
    float tall=CL_gustHeight;
    g.extrude*=tall;g.soften*=tall;g.offset*=tall;g.lift*=tall;g.top*=tall;
    g.erode*=CL_gustWisps;g.baseNoise*=CL_gustWisps;
    return g;
}
// The billow noise at q, dragged along by the air (flow mapping): all of it slides
// downwind with the steady wind (a rigid slide, which never tears it), and where the air moves
// otherwise two copies half a cycle apart are dragged that way and cross-faded, each shown when its
// drag is smallest. 0..1.
float GustNoise(float3 q,float2 air,GustLook g){
    float2 steady=weatherVelocity.xy;
    float3 at=float3(q.xy-steady*climateClock.x,q.z)/g.period;
    float t=climateClock.x/g.cycle;
    float a=frac(t)-.5,b=frac(t+.5)-.5,w=abs(a*2);
    float3 drag=float3(GustDragRest(air-steady,g.period,g.cycle)*g.cycle,0)/g.period;
    float na=gustNoise.SampleLevel(gustNoiseSampler,at-drag*a,0);
    float nb=gustNoise.SampleLevel(gustNoiseSampler,at-drag*b,0);
    return lerp(na,nb,w);
}
// THE FLOOR A GUST'S DRIFT LIES ON: the ground, not what stands on it, and no step at a kerb. Laid on
// the ground fog's floor map as it is, the drift lay on top of every crate, car and barrel, cut off at
// their edges as if with a knife, and stepped at every kerb (reported 2026-11-18). The drift floor
// (GroundFogDriftFloor: each column lowered to the ground round it and smoothed, stored over 100000)
// is read smoothly, and stands for this point's floor when it is that floor or below it by no more
// than a storey; a higher value is a deck over this street, and then the floor map's own floor is
// taken. Without a floor map, the eye's own ground.
static const float kGustDriftFloorBias=100000;
float GustFloor(float3 p){
    float f=GroundFogFloorHeightOnly(p);
    if(groundFogFloor.w<.5||f<=kGroundFogNoFloor)return camera.z-64;
    float2 uv=(p.xy-groundFogFloor.xy)/(groundFogFloor.z*groundFogFloorSize.xy);
    float drift=gustFloorMap.SampleLevel(groundFogSampler,uv,0)-kGustDriftFloorBias;
    return drift<=f+8&&drift>=f-150?drift:f;
}
// THE LIGHT ON THE SNOW UNDER A POINT OF THE DRIFT, the way the snow on the ground takes it
// (ApplyCoatings' mapped snow: the frame's light, its luminance through SnowCoverShade, a fifth of its
// colour). Read in the frame where that floor point is, five taps round it, so the drift is lit by the
// map's own sun and shade, whatever the Environment's sun is set to. Lit by that sun and sky instead,
// it came out a grey bed on a sunlit street under map lighting (reported 2026-11-18). A point whose
// floor is off screen or hidden takes the frame behind itself.
float3 GustFloorLight(float3 q,float floorZ){
    float3 at=float3(q.xy,floorZ);
    float4 h=mul(viewProjection,float4(at,1));
    float2 pixel=(h.xy/max(h.w,1e-4)*float2(.5,-.5)+.5)*dimensions.xy;
    bool seen=h.w>1e-4&&all(pixel>=0)&&all(pixel<dimensions.xy);
    if(seen)seen=length(World(pixel,ReadCombinedSample(pixel,0))-at)<40;
    [branch]if(!seen){float4 g=mul(viewProjection,float4(q,1));pixel=(g.xy/max(g.w,1e-4)*float2(.5,-.5)+.5)*dimensions.xy;}
    float3 light=ReadSource(pixel,0)*2;
    light+=ReadSource(pixel+float2(-12,-9),0)+ReadSource(pixel+float2(12,-9),0)+ReadSource(pixel+float2(-12,9),0)+ReadSource(pixel+float2(12,9),0);
    light=max(light/6,0);
    float l=dot(light,float3(.2126,.7152,.0722));
    return lerp(float3(1,1,1),light/max(l,1e-4),.22)*SnowCoverShade(l)*1.02;
}
// SMOOTH, FLICKER-FREE LIGHTING FOR ROLLING TUMBLEWEEDS: samples a world-projected ring on the
// floor beneath the brush, rejects player silhouettes and walls so a player's body or shadow
// crossing the centre never snaps the whole ball, de-shadows each floor tap with SnowSunSide and
// re-applies a smooth multi-tap world sun shadow across the tumbleweed's own volume.
float3 TumbleweedLight(float3 center,float size,float3 sun,out float sunVis){
    float floorZ=center.z-size*.92;
    float3 probe=center+float3(0,0,size*.35)+sun*shadowInfo.y;
    static const float2 kRing[9]={
        float2(0,0),float2(1,0),float2(-1,0),float2(0,1),float2(0,-1),
        float2(.707,.707),float2(-.707,.707),float2(.707,-.707),float2(-.707,-.707)};
    sunVis=1;
    [branch]if(shadowInfo.x>=.5&&CL_contactShadows>0){
        sunVis=0;
        [loop]for(int s=0;s<5;++s)sunVis+=WorldSunShadowSoft(probe+float3(kRing[s]*size*.55,0),float3(0,0,1))*(s==0?.36:.16);
    }
    const float3 kLuma=float3(.2126,.7152,.0722);
    float3 b0=0,b1=0,b2=0,b3=0;
    float weight=.35;
    float lit=0,litWeight=0,shade=0,shadeWeight=0;
    float ringR=max(size*1.35,18);
    [loop]for(int i=0;i<9;++i){
        float3 at=float3(center.xy+kRing[i]*ringR,floorZ);
        float4 h=mul(viewProjection,float4(at,1));
        if(h.w<=1e-4)continue;
        float2 q=(h.xy/h.w*float2(.5,-.5)+.5)*dimensions.xy;
        if(any(q<1)||any(q>=dimensions.xy-1))continue;
        float d=ReadSampleDepth(q,0);
        if(IsSky(d)||IsViewmodelSample(q,0))continue;
        float3 w=World(q,d);
        if(PlayerMaskAtPixel(q,w))continue;
        float keep=saturate(1.5-abs(w.z-floorZ)/24.)*saturate(2.-length(w.xy-at.xy)/max(ringR*1.6,28.));
        if(keep<=0)continue;
        float tapLift=fogAmbient.w>.5?clamp(fogFrontMask.Load(int3(int2(q),0)).b,.02,64):1;
        float3 ground=max(ReadSource(q,0)/tapLift,0);float sunlit=1;
        keep*=i==0?1.35:1.;
        [branch]if(shadowInfo.x>=.5&&CL_contactShadows>0)sunlit=SnowSunSide(w);
        float u=1./(.45+.55*sunlit)-1.;
        float3 wk=ground*keep;
        b0+=wk;float3 wu=wk*u;b1+=wu;wu*=u;b2+=wu;wu*=u;b3+=wu;
        weight+=keep;
        float l=dot(ground,kLuma),inSun=keep*saturate(sunlit*5-4),inShade=keep*saturate(1-sunlit*5);
        lit+=l*inSun;litWeight+=inSun;shade+=l*inShade;shadeWeight+=inShade;
    }
    float shadow=litWeight>.4&&shadeWeight>.4?clamp((shade/shadeWeight)/max(lit/litWeight,1e-4),.33,1):.45;
    float own=(shadowInfo.x>=.5&&CL_contactShadows>0)?lerp(shadow,1,sunVis):1;
    float3 fallback=max(fogAmbient.rgb,float3(.08,.08,.09))*.45;
    float3 sum=fallback*.35+SnowLightUnshadow(shadow,b0,b1,b2,b3);
    float3 light=max(sum/weight*own,0);
    float l=dot(light,kLuma);
    return lerp(float3(1,1,1),light/max(l,1e-4),.25)*SnowCoverShade(l)*1.02;
}
// The slab's density at q over a floor at floorZ, 0..1, before the noise (core) and the background
// layer's share (back): a plane extruded by the load, with a soft edge, and a fade gradient.
void GustSlab(float h,float d,GustLook g,out float core,out float back){
    core=1-saturate((h-g.offset-d*g.extrude+g.soften*.5)/g.soften);
    back=pow(1-saturate(h/(g.extrude+g.soften)),g.falloff)*d;
}
// Extinction per unit at q (and the load d, for the colour ramp). `noisy` false skips the noise
// (the march toward the sun), taking the share it keeps on average.
// One return: called inside branches of the big composite, where helpers that return early have
// overflowed the compiler's stack.
float GustVolumeAt(float3 q,float floorZ,GustLook g,bool noisy,out float d){
    d=0;
    float sigma=0;
    float h=abs(q.z-floorZ-g.lift);
    [branch]if(h<=g.top+g.lift){
        float4 air=WindAt(q);
        float load=GustCarried(air)*g.gain;
        [branch]if(load>.002){
            d=min(pow(load,g.power),g.most);
            float core,back;GustSlab(h,d,g,core,back);
            [branch]if(core>0||back>0){
                float m=noisy?1-GustNoise(q,air.xy,g):.5;
                sigma=saturate(saturate(core-m*g.erode*core)+saturate(g.base-m*g.baseNoise)*back)*g.sigma;
            }
        }
    }
    return sigma;
}

// What lights the gusts along one view ray, worked out once for all its samples.
struct GustLight{float3 sun,sunLight,sky,tint,alyxFog,stdFog;float sunPhase,camHeight,show;};
GustLight GustLightFor(float3 ray,float3 ambient,float lookType){
    GustLight s;
    // The weather's colour tints rain, snow and ash; sand is its own colour.
    s.tint=lookType==7?float3(1,1,1):weatherColor.rgb/max(max(weatherColor.r,max(weatherColor.g,weatherColor.b)),.05);
    s.show=GustShown();
    s.sun=SunDirection();
    s.sunPhase=Phase(dot(ray,s.sun));
    s.sunLight=SunColor()*(s.sunPhase*.2+.5);
    s.camHeight=exp(-max(0.,camera.z-CL_fogBase)/max(CL_fogHeight,20.));
    s.alyxFog=(AlyxAmbient(ray,ambient)+SunColor()*FogPhase(dot(ray,s.sun),1.)*.22*CL_fogLightIntensity)*fogColorDensity.rgb;
    s.stdFog=(ambient+SunColor()*s.sunPhase*.25)*fogColorDensity.rgb;
    s.sky=lerp(dot(ambient,float3(.2126,.7152,.0722)).xxx,ambient,.2)*.9;
    return s;
}
// The height fog between the eye and a sample at q, t units away, laid over its light.
float3 GustThroughFog(float3 lit,float3 q,float t,GustLight s){
    [branch]if(CL_fogDensity>0&&CL_localFogRadius<=0){
        float along=max(0,t-CL_fogStart);
        [branch]if(CL_alyxFog>.5){
            float hNorm=max(0,q.z-CL_fogBase)/max(CL_fogHeight,20.);
            float nearFade=smoothstep(50.,250.,t);
            float thick=CL_fogDensity*.00115*(depthRange.w>.5?.35:1.)*nearFade*exp(-pow(hNorm,1.35));
            lit=lerp(s.alyxFog,lit,max(.18,exp(-thick*along)));
        }else{
            float thick=CL_fogDensity*.001*.5*(s.camHeight+exp(-max(0,q.z-CL_fogBase)/CL_fogHeight));
            lit=lerp(s.stdFog,lit,exp(-thick*along));
        }
    }
    return lit;
}
// How far the walk through the drift steps from t: long steps over the layer and in the distance,
// short ones in it, none crossing more than a sixth of its depth on the way up or down. Negative once
// the ray is under the floor.
float GustStep(float3 ray,float t,float reach){
    float3 p=camera.xyz+ray*t;
    float over=p.z-GustFloor(p),above=over-reach;
    float dt=clamp(4+t*.045,4,180);
    if(over<reach*2)dt=min(dt,max((max(above,0)+reach/6)/max(abs(ray.z),.01),2));
    if(above>0)dt=max(dt,min(above/max(-ray.z,.04)*.6,300));
    return over<-40&&ray.z<0?-1:dt;
}
// The drift at q, t units from the eye: its extinction per unit, and the light it sends back.
float GustSampleAt(float3 q,float t,GustLook g,GustLight s,out float3 lit){
    lit=0;
    float d=0,sigma=0,region=PrecipitationRegion(q);
    // The sample's own floor: a step runs up to 180 units, and over a stair or a kerb the floor at its
    // start left the drift floating over the higher ground or sunk into the lower.
    float floorZ=0;
    [branch]if(region>0){
        floorZ=GustFloor(q);
        sigma=GustVolumeAt(q,floorZ,g,true,d);
        // Out in the open air, and as far under cover as open air reaches (a doorway, an arch). Drawn
        // out to 3000 units from the eye, faded over the last 600.
        [branch]if(sigma>0)sigma*=region*max(PrecipitationOpenSky(q),CoverReach(q).x)*s.show*(1-smoothstep(2400,3000,t));
    }
    [branch]if(sigma>0){
        // The colour ramp: thin wisps toward the first colour, the dense body toward the second.
        float3 albedo=lerp(g.thin,g.dense,saturate(pow(d,g.rampPow)*g.rampMul+g.rampAdd))*s.tint;
        // A HOUSE'S SHADOW ON A BANK IS SOFT. Light is scattered about inside blown snow or spray, so
        // the shade a house casts into it blurs over a few paces and never goes dark: read at one
        // point, the bank went from sun-white to grey along the exact line of the shadow on the floor
        // and looked cut off there, worst where a gust ran down a street half in shade (reported
        // 2026-11-18). Four reads across 48 units, and a quarter of the light kept.
        float shade=1.;
        [branch]if(shadowInfo.x>=.5){
            float sSum=0;
            [loop]for(int k=0;k<4;++k)sSum+=WorldSunShadow(q+s.sun*shadowInfo.y+float3(kSoftTaps[k*3]*48,0));
            shade=lerp(.25,1,sSum*.25);
        }
        float tau=0,ds=12/max(s.sun.z,.3);
        [loop]for(int j=0;j<4;++j){float dk;tau+=GustVolumeAt(q+s.sun*ds*(j+.5),floorZ,g,false,dk);}
)HLSL"
R"HLSL(        float3 light=GustFloorLight(q,floorZ)*(lerp(.8,1,exp(-tau*ds*g.shadow)*lerp(.6,1,shade))+s.sunPhase*.25*shade);
        lit=GustThroughFog(albedo*light,q,t,s);
    }
    return sigma;
}
void GustVolumeMarch(float3 ray,float distance,float jitter,float3 ambient,inout float3 color,inout float trans){
    const float lookType=GustLookType();
    [branch]if(CL_gusts<=0||lookType<=0||windFluidWindow.z<=0)return;
    GustLook g=GustLookFor(lookType);
    GustLight s=GustLightFor(ray,ambient,lookType);
    float range=min(distance,3000),t=0;
    [loop]for(int i=0;i<80&&t<range;++i){
        float dt=GustStep(ray,t,g.top+g.lift);
        if(dt<0)break;
        dt=min(dt,range-t);
        float3 q=camera.xyz+ray*(t+dt*jitter);
        t+=dt;
        float3 lit;float sigma=GustSampleAt(q,t,g,s,lit);
        if(sigma<=0)continue;
        float a=1-exp(-sigma*dt);
        color+=trans*a*lit;trans*=1-a;
        if(trans<.01)break;
    }
}

// GUSTS OF RAIN are sheets of blown mist as tall as the houses, sweeping down the street with the gust
// fronts: the view greys out as one passes and clears again. Each sheet leans the way the rain falls,
// is torn into falling curtains by the billow noise, and is thickest near the ground. Extinction per
// unit at q, and the light it sends back.
float RainSheetAt(float3 q,float t,GustLight s,out float3 lit){
    lit=0;
    float sigma=0,region=PrecipitationRegion(q);
    [branch]if(region>0){
        float tall=max(CL_gustHeight,.1),over=max(q.z-GustFloor(q),0);
        float height=lerp(exp(-over/(90*tall)),exp(-over/(420*tall)),.6)*(1-smoothstep(500,850,over/tall));
        float4 air=WindAt(q);
        float load=lerp(.12,1,GustAmount(air))*(1-saturate(air.w*2));
        [branch]if(height*load>.002){
            float2 d=GustAlong(),n=float2(-d.y,d.x);
            float wind=length(weatherVelocity.xy),fall=max(-weatherVelocity.z,100);
            // One drop's path keeps the same place in the pattern: that is what makes the sheet lean.
            float along=dot(q.xy,d)+over*min(wind/fall,1.2)-climateClock.x*(220+1.5*wind),across=dot(q.xy,n);
            float broad=gustNoise.SampleLevel(gustNoiseSampler,float3(along/1500,across/2300,(q.z+climateClock.x*fall*.3)/3600),0);
            float torn=gustNoise.SampleLevel(gustNoiseSampler,float3(along/560,across/700,(q.z+climateClock.x*fall)/2400)+.37,0);
            // Clear air between the sheets: with a softer cut the gusts were one even haze.
            float sheet=smoothstep(.36,.68,broad*.7+torn*.3);
            float open=max(PrecipitationOpenSky(q),CoverReach(q).x);
            sigma=.0055*CL_gustDensity*s.show*load*height*max(lerp(1,sheet*1.7,CL_gustWisps),0)*region*open*(1-smoothstep(2400,3000,t));
            [branch]if(sigma>0){
                float shade=shadowInfo.x>=.5?lerp(.25,1,WorldSunShadow(q+s.sun*shadowInfo.y)):1;
                float3 albedo=lerp(float3(.62,.64,.67),float3(.86,.88,.90),sheet)*s.tint;
                lit=GustThroughFog(albedo*(s.sky*GroundFogSkyOpen(q)*1.1+s.sunLight*.35*shade),q,t,s);
            }
        }
    }
    return sigma;
}
// THE GUSTS IN FRONT OF EVERYTHING ELSE, WALKED ONCE A FRAME. A small grid over the view holds the light
// and the share hidden from the eye out to each of its depths. The rain, the flakes, the splashes, the
// veil and the pixels the fog volume has no match for read it (GustFroxelAt). Each used to walk through
// the gusts itself, up to 80 steps, tens of thousands of times a frame. Depth k lies at 3000*((k+.5)/n)^2.
Texture3D<float4> gustFroxels : register(t66);
RWTexture3D<float4> gustFroxelsOut : register(u0);
float GustFroxelDepth(uint k){float w=(k+.5)/GUST_FROXELS_Z;return 3000*w*w;}
// Light (rgb) and the share hidden (a) between the eye and `distance`. Nothing when the grid is not bound.
float4 GustFroxelAt(float2 pixel,float distance){
    return gustFroxels.SampleLevel(windSampler,float3(pixel/dimensions.xy,sqrt(saturate(distance/3000))),0);
}
[numthreads(8,6,1)]
void GustFroxelCS(uint3 id:SV_DispatchThreadID){
    float2 pixel=(id.xy+.5)/float2(GUST_FROXELS_X,GUST_FROXELS_Y)*dimensions.xy;
    float3 ray=normalize(World(pixel,camera.w>0?.00001:.99999)-camera.xyz);
    const float lookType=GustLookType();
    GustLight s=GustLightFor(ray,FogAmbient(),lookType);
    float3 color=0,lit;float trans=1,t=0;uint k=0;
    [branch]if(lookType==1){
        [loop]for(;k<GUST_FROXELS_Z;++k){
            float next=GustFroxelDepth(k),middle=(t+next)*.5;
            float a=1-exp(-RainSheetAt(camera.xyz+ray*middle,middle,s,lit)*(next-t));
            color+=trans*a*lit;trans*=1-a;t=next;
            gustFroxelsOut[uint3(id.xy,k)]=float4(color,1-trans);
        }
    }else{
        GustLook g=GustLookFor(lookType);
        [loop]for(int i=0;i<96&&k<GUST_FROXELS_Z;++i){
            float dt=GustStep(ray,t,g.top+g.lift);
            if(dt<0)break;
            float a=1-exp(-GustSampleAt(camera.xyz+ray*(t+dt*.5),t+dt,g,s,lit)*dt);
            float3 colorNext=color+trans*a*lit;float transNext=trans*(1-a);
            [loop]for(;k<GUST_FROXELS_Z&&GustFroxelDepth(k)<=t+dt;++k){
                float part=saturate((GustFroxelDepth(k)-t)/dt);
                gustFroxelsOut[uint3(id.xy,k)]=float4(lerp(color,colorNext,part),1-lerp(trans,transNext,part));
            }
            color=colorNext;trans=transNext;t+=dt;
        }
        [loop]for(;k<GUST_FROXELS_Z;++k)gustFroxelsOut[uint3(id.xy,k)]=float4(color,1-trans);
    }
}

// How a march places its samples in each step. STILL: one offset per volume texel, fixed, for the
// coarse sky march the blur smooths. BLENDED: the live march, jittered anew every frame and averaged
// by VolumeTemporalPS. EXACT: a full-resolution pixel the coarse volume has no match for (a crack,
// a near outline), sampled mid-step. Those used the coarse texel's offset, the same for a 4 x 4
// block and different for the next, so a thin layer seen through a crack came out as a row of
// fogged and clear squares (the checkerboard reported 2026-11-17).
static const int kMarchStill=0,kMarchBlended=1,kMarchExact=2;
// The gusts along one ray of the fog volume. The low drift is walked here, for its fine detail; the rain
// sheets are broad and soft, and an exact pixel is a sliver, so both take the shared grid.
void GustVolume(float2 pixel,float3 ray,float distance,float jitter,float3 ambient,int sampling,inout float3 color,inout float trans){
    [branch]if(sampling==kMarchExact||GustLookType()==1){
        float4 seen=GustFroxelAt(pixel,distance);
        color+=trans*seen.rgb;trans*=1-seen.a;
    }else GustVolumeMarch(ray,distance,jitter,ambient,color,trans);
}
void MarchClouds(float d,float3 ray,float distance,int steps,float jitter,inout float3 color,inout float trans) {
    if(CL_clouds>0&&!IsSkyboxGeometry(d)&&abs(ray.z)>.0001) {
        float t0=(CL_cloudBase-camera.z)/ray.z,t1=(CL_cloudBase+CL_cloudDepth-camera.z)/ray.z;
        float enter=max(0,min(t0,t1)),leave=min(distance,max(t0,t1));leave=min(leave,24000);
        if(leave>enter) {
            float dt=(leave-enter)/steps,cloudTrans=1;float3 cloudColor=0;
            float precipitation=CloudPrecipitation();
            float3 key=SunDirection(),keyColor=SunColor();
            float phase=CloudPhase(dot(ray,key));
            // The light toward the key light is marched to the top of the layer (6 steps, as
            // TerrainEngine-OpenGL's cone march), through the cheap shape without edge detail.
            float lightLength=min(CL_cloudDepth/max(key.z,.15),CL_cloudDepth*3)/6;
            float absorption=.0035*(1+2*precipitation)*CL_clouds;
            float darkness=.2*(1-.75*precipitation);
            // Precomputed on CPU once per frame (replaces per-pixel SkyColor ray marches).
            float3 skyLight=cloudSkyLight.rgb*(1-.65*precipitation);
            [loop] for(int k=0;k<steps;++k) {
                float3 p=camera.xyz+ray*(enter+(k+jitter)*dt);
                float density=CloudDensity(p,precipitation);
                if(density>.001) {
                    float shadow=0;
                    [loop]for(int sh=0;sh<6;++sh)shadow+=CloudDensity(p+key*lightLength*(sh+.5),precipitation,false);
                    float toLight=exp(-shadow*lightLength*absorption);
                    toLight=darkness+toLight*(1-darkness);
                    float h=saturate((p.z-CL_cloudBase)/CL_cloudDepth);
                    float3 light=skyLight*lerp(.55,1,h);
                    light+=keyColor*WorldSunShadow(p)*toLight*phase*(1-.5*precipitation);
                    light+=StormCloudLight(p);
                    float a=1-exp(-density*dt*.004*CL_clouds);
                    cloudColor+=cloudTrans*a*light;cloudTrans*=1-a;
                    if(cloudTrans<.01)break;
                }
            }
            color+=trans*cloudColor;trans*=cloudTrans;
        }
    }
}
// The mean of exp(-max(0,z)/CL_fogHeight) along a straight line from height z0 to z1 over the fog base,
// exactly: the integral is z below the base and H(1-exp(-z/H)) above it.
float HeightFogMean(float z0,float z1) {
    float dz=z1-z0;
    if(abs(dz)<CL_fogHeight*.01)return exp(-max(0,(z0+z1)*.5)/CL_fogHeight);
    float2 z=float2(z0,z1),above=CL_fogHeight*(1-exp(-max(0,z)/CL_fogHeight)),whole=min(z,0)+above;
    return (whole.y-whole.x)/dz;
}
void StandardHeightFogMarch(float3 ray,float distance,int steps,float jitter,float3 ambient,inout float3 color,inout float trans) {
    [branch]if(CL_fogDensity>0) {
        float enter=min(distance,CL_fogStart),extent=min(distance,CL_fogStart+CL_fogRange);
        float stepLength=max(0,extent-enter)/steps;
        [branch]if(stepLength>1e-5){
            float3 sunDir=SunDirection();
            float3 sunCol=SunColor();
            float volGain=CL_fogLightIntensity;
            float sunPhase=Phase(dot(ray,sunDir))*.25;
            float3 sunBase=sunCol*(sunPhase*volGain);
            float invSunZ=1/max(sunDir.z,.08);
            [loop] for(int j=0;j<steps;++j) {
                float distHere=enter+(j+jitter)*stepLength;
                float3 p=camera.xyz+ray*distHere;
                float local=CL_localFogRadius>0?1-smoothstep(CL_localFogRadius*.65,CL_localFogRadius,length(p-float3(CL_fogX,CL_fogY,CL_fogZ))):1;
                if(local<=0)continue;
                float vary=CL_fogNoise>0?FogVariation(p):.5;
                float height=exp(-max(0,p.z-CL_fogBase)/(CL_fogHeight*lerp(1,.4+1.2*vary,CL_fogNoise)));
                float density=CL_fogDensity*.001*height*local*lerp(1,vary*2,CL_fogNoise);
                if(density*stepLength<=1e-6)continue;
                float visibility=CL_lightShafts>0?WorldSunShadow(p+sunDir*shadowInfo.y):1;
                float selfShadow=FogSunTransmittance(density*CL_fogHeight*invSunZ);
                float3 illumination=ambient+sunBase*(visibility*selfShadow);
                [loop] for(int l=0;l<min((int)lighting.x,4);++l) {
                    [loop]for(int sample=0;sample<StudioSamples(l);++sample){
                        float3 dir;float atten=StudioAttenuation(l,sample,p,dir);
                        if(CL_lightShafts>0&&atten>.001)atten*=WorldLightShadowSample(l,p,sample);
                        illumination+=lightColorIntensity[l].rgb*lightColorIntensity[l].w*atten*Phase(dot(ray,dir))*volGain;
                    }
                }
                [loop] for(int m=0;m<min((int)mapLampInfo.x,4);++m) {
                    float4 at=mapLamps[m*4],shine=mapLamps[m*4+1],second=mapLamps[m*4+2],third=mapLamps[m*4+3];
                    float3 delta=at.xyz-p;float d2=max(dot(delta,delta),1e-5),dist=sqrt(d2);float3 dir=delta/dist;
                    float softR2=max(at.w,2500.);
                    float bf=saturate(third.x+second.w*dist);bf=bf*bf*(3-2*bf)*at.w/(softR2+d2)*(third.z!=0?saturate(third.y+third.z*dot(second.xyz,dir)):1);
                    float3 e=second.xyz-p;float sf=at.w/(softR2+dot(e,e))*smoothstep(0,.25,dot(third.xyz,-dir));
                    float lp=Phase(dot(ray,dir))*.12;
                    float3 lampScatter=shine.rgb*lerp(bf,sf,step(.5,shine.w))*lp*volGain;
                    illumination+=lampScatter/(1.+lampScatter*0.35);
                }
                float a=1-exp(-density*stepLength);color+=trans*a*illumination*fogColorDensity.rgb;trans*=1-a;
                if(trans<.01)break;
            }
        }
)HLSL"
R"HLSL(        // Continue the same medium beyond the detailed, lit interval. Disjoint intervals mean
        // near fog is never applied twice. Height and color still come from the same controls.
        [branch]if(CL_localFogRadius<=0 && distance>CL_fogStart+CL_fogRange) {
            float enterFar=CL_fogStart+CL_fogRange;
            float2 z=camera.z+ray.z*float2(enterFar,distance)-CL_fogBase;
            float optical=CL_fogDensity*.001*(distance-enterFar)*HeightFogMean(z.x,z.y);
            float a=1-exp(-optical);
            // Lit like the near interval (unshadowed sun), so the two meet without a brightness step.
            float3 farLight=ambient+SunColor()*Phase(dot(ray,SunDirection()))*.25*CL_fogLightIntensity;
            color+=trans*a*farLight*fogColorDensity.rgb;trans*=1-a;
        }
    }
}
void AlyxHeightFogMarch(float3 ray,float distance,bool sky,int steps,float jitter,float3 ambient,inout float3 color,inout float trans) {
    [branch]if(CL_fogDensity>0) {
        float3 alyxAmb=AlyxAmbient(ray,ambient);
        float enter=min(distance,CL_fogStart);
        float extent=min(distance,CL_fogStart+max(800.,CL_fogRange));
        float span=max(0.,extent-enter);
        [branch]if(span>1e-4){
            float fadeStart=max(50.,CL_fogStart);
            float extScale=depthRange.w>.5?.55:1.;
            float noiseAmt=max(CL_fogNoise,.55);
            float3 sunDir=SunDirection();
            float3 sunCol=SunColor();
            float volGain=CL_fogLightIntensity;
            float sunPhase=AlyxPhase(dot(ray,sunDir))*.32;
            float3 sunBase=sunCol*(sunPhase*volGain);
            float invSunZ=1/max(sunDir.z,.08);
            float u0=0.;
            [loop] for(int j=0;j<steps;++j) {
                float u1=pow(float(j+1)/steps,1.35);
                float distHere=enter+span*lerp(u0,u1,jitter);
                float stepLength=span*(u1-u0);
                u0=u1;
                float nearFade=smoothstep(fadeStart,fadeStart+200.,distHere);
                if(nearFade<=0)continue;
                float3 p=camera.xyz+ray*distHere;
                float local=CL_localFogRadius>0?1-smoothstep(CL_localFogRadius*.65,CL_localFogRadius,length(p-float3(CL_fogX,CL_fogY,CL_fogZ))):1;
                if(local<=0)continue;
                float vary=AlyxFogNoise(p);
                float hNorm=max(0.,p.z-CL_fogBase)/max(CL_fogHeight*lerp(1.,.55+.95*vary,noiseAmt),20.);
                float height=exp(-pow(hNorm,1.65));
                float density=CL_fogDensity*.00125*extScale*nearFade*height*local*lerp(.55,vary*1.9,noiseAmt);
                if(density*stepLength<=1e-6)continue;
                float visibility=CL_lightShafts>0?WorldSunShadow(p+sunDir*shadowInfo.y):1;
                float selfShadow=FogSunTransmittance(density*CL_fogHeight*invSunZ);
                float3 illumination=alyxAmb+sunBase*(visibility*selfShadow);
                [loop] for(int l=0;l<min((int)lighting.x,4);++l) {
                    [loop]for(int sample=0;sample<StudioSamples(l);++sample){
                        float3 dir;float atten=StudioAttenuation(l,sample,p,dir);
                        if(CL_lightShafts>0&&atten>.001)atten*=WorldLightShadowSample(l,p,sample);
                        illumination+=lightColorIntensity[l].rgb*lightColorIntensity[l].w*atten*AlyxPhase(dot(ray,dir))*volGain;
                    }
                }
                [loop] for(int m=0;m<min((int)mapLampInfo.x,4);++m) {
                    float4 at=mapLamps[m*4],shine=mapLamps[m*4+1],second=mapLamps[m*4+2],third=mapLamps[m*4+3];
                    float3 delta=at.xyz-p;float d2=max(dot(delta,delta),1e-5),dist=sqrt(d2);float3 dir=delta/dist;
                    float softR2=max(at.w,2500.);
                    float bf=saturate(third.x+second.w*dist);bf=bf*bf*(3-2*bf)*at.w/(softR2+d2)*(third.z!=0?saturate(third.y+third.z*dot(second.xyz,dir)):1);
                    float3 e=second.xyz-p;float sf=at.w/(softR2+dot(e,e))*smoothstep(0,.25,dot(third.xyz,-dir));
                    float lp=AlyxPhase(dot(ray,dir))*.20;
                    float3 lampScatter=shine.rgb*lerp(bf,sf,step(.5,shine.w))*lp*volGain;
                    illumination+=lampScatter/(1.+lampScatter*0.35);
                }
                float a=1-exp(-density*stepLength);color+=trans*a*illumination*fogColorDensity.rgb;trans*=1-a;
                if(trans<.01)break;
            }
        }
        [branch]if(CL_localFogRadius<=0 && distance>CL_fogStart+max(800.,CL_fogRange)) {
            float enterFar=CL_fogStart+max(800.,CL_fogRange),dt=(distance-enterFar)/8,optical=0;
            float extScale=depthRange.w>.5?.55:1.;
            [loop]for(int f=0;f<8;++f) {
                float3 p=camera.xyz+ray*(enterFar+(f+.5)*dt);
                float hNorm=max(0.,p.z-CL_fogBase)/max(CL_fogHeight,20.);
                optical+=CL_fogDensity*.00125*extScale*exp(-pow(hNorm,1.65))*dt;
            }
            float a=min(1-exp(-optical),sky?.88:.78);
            float3 farLight=alyxAmb+SunColor()*AlyxPhase(dot(ray,SunDirection()))*.24*CL_fogLightIntensity;
            color+=trans*a*farLight*fogColorDensity.rgb;trans*=1-a;
        }
    }
}
float4 VolumeAt(float2 pixel,float d,int sampling=0) {
    float3 farPoint=World(pixel,camera.w>0?.00001:.99999);
    float3 ray=normalize(farPoint-camera.xyz);
    float distance=FogDistance(pixel,d);
    float3 color=0;float trans=1;int steps=(int)volumeDimensions.z;
    // A new offset every frame in the live view (temporalInfo.y), which VolumeTemporalPS averages.
    float jitter=sampling==kMarchExact?.5:frac(InterleavedGradient(floor(pixel*volumeDimensions.xy/dimensions.xy))+(sampling==kMarchBlended?temporalInfo.y:0));
    float3 ambient=(CL_fogDensity>0||CL_groundFog>0||CL_gusts>0)?FogAmbient():0;
    GroundFogMarch(ray,distance,jitter,ambient,color,trans);
    GustVolume(pixel,ray,distance,jitter,ambient,sampling,color,trans);
    StandardHeightFogMarch(ray,distance,steps,jitter,ambient,color,trans);
    MarchClouds(d,ray,distance,steps,jitter,color,trans);
    return float4(color,trans);
}

// Dedicated 1:1 Half-Life: Alyx volumetric froxel shader (calibrated against live `a3_c17_processing_plant`:
// exponential Z slice spacing, crisp 50..250 foreground fade-in, counter-drifting 3D air noise, and
// dual-lobe Henyey-Greenstein forward scattering + sky irradiance).
float4 AlyxVolumeAt(float2 pixel,float d,int sampling=0) {
    bool sky=IsSky(d);
    float3 farPoint=World(pixel,camera.w>0?.00001:.99999);
    float3 ray=normalize(farPoint-camera.xyz);
    float distance=FogDistance(pixel,d);
    float3 color=0;float trans=1;int steps=(int)volumeDimensions.z;
    float jitter=sampling==kMarchExact?.5:frac(InterleavedGradient(floor(pixel*volumeDimensions.xy/dimensions.xy))+(sampling==kMarchBlended?temporalInfo.y:0));
    float3 ambient=(CL_fogDensity>0||CL_groundFog>0||CL_gusts>0)?FogAmbient():0;
    GroundFogMarch(ray,distance,jitter,ambient,color,trans);
    GustVolume(pixel,ray,distance,jitter,ambient,sampling,color,trans);
    AlyxHeightFogMarch(ray,distance,sky,steps,jitter,ambient,color,trans);
    MarchClouds(d,ray,distance,steps,jitter,color,trans);
    return float4(color,trans);
}
struct VolumeOutput {float4 scene:SV_Target0;float4 sky:SV_Target1;};
struct VolumeMarchOutput {float4 scene:SV_Target0;float2 geometry:SV_Target1;};
VolumeMarchOutput VolumePS(Screen i) {
    float2 p=i.position.xy*dimensions.xy/volumeDimensions.xy;float d=ReadDepth(p);
    VolumeMarchOutput o;o.scene=VolumeAt(p,d,kMarchBlended);o.geometry=float2(FogDistance(p,d),IsSky(d));return o;
}
VolumeMarchOutput AlyxVolumePS(Screen i) {
    float2 p=i.position.xy*dimensions.xy/volumeDimensions.xy;float d=ReadDepth(p);
    VolumeMarchOutput o;o.scene=AlyxVolumeAt(p,d,kMarchBlended);o.geometry=float2(FogDistance(p,d),IsSky(d));return o;
}
float2 VolumeGeometry(int2 q) {return volumeGeometryTexture.Load(int3(q,0));}
// THE VOLUME'S TEMPORAL BLEND (live view). The march is jittered differently every frame and each
// frame is blended into what the last frames found at the same place, so one march's grain averages
// out over about eight frames instead of crawling across the fog as the camera moves (reported
// 2026-11-17). Last frame's texel is found by putting this texel's surface (a far point for open sky)
// through last frame's view. It counts only where last frame saw the same surface there, and only
// within the range of this frame's march around the texel, so what moved leaves no trail.
float4 VolumeTemporalPS(Screen i):SV_Target{
    int2 q=int2(i.position.xy),size=int2(volumeDimensions.xy);
    float4 current=volumeTexture.Load(int3(q,0));
    [branch]if(temporalInfo.x<.5)return current;
    float2 geometry=VolumeGeometry(q);bool sky=geometry.y>0;
    float4 lo=current,hi=current;
    [unroll]for(int ny=-1;ny<=1;++ny)[unroll]for(int nx=-1;nx<=1;++nx){
        int2 t=clamp(q+int2(nx,ny),int2(0,0),size-1);
        float2 g=VolumeGeometry(t);
        if((g.y>0)!=sky||(!sky&&abs(g.x-geometry.x)>max(16,geometry.x*.05)))continue;
        float4 n=volumeTexture.Load(int3(t,0));lo=min(lo,n);hi=max(hi,n);
    }
    float2 pixel=(float2(q)+.5)*dimensions.xy/volumeDimensions.xy;
    float3 ray=normalize(World(pixel,camera.w>0?.00001:.99999)-camera.xyz);
    float3 w=camera.xyz+ray*min(geometry.x,24000);
    float4 clip=mul(previousViewProjection,float4(w,1));
    if(clip.w<=1e-3)return current;
    float2 uv=clip.xy/clip.w*float2(.5,-.5)+.5;
    if(any(uv<=0)||any(uv>=1))return current;
    float expected=length(w-previousCamera.xyz);
    float2 v=uv*volumeDimensions.xy-.5;int2 b=int2(floor(v));float2 f=v-float2(b);
    float4 sum=0;float weights=0;
    [unroll]for(int y=0;y<2;++y)[unroll]for(int x=0;x<2;++x){
        int2 t=clamp(b+int2(x,y),int2(0,0),size-1);
        float2 g=volumeHistoryGeometry.Load(int3(t,0));
        float weight=(x?f.x:1-f.x)*(y?f.y:1-f.y);
        if((g.y>0)!=sky)weight=0;
        else if(!sky)weight*=exp(-abs(g.x-expected)/max(8,expected*.03));
        sum+=volumeHistoryTexture.Load(int3(t,0))*weight;weights+=weight;
    }
    if(weights<.25)return current;
    return lerp(clamp(sum/weights,lo,hi),current,temporalInfo.z);
}
float4 SkyVolumePS(Screen i):SV_Target {
    float2 p=i.position.xy*dimensions.xy/volumeDimensions.xy;float d=ReadDepth(p);
    [branch]if(IsSky(d))return volumeTexture.Load(int3(int2(i.position.xy),0));
#if COLOR_MS
    bool sky=false;
    uint w,h,n;sourceColor.GetDimensions(w,h,n);
    [loop]for(uint sample=0;sample<n&&!sky;++sample)sky=IsSky(ReadCombinedSample(p,sample));
    // Keep minority sky coverage in the same filtered cache as open sky. A closest-depth
    // cache alone forces those samples through an unfiltered, differently jittered march.
    [branch]if(sky)return VolumeAt(p,camera.w>0?0:1);
#endif
    return float4(0,0,0,-1);
}
float4 AlyxSkyVolumePS(Screen i):SV_Target {
    float2 p=i.position.xy*dimensions.xy/volumeDimensions.xy;float d=ReadDepth(p);
    [branch]if(IsSky(d))return volumeTexture.Load(int3(int2(i.position.xy),0));
#if COLOR_MS
    bool sky=false;
    uint w,h,n;sourceColor.GetDimensions(w,h,n);
    [loop]for(uint sample=0;sample<n&&!sky;++sample)sky=IsSky(ReadCombinedSample(p,sample));
    [branch]if(sky)return AlyxVolumeAt(p,camera.w>0?0:1);
#endif
    return float4(0,0,0,-1);
}
// 5x5 depth-aware Gaussian over the marched volume, at volume resolution. Taps across a depth edge
// are rejected, so shafts stay sharp against silhouettes while the jitter grain averages out.
VolumeOutput VolumeBlurPS(Screen i) {
    int2 q=int2(i.position.xy),size=int2(volumeDimensions.xy);
    float2 geometry=VolumeGeometry(q);bool sky=geometry.y>0;float centre=geometry.x;
    float4 sum=0,skySum=0;float weights=0,skyWeights=0;
    [unroll]for(int y=-2;y<=2;++y)[unroll]for(int x=-2;x<=2;++x){
        int2 t=clamp(q+int2(x,y),int2(0,0),size-1);
        float2 neighbour=VolumeGeometry(t);
)HLSL"
R"HLSL(        float weight=exp(-(x*x+y*y)/4.5);
        float4 skyValue=skyVolumeTexture.Load(int3(t,0));
        if(skyValue.a>=0){skySum+=skyValue*weight;skyWeights+=weight;}
        weight*=(neighbour.y>0)==sky?exp(-abs(neighbour.x-centre)/max(8,centre*.03)):0;
        sum+=volumeTexture.Load(int3(t,0))*weight;weights+=weight;
    }
    VolumeOutput o;o.scene=sum/max(weights,1e-6);
    o.sky=skyWeights>0?skySum/skyWeights:float4(0,0,0,-1);return o;
}
// How much of the ray to maxT lies in front of the effect on it, from where effects are known to be.
// `known`: how sure, fading to 0 at an anchor's edge. Reference: FogEffectShare in EnvironmentGroundFogMath.h.
float FogEffectShare(float3 dir,float maxT,out float known){
    known=0;float sum=0,weight=0;
    int count=(int)effectAnchorCount.x;
    for(int i=0;i<count;++i){
        float r=effectAnchors[i].w;if(r<=0)continue;
        float3 o=effectAnchors[i].xyz-camera.xyz;
        float t=dot(o,dir);if(t<=0)continue;
        float w=1-smoothstep(r*.6,r,length(o-dir*t));
        if(w<=0)continue;
        known=max(known,w);
        sum+=w*max(t-r*.3,0);weight+=w;
    }
    return weight>0?saturate(sum/weight/max(maxT,1)):1;
}
// The ground fog's optical depth over the first `reach` units of a ray from the camera. Only for pixels
// with an effect on them, so eight even steps are enough for what is multiplied onto that effect.
float GroundFogDepthAlong(float3 dir,float reach){
    [branch] if(CL_groundFog<=0||reach<=0)return 0;
    float dt=reach/8,tau=0;
    [loop]for(int k=0;k<8;++k){
        float top,h,floorZ,held;
        tau+=GroundFogAt(camera.xyz+dir*dt*(k+.5),top,h,floorZ,held);
    }
    return tau*dt;
}

// MSAA cost split, as for the atmosphere pass (AtmospherePS): the fog and cloud composite shaded
// every sample of every pixel. With shadowDebug.z set, CompositePixelPS shades the pixels whose
// samples lie on one surface once, and CompositePS keeps per-sample shading for the edge pixels.
// The split is used only while nothing after the atmosphere pass (props, precipitation) has given
// the samples of an interior pixel different colours.
//
// ONE FOG MODEL PER PROGRAM. The composite walks the samples the coarse volume has no match for
// with the fog march, and the gradient fog has its own march (AlyxVolumeAt). Choosing between them
// at run time put both long marches into every composite: fxc inlines each in full, and the
// composite went from about 2 to 13 minutes a variant, which timed the CI build out (2026-11-25).
// The model is now a literal argument from the entry point, so each program carries one march;
// the renderer binds AlyxCompositePS/AlyxCompositePixelPS while CL_alyxFog is on.
bool CachedAtmosphereEdge(float2 pixel);
float4 Composite(float2 p,uint sample,bool alyx);
float4 CompositeAt(float2 p,uint sample,float d,float3 color,bool alyx);
// SHARED EXACT WALKS. The pixels the coarse volume has no match for (an outline: a pole, a roof
// edge, a player against the far street) are walked from the eye at full resolution, and a walk
// with blown snow in it is long. Walked inside the composite they were a thin line of pixels each
// holding up the GPU's whole group of neighbours, which had nothing to do: 8.5 ms of a rainy Dust 2
// frame went on the gust part of those walks (2026-11-19). And at an MSAA edge every sample of the
// pixel walked, two or four times the same ray.
// So the walks are listed first (ExactListPS: up to two per pixel, one per depth its samples
// stand at), walked packed side by side (ExactWalkPS), and read back by the composite
// (ExactShared). The sample that is listed walks exactly as the composite would have; the other
// samples at the same depth take its walk, a ray a fraction of a pixel away.
static const uint kExactWalkWidth=1024,kExactWalkRows=256,kExactWalkCapacity=kExactWalkWidth*kExactWalkRows;
Texture2D<uint4> exactIndex : register(t53);           // per pixel: walk number+1 of up to two walks, and each one's distance
Texture2D<float4> exactWalks : register(t54);          // the walks, kExactWalkWidth to a row
Buffer<uint> exactCount : register(t55);               // how many walks were listed (CopyStructureCount)
StructuredBuffer<uint4> exactEntries : register(t56);  // pixel x | y<<16, sample, depth bits
RWStructuredBuffer<uint4> exactEntriesOut : register(u1);
// Two distances count as the same surface within a part in 250 (a unit up close).
bool ExactSameDepth(float a,float b) {return abs(a-b)<=max(1,b*.004);}
// One return: called inside branches of the big composite (see GustVolumeAt).
bool ExactShared(float2 p,float distance,out float4 v) {
    uint4 e=exactIndex.Load(int3(int2(p),0));
    uint at=e.x&&ExactSameDepth(distance,asfloat(e.z))?e.x:e.y&&ExactSameDepth(distance,asfloat(e.w))?e.y:0;
    v=0;
    [branch]if(at>0){--at;v=exactWalks.Load(int3(at%kExactWalkWidth,at/kExactWalkWidth,0));}
    return at>0;
}
float4 CompositePS(Screen i,uint sample:SV_SampleIndex):SV_Target {
#if COLOR_MS
    [branch]if(shadowDebug.z>.5&&!CachedAtmosphereEdge(SamplePixel(i.position.xy,0)))discard;
#endif
    return Composite(SamplePixel(i.position.xy,sample),sample,false);
}
float4 AlyxCompositePS(Screen i,uint sample:SV_SampleIndex):SV_Target {
#if COLOR_MS
    [branch]if(shadowDebug.z>.5&&!CachedAtmosphereEdge(SamplePixel(i.position.xy,0)))discard;
#endif
    return Composite(SamplePixel(i.position.xy,sample),sample,true);
}
float4 CompositePixelPS(Screen i):SV_Target {
#if COLOR_MS
    float2 pixel=SamplePixel(i.position.xy,0);
    [branch]if(CachedAtmosphereEdge(pixel))discard;
    return Composite(pixel,0,false);
#else
    discard;
    return 0;
#endif
}
float4 AlyxCompositePixelPS(Screen i):SV_Target {
#if COLOR_MS
    float2 pixel=SamplePixel(i.position.xy,0);
    [branch]if(CachedAtmosphereEdge(pixel))discard;
    return Composite(pixel,0,true);
#else
    discard;
    return 0;
#endif
}
float4 Composite(float2 p,uint sample,bool alyx) {
    float d=ReadCombinedSample(p,sample);
    float3 color=ReadColor(p,sample);
    // An edge pixel against the sky (EdgeSkyShare) is two layers: the thing in front, and the sky
    // as drawn for the samples that missed it, each given its own clouds and fog. One copy of the
    // composite in a loop, so the shader does not carry it twice.
    float share=IsSky(d)?0:EdgeSkyShare(p);
    float3 sky=0;
    [branch]if(share>0){float found;sky=EdgeSkyColor(p,found,false);if(found<=0)share=0;}
    float3 surface=share>0?max((color-share*sky)/max(1-share,.125),0):color;
    float4 sum=0;
    [loop]for(uint layer=0;layer<(share>0?2u:1u);++layer)
        sum+=(layer?share:1-share)*CompositeAt(p,sample,layer?SkyDepth():d,layer?sky:surface,alyx);
    return sum;
}
// The coarse volume's texels around p that match its depth, weighted, and how much they weigh.
float4 CoarseVolume(float2 p,float d,float distance,out float weights) {
    float2 uv=p/dimensions.xy;
    bool sky=IsSky(d);
    float2 v=uv*volumeDimensions.xy-.5;int2 lo=int2(floor(v));float2 f=frac(v);
    float4 sum=0;weights=0;
    [unroll]for(int y=0;y<2;++y)[unroll]for(int x=0;x<2;++x){
        int2 q=clamp(lo+int2(x,y),int2(0,0),int2(volumeDimensions.xy)-1);
        float2 geometry=VolumeGeometry(q);bool ss=geometry.y>0;float dist=geometry.x;
        float weight=(x?f.x:1-f.x)*(y?f.y:1-f.y);
        float4 value;
        if(sky){value=skyVolumeTexture.Load(int3(q,0));weight*=value.a>=0?1:0;}
        else {value=volumeTexture.Load(int3(q,0));
            // Fog that went solid in front of the texel's surface hides everything behind that surface
            // too, so a pixel farther off sees the same fog, whatever its own depth. Walked by itself,
            // grass under solid fog came out as blocky specks at the edge of a lit patch.
            float solid=dist<distance?1-smoothstep(.01,.03,value.a):0;
            weight*=!ss?lerp(exp(-abs(dist-distance)/max(8,distance*.02)),1,solid):0;}
        sum+=value*weight;weights+=weight;
    }
    return sum;
}
float4 CompositeFinish(float2 p,uint sample,float d,bool sky,float distance,float3 color,float smoke,float4 volume) {
    float2 uv=p/dimensions.xy;
    // EFFECTS IN THE FOG. A particle has no depth, so the fog above was measured to the surface behind
    // it. Only the fog between the camera and the effect belongs over it: all of it for a fire far down
    // a fog bank, which sinks in smoothly, hardly any for a close explosion cloud. So a cloud across a
    // depth edge (a wall and the far end of an alley behind it) carries the same fog on both sides.
    // Unplaced light (a tracer's far end) is taken as most of the way to the surface; anything else
    // unplaced, like glass, keeps the surface's fog: it must not stand out of the fog.
    // The player's own gun and arms stay readable however thick the fog around the camera is.
    [branch] if(IsViewmodelSample(p,sample)) volume=lerp(volume,float4(0,0,0,1),.85);
    else if(fogAmbient.w>.5){
        float2 effect=fogFrontMask.Load(int3(int2(p),0)).rg;
        // The frame only shows how much a cloud darkened what was behind it, and a cloud has some light
        // of its own, so it hides more than that. Over a dark background it shows nothing: there, what
        // the cloud hides close by counts for pixels dark enough to be under it.
        effect.g=max(saturate(effect.g*1.3),fogFrontNearby.SampleLevel(groundFogSampler,uv,0)*
                     (1-smoothstep(.06,.22,dot(color,float3(.2126,.7152,.0722)))));
        effect*=1-smoke;
        [branch] if(max(effect.r,effect.g)>.002){
            float3 farPoint=World(p,sky?(camera.w>0?.00001:.99999):d);
            float3 dir=normalize(farPoint-camera.xyz);
            float known;float along=FogEffectShare(dir,distance,known);
            float through=clamp(volume.a,1e-4,1);
            float kept=pow(through,effect.r>=effect.g?lerp(1,.7,smoothstep(.3,.8,effect.r)):1);
            // Placed: what really lies on the stretch to it. A blast clears the air around itself, so
            // the fog is not spread evenly along the ray. Height fog is, near enough.
            [branch] if(known>0)
                kept=lerp(kept,exp(-GroundFogDepthAlong(dir,min(along*distance,9000)))*
                               (CL_fogDensity>0?pow(through,along*(CL_groundFog>0?.5:1)):1),known);
            kept=max(kept,through);
            // The fog behind an effect is hidden as far as the effect hides things. What shows through
            // a thin cloud is the scene behind it, which keeps all its fog: only a nearly solid cloud's
            // own colour gets the lighter fog of the stretch in front of it.
            float dark=effect.g*effect.g;dark*=dark;
            // A placed flame's light is much brighter than the frame shows after tonemapping, so it
            // holds more of the pixel than its share says, and fog does not wash over it.
            float flame=saturate(effect.r*effect.r*(1+.4*known));
            volume=float4(lerp(volume.rgb,volume.rgb*(1-kept)/max(1-through,1e-4),max(flame,effect.g)),
                          lerp(volume.a,kept,max(flame,dark)));
        }
    }
    // Distant 3D-skybox buildings live in the leftover depth range; VolumeAt gives them the medium
    // out to kSkyboxFogDistance, so they sink into the fog with the sky behind them.
    return float4(color*volume.a+volume.rgb,1);
}
float4 CompositeAt(float2 p,uint sample,float d,float3 color,bool alyx) {
    float2 uv=p/dimensions.xy;
    bool sky=IsSky(d);
    float distance=FogDistance(p,d);
    float weights;float4 sum=CoarseVolume(p,d,distance,weights);
    // A minority MSAA sample can have no representative in the coarse depth image.
    // Integrate that sample directly; never leave unclouded sky holes around a dark silhouette.
    // HLSL's conditional operator evaluates both operands. Keep the full raymarch
    // behind a real branch: it is needed only for unmatched depth/MSAA edges,
    // not for every sample of every full-resolution pixel.
    float4 volume;
    // (When the coarse texels that match this pixel's depth weigh next to nothing, their value is one
    // far corner's, and along the outline of anything close, a barrel a pace away, the fog was drawn
    // in the coarse image's squares. Those pixels are walked exactly as well.)
    bool exact=weights<=.2;
)HLSL"
R"HLSL(    volume=exact?float4(0,0,0,1):sum/weights;
    // FOG BEHIND A SMOKE. Where a CS2 smoke covers the pixel, only the fog BETWEEN the camera and
    // the smoke may show; the fog integrated past it (a deep doorway behind the cloud) used to be
    // painted over the smoke. That share is re-integrated up to where the smoke starts; with no
    // placed smokes to measure against, the covered share gets no added fog at all.
    // Only the share of the coverage that is a placed smoke the ray passes through: glass, flames
    // and leaf cards in the same OIT buffer keep the full fog of the surface behind them.
    float smoke=SmokeCover(p);
    float frontDepth=0;int frontKind=0;   // in front of the smoke: 0 clear air, 1 the surface's fog, 2 walked
    [branch] if(smoke>0) {
        float3 farPoint=World(p,sky?(camera.w>0?.00001:.99999):d);
        float3 dir=normalize(farPoint-camera.xyz);
        float entry;
        smoke*=SmokeRayShare(dir,distance,entry);
        if(entry>=distance) frontKind=1;   // the smoke starts beyond the surface
        else if(entry>1) {
            float4 clip=mul(viewProjection,float4(camera.xyz+dir*entry,1));
            frontDepth=clip.z/clip.w;frontKind=2;
        }
    }
    // The exact walks, this pixel's own (walk 0, when no coarse texel matched its depth) and the one
    // up to the smoke (walk 1), share one call in a loop, so the shader carries the long march once.
    float4 front=float4(0,0,0,1);
    [loop]for(uint walk=exact?0u:1u;walk<(smoke>0&&frontKind==2?2u:1u);++walk){
        // This pixel's own walk is usually waiting in the shared list (ExactListPS); only a sample
        // the list has no walk for (a third depth in one pixel, a full list) walks here.
        bool listed=false;float4 walked=0;
        [branch]if(!walk)listed=ExactShared(p,distance,walked);
        [branch]if(!listed)walked=alyx?AlyxVolumeAt(p,walk?frontDepth:d,kMarchExact):VolumeAt(p,walk?frontDepth:d,kMarchExact);
        if(walk)front=walked;else volume=walked;
    }
    [branch] if(smoke>0) {
        if(frontKind==1) front=volume;
        volume=lerp(volume,front,smoke);
    }
    return CompositeFinish(p,sample,d,sky,distance,color,smoke,volume);
}
// The list (see ExactShared): every sample the composite will shade, through the same coarse test.
// Samples at one depth share a walk; a third depth in the pixel walks inside the composite.
uint4 ExactListPS(Screen i):SV_Target {
    uint n=1;
#if COLOR_MS
    uint w,h;sourceColor.GetDimensions(w,h,n);
    // Interior pixels are shaded once, from sample 0 (CompositePixelPS), while the split is on.
    if(shadowDebug.z>.5&&!CachedAtmosphereEdge(SamplePixel(i.position.xy,0)))n=1;
#endif
    uint4 o=0;
    [loop]for(uint s=0;s<n;++s){
        float2 p=SamplePixel(i.position.xy,s);
        float d=ReadCombinedSample(p,s);
        float distance=FogDistance(p,d),weights;
        CoarseVolume(p,d,distance,weights);
        bool known=(o.x&&ExactSameDepth(distance,asfloat(o.z)))||(o.y&&ExactSameDepth(distance,asfloat(o.w)));
        [branch]if(weights<=.2&&!known&&!o.y){
            uint at=exactEntriesOut.IncrementCounter();
            [branch]if(at<kExactWalkCapacity){
                exactEntriesOut[at]=uint4(uint(i.position.x)|(uint(i.position.y)<<16),s,asuint(d),0);
                if(o.x){o.y=at+1;o.w=asuint(distance);}else{o.x=at+1;o.z=asuint(distance);}
            }
        }
    }
    if(!o.x)discard;
    return o;
}
// The packed walks: a rectangle as many rows tall as the list needs.
Screen ExactWalkVS(uint id:SV_VertexID) {
    float rows=ceil(min(exactCount[0],kExactWalkCapacity)/float(kExactWalkWidth));
    float bottom=1-2*rows/kExactWalkRows;
    Screen o;o.position=float4(id==1||id==4||id==5?1:-1,id==2||id==3||id==5?bottom:1,0,1);
    return o;
}
float4 ExactWalkPS(Screen i):SV_Target {
    uint at=uint(i.position.y)*kExactWalkWidth+uint(i.position.x);
    float4 v=float4(0,0,0,1);
    [branch]if(at<min(exactCount[0],kExactWalkCapacity)){
        uint4 e=exactEntries[at];
        v=VolumeAt(SamplePixel(float2(e.x&0xffff,e.x>>16)+.5,e.y),asfloat(e.z),kMarchExact);
    }
    return v;
}
float4 AlyxExactWalkPS(Screen i):SV_Target {
    uint at=uint(i.position.y)*kExactWalkWidth+uint(i.position.x);
    float4 v=float4(0,0,0,1);
    [branch]if(at<min(exactCount[0],kExactWalkCapacity)){
        uint4 e=exactEntries[at];
        v=AlyxVolumeAt(SamplePixel(float2(e.x&0xffff,e.x>>16)+.5,e.y),asfloat(e.z),kMarchExact);
    }
    return v;
}

// SPLIT-LAYER VOLUMETRIC PASSES (Tier-B hardware underBlend):
//   SrcBlend=DEST_ALPHA, DestBlend=ONE, SrcBlendAlpha=ZERO, DestBlendAlpha=SRC_ALPHA.
// temporalInfo.w selects volumeMode:
//   0 = coarse volume (volumeDimensions, reads volumeGeometryTexture)
//   1 = minority MSAA sky volume (volumeDimensions, marches only g.y < -1.5 after SkyVolumeCopyPS)
//   2 = packed exact walks (ExactWalkVS viewport, reads packed exactEntries[at] = (asuint(p.x), asuint(p.y), asuint(d), 0))
// volumeGeometryTexture.y encoding (all existing readers test g.y > 0 for open sky):
//   +1 = open sky, 0 = normal surface, -1 = 3D skybox, -2 = normal surface + minority sky, -3 = 3D skybox + minority sky.
float2 VolumeGeometryPS(Screen i):SV_Target {
    float2 p=i.position.xy*dimensions.xy/volumeDimensions.xy;
    float d=ReadDepth(p);
    float flag=IsSky(d)?1:(IsSkyboxGeometry(d)?-1:0);
#if COLOR_MS
    if(!IsSky(d)){
        bool minoritySky=false;
        uint w,h,n;sourceColor.GetDimensions(w,h,n);
        [loop]for(uint sample=0;sample<n&&!minoritySky;++sample)minoritySky=IsSky(ReadCombinedSample(p,sample));
        if(minoritySky)flag=IsSkyboxGeometry(d)?-3:-2;
    }
#endif
    return float2(FogDistance(p,d),flag);
}
float4 SkyVolumeCopyPS(Screen i):SV_Target {
    int2 q=int2(i.position.xy);
    float2 g=volumeGeometryTexture.Load(int3(q,0));
    [branch]if(g.y>.5)return volumeTexture.Load(int3(q,0));
    return g.y<-1.5?float4(0,0,0,1):float4(0,0,0,-1);
}
struct VolumeRay {
    float2 pixel;
    float3 ray;
    float distance;
    float jitter;
    int sampling;
    bool sky;
    bool skybox;
    bool active;
};
VolumeRay ReadVolumeRay(float2 fragPos) {
    VolumeRay r;
    r.pixel=0;r.ray=float3(0,0,1);r.distance=0;r.jitter=.5;r.sampling=kMarchBlended;
    r.sky=false;r.skybox=false;r.active=true;
    int mode=(int)round(temporalInfo.w);
    [branch]if(mode>=2){
        uint at=uint(fragPos.y)*kExactWalkWidth+uint(fragPos.x);
        if(at>=min(exactCount[0],kExactWalkCapacity)){
            r.active=false;
        }else{
            uint4 e=exactEntries[at];
            r.pixel=float2(asfloat(e.x),asfloat(e.y));
            float d=asfloat(e.z);
            r.sky=IsSky(d);
            r.skybox=IsSkyboxGeometry(d);
            r.distance=FogDistance(r.pixel,d);
            r.ray=normalize(World(r.pixel,camera.w>0?.00001:.99999)-camera.xyz);
            r.sampling=kMarchExact;
            r.jitter=.5;
        }
    }else{
        float2 g=volumeGeometryTexture.Load(int3(int2(fragPos),0));
        r.pixel=fragPos*dimensions.xy/volumeDimensions.xy;
        r.ray=normalize(World(r.pixel,camera.w>0?.00001:.99999)-camera.xyz);
        if(mode==1){
            if(g.y>-1.5){
                r.active=false;
            }else{
                r.sky=true;r.skybox=false;r.distance=24000;
                r.sampling=kMarchStill;
                r.jitter=frac(InterleavedGradient(floor(fragPos)));
            }
        }else{
            r.distance=g.x;
            r.sky=g.y>.5;
            r.skybox=(g.y<-.5&&g.y>-1.5)||(g.y<-2.5);
            r.sampling=kMarchBlended;
            r.jitter=frac(InterleavedGradient(floor(fragPos))+temporalInfo.y);
        }
    }
    return r;
}
float4 VolumeGroundFogPS(Screen i):SV_Target {
    VolumeRay r=ReadVolumeRay(i.position.xy);
    if(!r.active)discard;
    float3 color=0;float trans=1;
    GroundFogMarch(r.ray,r.distance,r.jitter,FogAmbient(),color,trans);
    return float4(color,trans);
}
float4 VolumeGustPS(Screen i):SV_Target {
    VolumeRay r=ReadVolumeRay(i.position.xy);
    if(!r.active||r.sampling==kMarchExact)discard;
    float3 color=0;float trans=1;
    GustVolume(r.pixel,r.ray,r.distance,r.jitter,FogAmbient(),r.sampling,color,trans);
    return float4(color,trans);
}
float4 VolumeGustFroxelPS(Screen i):SV_Target {
    VolumeRay r=ReadVolumeRay(i.position.xy);
    if(!r.active)discard;
    float4 seen=GustFroxelAt(r.pixel,r.distance);
    return float4(seen.rgb,1-seen.a);
}
float4 VolumeHeightFogPS(Screen i):SV_Target {
    VolumeRay r=ReadVolumeRay(i.position.xy);
    if(!r.active)discard;
    float3 color=0;float trans=1;
    StandardHeightFogMarch(r.ray,r.distance,(int)volumeDimensions.z,r.jitter,FogAmbient(),color,trans);
    return float4(color,trans);
}
float4 AlyxVolumeHeightFogPS(Screen i):SV_Target {
    VolumeRay r=ReadVolumeRay(i.position.xy);
    if(!r.active)discard;
    float3 color=0;float trans=1;
    AlyxHeightFogMarch(r.ray,r.distance,r.sky,(int)volumeDimensions.z,r.jitter,FogAmbient(),color,trans);
    return float4(color,trans);
}
float4 VolumeCloudsPS(Screen i):SV_Target {
    VolumeRay r=ReadVolumeRay(i.position.xy);
    if(!r.active)discard;
    float3 color=0;float trans=1;
    float d=r.skybox?(camera.w>0?1e-6:.999995):SkyDepth();
    MarchClouds(d,r.ray,r.distance,(int)volumeDimensions.z,r.jitter,color,trans);
    return float4(color,trans);
}

// EXTENDED EXACT WALK LIST + ZERO-MARCH COMPOSITE (Tier-B):
// Packs exactEntriesOut[at] = uint4(asuint(p.x), asuint(p.y), asuint(d), 0) directly so the
// split-layer Volume*PS passes in mode 2 need neither DEPTH_MS nor COLOR_MS.
// exactIndex layout per pixel (R32G32B32A32_UINT):
//   x = walk0 index+1 (0 = none), y = walk1 index+1 (0 = none),
//   z = f32tof16(dist0) | (f32tof16(dist1) << 16),
//   w = smoke frontDepth walk index+1 (0 = none).
uint4 ExactListV2PS(Screen i):SV_Target {
    uint n=1;
#if COLOR_MS
    uint w,h;sourceColor.GetDimensions(w,h,n);
    if(shadowDebug.z>.5&&!CachedAtmosphereEdge(SamplePixel(i.position.xy,0)))n=1;
#endif
    uint4 o=0;
    float d0=0,d1=0,maxDist=0;
    float2 p0=SamplePixel(i.position.xy,0);
    float depth0=0;
    [loop]for(uint s=0;s<n;++s){
        float2 p=SamplePixel(i.position.xy,s);
        float d=ReadCombinedSample(p,s);
        if(s==0)depth0=d;
        float distance=FogDistance(p,d),weights;
        maxDist=max(maxDist,distance);
        CoarseVolume(p,d,distance,weights);
        bool known=(o.x&&ExactSameDepth(distance,d0))||(o.y&&ExactSameDepth(distance,d1));
        [branch]if(weights<=.2&&!known&&!o.y){
            uint at=exactEntriesOut.IncrementCounter();
            [branch]if(at<kExactWalkCapacity){
                exactEntriesOut[at]=uint4(asuint(p.x),asuint(p.y),asuint(d),0);
                if(o.x){o.y=at+1;d1=distance;}else{o.x=at+1;d0=distance;}
            }
        }
    }
#if DEPTH_MS && !COLOR_MS
    [branch]if(!IsSky(depth0)&&EdgeSkyShare(p0)>0){
        float skyDist=24000,weightsSky;
        maxDist=max(maxDist,skyDist);
        CoarseVolume(p0,SkyDepth(),skyDist,weightsSky);
        bool known=(o.x&&ExactSameDepth(skyDist,d0))||(o.y&&ExactSameDepth(skyDist,d1));
        [branch]if(weightsSky<=.2&&!known&&!o.y){
            uint at=exactEntriesOut.IncrementCounter();
            [branch]if(at<kExactWalkCapacity){
                exactEntriesOut[at]=uint4(asuint(p0.x),asuint(p0.y),asuint(SkyDepth()),0);
                if(o.x){o.y=at+1;d1=skyDist;}else{o.x=at+1;d0=skyDist;}
            }
        }
    }
#endif
    float smoke=SmokeCover(p0);
    [branch]if(smoke>0){
        float3 farPoint=World(p0,camera.w>0?.00001:.99999);
        float3 dir=normalize(farPoint-camera.xyz);
        float entry;
        smoke*=SmokeRayShare(dir,maxDist,entry);
        [branch]if(smoke>0&&entry>1&&entry<maxDist){
            float4 clip=mul(viewProjection,float4(camera.xyz+dir*entry,1));
            float frontDepth=clip.z/clip.w;
            uint at=exactEntriesOut.IncrementCounter();
)HLSL"
R"HLSL(            [branch]if(at<kExactWalkCapacity){
                exactEntriesOut[at]=uint4(asuint(p0.x),asuint(p0.y),asuint(frontDepth),0);
                o.w=at+1;
            }
        }
    }
    o.z=(f32tof16(d0)&0xffffu)|(f32tof16(d1)<<16);
    if(!o.x&&!o.w)discard;
    return o;
}
float4 CompositeFastAt(float2 p,uint sample,float d,float3 color) {
    bool sky=IsSky(d);
    float distance=FogDistance(p,d);
    float weights;float4 sum=CoarseVolume(p,d,distance,weights);
    bool exact=weights<=.2;
    float4 volume=exact?(weights>1e-5?sum/weights:float4(0,0,0,1)):sum/weights;
    uint4 idx=exactIndex.Load(int3(int2(p),0));
    [branch]if(exact){
        float d0=f16tof32(idx.z&0xffffu),d1=f16tof32(idx.z>>16);
        uint at=idx.x&&ExactSameDepth(distance,d0)?idx.x:idx.y&&ExactSameDepth(distance,d1)?idx.y:0;
        if(at==0&&weights<=1e-5&&idx.x)at=idx.x;
        [branch]if(at>0){--at;volume=exactWalks.Load(int3(at%kExactWalkWidth,at/kExactWalkWidth,0));}
    }
    float smoke=SmokeCover(p);
    [branch]if(smoke>0){
        float3 farPoint=World(p,sky?(camera.w>0?.00001:.99999):d);
        float3 dir=normalize(farPoint-camera.xyz);
        float entry;
        smoke*=SmokeRayShare(dir,distance,entry);
        float4 front=float4(0,0,0,1);
        if(entry>=distance){
            front=volume;
        }else if(entry>1){
            [branch]if(idx.w>0){
                uint sat=idx.w-1;
                front=exactWalks.Load(int3(sat%kExactWalkWidth,sat/kExactWalkWidth,0));
            }else{
                float4 clip=mul(viewProjection,float4(camera.xyz+dir*entry,1));
                float fw;float4 fsum=CoarseVolume(p,clip.z/clip.w,entry,fw);
                if(fw>1e-5)front=fsum/fw;
            }
        }
        volume=lerp(volume,front,smoke);
    }
    return CompositeFinish(p,sample,d,sky,distance,color,smoke,volume);
}
float4 CompositeFast(float2 p,uint sample) {
    float d=ReadCombinedSample(p,sample);
    float3 color=ReadColor(p,sample);
    float share=IsSky(d)?0:EdgeSkyShare(p);
    float3 sky=0;
    [branch]if(share>0){float found;sky=EdgeSkyColor(p,found,false);if(found<=0)share=0;}
    float3 surface=share>0?max((color-share*sky)/max(1-share,.125),0):color;
    float4 sum=0;
    [loop]for(uint layer=0;layer<(share>0?2u:1u);++layer)
        sum+=(layer?share:1-share)*CompositeFastAt(p,sample,layer?SkyDepth():d,layer?sky:surface);
    return sum;
}
float4 CompositeFastPS(Screen i,uint sample:SV_SampleIndex):SV_Target {
#if COLOR_MS
    [branch]if(shadowDebug.z>.5&&!CachedAtmosphereEdge(SamplePixel(i.position.xy,0)))discard;
#endif
    return CompositeFast(SamplePixel(i.position.xy,sample),sample);
}
float4 CompositeFastPixelPS(Screen i):SV_Target {
#if COLOR_MS
    float2 pixel=SamplePixel(i.position.xy,0);
    [branch]if(CachedAtmosphereEdge(pixel))discard;
    return CompositeFast(pixel,0);
#else
    discard;
    return 0;
#endif
}

float4 BlitAt(float2 p,uint sampleIndex) {
    float2 uv=p/dimensions.xy;float3 color=ReadColor(p,sampleIndex);
    if(CL_chromatic>0){float2 shift=(uv-.5)*CL_chromatic;color.r=ReadColor(p+shift,sampleIndex).r;color.b=ReadColor(p-shift,sampleIndex).b;}
    if(CL_bloom>0){float3 glow=0;
        [unroll]for(int j=0;j<8;++j){float a=j*.785398;float3 sample=ReadColor(p+float2(cos(a),sin(a))*8,sampleIndex);glow+=max(0,sample-CL_bloomThreshold);}
        color+=glow*(CL_bloom/8);
    }
    float luminance=dot(color,float3(.2126,.7152,.0722));color=lerp(luminance.xxx,color,CL_saturation);
    color=(color-.5)*CL_contrast+.5;
    color*=1-CL_vignette*smoothstep(.15,.7,length(uv-.5));
    color+=(Hash31(float3(p,floor(climateClock.x*24)))-.5)*CL_grain;
    return float4(color,1);
}
float4 BlitPS(Screen i,uint sampleIndex:SV_SampleIndex):SV_Target {
#if COLOR_MS
    [branch]if(shadowDebug.w>.5&&!CachedAtmosphereEdge(SamplePixel(i.position.xy,0)))discard;
#endif
    return BlitAt(i.position.xy,sampleIndex);
}
float4 BlitPixelPS(Screen i):SV_Target {
#if COLOR_MS
    float2 p=i.position.xy;
    [branch]if(CachedAtmosphereEdge(SamplePixel(p,0)))discard;
    return BlitAt(p,0);
#else
    discard;
    return 0;
#endif
}
float3 GradeSourceSample(float2 p,uint sampleIndex) {
    float3 src=ReadSource(p,sampleIndex);
    float3 linearColor=relightSky.w>.5?src/max(1-max(src.r,max(src.g,src.b)),.00048828125):src;
    float3 graded=linearColor*(tintExposure.rgb*tintExposure.w);
    if(relightSky.w<.5)return graded;
    graded=max(graded,0);
    float peak=max(graded.r,max(graded.g,graded.b));
    return graded*min(rcp(1+peak),.99951171875/max(peak,1e-6));
}
float4 GradePS(Screen i,uint sampleIndex:SV_SampleIndex):SV_Target {
    float2 p=i.position.xy,uv=p/dimensions.xy;
    float3 color=GradeSourceSample(p,sampleIndex);
    if(CL_chromatic>0){float2 shift=(uv-.5)*CL_chromatic;color.r=GradeSourceSample(p+shift,sampleIndex).r;color.b=GradeSourceSample(p-shift,sampleIndex).b;}
    if(CL_bloom>0){float3 glow=0;
        [unroll]for(int j=0;j<8;++j){float a=j*.785398;float3 sample=GradeSourceSample(p+float2(cos(a),sin(a))*8,sampleIndex);glow+=max(0,sample-CL_bloomThreshold);}
        color+=glow*(CL_bloom/8);
    }
    float luminance=dot(color,float3(.2126,.7152,.0722));color=lerp(luminance.xxx,color,CL_saturation);
    color=(color-.5)*CL_contrast+.5;
    color*=1-CL_vignette*smoothstep(.15,.7,length(uv-.5));
    color+=(Hash31(float3(p,floor(climateClock.x*24)))-.5)*CL_grain;
    return float4(color,1);
}
)HLSL"
