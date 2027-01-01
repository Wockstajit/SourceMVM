#pragma once
// GROUND FOG FLUID: Stable Fluids (Stam 1999) on the GPU, one 2D grid laid over the whole map's floor.
// State texel = (velocity x, velocity y, fog amount, unused); velocity in world units per second, fog
// amount 1 at rest. EnvironmentGroundFog.cpp dispatches these in order each step: Curl, Force, Advect,
// Divergence, Jacobi (several times), Project. Init lays the resting pattern down after a restart;
// Rebase moves the field onto a new pattern when Coverage changes.
// OverlayVS/OverlayPS draw the live field in a corner of
// the frame (`environment groundfog-view`). 8 x 8 threads per group.
namespace Filmmaker::Environment {
inline constexpr char GroundFogShader[] = R"HLSL(
#define BODIES 12
#define BLASTS 16
cbuffer GroundFogStep : register(b0) {
    float4 stepInfo;    // dt (s), cell size (u), refill share this step, swirl strength
    float4 windInfo;    // drift velocity xy (u/s), stir amount, absolute time (s)
    float4 gridInfo;    // grid min corner xy (world), cells across, cells down
    float4 bodyInfo;    // body count, disturbance strength, blast count, 1 = the wall map is bound
    float4 bodies[BODIES];       // xy world position, z footprint radius
    float4 bodyVelocity[BODIES]; // xy velocity (u/s)
    float4 cameraInfo;  // overlay: camera xy (world), view direction xy
    float4 floorInfo;   // overlay: floor map origin xy, texel size, 1 = bound
    float4 floorSize;   // overlay: floor map texels xy; FrontMask: zw the share of the frame the world is drawn into
    float4 restInfo;    // billow drift xy (u), floor coverage (1 = unbroken sheet), previous coverage
    float4 overlayInfo; // overlay: centre xy (world), span xy (world units across)
    float4 blasts[BLASTS]; // explosions, fires, smokes: xy world position, z radius, w outward push (u/s)
};
Texture2D<float4> stateIn : register(t0);
Texture2D<float> scalarIn : register(t1);   // curl for Force, divergence for Jacobi
Texture2D<float> pressureIn : register(t2);
Texture2D<float4> floorMap : register(t3);  // overlay: the map's outline
Texture2D<float4> beforeIn : register(t4);  // FrontMask: the HDR frame before CS2's transparent effects
Texture2D<float> wallIn : register(t5);     // 1 where a wall stands in the fog's way
RWTexture2D<float4> stateOut : register(u0);
RWTexture2D<float> scalarOut : register(u1);
SamplerState linearClamp : register(s0);

int2 Cells() { return int2(gridInfo.zw); }
bool Outside(int2 q) { return any(q >= Cells()); }
float4 State(int2 q) { return stateIn.Load(int3(clamp(q, int2(0, 0), Cells() - 1), 0)); }
float Scalar(int2 q) { return scalarIn.Load(int3(clamp(q, int2(0, 0), Cells() - 1), 0)); }
float Pressure(int2 q) { return pressureIn.Load(int3(clamp(q, int2(0, 0), Cells() - 1), 0)); }
// WALLS, TURBULENCE AND A SPRINGY PRESSURE (chosen over the plain solver in a
// side-by-side, 2026-11-16). The fog cannot pass a WALL: it piles against it, flows round its ends and
// its wakes come back off it. TURBULENCE is added only where the air moves (Force). And the pressure
// is SPRINGY: a few relaxations a step on a pressure that carries over, so a shove sends a soft swell
// outward instead of being cancelled at once.
bool Wall(int2 q) { return bodyInfo.w > .5 && wallIn.Load(int3(clamp(q, int2(0, 0), Cells() - 1), 0)) > .5; }
float PressureBy(int2 q, float here) { return Wall(q) ? here : Pressure(q); }
// 4-lane SIMD ValueNoise matching scalar Hash(p) in exact FMA order (`px*(py+33.33)` then `mad py*(px+33.33)`).
float ValueNoise(float2 p) {
    float2 a = floor(p), f = frac(p); f = f * f * (3 - 2 * f);
    float4 p01 = frac((a.xyxy + float4(0, 0, 1, 1)) * float4(.1031, .1030, .1031, .1030));
    float4 q01 = p01 + 33.33;
    float4 px = p01.xzxz, py = p01.yyww;
    float4 d = py * q01.xzxz + px * q01.yyww;
    px += d; py += d;
    float4 h = frac((px + py) * px);
    float2 b = lerp(h.xz, h.yw, f.x);
    return lerp(b.x, b.y, f.y);
}

// THE FOG AT REST. Fog is a quantity the flow carries, so this pattern is what you see move. Relief is
// fine unevenness everywhere (it curls and streaks into marbling as air moves through it); Coverage
// below 1 also breaks the fog into patches a few bodies wide (about 150 units), so several are in view
// at once. Everything fills back toward this over the Refill time. It drifts with the wind.
static const float4 kRestOctA[5] = {
    float4(.0068, 0.0, .011, -.007),
    float4(.0068 * 2.3, 5.1, -.013, -.009),
    float4(.0068 * 5.3, 9.7, .017, -.021),
    float4(.0068 * 3.1, 21.3, -.02, .015),
    float4(.0068 * 7.7, 3.3, -.03, -.025),
};
static const float kRestOctW[5] = { .55, .3, .15, .6, .4 };
float2 RestFogTerms(float2 world, bool needPatch) {
    float2 p = world - restInfo.xy;
    float t = windInfo.w;
    float n = 0, relief = 0;
    int startOct = needPatch ? 0 : 3;
    [loop] for (int oi = startOct; oi < 5; ++oi) {
        float4 a = kRestOctA[oi];
        float v = ValueNoise(p * a.x + a.y + t * a.zw) * kRestOctW[oi];
        if (oi < 3) n += v; else relief += v;
    }
    return float2(saturate((n - .5) * 2.6 + .5), .7 + .6 * relief);
}
float RestFogMask(float n, float coverage) {
    float threshold = 1 - coverage;
    return smoothstep(threshold - .2, threshold + .2, n);
}
float RestFog(float2 world, float coverage) {
    bool needPatch = coverage < .999;
    float2 terms = RestFogTerms(world, needPatch);
    return (needPatch ? RestFogMask(terms.x, coverage) : 1) * terms.y;
}
[numthreads(8, 8, 1)] void Init(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    stateOut[q] = float4(0, 0, RestFog(gridInfo.xy + (float2(q) + .5) * stepInfo.y, restInfo.z), 0);
}
// Coverage changed (restInfo.w was the old value): move the field onto the new pattern at once, keeping
// what bodies did to it, which is its difference from rest. The slider answers immediately, paused too.
[numthreads(8, 8, 1)] void Rebase(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    float2 world = gridInfo.xy + (float2(q) + .5) * stepInfo.y;
    float4 s = stateIn.Load(int3(q, 0));
    bool needNew = restInfo.z < .999, needOld = restInfo.w < .999;
    float2 terms = RestFogTerms(world, needNew || needOld);
    float mNew = needNew ? RestFogMask(terms.x, restInfo.z) : 1;
    float mOld = needOld ? RestFogMask(terms.x, restInfo.w) : 1;
    stateOut[q] = float4(s.xy, clamp(s.z + (mNew - mOld) * terms.y, 0, 1.3), 0);
}
static const float2 kCurlOffset[3] = { float2(0, 0), float2(0, .5), float2(.5, 0) };
// Divergence-free noise: the curl of a smooth field.
float2 CurlNoise(float2 p) {
    float n0 = 0, ny = 0, nx = 0;
    [loop] for (int ci = 0; ci < 3; ++ci) {
        float v = ValueNoise(p + kCurlOffset[ci]);
        if (ci == 0) n0 = v; else if (ci == 1) ny = v; else nx = v;
    }
    return float2(ny - n0, -(nx - n0)) * 2;
}
// Catmull-Rom over 4 x 4 texels, kept within the middle four so it cannot overshoot. A bilinear lookup
// blurs the field a little every step, and at this grid size that erased the streaks within a second.
float CatmullFog(float2 pos) {
    float2 f = pos - .5;
    int2 b = int2(floor(f));
    float2 t = f - float2(b);
    float2 t2 = t * t;
    float2 w0 = t * (-.5 + t * (1 - .5 * t));
    float2 w1 = 1 + t2 * (-2.5 + 1.5 * t);
    float2 w2 = t * (.5 + t * (2 - 1.5 * t));
    float2 w3 = t2 * (-.5 + .5 * t);
    float4 wx = float4(w0.x, w1.x, w2.x, w3.x);
    float4 wy = float4(w0.y, w1.y, w2.y, w3.y);
    float2 inv = 1 / float2(Cells());
    float4 q00 = stateIn.GatherBlue(linearClamp, float2(b) * inv);
    float4 q10 = stateIn.GatherBlue(linearClamp, float2(b + int2(2, 0)) * inv);
    float4 q01 = stateIn.GatherBlue(linearClamp, float2(b + int2(0, 2)) * inv);
    float4 q11 = stateIn.GatherBlue(linearClamp, float2(b + int2(2, 2)) * inv);
    float4 mid = float4(q00.y, q10.x, q01.z, q11.w);
    float lo = min(min(mid.x, mid.y), min(mid.z, mid.w));
    float hi = max(max(mid.x, mid.y), max(mid.z, mid.w));
    float4 rows = float4(
        dot(float4(q00.w, q00.z, q10.w, q10.z), wx),
        dot(float4(q00.x, q00.y, q10.x, q10.y), wx),
        dot(float4(q01.w, q01.z, q11.w, q11.z), wx),
        dot(float4(q01.x, q01.y, q11.x, q11.y), wx));
    return clamp(dot(rows, wy), lo, hi);
}

)HLSL" R"HLSL(
// Vorticity (1/s): how fast the flow turns at each cell.
[numthreads(8, 8, 1)] void Curl(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    float h = stepInfo.y;
    scalarOut[q] = ((State(q + int2(1, 0)).y - State(q - int2(1, 0)).y) -
                    (State(q + int2(0, 1)).x - State(q - int2(0, 1)).x)) * .5 / h;
}

// Forces: bodies drag and part the fog and thin it where they pass, vorticity confinement keeps
// the eddies in their wake curling, and a faint stir keeps still air from looking frozen.
[numthreads(8, 8, 1)] void Force(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    float dt = stepInfo.x, h = stepInfo.y;
    float4 s = State(q);
    if (Wall(q)) { stateOut[q] = float4(0, 0, s.z, 0); return; }
    float2 v = s.xy;
    float fog = s.z;
    // Vorticity confinement (Fedkiw et al. 2001): push along the curl's gradient, sideways to it.
    float w = Scalar(q);
    float2 g = float2(abs(Scalar(q + int2(1, 0))) - abs(Scalar(q - int2(1, 0))),
                      abs(Scalar(q + int2(0, 1))) - abs(Scalar(q - int2(0, 1)))) * .5;
    float gl = length(g);
    if (gl > 1e-5) {
        float2 n = g / gl;
        v += stepInfo.w * h * float2(n.y * w, -n.x * w) * dt;
    }
    float2 world = gridInfo.xy + (float2(q) + .5) * h;
    // Stir (slow eddies at two sizes) + turbulence where the air moves, sharing one CurlNoise loop.
    static const float4 kFogCurlA[4] = {
        float4(.004, 0, .021, -.017),
        float4(.011, 7.3, -.03, -.02),
        float4(.03, 0, .9, -.7),
        float4(.085, 3.1, -1.3, -1.1),
    };
    static const float kFogCurlW[4] = { 1.0, .6, 2.5, 1.5 };
    float2 stir = 0;
    int octStart = windInfo.z > 0 ? 0 : 2;
    [loop] for (int oct = octStart; oct < 4; ++oct) {
        if (oct == 2) {
            if (windInfo.z > 0) v += stir * windInfo.z * dt;
            stir = 0;
            if (length(v) <= .5) break;
        }
        float4 a = kFogCurlA[oct];
        stir += CurlNoise(world * a.x + a.y + windInfo.w * a.zw) * kFogCurlW[oct];
    }
    float speed = length(v);
    if (speed > .5) v += stir * speed * dt;
    int count = (int)bodyInfo.x;
    [loop] for (int i = 0; i < count; ++i) {
        float2 rel = world - bodies[i].xy;
        float r = bodies[i].z, d = length(rel);
        // Nothing past the rim (4 radii) feels this body.
        if (d >= r * 4) continue;
        float k = 1 - smoothstep(r * .55, r * 1.9, d);
        float2 bv = bodyVelocity[i].xy;
        float speed = length(bv);
        float strength = bodyInfo.y;
        // The body carries the air it occupies with it (that shear is what rolls the wake up)...
        v = lerp(v, bv, saturate(k * strength * 10 * dt));
        // ...and shoves the fog in front and beside it outward.
        v += (rel / max(d, 1)) * speed * k * strength * saturate(14 * dt) * .7;
        // Moving through fog clears it from a footprint a little wider than the body (the legs swing
        // through it); standing still only thins it. The fog it clears is shoved into a thicker rim
        // just outside, the bow wave that shows the push even where the fog is dense.
        float clearZone = 1 - smoothstep(r * .7, r * 2.4, d);
        fog -= fog * saturate(clearZone * strength * dt * (.12 + speed / 35));
        float rim = smoothstep(r * 1.6, r * 2.6, d) * (1 - smoothstep(r * 2.6, r * 4, d));
        fog = min(fog + rim * strength * dt * speed / 200 * saturate(fog + .1), 1.3);
    }
    // Explosions blow the fog away, fires burn it off and smokes displace it: so flames and clouds stand
    // in clear air instead of behind fog drawn over them.
    int blastCount = (int)bodyInfo.z;
    [loop] for (int bi = 0; bi < blastCount; ++bi) {
        float2 rel = world - blasts[bi].xy;
        float r = blasts[bi].z, d = length(rel);
        if (d >= r) continue;
        float k = 1 - smoothstep(r * .35, r, d);
        v += (rel / max(d, 1)) * blasts[bi].w * k * saturate(14 * dt);
        fog -= fog * saturate(k * dt * 9);
    }
    stateOut[q] = float4(v, max(fog, 0), 0);
}

// Semi-Lagrangian advection of velocity and fog by the flow plus the drift, then fog refills toward
// rest and the motion slowly dies down.
[numthreads(8, 8, 1)] void Advect(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    float dt = stepInfo.x, h = stepInfo.y;
    float4 s = stateIn.Load(int3(q, 0));
    if (Wall(q)) { stateOut[q] = float4(0, 0, s.z, 0); return; }
    float2 back = (float2(q) + .5) - (s.xy + windInfo.xy) * dt / h;
    float2 uv = back / float2(Cells());
    float rest = RestFog(gridInfo.xy + (float2(q) + .5) * h, restInfo.z);
    float4 a = float4(0, 0, rest, 0);
    if (all(uv >= 0) && all(uv <= 1)) {
        a = stateIn.SampleLevel(linearClamp, uv, 0);
        a.z = CatmullFog(back);
    }
    a.z = lerp(a.z, rest, stepInfo.z);
    a.xy *= exp(-dt * .6);
    stateOut[q] = float4(a.xy, a.z, 0);
}

[numthreads(8, 8, 1)] void Divergence(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    scalarOut[q] = .5 * ((State(q + int2(1, 0)).x - State(q - int2(1, 0)).x) +
                         (State(q + int2(0, 1)).y - State(q - int2(0, 1)).y));
}

// A soft copy of the fog amount at a quarter of the grid, which the top of the layer follows: the fine
// marbling stays in the density, and the surface stays a gentle dune instead of spiking along it.
// Separable 1D+1D evaluation of the exact (3-|x|)(3-|y|) tent kernel (weights 1,2,3,2,1 / 9).
// SmoothX writes into the scratch scalar buffer at quarter width x (H/2 + 1) rows covering every
// clamped even row plus the final boundary row; SmoothY finishes vertically into the smooth target.
[numthreads(8, 8, 1)] void SmoothX(uint3 id : SV_DispatchThreadID) {
    int2 cells = Cells();
    uint2 ucells = uint2(cells);
    int2 q = int2(id.xy);
    if (id.x >= ((ucells.x + 3u) >> 2) || id.y > (ucells.y >> 1)) return;
    int cx = q.x * 4 + 2;
    int cy = min(q.y * 2, cells.y - 1);
    float sum = State(int2(cx - 4, cy)).z + 2 * State(int2(cx - 2, cy)).z + 3 * State(int2(cx, cy)).z +
                2 * State(int2(cx + 2, cy)).z + State(int2(cx + 4, cy)).z;
    scalarOut[q] = sum * (1.0 / 9.0);
}
[numthreads(8, 8, 1)] void SmoothY(uint3 id : SV_DispatchThreadID) {
    int2 cells = Cells();
    uint2 ucells = uint2(cells);
    int2 q = int2(id.xy);
    if (any(id.xy >= ((ucells + 3u) >> 2))) return;
    int maxRow = int(ucells.y >> 1);
    int cy = q.y * 2 + 1;
    float sum = scalarIn.Load(int3(q.x, clamp(cy - 2, 0, maxRow), 0)) +
                2 * scalarIn.Load(int3(q.x, clamp(cy - 1, 0, maxRow), 0)) +
                3 * scalarIn.Load(int3(q.x, clamp(cy, 0, maxRow), 0)) +
                2 * scalarIn.Load(int3(q.x, clamp(cy + 1, 0, maxRow), 0)) +
                scalarIn.Load(int3(q.x, clamp(cy + 2, 0, maxRow), 0));
    scalarOut[q] = sum * (1.0 / 9.0);
}
)HLSL" R"HLSL(

// WHAT THE TRANSPARENT EFFECTS DID TO THE FRAME. Particles write no depth, so the fog cannot tell a close
// flame or explosion cloud from the wall behind it. The finished HDR frame (stateIn) against the same
// frame before CS2's transparent effects (beforeIn) shows it, whatever drew them.
// r: the share of the pixel's light an effect added (flames, tracers, sparks).
// g: the share of what was behind it an effect hid (explosion smoke, glass).
// Both are shares, not cut-offs: a thresholded mask broke a flame into hard-edged chunks.
[numthreads(8, 8, 1)] void FrontMask(uint3 id : SV_DispatchThreadID) {
    // The mask covers the finished picture; below 100% render scale the frame it is taken from was drawn
    // into the top left part of its texture.
    int3 q = int3((id.xy + .5) * floorSize.zw, 0);
    const float3 kLuma = float3(.2126, .7152, .0722);
    float3 after = max(stateIn.Load(q).rgb, 0), before = max(beforeIn.Load(q).rgb, 0);
    // By channel: a gold object over grey stone has about the same brightness, and still hides the stone.
    float3 up = max(after - before, 0), down = max(before - after, 0), hid = down / (before + .01);
    float added = max(up.r, max(up.g, up.b)), removed = max(down.r, max(down.g, down.b));
    // Light counts by how it stands against what it was added to: a flame or a tracer swamps the
    // scene behind it, a puff of muzzle smoke or a spent case only lightens it a little. Counted alike,
    // every pale puff cut a clear hole in the fog and the ground showed through it unfogged.
    stateOut[id.xy] = float4(saturate(added / (added + 1.1 * dot(before, kLuma) + .12)) * smoothstep(.02, .14, added),
                            saturate(max(hid.r, max(hid.g, hid.b))) * smoothstep(.004, .04, removed),
                            // b, a: for the snow and wet painted on the ground behind an effect (Atmosphere
                            // in EnvironmentShaders.h). b is how many times brighter or darker the effect
                            // left the pixel (1 where nothing was drawn); a is how coloured the light it
                            // added is (a flame, a flash, sparks: 1; grey smoke and dust: 0).
                            lerp(1, clamp((dot(after, kLuma) + .004) / (dot(before, kLuma) + .004), .02, 64), smoothstep(.004, .04, max(added, removed))),
                            saturate((added - min(up.r, min(up.g, up.b))) / (added + 1e-4)) * smoothstep(.004, .04, added));
}

// A black cloud over something already dark changes next to nothing, so the mask follows the shapes
// behind the cloud. But a cloud is one soft thing: what it hides close by says what it hides here.
// This holds the average share nearby at a sixteenth of the size: a cloud fills it, a thin streak barely
// shows. The composite uses it only on pixels dark enough to be under such a cloud.
[numthreads(8, 8, 1)] void FrontNearby(uint3 id : SV_DispatchThreadID) {
    uint w, h, cw, ch;
    stateIn.GetDimensions(w, h);
    scalarOut.GetDimensions(cw, ch);
    float2 centre = (id.xy + .5) * float2(w, h) / float2(cw, ch);
    float reach = h / 7., sum = 0, weight = 0;
    [loop] for (int y = -5; y <= 5; ++y)
        [loop] for (int x = -5; x <= 5; ++x) {
            float2 o = float2(x, y) / 5;
            int2 q = clamp(int2(centre + o * reach), int2(0, 0), int2(w, h) - 1);
            float k = saturate((1 - length(o)) * 2);
            sum += stateIn.Load(int3(q, 0)).g * k;
            weight += k;
        }
    scalarOut[id.xy] = saturate(sum / weight * 2);
}

// One Jacobi relaxation of the pressure Poisson equation (cell units).
[numthreads(8, 8, 1)] void Jacobi(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    float here = Pressure(q);
    scalarOut[q] = (PressureBy(q + int2(1, 0), here) + PressureBy(q - int2(1, 0), here) + PressureBy(q + int2(0, 1), here) +
                    PressureBy(q - int2(0, 1), here) - Scalar(q)) * .25;
}

// Two exact Jacobi relaxations per dispatch using packed 12x12 (pressure, wall) + 10x10 (mid, div) LDS tiles.
groupshared float2 sFog0[144];
groupshared float2 sFog1[100];
[numthreads(8, 8, 1)] void Jacobi2(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    int2 base = int2(gid.xy) * 8;
    int2 cells = Cells();
    int2 maxCell = cells - 1;
    uint flat = gtid.y * 8 + gtid.x;
    [loop] for (uint k = flat; k < 144; k += 64) {
        int tx = int(k % 12), ty = int(k / 12);
        int2 c = clamp(base + int2(tx - 2, ty - 2), int2(0, 0), maxCell);
        sFog0[k] = float2(pressureIn.Load(int3(c, 0)), (bodyInfo.w > .5 && wallIn.Load(int3(c, 0)) > .5) ? 1.0 : 0.0);
    }
    GroupMemoryBarrierWithGroupSync();
    [loop] for (uint k2 = flat; k2 < 100; k2 += 64) {
        int ux = int(k2 % 10), uy = int(k2 / 10);
        int2 u = base + int2(ux - 1, uy - 1);
        if (all(u >= 0) && all(u < cells)) {
            uint idx = uint((uy + 1) * 12 + (ux + 1));
            float here = sFog0[idx].x;
            float2 sR = sFog0[idx + 1], sL = sFog0[idx - 1], sU = sFog0[idx + 12], sD = sFog0[idx - 12];
            float pR = sR.y > .5 ? here : sR.x;
            float pL = sL.y > .5 ? here : sL.x;
            float pU = sU.y > .5 ? here : sU.x;
            float pD = sD.y > .5 ? here : sD.x;
            float div = scalarIn.Load(int3(u, 0));
            sFog1[k2] = float2((pR + pL + pU + pD - div) * .25, div);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    int2 q = base + int2(gtid.xy);
    if (any(q >= cells)) return;
    int ux = int(gtid.x) + 1, uy = int(gtid.y) + 1;
    float2 cur = sFog1[uy * 10 + ux];
    float here = cur.x;
    int xR = q.x + 1 < cells.x ? ux + 1 : ux;
    int xL = q.x > 0 ? ux - 1 : ux;
    int yU = q.y + 1 < cells.y ? uy + 1 : uy;
    int yD = q.y > 0 ? uy - 1 : uy;
    float pR = sFog0[(uy + 1) * 12 + (xR + 1)].y > .5 ? here : sFog1[uy * 10 + xR].x;
    float pL = sFog0[(uy + 1) * 12 + (xL + 1)].y > .5 ? here : sFog1[uy * 10 + xL].x;
    float pU = sFog0[(yU + 1) * 12 + (ux + 1)].y > .5 ? here : sFog1[yU * 10 + ux].x;
    float pD = sFog0[(yD + 1) * 12 + (ux + 1)].y > .5 ? here : sFog1[yD * 10 + ux].x;
    scalarOut[q] = (pR + pL + pU + pD - cur.y) * .25;
}

// Subtract the pressure gradient: the flow goes around and past instead of piling up.
[numthreads(8, 8, 1)] void Project(uint3 id : SV_DispatchThreadID) {
    int2 q = int2(id.xy);
    if (Outside(q)) return;
    float4 s = stateIn.Load(int3(q, 0));
    if (Wall(q)) { stateOut[q] = float4(0, 0, s.z, 0); return; }
    float here = Pressure(q);
    s.xy -= .5 * float2(PressureBy(q + int2(1, 0), here) - PressureBy(q - int2(1, 0), here),
                        PressureBy(q + int2(0, 1), here) - PressureBy(q - int2(0, 1), here));
    // No fog goes into a wall.
    if (Wall(q + int2(1, 0))) s.x = min(s.x, 0);
    if (Wall(q - int2(1, 0))) s.x = max(s.x, 0);
    if (Wall(q + int2(0, 1))) s.y = min(s.y, 0);
    if (Wall(q - int2(0, 1))) s.y = max(s.y, 0);
    stateOut[q] = s;
}

// THE LIVE OVERLAY: the field from above, north up, around overlayInfo. Bright is heaped fog, mid grey
// is at rest, dark is cleared; blue tints moving air. Cells with no floor are dimmed so the map's
// outline reads. Orange dots are players, red dots are blasts, fires and smokes, and the green dot and
// tick are the camera and where it looks.
struct OverlayVertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
OverlayVertex OverlayVS(uint id : SV_VertexID) {
    OverlayVertex o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.uv = p;
    o.position = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 OverlayPS(OverlayVertex i) : SV_Target {
    float2 world = overlayInfo.xy + (float2(i.uv.x, 1 - i.uv.y) - .5) * overlayInfo.zw;
    float2 tex = (world - gridInfo.xy) / (gridInfo.zw * stepInfo.y);
    bool onGrid = all(tex > 0) && all(tex < 1);
    float4 s = stateIn.SampleLevel(linearClamp, tex, 0);
    float3 color = onGrid ? saturate(s.z / 1.3).xxx : float3(0, 0, 0);
    if (onGrid) color = lerp(color, float3(.15, .55, 1), saturate(length(s.xy) / 160) * .6);
    if (floorInfo.w > .5) {
        int2 t = int2(floor((world - floorInfo.xy) / floorInfo.z));
        bool mapped = all(t >= 0) && all(t < int2(floorSize.xy)) && floorMap.Load(int3(t, 0)).x > -5e5;
        if (!mapped) color *= .16;
    }
    // Sizes are in screen pixels, so markers stay readable at any zoom.
    float unit = abs(ddx(world.x));
    int count = (int)bodyInfo.x;
    [loop] for (int b = 0; b < count; ++b) {
        float d = length(world - bodies[b].xy);
        color = lerp(color, float3(1, .55, .1), 1 - smoothstep(unit * 2.5, unit * 3.5, d));
    }
    int blastCount = (int)bodyInfo.z;
    [loop] for (int j = 0; j < blastCount; ++j) {
        float d = length(world - blasts[j].xy);
        color = lerp(color, float3(1, .15, .1), 1 - smoothstep(unit * 2.5, unit * 3.5, d));
    }
    float2 toCamera = world - cameraInfo.xy;
    float along = dot(toCamera, cameraInfo.zw);
    float beside = abs(toCamera.x * cameraInfo.w - toCamera.y * cameraInfo.z);
    float tick = (along > 0 && along < unit * 14) ? 1 - smoothstep(unit * .9, unit * 1.7, beside) : 0;
    color = lerp(color, float3(.2, 1, .4), max(tick, 1 - smoothstep(unit * 2.5, unit * 3.5, length(toCamera))));
    float2 fromEdge = min(i.uv, 1 - i.uv) * overlayInfo.zw;
    color = lerp(float3(1, .72, .2), color, smoothstep(1.5, 2.5, min(fromEdge.x, fromEdge.y) / unit));
    // The frame's target decodes to display light, so this keeps the greys as they read above.
    return float4(pow(max(color, 0), 2.2), 1);
}
)HLSL";
inline constexpr const char *GroundFogShaderEntries[] = {"Curl", "Force", "Advect", "Divergence", "Jacobi", "Jacobi2", "Project", "Init", "Rebase", "SmoothX", "SmoothY", "FrontMask", "FrontNearby"};
inline constexpr int GroundFogShaderEntryCount = int(sizeof(GroundFogShaderEntries) / sizeof(GroundFogShaderEntries[0]));
} // namespace Filmmaker::Environment
