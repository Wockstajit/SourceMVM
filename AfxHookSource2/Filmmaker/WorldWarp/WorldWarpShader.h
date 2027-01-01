#pragma once

// HLSL of World Effects. Engine-free, so the offline shader test compiles exactly what the game runs.
//
// kWarpHlsl bends CS2's own geometry. The game's vertex shaders stay as they are; a hull and domain
// shader behind them (WorldWarpDxbcMath.h) subdivides triangles where the bend needs it and moves the
// final clip position. The world position the pixel shader lights with is not touched, so light,
// shadow and texture stay glued to the surface.
//
// The depth pre-pass and the color pass draw the same triangles with different shaders and compare
// depth with EQUAL (cut-out leaves and fences rely on it). Both must produce the same bits: every
// value that reaches the position or a tessellation factor is `precise`.
//
// WarpDelta and EdgeFactor are the twins of the C++ functions in WorldWarpMath.h.

namespace Filmmaker::WorldWarp {

inline constexpr char kWarpHlsl[] = R"HLSL(
// The head of CS2's PerViewConstantBuffer_t. Its shaders compute c0 * x + c1 * y + c2 * z + c3 * w of
// (world position + offset): the registers hold the matrix by columns, in every shader of the game.
cbuffer NativeView : register(b12) {
    column_major float4x4 g_toClip;
    float4 g_unused[20];
    float4 g_toCamera;  // world to camera offset
};
cbuffer WorldWarp : register(b13) {
    float4 g_head;      // mode, ride, tolerance, depth pull
    float4 g_anchor;    // xyz, ground z
    float4 g_a;
    float4 g_b;
    float4 g_camera;    // xyz, skybox scale (0: the draw is the world itself)
    float4 g_ride[3];
    float4 g_tess;      // curvature, longest segment, start distance, max factor
    float4 g_squeeze;   // knee, limit; size of the viewport (debug picture)
};

void OnsetArc(float s, float angle, out precise float x, out precise float z) {
    precise float q = angle * angle;
    x = s * (1.0 - q * (1.0 / 10.0 - q * (1.0 / 216.0 - q * (1.0 / 9360.0 - q * (1.0 / 685440.0)))));
    z = s * angle * (1.0 / 3.0 - q * (1.0 / 42.0 - q * (1.0 / 1320.0 - q * (1.0 / 75600.0))));
}

float SqueezeHeight(float h) {
    precise float room = g_squeeze.y - g_squeeze.x;
    precise float r = h;
    if (h > g_squeeze.x) r = g_squeeze.x + room * (1.0 - exp(-(h - g_squeeze.x) / room));
    return r;
}

float Step01(float lo, float hi, float x) {
    precise float t = saturate((x - lo) / (hi - lo));
    precise float r = t * t * (3.0 - 2.0 * t);
    return r;
}

float3 BendDelta(float3 p) {
    precise float3 o = 0.0;
    precise float2 r = p.xy - g_anchor.xy;
    precise float below = p.z - g_anchor.w;
    int mode = int(g_head.x + 0.5);
    [branch] if (mode == 2 || mode == 3) {
        precise float d = sqrt(dot(r, r));
        precise float s = d - g_a.y;
        if (s > 0.0) {
            float sgn = g_a.x < 0.0 ? -1.0 : 1.0;
            float k = abs(g_a.x);
            precise float x, z, angle;
            [branch] if (s < g_a.z) {
                angle = 0.5 * k * s * s / g_a.z;
                OnsetArc(s, angle, x, z);
            } else {
                precise float arc = min(s, g_b.w) - g_a.z;
                angle = g_b.z + k * arc;
                precise float over = max(s - g_b.w, 0.0);
                precise float sb, cb;
                sincos(g_b.z, sb, cb);
                x = g_b.x + (sin(angle) - sb) / k + over * cos(angle);
                z = g_b.y + (cb - cos(angle)) / k + over * sin(angle);
            }
            precise float h = below * sgn;
            h += (SqueezeHeight(h) - h) * Step01(0.0, 0.35, angle);
            precise float reach = max(g_a.y + x - h * sin(angle), 0.0);
            o.xy = r * (reach / d - 1.0);
            o.z = sgn * (z + h * cos(angle)) - below;
        }
    } else [branch] if (mode == 4) {
        precise float coord = g_b.x > 0.5 ? sqrt(dot(r, r)) : dot(r, g_a.zw);
        precise float2 c = p.xy - g_camera.xy;
        precise float ramp = Step01(g_b.y, g_b.z, sqrt(dot(c, c)));
        o.z = g_a.x * sin(g_a.y * coord + g_b.w) * ramp;
    } else [branch] if (mode == 5) {
        precise float u = dot(r, g_a.xy) - g_a.z;
        [branch] if (u > 0.0) {
            float sgn = g_b.x < 0.0 ? -1.0 : 1.0;
            float k = abs(g_b.x);
            precise float arc = min(u, g_a.w);
            precise float over = u - arc;
            precise float angle = k * arc;
            precise float sn = sin(angle), cs = cos(angle);
            precise float x = sn / k + over * cs;
            precise float z = (1.0 - cs) / k + over * sn;
            precise float t = u / g_a.w;
            precise float h = below * sgn;
            h += (SqueezeHeight(h) - h) * Step01(0.0, 0.25, t) * Step01(0.0, 0.25, 1.0 - t);
            o.xy = g_a.xy * (x - h * sn - u);
            o.z = sgn * (z + h * cs) - below;
        }
    }
    return o;
}

float3 WarpDelta(float3 p) {
    precise float3 d = BendDelta(p);
    [branch] if (g_head.y > 0.5) {
        precise float3 rel = p - g_camera.xyz;
        precise float3 q = rel + d - float3(g_ride[0].w, g_ride[1].w, g_ride[2].w);
        d = float3(dot(g_ride[0].xyz, q), dot(g_ride[1].xyz, q), dot(g_ride[2].xyz, q)) - rel;
    }
    return d;
}

// What the game's matrix was given for a clip position (world position + offset); for the 3D skybox,
// the way there from its own eye. Uses x, y and w only: clip z loses its precision with distance, and
// a wrong bit there is a wrong place in the world.
bool Unproject(float4 clip, out precise float3 rel) {
    precise float3 r0 = g_toClip[0].xyz, r1 = g_toClip[1].xyz, r3 = g_toClip[3].xyz;
    precise float3 c0 = cross(r1, r3), c1 = cross(r3, r0), c2 = cross(r0, r1);
    precise float det = dot(r0, c0);
    precise float3 v = clip.xyw;
    if (g_camera.w <= 0.0) v -= float3(g_toClip[0].w, g_toClip[1].w, g_toClip[3].w);
    bool ok = abs(det) > 1e-6;
    rel = ok ? (c0 * v.x + c1 * v.y + c2 * v.z) / det : 0.0;
    return ok;
}

bool FromClip(float4 clip, out precise float3 rel) {
    bool ok = Unproject(clip, rel);
    return ok && g_head.x > 0.5;
}

float3 ToWorld(float3 rel) {
    precise float3 p = g_camera.w > 0.0 ? rel * g_camera.w + g_camera.xyz : rel - g_toCamera.xyz;
    return p;
}

float3 ToView(float3 delta) {
    precise float3 d = g_camera.w > 0.0 ? delta / g_camera.w : delta;
    return d;
}

float4 MoveClip(float4 clip, float3 delta) {
    precise float4 o;
    o.x = clip.x + dot(g_toClip[0].xyz, delta);
    o.y = clip.y + dot(g_toClip[1].xyz, delta);
    o.z = clip.z + dot(g_toClip[2].xyz, delta);
    o.w = clip.w + dot(g_toClip[3].xyz, delta);
    o.z -= g_head.w * o.w;
    return o;
}

float4 WarpClip(float4 clip) {
    precise float3 rel;
    precise float4 o = clip;
    if (FromClip(clip, rel)) o = MoveClip(clip, ToView(WarpDelta(ToWorld(rel))));
    return o;
}

float4 WarpSnippetVS(float4 clipIn : POSITION) : SV_Position {
    precise float4 o = WarpClip(clipIn);
    return o;
}

struct Corner { float4 pos : SV_Position; };
struct Factors { float edge[3] : SV_TessFactor; float inside : SV_InsideTessFactor; };

bool StaysStraight(float3 p, float3 q) {
    int mode = int(g_head.x + 0.5);
    float2 p2 = p.xy, q2 = q.xy;
    if (mode == 5) {
        precise float u = dot(p2 - g_anchor.xy, g_a.xy) - g_a.z;
        precise float v = dot(q2 - g_anchor.xy, g_a.xy) - g_a.z;
        return (u <= 0.0 && v <= 0.0) || (u >= g_a.w && v >= g_a.w);
    }
    float2 center = mode == 4 ? g_camera.xy : g_anchor.xy;
    float radius = mode == 4 ? g_b.y : g_a.y;
    precise float2 a = p2 - center, b = q2 - center;
    return dot(a, a) <= radius * radius && dot(b, b) <= radius * radius;
}

// p, q: world positions of the edge's ends; dp, dq: how far each is moved.
float EdgeFactor(float3 p, float3 q, float3 dp, float3 dq) {
    precise float result = 1.0;
    if (!StaysStraight(p, q)) {
        // The same edge arrives in either order from the two triangles that share it.
        bool swapped = p.x != q.x ? p.x > q.x : (p.y != q.y ? p.y > q.y : p.z > q.z);
        precise float3 s = swapped ? q : p, t = swapped ? p : q;
        precise float3 ds = swapped ? dq : dp, dt = swapped ? dp : dq;
        precise float3 e = t - s;
        precise float len = sqrt(dot(e, e));
        if (len > 1e-3) {
            precise float at = saturate(dot(g_camera.xyz - s, e) / (len * len));
            precise float3 v0 = s + e * at - g_camera.xyz;
            precise float3 v1 = s + ds - g_camera.xyz, v2 = t + dt - g_camera.xyz;
            precise float away = max(min(sqrt(dot(v0, v0)), sqrt(min(dot(v1, v1), dot(v2, v2)))), g_tess.z);
            precise float tolerance = max(0.02, away * g_head.z);
            result = clamp(max(len * sqrt(g_tess.x / (8.0 * tolerance)), len / g_tess.y), 1.0, g_tess.w);
        }
    }
    return result;
}

Factors PatchHS(InputPatch<Corner, 3> patch) {
    precise Factors f;
    precise float3 r0, r1, r2;
    bool ok = FromClip(patch[0].pos, r0);
    FromClip(patch[1].pos, r1);
    FromClip(patch[2].pos, r2);
    f.edge[0] = f.edge[1] = f.edge[2] = f.inside = 1.0;
    if (ok) {
        precise float3 p0 = ToWorld(r0), p1 = ToWorld(r1), p2 = ToWorld(r2);
        precise float3 d0 = 0.0, d1 = 0.0, d2 = 0.0;
        int nTri = g_tess.w > 0.0 ? 3 : 0;
        [loop] for (int k = 0; k < nTri; ++k) {
            precise float3 pk = k == 0 ? p0 : (k == 1 ? p1 : p2);
            precise float3 dk = WarpDelta(pk);
            if (k == 0) d0 = dk; else if (k == 1) d1 = dk; else d2 = dk;
        }
        precise float fe0 = 1.0, fe1 = 1.0, fe2 = 1.0;
        [loop] for (int e = 0; e < nTri; ++e) {
            precise float3 pa = e == 0 ? p1 : (e == 1 ? p2 : p0);
            precise float3 pb = e == 0 ? p2 : (e == 1 ? p0 : p1);
            precise float3 da = e == 0 ? d1 : (e == 1 ? d2 : d0);
            precise float3 db = e == 0 ? d2 : (e == 1 ? d0 : d1);
            precise float fe = EdgeFactor(pa, pb, da, db);
            if (e == 0) fe0 = fe; else if (e == 1) fe1 = fe; else fe2 = fe;
        }
        f.edge[0] = fe0;
        f.edge[1] = fe1;
        f.edge[2] = fe2;
        f.inside = max(f.edge[0], max(f.edge[1], f.edge[2]));

        // Culling is off while the world is bent, so throw away what the bent view cannot see. The
        // surface between bent corners bulges past their triangle by no more than `bulge`.
        precise float4 c0 = MoveClip(patch[0].pos, ToView(d0));
        precise float4 c1 = MoveClip(patch[1].pos, ToView(d1));
        precise float4 c2 = MoveClip(patch[2].pos, ToView(d2));
        precise float3 e0 = p1 - p0, e1 = p2 - p1, e2 = p0 - p2;
        precise float len2 = max(dot(e0, e0), max(dot(e1, e1), dot(e2, e2)));
        precise float bulge = f.inside > 1.0 ? min(g_tess.x * len2 * 0.25, sqrt(len2) * 2.0) : 0.0;
        bulge = ToView(bulge.xxx).x + 0.01;
        precise float4 n = float4(length(g_toClip[3].xyz + g_toClip[0].xyz), length(g_toClip[3].xyz - g_toClip[0].xyz),
                                  length(g_toClip[3].xyz + g_toClip[1].xyz), length(g_toClip[3].xyz - g_toClip[1].xyz));
        precise float4 s0 = float4(c0.w + c0.x, c0.w - c0.x, c0.w + c0.y, c0.w - c0.y) + n * bulge;
        precise float4 s1 = float4(c1.w + c1.x, c1.w - c1.x, c1.w + c1.y, c1.w - c1.y) + n * bulge;
        precise float4 s2 = float4(c2.w + c2.x, c2.w - c2.x, c2.w + c2.y, c2.w - c2.y) + n * bulge;
        if (any(max(s0, max(s1, s2)) < 0.0)) f.edge[0] = f.edge[1] = f.edge[2] = f.inside = 0.0;
    }
    return f;
}

[domain("tri")]
[partitioning("fractional_odd")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("PatchHS")]
[maxtessfactor(64.0)]
Corner WarpHS(InputPatch<Corner, 3> patch, uint i : SV_OutputControlPointID) { return patch[i]; }

// Clip position is linear in world position, so blending the corners gives the exact flat point.
[domain("tri")]
Corner WarpDS(Factors f, float3 at : SV_DomainLocation, const OutputPatch<Corner, 3> patch) {
    precise Corner o;
    precise float4 clip = patch[0].pos * at.x + patch[1].pos * at.y + patch[2].pos * at.z;
    o.pos = WarpClip(clip);
    return o;
}

// Debug picture: every surface is painted with the world position the bend works out for it. Red, green
// and blue run along x, y and z, dark lines stand every 128 units, and a pinned origin is a magenta
// ball. With the bend held straight the lines must lie still on the walls while the camera moves.
float4 WarpPicturePS(float4 pos : SV_Position) : SV_Target {
    float2 ndc = pos.xy / g_squeeze.zw * float2(2, -2) + float2(-1, 1);
    float3 rel;
    Unproject(float4(ndc * pos.w, 0, pos.w), rel);
    float3 p = ToWorld(rel);
    float3 cell = abs(frac(p / 128.0) - 0.5);
    float lines = max(cell.x, max(cell.y, cell.z)) > 0.485 ? 0.15 : 1.0;
    float3 color = (0.15 + 0.75 * frac(p / 1024.0)) * lines;
    if (length(g_anchor.xyz - g_camera.xyz) > 1.0 && length(p - g_anchor.xyz) < 24.0) color = float3(1, 0, 1);
    return float4(color, 1);
}
)HLSL";

} // namespace Filmmaker::WorldWarp
