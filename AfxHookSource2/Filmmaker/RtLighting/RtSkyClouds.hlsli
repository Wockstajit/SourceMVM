// ============================================================================
// RtSkyClouds.hlsli — the Ray Tracing sky's weather layer.
// Shared by the sky bake, the live half-resolution cloud pass (RtHdriCompute.hlsl) and the sky
// backdrop (RtSkyBackdrop.hlsl), so reflections and the visible sky draw the same clouds.
//
// The including shader declares, before the include:
//   Texture3D<float4> g_cloudShape;   // 128^3: r = Perlin-Worley, gba = Worley octaves
//   Texture3D<float4> g_cloudDetail;  // 32^3: rgb = Worley octaves
//   SamplerState      g_noiseWrap;    // linear, wrap on all three axes
//   Texture2D<float4> g_skyViewLut;   // clear atmosphere (Hillaire sky-view LUT)
//   Texture2D<float4> g_transLut;     // atmosphere transmittance LUT
//   SamplerState      g_linearClamp;
//
// Cumulus after Schneider, "The Real-time Volumetric Cloudscapes of Horizon Zero Dawn"
// (SIGGRAPH 2015): Perlin-Worley base shape, coverage as a remap, Worley erosion. Lighting uses
// Wrenninge's multiple-scattering octaves. Cirrus wisps and contrails are thin shells.
// Every layer is a sphere around the planet, so clouds are always behind the map.
// Include RtLightingAbi.h first (RtCloudParams).
// ============================================================================
#ifndef AFX_RT_SKY_CLOUDS_HLSLI
#define AFX_RT_SKY_CLOUDS_HLSLI

static const float kCloudPlanetKm = 6360.0;
static const float kCloudAtmoKm = 6460.0;
static const float kCloudEyeKm = 0.20;
static const float kCloudShapeTileKm = 5.5;
static const float kCloudDetailTileKm = 0.9;
static const float kCloudMaxMarchKm = 16.0;
static const float kCloudPi = 3.14159265359;

struct CloudLighting {
    float3 sunDir;        // the key light: the sun, or the moon at night
    float3 sunRad;        // radiance it lays on a cloud
    float3 ambientTop;
    float3 ambientBottom;
};

float CloudLuma(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float2 TransmittanceUvFromAltitudeCos(float rKm, float cosZenith) {
    float H = sqrt(max(kCloudAtmoKm * kCloudAtmoKm - kCloudPlanetKm * kCloudPlanetKm, 1e-4));
    float rho = sqrt(max(rKm * rKm - kCloudPlanetKm * kCloudPlanetKm, 0.0));
    float dMin = kCloudAtmoKm - rKm;
    float dMax = rho + H;
    float disc = rKm * rKm * (cosZenith * cosZenith - 1.0) + kCloudAtmoKm * kCloudAtmoKm;
    float d = max(0.0, -rKm * cosZenith + sqrt(max(disc, 0.0)));
    float u = saturate((d - dMin) / max(dMax - dMin, 1e-4));
    float v = saturate(rho / max(H, 1e-4));
    return float2(u, v);
}

// Clear atmosphere toward rd, from the sky-view LUT.
float3 CloudSkyView(float3 rd) {
    float az = atan2(rd.y, rd.x);
    float u = frac(az / (2.0 * kCloudPi) + 0.5);
    float lat = asin(clamp(rd.z, -1.0, 1.0));
    float s = sqrt(abs(lat) / (0.5 * kCloudPi));
    float v = (lat >= 0.0) ? (0.5 + 0.5 * s) : (0.5 - 0.5 * s);
    return g_skyViewLut.SampleLevel(g_linearClamp, float2(u, saturate(v)), 0).rgb;
}

// Transmittance from the ground to the light.
float3 CloudSunT(float cosZenith) {
    return g_transLut.SampleLevel(g_linearClamp,
        TransmittanceUvFromAltitudeCos(kCloudPlanetKm + kCloudEyeKm, cosZenith), 0).rgb;
}

float CloudHg(float cosine, float g) {
    float g2 = g * g;
    return (1.0 - g2) / pow(max(1.0 + g2 - 2.0 * g * cosine, 1e-4), 1.5);   // 1 when isotropic
}

// Distance in km from the eye along rd to the sphere altKm above ground (altKm above the eye).
float CloudShellDistance(float3 rd, float altKm) {
    float rEye = kCloudPlanetKm + kCloudEyeKm;
    float b = rEye * rd.z;
    float c = (altKm - kCloudEyeKm) * (kCloudPlanetKm * 2.0 + altKm + kCloudEyeKm);
    return c / max(b + sqrt(b * b + c), 1e-4);
}

float CloudThicknessKm(RtCloudParams c) {
    return lerp(1.1, 2.3, c.shape.w);   // storm cells tower higher
}

// posKm: xy = horizontal position, z = altitude above ground.
float CloudDensityAt(float3 posKm, RtCloudParams c, bool detail) {
    float h = (posKm.z - c.shape.z) / CloudThicknessKm(c);
    if (h <= 0.0 || h >= 1.0) return 0.0;

    float3 p = float3(posKm.xy - c.wind.xy, posKm.z);
    // Weather map several kilometres wide: banks with open sky between them.
    // The noise textures use a narrow band of values (the shape channel's median is 0.75, the
    // Perlin-Worley base's 0.83), so both are stretched to 0..1 before coverage cuts into them.
    float weather = saturate((g_cloudShape.SampleLevel(g_noiseWrap, float3(p.xy / 27.0, 0.37), 0).r - 0.62) * 4.0);
    float cover = saturate(c.shape.x * 0.92 + (weather - 0.5) * 0.6);
    if (cover <= 0.02) return 0.0;

    float4 s = g_cloudShape.SampleLevel(g_noiseWrap, p / kCloudShapeTileKm, 0);
    float worley = dot(s.gba, float3(0.625, 0.25, 0.125));
    float base = saturate((s.r - (worley - 1.0)) / max(2.0 - worley, 1e-3));
    base = saturate((base - 0.78) * 5.9);
    // Flat bases, rounded tops; storm cells keep their mass higher.
    float gradient = saturate(h / 0.07) * saturate((1.0 - h) / lerp(0.70, 0.35, c.shape.w));
    base *= gradient;

    float low = 1.0 - cover;
    float cloud = saturate((base - low) / max(cover, 1e-3));
    if (cloud <= 0.0) return 0.0;

    if (detail) {
        // Two scales of erosion, so edges break into billows and then into small shreds.
        float3 d = g_cloudDetail.SampleLevel(g_noiseWrap, p / kCloudDetailTileKm, 0).rgb;
        float3 s2 = g_cloudDetail.SampleLevel(g_noiseWrap, p / (kCloudDetailTileKm * 0.31) + 0.37, 0).rgb;
        float fine = dot(d, float3(0.625, 0.25, 0.125)) * 0.68 + dot(s2, float3(0.625, 0.25, 0.125)) * 0.32;
        float erode = lerp(fine, 1.0 - fine, saturate(h * 5.0)) * 0.62;   // wispy base, billowed top
        cloud = saturate((cloud - erode) / (1.0 - erode));
    }
    return cloud * c.shape.y;
}

CloudLighting CloudLightingFor(float3 sunDir, float sunIllum, float storm, float3 groundAlbedo) {
    CloudLighting L;
    L.sunDir = sunDir;
    float3 sunT = CloudSunT(max(sunDir.z, 0.02));
    L.sunRad = sunT * sunIllum * lerp(0.17, 0.09, storm);
    float3 zenith = CloudSkyView(float3(0.0, 0.0, 1.0));
    L.ambientTop = lerp(CloudLuma(zenith).xxx, zenith, 0.5) * lerp(1.45, 0.95, storm) + L.sunRad * 0.12;
    float3 horizon = CloudSkyView(normalize(float3(sunDir.x, sunDir.y, 0.2)));
    L.ambientBottom = lerp(L.ambientTop, horizon, 0.3) * lerp(0.62, 0.36, storm) + groundAlbedo * L.sunRad * 0.2;
    return L;
}

// Returns rgb = light the cumulus adds, a = how much of the sky behind still shows.
float4 CloudMarchCumulus(float3 rd, RtCloudParams c, CloudLighting L, uint maxSteps, float jitter) {
    float4 clear = float4(0.0, 0.0, 0.0, 1.0);
    if (rd.z <= 0.002 || c.shape.x <= 0.002) return clear;

    float enter = CloudShellDistance(rd, c.shape.z);
    float leave = CloudShellDistance(rd, c.shape.z + CloudThicknessKm(c));
    leave = min(leave, enter + kCloudMaxMarchKm);
    if (leave <= enter) return clear;

    uint steps = max(8u, uint(float(maxSteps) * lerp(1.0, 0.65, saturate(rd.z * 1.6))));
    float dt = (leave - enter) / float(steps);
    float3 eye = float3(0.0, 0.0, kCloudPlanetKm + kCloudEyeKm);
    float cosSun = dot(rd, L.sunDir);

    float3 scatter = float3(0.0, 0.0, 0.0);
    float trans = 1.0;
    float distSum = 0.0;
    float distWeight = 0.0;

    [loop]
    for (uint i = 0u; i < steps; ++i) {
        float t = enter + (float(i) + jitter) * dt;
        float3 p = eye + rd * t;
        float3 posKm = float3(p.xy, length(p) - kCloudPlanetKm);
        float density = CloudDensityAt(posKm, c, t < 22.0);
        if (density <= 0.002) continue;

        // Optical depth toward the light over about a kilometre, with growing steps. Once the cloud
        // in front hides most of what lies behind, two coarse samples cover the same distance.
        bool fine = trans > 0.25;
        uint lightSteps = fine ? 5u : 2u;
        float od = 0.0;
        float walked = 0.0;
        float stepLen = fine ? 0.06 : 0.45;
        [loop]
        for (uint k = 0u; k < lightSteps; ++k) {
            float3 lp = p + L.sunDir * (walked + stepLen * 0.5);
            float3 lpKm = float3(lp.xy, length(lp) - kCloudPlanetKm);
            od += CloudDensityAt(lpKm, c, fine && k < 2u) * stepLen * 20.0;
            walked += stepLen;
            stepLen *= 1.75;
        }

        // Three octaves stand in for multiple scattering: each is weaker, reaches deeper and is
        // less directional. This keeps thick cloud bright instead of grey.
        float light = 0.0;
        float a = 1.0, b = 1.0, g = 1.0;
        for (uint n = 0u; n < 3u; ++n) {
            float phase = lerp(CloudHg(cosSun, 0.78 * g), CloudHg(cosSun, -0.18 * g), 0.45);
            light += a * phase * exp(-od * b);
            a *= 0.55;
            b *= 0.35;
            g *= 0.5;
        }
        float powder = 1.0 - 0.45 * exp(-density * 9.0) * saturate(0.6 - cosSun * 0.5);
        float h = saturate((posKm.z - c.shape.z) / CloudThicknessKm(c));
        // Lit faces read white against the blue: cloud droplets bounce far more sunlight back than
        // the single-scatter lobes alone.
        float3 radiance = L.sunRad * ((light * 1.9 + 0.06) * powder) + lerp(L.ambientBottom, L.ambientTop, h);

        float stepTrans = exp(-density * 22.0 * dt);
        float weight = trans * (1.0 - stepTrans);
        scatter += radiance * weight;
        distSum += t * weight;
        distWeight += weight;
        trans *= stepTrans;
        if (trans < 0.012) {
            trans = 0.0;
            break;
        }
    }

    float dist = (distWeight > 1e-5) ? distSum / distWeight : enter;
    // Far clouds sink into the sky behind them and none sit on the horizon line.
    float fade = smoothstep(0.002, 0.045, rd.z) * exp(-max(dist - 6.0, 0.0) / 28.0);
    return float4(scatter * fade, 1.0 - (1.0 - trans) * fade);
}

// Thin high ice cloud at 8 km, combed into streaks along the upper wind. Returns coverage 0..1.
float CloudCirrusAlpha(float3 rd, RtCloudParams c) {
    float amount = c.wind.z;
    if (amount <= 0.001 || rd.z <= 0.012) return 0.0;
    float2 p = rd.xy * CloudShellDistance(rd, 8.0) - c.wind.xy * 1.7;
    float2 along = c.windDir.xy;
    float2 across = float2(-along.y, along.x);
    float2 q = float2(dot(p, along), dot(p, across));

    float warp = g_cloudShape.SampleLevel(g_noiseWrap, float3(q / 53.0, 0.29), 0).g;
    q.y += (warp - 0.6) * 14.0;                    // curl the streaks into hooks
    float streak = g_cloudShape.SampleLevel(g_noiseWrap, float3(q.x / 90.0, q.y / 14.0, 0.53), 0).g;
    float fibre = g_cloudDetail.SampleLevel(g_noiseWrap, float3(q.x / 21.0, q.y / 2.1, 0.71), 0).r;
    float patchy = g_cloudShape.SampleLevel(g_noiseWrap, float3(p / 130.0, 0.83), 0).r;

    float near = saturate(rd.z * 5.0);             // fibres are below a pixel near the horizon
    float s = streak + (fibre - 0.55) * 0.60 * near;
    float body = saturate((s - (0.66 - 0.22 * amount)) * 3.2);
    float where = smoothstep(0.80 - 0.15 * amount, 0.92 - 0.10 * amount, patchy);
    // Fibres stay visible inside the veil: thin strands rather than one smooth patch.
    float strands = lerp(1.0, saturate(0.25 + (fibre - 0.35) * 2.2), near * 0.7);
    return saturate(body * where * strands * 1.1) * smoothstep(0.012, 0.09, rd.z);
}

float4 CloudHash4(uint seed) {
    uint4 v = uint4(seed, seed * 2654435761u + 7u, seed * 1274126177u + 13u, seed * 374761393u + 29u);
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.w; v.y += v.z * v.x; v.z += v.x * v.y; v.w += v.y * v.z;
    v ^= v >> 16u;
    v.x += v.y * v.w; v.y += v.z * v.x; v.z += v.x * v.y; v.w += v.y * v.z;
    return float4(v) * (1.0 / 4294967296.0);
}

// Contrails at 10.5 km: young ones are two sharp lines, old ones widen, break up and fade.
// footAngle = the angle one pixel covers, so lines thinner than that fade instead of shimmering.
float CloudContrailAlpha(float3 rd, float footAngle, RtCloudParams c) {
    float amount = c.wind.w;
    if (amount <= 0.001 || rd.z <= 0.03) return 0.0;
    float t = CloudShellDistance(rd, 10.5);
    float2 p = rd.xy * t;
    float footKm = t * footAngle * 0.8;

    float alpha = 0.0;
    uint count = 2u + uint(amount * 5.0 + 0.5);
    [loop]
    for (uint i = 0u; i < count; ++i) {
        float4 h = CloudHash4(i * 17u + 5u);
        float4 k = CloudHash4(i * 31u + 11u);
        // Kept within 45 km of the map as the upper wind carries it.
        float2 centre = frac((h.xy * 66.0 - 33.0 + c.wind.xy * 2.2) / 90.0 + 0.5) * 90.0 - 45.0;
        float angle = h.z * kCloudPi;
        float2 dir = float2(cos(angle), sin(angle));
        float2 rel = p - centre;
        float s = dot(rel, dir);
        float n = dot(rel, float2(-dir.y, dir.x));
        float len = lerp(14.0, 70.0, h.w);
        float ends = saturate(1.0 - max(abs(s) - len * 0.5, 0.0) / (len * 0.18));
        if (ends <= 0.0) continue;

        float age = k.x;
        float wobble = g_cloudShape.SampleLevel(g_noiseWrap, float3(s / 31.0, k.y, 0.19), 0).r - 0.6;
        n += wobble * age * 1.4;
        float width = lerp(0.035, 0.42, age * age);
        float offLine = (age < 0.45) ? (abs(abs(n) - 0.055)) : abs(n);
        float wide = max(width, footKm);
        float x = offLine / wide;
        float profile = exp(-x * x) * saturate(width / wide * 1.6);
        float puff = g_cloudDetail.SampleLevel(g_noiseWrap, float3(s / 6.0, n / 2.5, k.z), 0).r;
        float broken = lerp(1.0, smoothstep(0.35, 0.80, puff) * 1.5, saturate(age * 1.3));
        alpha = max(alpha, saturate(profile * ends * broken * lerp(0.95, 0.40, age)));
    }
    return alpha * smoothstep(0.03, 0.12, rd.z) * saturate(amount * 2.5);
}

// Graded clear sky: a little less saturated, greyer in storms, with the warm break around a low sun.
float3 CloudGradeSky(float3 clearSky, float3 rd, float3 sunDir, float storm, float sunIllum, float moonKey) {
    float mu = dot(rd, sunDir);
    float3 sunT = CloudSunT(max(sunDir.z, 0.02));
    float luma = CloudLuma(clearSky);
    float warmBreak = pow(saturate(mu * 0.5 + 0.5), lerp(3.0, 5.0, storm)) * smoothstep(0.75, 0.0, rd.z);
    float3 sky = lerp(luma.xxx, clearSky, lerp(0.76, 0.56, storm));
    sky *= lerp(1.0, 0.82 + 0.24 * warmBreak, storm);

    float lowSun = smoothstep(0.65, 0.15, max(sunDir.z, 0.0));
    float broad = 0.18 * lerp(1.0, 0.35, storm) * pow(saturate(mu * 0.5 + 0.5), lerp(4.0, 7.0, storm));
    float tight = 0.48 * lerp(1.0, 0.85, storm) * pow(saturate(mu), lerp(8.0, 14.0, storm));
    float3 glow = sunT * sunIllum * float3(1.22, 0.68, 0.26) * (broad + tight) *
                  smoothstep(-0.02, 0.10, rd.z) * smoothstep(lerp(0.78, 0.60, storm), 0.02, rd.z) *
                  (0.25 + 0.75 * lowSun);
    return sky + glow * (1.0 - moonKey);
}

// Wisps and contrails over whatever lies behind them. thinAlpha = how much they covered.
float3 CloudThinLayers(float3 behind, float3 rd, float footAngle, RtCloudParams c, CloudLighting L, out float thinAlpha) {
    float cirrus = CloudCirrusAlpha(rd, c);
    float trail = CloudContrailAlpha(rd, footAngle, c);
    float cosSun = dot(rd, L.sunDir);
    float3 ice = L.ambientTop * 1.05 + L.sunRad * (0.55 * CloudHg(cosSun, 0.55) + 0.55);
    float3 trailCol = L.ambientTop * 1.15 + L.sunRad * (0.45 * CloudHg(cosSun, 0.45) + 1.05);
    float3 col = lerp(behind, ice, cirrus);
    col = lerp(col, trailCol, trail);
    thinAlpha = 1.0 - (1.0 - cirrus) * (1.0 - trail);
    return col;
}

// Sun disc and corona, seen through whatever covers them (through: 1 clear, 0 hidden).
float3 CloudSunDisc(float3 rd, float3 sunDir, float halfAngle, float sunIllum, float storm, float through) {
    float cosAngle = dot(rd, sunDir);
    float sunVis = smoothstep(-0.02, 0.03, sunDir.z);
    if (sunVis <= 0.0 || cosAngle <= 0.0) return float3(0.0, 0.0, 0.0);
    halfAngle = max(halfAngle, 0.00465);
    float disc = smoothstep(cos(halfAngle * 1.15), cos(halfAngle * 0.85), cosAngle);
    float corona = pow(cosAngle, lerp(96.0, 144.0, storm)) * 0.42 +
                   pow(cosAngle, lerp(20.0, 40.0, storm)) * lerp(0.05, 0.02, storm);
    float3 sunT = CloudSunT(max(sunDir.z, 0.0));
    float solidAngle = max(2.0 * kCloudPi * (1.0 - cos(halfAngle)), 1e-5);
    float3 discRad = min(sunT * (sunIllum / solidAngle), float3(65000.0, 65000.0, 65000.0));
    float3 coronaRad = sunT * sunIllum * float3(1.15, 0.72, 0.30) * corona * lerp(1.0, through, lerp(0.55, 0.88, storm));
    return (discRad * (disc * through * through) + coronaRad) * sunVis;
}

// The moon with its phase. phase: 0 new, 0.25 first quarter, 0.5 full, 0.75 last quarter.
float3 CloudMoonDisc(float3 rd, RtCloudParams c, out float cover) {
    cover = 0.0;
    float radius = c.night.z;
    float3 m = c.moon.xyz;
    if (radius <= 0.0 || dot(rd, m) < cos(radius * 1.3) || rd.z <= 0.0) return float3(0.0, 0.0, 0.0);
    float3 right = normalize(cross(m, abs(m.z) < 0.99 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0)));
    float3 up = cross(right, m);
    float2 d = float2(dot(rd, right), dot(rd, up)) / sin(radius);
    float r = length(d);
    cover = saturate((1.0 - r) * 22.0);
    if (cover <= 0.0) return float3(0.0, 0.0, 0.0);

    float nz = sqrt(saturate(1.0 - r * r));
    float3 normal = float3(d, nz);
    float angle = (c.moon.w - 0.5) * 2.0 * kCloudPi;
    float lit = saturate(dot(normal, float3(sin(angle), 0.0, cos(angle))));
    lit = pow(lit, 0.6);
    float maria = g_cloudShape.SampleLevel(g_noiseWrap, normal * 0.42 + 0.31, 0).r;
    float spots = g_cloudDetail.SampleLevel(g_noiseWrap, normal * 1.35 + 0.17, 0).r;
    float albedo = lerp(0.52, 1.0, smoothstep(0.42, 0.72, maria)) * lerp(0.86, 1.06, spots);
    return float3(1.0, 0.97, 0.92) * albedo * ((lit * 0.40 + 0.004) * c.windDir.z * cover);
}

// Stars on a cube-face grid; a star covers at least one pixel so it does not flicker.
float3 CloudStars(float3 rd, float footAngle, RtCloudParams c) {
    float amount = c.night.x;
    if (amount <= 0.001 || rd.z <= 0.01) return float3(0.0, 0.0, 0.0);
    float3 a = abs(rd);
    uint face;
    float2 uv;
    if (a.z >= a.x && a.z >= a.y) { face = 0u; uv = rd.xy / a.z; }
    else if (a.x >= a.y) { face = rd.x > 0.0 ? 1u : 2u; uv = rd.yz / a.x; }
    else { face = rd.y > 0.0 ? 3u : 4u; uv = rd.xz / a.y; }

    float2 g = uv * 260.0;
    int2 cell = int2(floor(g));
    float4 h = CloudHash4(uint(cell.x + 1024) * 73856093u ^ uint(cell.y + 1024) * 19349663u ^ face * 83492791u);
    if (h.x < 1.0 - 0.014 * amount) return float3(0.0, 0.0, 0.0);
    float2 centre = float2(cell) + 0.5 + (h.yz - 0.5) * 0.6;
    float dist = length(g - centre) / 260.0;
    float radius = max(footAngle * 1.1, 0.0009);
    float bright = 0.05 + pow(h.w, 7.0) * 0.9;
    float3 tint = lerp(float3(0.75, 0.83, 1.0), float3(1.0, 0.88, 0.72), frac(h.w * 13.7));
    return tint * bright * saturate(1.0 - dist / radius) * smoothstep(0.01, 0.15, rd.z);
}

#endif // AFX_RT_SKY_CLOUDS_HLSLI
