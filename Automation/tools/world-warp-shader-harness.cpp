// Runs the World Effects shaders (AfxHookSource2/Filmmaker/WorldWarp) outside the game.
//
//   WorldWarpShaderHarness [--hardware] [--images <dir>] [--signatures <dir with *.dxbc>]
//
// 1. Signatures: builds the hull and domain shader for every vertex shader in the folder (or for the
//    test's own), creates them on a real device and patches the vertex shader for the strip path.
// 2. Bends: draws a floor, walls and columns with a depth pre-pass and an EQUAL color pass that use
//    different output signatures, as CS2 does, then checks every pixel against the C++ math: the world
//    point shown there must be the one WorldWarpMath.h puts there, with no cracks and no lost pixels.
#define NOMINMAX
#include "../../AfxHookSource2/Filmmaker/WorldWarp/WorldWarpDxbcMath.h"
#include "../../AfxHookSource2/Filmmaker/WorldWarp/WorldWarpMath.h"
#include "../../AfxHookSource2/Filmmaker/WorldWarp/WorldWarpShader.h"

#include <windows.h>
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;
using namespace Filmmaker::WorldWarp;
namespace Dx = Filmmaker::WorldWarpDxbc;

static int g_failures = 0;
static void Expect(bool ok, const char* what) {
	if (!ok) { std::printf("FAIL: %s\n", what); ++g_failures; }
}

static ComPtr<ID3D11Device> g_device;
static ComPtr<ID3D11DeviceContext> g_ctx;
static ComPtr<ID3D11InfoQueue> g_info;

static int DrainMessages(const char* where) {
	if (!g_info) return 0;
	const UINT64 n = g_info->GetNumStoredMessages();
	int bad = 0;
	for (UINT64 i = 0; i < n; ++i) {
		SIZE_T size = 0;
		g_info->GetMessage(i, nullptr, &size);
		std::vector<char> buffer(size);
		auto* m = reinterpret_cast<D3D11_MESSAGE*>(buffer.data());
		g_info->GetMessage(i, m, &size);
		if (m->Severity > D3D11_MESSAGE_SEVERITY_WARNING) continue;
		if (bad++ < 4) std::printf("  d3d11 (%s): %s\n", where, m->pDescription);
	}
	g_info->ClearStoredMessages();
	return bad;
}

static ComPtr<ID3DBlob> Compile(const char* source, const char* entry, const char* profile) {
	ComPtr<ID3DBlob> code, errors;
	if (FAILED(D3DCompile(source, std::strlen(source), "harness", nullptr, nullptr, entry, profile,
		D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors))) {
		std::printf("FAIL: compile %s: %s\n", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
		++g_failures;
	} else if (errors) {
		std::printf("  %s: %s\n", entry, static_cast<const char*>(errors->GetBufferPointer()));
	}
	return code;
}

static std::vector<uint8_t> ReadAll(const std::filesystem::path& path) {
	std::ifstream in(path, std::ios::binary);
	return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
}

struct Pair { ComPtr<ID3D11HullShader> hull; ComPtr<ID3D11DomainShader> domain; };
static ComPtr<ID3DBlob> g_hullTemplate, g_domainTemplate;

static bool MakePair(const void* vs, size_t size, Pair& out) {
	std::vector<uint8_t> signature, hull, domain;
	std::vector<Dx::SignatureElement> elements;
	unsigned position = 0;
	if (!Dx::ReadOutputSignature(vs, size, signature, elements, position)) return false;
	if (!Dx::BuildTessellationDxbc(g_hullTemplate->GetBufferPointer(), g_hullTemplate->GetBufferSize(),
		g_domainTemplate->GetBufferPointer(), g_domainTemplate->GetBufferSize(), signature, elements, position, hull, domain))
		return false;
	return SUCCEEDED(g_device->CreateHullShader(hull.data(), hull.size(), nullptr, &out.hull))
		&& SUCCEEDED(g_device->CreateDomainShader(domain.data(), domain.size(), nullptr, &out.domain));
}

// ---- 1. signatures --------------------------------------------------------------------------------

static void TestSignatures(const std::string& dir) {
	Dx::WarpSnippet snippet;
	const auto blob = Compile(kWarpHlsl, "WarpSnippetVS", "vs_5_0");
	Expect(blob && Dx::ExtractWarpSnippet(blob->GetBufferPointer(), blob->GetBufferSize(), snippet), "strip snippet extracted");
	if (dir.empty()) return;
	std::map<std::vector<uint8_t>, bool> built;
	int total = 0, noPosition = 0, pairFailed = 0, patchFailed = 0, patched = 0, columns = 0, otherLayout = 0;
	for (const auto& entry : std::filesystem::directory_iterator(dir)) {
		if (entry.path().extension() != ".dxbc") continue;
		const auto code = ReadAll(entry.path());
		++total;
		std::vector<uint8_t> signature;
		std::vector<Dx::SignatureElement> elements;
		unsigned position = 0;
		if (!Dx::ReadOutputSignature(code.data(), code.size(), signature, elements, position)) { ++noPosition; continue; }
		if (!built.count(signature)) {
			Pair pair;
			built[signature] = MakePair(code.data(), code.size(), pair);
			if (!built[signature]) { ++pairFailed; std::printf("  no pair: %s\n", entry.path().filename().string().c_str()); }
		}
		ComPtr<ID3D11ShaderReflection> r;
		D3D11_SHADER_INPUT_BIND_DESC bind{};
		if (FAILED(D3DReflect(code.data(), code.size(), __uuidof(ID3D11ShaderReflection), &r))
			|| FAILED(r->GetResourceBindingDescByName("PerViewConstantBuffer_t", &bind))) continue;
		auto* matrix = r->GetConstantBufferByName("PerViewConstantBuffer_t")->GetVariableByName("g_matWorldToProjection");
		D3D11_SHADER_TYPE_DESC type{};
		if (SUCCEEDED(matrix->GetType()->GetDesc(&type))) ++(type.Class == D3D_SVC_MATRIX_COLUMNS ? columns : otherLayout);
		if (total % 8 == 0) {
			std::vector<uint8_t> out;
			ComPtr<ID3D11VertexShader> vs;
			if (Dx::PatchVertexShaderDxbc(code.data(), code.size(), bind.BindPoint, snippet, out)
				&& SUCCEEDED(g_device->CreateVertexShader(out.data(), out.size(), nullptr, &vs))) ++patched;
			else ++patchFailed;
		}
	}
	std::printf("signatures: %d shaders, %zu signatures, %d pairs failed, %d without a usable position, strip patch %d ok %d failed\n",
		total, built.size(), pairFailed, noPosition, patched, patchFailed);
	std::printf("signatures: the world to clip matrix is stored by columns in %d shaders, otherwise in %d\n", columns, otherLayout);
	Expect(columns > 0 && otherLayout == 0, "every shader stores the matrix the way the bend reads it");
	Expect(pairFailed == 0, "every signature gets a hull and domain shader");
	Expect(patchFailed == 0, "every sampled vertex shader can be patched");
	Expect(DrainMessages("signatures") == 0, "no debug-layer complaints about the shaders");
}

// ---- 2. bends -------------------------------------------------------------------------------------

constexpr UINT kW = 1280, kH = 720;

constexpr char kSceneHlsl[] = R"HLSL(
// Declared and used the way CS2's own vertex shaders are compiled: the matrix is stored by columns,
// clip = c0 * x + c1 * y + c2 * z + c3. The bend has to cope with this, not with our own idea of it.
cbuffer PerViewConstantBuffer_t : register(b3) {
    column_major float4x4 g_matWorldToProjection;
    float4 g_vUnused[20];
    float4 g_vWorldToCameraOffset;
};
struct In { float3 p : POSITION; uint id : ID; };
struct ColorOut {
    float3 world : TEXCOORD0;
    float2 uv : TEXCOORD1;
    nointerpolation uint id : TEXCOORD2;
    nointerpolation uint2 pad : TEXCOORD3;
    float4 pos : SV_Position;
};
float4 Project(float3 p) {
    return mul(g_matWorldToProjection, float4(p, 1) + g_vWorldToCameraOffset);
}
float4 DepthVS(In i) : SV_Position { return Project(i.p); }
ColorOut ColorVS(In i) {
    ColorOut o;
    o.world = i.p; o.uv = i.p.xy * 0.01; o.id = i.id; o.pad = i.id; o.pos = Project(i.p);
    return o;
}
struct PsOut { float4 world : SV_Target0; float4 color : SV_Target1; };
PsOut ColorPS(ColorOut i) {
    PsOut o;
    o.world = float4(i.world, float(i.id + 1));
    float3 n = normalize(cross(ddx(i.world), ddy(i.world)));
    float3 g = abs(frac(i.world / 128.0) - 0.5);
    float check = (step(0.25, g.x) != step(0.25, g.y)) != (step(0.25, g.z) > 0) ? 1.0 : 0.72;
    float3 base = i.id == 0 ? float3(0.75, 0.68, 0.52) : i.id == 1 ? float3(0.55, 0.62, 0.7) : float3(0.75, 0.45, 0.35);
    o.color = float4(base * check * (0.55 + 0.45 * abs(dot(n, normalize(float3(0.4, 0.5, 0.8))))), 1);
    return o;
}
)HLSL";

struct Vertex { float x, y, z; uint32_t id; };

// A floor of large, uneven triangles (up to 1,148 units), walls standing on it and thin columns. Much
// larger triangles run into D3D11's limit of 64 segments an edge and show facets close to the camera.
static std::vector<Vertex> BuildScene() {
	std::vector<Vertex> out;
	const auto quad = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d, uint32_t id) {
		for (const Vec3& v : { a, b, c, a, c, d }) out.push_back({ v.x, v.y, v.z, id });
	};
	const float xs[] = { -4096, -3072, -2100, -1500, -800, -300, 40, 700, 1400, 2300, 3072, 4096 };
	const float ys[] = { -4096, -3072, -2048, -900, -64, 512, 1400, 2400, 3300, 4096 };
	for (int i = 0; i < 11; ++i) for (int j = 0; j < 9; ++j)
		quad({ xs[i], ys[j], 0 }, { xs[i + 1], ys[j], 0 }, { xs[i + 1], ys[j + 1], 0 }, { xs[i], ys[j + 1], 0 }, 0);
	const auto box = [&](float x, float y, float w, float d, float h, uint32_t id) {
		const Vec3 p[8] = { { x, y, 0 }, { x + w, y, 0 }, { x + w, y + d, 0 }, { x, y + d, 0 },
			{ x, y, h }, { x + w, y, h }, { x + w, y + d, h }, { x, y + d, h } };
		quad(p[0], p[1], p[5], p[4], id); quad(p[1], p[2], p[6], p[5], id); quad(p[2], p[3], p[7], p[6], id);
		quad(p[3], p[0], p[4], p[7], id); quad(p[4], p[5], p[6], p[7], id);
	};
	for (int i = -3; i <= 3; ++i) if (i) {
		box(i * 1000.0f - 150.0f, 700, 420, 500, 320 + 40.0f * (i & 3), 1);
		box(i * 1000.0f - 150.0f, -1300, 600, 360, 260 + 60.0f * (i & 3), 1);
	}
	for (int i = -12; i <= 12; ++i) { box(i * 300.0f, 300, 24, 24, 200, 2); box(i * 300.0f, -260, 24, 24, 200, 2); }
	return out;
}

struct View { Vec3 camera; float pitch, yaw, fovY; float rows[25][4]; };

static View MakeView(Vec3 camera, float pitch, float yaw, float fovY, float aspect) {
	View v{ camera, pitch, yaw, fovY, {} };
	const float p = pitch * kDegToRad, y = yaw * kDegToRad;
	const float sp = std::sin(p), cp = std::cos(p), sy = std::sin(y), cy = std::cos(y);
	const Vec3 forward{ cp * cy, cp * sy, -sp }, right{ sy, -cy, 0.0f }, up{ sp * cy, sp * sy, cp };
	const float ty = std::tan(fovY * 0.5f * kDegToRad), tx = ty * aspect, n = 8.0f, f = 28000.0f;
	const Vec3 rows[4] = { right * (1 / tx), up * (1 / ty), forward * (f / (f - n)), forward };
	for (int i = 0; i < 4; ++i) { v.rows[i][0] = rows[i].x; v.rows[i][1] = rows[i].y; v.rows[i][2] = rows[i].z; }
	v.rows[2][3] = -f * n / (f - n);
	v.rows[24][0] = -camera.x; v.rows[24][1] = -camera.y; v.rows[24][2] = -camera.z;
	return v;
}

// PerViewConstantBuffer_t as the game fills it: the matrix by columns, the rest as it is.
struct NativeView { float data[25][4]; };
static NativeView AsNative(const View& v) {
	NativeView n;
	std::memcpy(n.data, v.rows, sizeof(n.data));
	for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) n.data[c][r] = v.rows[r][c];
	return n;
}

static bool ProjectPoint(const View& v, Vec3 p, float& x, float& y) {
	const Vec3 r = p - v.camera;
	const auto row = [&](int i) { return v.rows[i][0] * r.x + v.rows[i][1] * r.y + v.rows[i][2] * r.z + v.rows[i][3]; };
	const float w = row(3);
	if (w <= 1.0f) return false;
	x = (row(0) / w * 0.5f + 0.5f) * kW;
	y = (0.5f - row(1) / w * 0.5f) * kH;
	return true;
}

static ComPtr<ID3D11Buffer> MakeBuffer(const void* data, UINT size, UINT bind) {
	D3D11_BUFFER_DESC d{ size, D3D11_USAGE_DEFAULT, bind, 0, 0, 0 };
	D3D11_SUBRESOURCE_DATA s{ data, 0, 0 };
	ComPtr<ID3D11Buffer> b;
	g_device->CreateBuffer(&d, &s, &b);
	return b;
}

struct Target { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11RenderTargetView> rtv; };
static Target MakeTarget(DXGI_FORMAT format, UINT w, UINT h) {
	D3D11_TEXTURE2D_DESC d{ w, h, 1, 1, format, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0 };
	Target t;
	g_device->CreateTexture2D(&d, nullptr, &t.tex);
	g_device->CreateRenderTargetView(t.tex.Get(), nullptr, &t.rtv);
	return t;
}

template <class T> static std::vector<T> ReadTarget(ID3D11Texture2D* tex) {
	D3D11_TEXTURE2D_DESC d{};
	tex->GetDesc(&d);
	d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ComPtr<ID3D11Texture2D> copy;
	g_device->CreateTexture2D(&d, nullptr, &copy);
	g_ctx->CopyResource(copy.Get(), tex);
	D3D11_MAPPED_SUBRESOURCE m{};
	g_ctx->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &m);
	std::vector<T> out(size_t(d.Width) * d.Height);
	for (UINT y = 0; y < d.Height; ++y)
		std::memcpy(out.data() + size_t(y) * d.Width, static_cast<const char*>(m.pData) + size_t(y) * m.RowPitch, d.Width * sizeof(T));
	g_ctx->Unmap(copy.Get(), 0);
	return out;
}

static void WriteBmp(const std::string& path, const std::vector<uint32_t>& rgba, int w, int h) {
	BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
	fh.bfType = 0x4d42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + w * h * 4;
	ih.biSize = sizeof(ih); ih.biWidth = w; ih.biHeight = -h; ih.biPlanes = 1; ih.biBitCount = 32;
	std::vector<uint32_t> bgra(rgba);
	for (auto& c : bgra) c = (c & 0xff00ff00u) | ((c & 0xff) << 16) | ((c >> 16) & 0xff);
	std::ofstream out(path, std::ios::binary);
	out.write(reinterpret_cast<const char*>(&fh), sizeof(fh)); out.write(reinterpret_cast<const char*>(&ih), sizeof(ih));
	out.write(reinterpret_cast<const char*>(bgra.data()), bgra.size() * 4);
}

struct Bend { const char* name; Settings settings; Vec3 camera; float pitch, yaw; bool ride; bool identity; };

static void TestBends(const std::string& images) {
	const auto scene = BuildScene();
	const auto vb = MakeBuffer(scene.data(), UINT(scene.size() * sizeof(Vertex)), D3D11_BIND_VERTEX_BUFFER);
	const auto depthCode = Compile(kSceneHlsl, "DepthVS", "vs_5_0"), colorCode = Compile(kSceneHlsl, "ColorVS", "vs_5_0"),
		pixelCode = Compile(kSceneHlsl, "ColorPS", "ps_5_0");
	if (!depthCode || !colorCode || !pixelCode) return;
	ComPtr<ID3D11VertexShader> depthVs, colorVs;
	ComPtr<ID3D11PixelShader> ps, picture;
	{
		const auto code = Compile(kWarpHlsl, "WarpPicturePS", "ps_5_0");
		std::vector<uint8_t> signature, moved;
		std::vector<Dx::SignatureElement> elements;
		unsigned position = 0;
		Expect(code && Dx::ReadOutputSignature(colorCode->GetBufferPointer(), colorCode->GetBufferSize(), signature, elements, position)
			&& position != 0 && Dx::RetargetPixelPosition(code->GetBufferPointer(), code->GetBufferSize(), position, moved)
			&& SUCCEEDED(g_device->CreatePixelShader(moved.data(), moved.size(), nullptr, &picture)), "debug picture shader");
	}
	ComPtr<ID3D11InputLayout> layout;
	g_device->CreateVertexShader(depthCode->GetBufferPointer(), depthCode->GetBufferSize(), nullptr, &depthVs);
	g_device->CreateVertexShader(colorCode->GetBufferPointer(), colorCode->GetBufferSize(), nullptr, &colorVs);
	g_device->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), nullptr, &ps);
	const D3D11_INPUT_ELEMENT_DESC il[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "ID", 0, DXGI_FORMAT_R32_UINT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
	g_device->CreateInputLayout(il, 2, colorCode->GetBufferPointer(), colorCode->GetBufferSize(), &layout);
	Pair depthPair, colorPair;
	Expect(MakePair(depthCode->GetBufferPointer(), depthCode->GetBufferSize(), depthPair), "pre-pass hull and domain");
	Expect(MakePair(colorCode->GetBufferPointer(), colorCode->GetBufferSize(), colorPair), "color hull and domain");

	Target world = MakeTarget(DXGI_FORMAT_R32G32B32A32_FLOAT, kW, kH), color = MakeTarget(DXGI_FORMAT_R8G8B8A8_UNORM, kW, kH);
	D3D11_TEXTURE2D_DESC dd{ kW, kH, 1, 1, DXGI_FORMAT_D32_FLOAT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0 };
	ComPtr<ID3D11Texture2D> depthTex;
	ComPtr<ID3D11DepthStencilView> dsv;
	g_device->CreateTexture2D(&dd, nullptr, &depthTex);
	g_device->CreateDepthStencilView(depthTex.Get(), nullptr, &dsv);
	D3D11_DEPTH_STENCIL_DESC ds{};
	ds.DepthEnable = TRUE; ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
	ComPtr<ID3D11DepthStencilState> writeState, equalState;
	g_device->CreateDepthStencilState(&ds, &writeState);
	ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; ds.DepthFunc = D3D11_COMPARISON_EQUAL;
	g_device->CreateDepthStencilState(&ds, &equalState);
	D3D11_RASTERIZER_DESC rd{};
	rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
	ComPtr<ID3D11RasterizerState> raster, cullBack, cullFront;
	g_device->CreateRasterizerState(&rd, &raster);
	rd.CullMode = D3D11_CULL_BACK; g_device->CreateRasterizerState(&rd, &cullBack);
	rd.CullMode = D3D11_CULL_FRONT; g_device->CreateRasterizerState(&rd, &cullFront);
	D3D11_QUERY_DESC qd{ D3D11_QUERY_PIPELINE_STATISTICS, 0 };
	ComPtr<ID3D11Query> stats;
	g_device->CreateQuery(&qd, &stats);

	const auto draw = [&](const Bend& bend, const View& view, ID3D11Buffer* viewCb, ID3D11Buffer* warpCb, ID3D11RasterizerState* rs, bool tessellate) {
		const float zero[4] = {};
		g_ctx->ClearRenderTargetView(world.rtv.Get(), zero);
		const float sky[4] = { 0.45f, 0.62f, 0.85f, 1 };
		g_ctx->ClearRenderTargetView(color.rtv.Get(), sky);
		g_ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
		const D3D11_VIEWPORT vp{ 0, 0, float(kW), float(kH), 0, 0.95f };
		g_ctx->RSSetViewports(1, &vp);
		g_ctx->RSSetState(rs);
		const UINT stride = sizeof(Vertex), offset = 0;
		g_ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
		g_ctx->IASetInputLayout(layout.Get());
		g_ctx->IASetPrimitiveTopology(tessellate ? D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		g_ctx->VSSetConstantBuffers(3, 1, &viewCb);
		ID3D11Buffer* cbs[2] = { viewCb, warpCb };
		g_ctx->HSSetConstantBuffers(12, 2, cbs);
		g_ctx->DSSetConstantBuffers(12, 2, cbs);
		for (int pass = 0; pass < 2; ++pass) {
			ID3D11RenderTargetView* rts[2] = { world.rtv.Get(), color.rtv.Get() };
			g_ctx->OMSetRenderTargets(pass ? 2 : 0, pass ? rts : nullptr, dsv.Get());
			g_ctx->OMSetDepthStencilState(pass ? equalState.Get() : writeState.Get(), 0);
			g_ctx->VSSetShader(pass ? colorVs.Get() : depthVs.Get(), nullptr, 0);
			const Pair& pair = pass ? colorPair : depthPair;
			g_ctx->HSSetShader(tessellate ? pair.hull.Get() : nullptr, nullptr, 0);
			g_ctx->DSSetShader(tessellate ? pair.domain.Get() : nullptr, nullptr, 0);
			g_ctx->PSSetShader(pass ? ps.Get() : nullptr, nullptr, 0);
			g_ctx->Draw(UINT(scene.size()), 0);
		}
		g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
		(void)bend; (void)view;
	};

	const auto preset = [](Mode m) { return PresetFor(m); };
	const auto with = [](Settings s, auto edit) { edit(s); return s; };
	const Vec3 eye{ 0, 0, 64 }, high{ -300, 100, 420 };
	const auto origin = [](Settings& s) { s.useSceneOrigin = true; s.origin[0] = 0; s.origin[1] = 0; s.origin[2] = 64; };
	const std::vector<Bend> bends = {
		{ "identity", Settings{}, eye, 5, 20, false, true },
		{ "planet", preset(Mode::LittlePlanet), eye, 5, 0, true, false },
		{ "planet-high", with(preset(Mode::LittlePlanet), origin), { -300, 100, 1900 }, 65, 0, false, false },
		{ "inception", preset(Mode::Inception), eye, -8, 0, false, false },
		{ "inception-up", preset(Mode::Inception), eye, -50, 30, false, false },
		{ "inception-high", preset(Mode::Inception), high, 10, 0, false, false },
		{ "horizon", preset(Mode::RollingHorizon), eye, 0, 0, false, false },
		{ "horizon-down", with(preset(Mode::RollingHorizon), [](Settings& s) { s.horizonBend = -1.5f; }), high, 10, 30, false, false },
		{ "wave", preset(Mode::WorldWave), high, 8, 25, false, false },
		{ "wave-steep", with(preset(Mode::WorldWave), [](Settings& s) { s.waveHeight = 200; s.waveLength = 600; s.waveRadial = true; }), high, 15, 25, false, false },
		{ "fold", preset(Mode::WorldFold), eye, -10, 70, false, false },
		{ "fold-flip-high", with(preset(Mode::WorldFold), [](Settings& s) { s.foldFlipSide = true; s.foldAngle = 120; }), high, 0, -90, false, false },
		{ "fold-down", with(preset(Mode::WorldFold), [](Settings& s) { s.foldAngle = -60; }), high, 10, 90, false, false },
		{ "fold-hard", with(preset(Mode::WorldFold), [](Settings& s) { s.foldSoftness = 0; s.foldAngle = 90; }), eye, -10, 90, false, false },
		{ "ride-inception", with(preset(Mode::Inception), origin), { 1500, 120, 64 }, 15, 40, true, false },
		{ "ride-fold", with(preset(Mode::WorldFold), origin), { 100, 700, 64 }, 10, 80, true, false },
	};
	const float aspect = float(kW) / kH;
	for (const Bend& bend : bends) {
		const View view = MakeView(bend.camera, bend.pitch, bend.yaw, 73.7f, aspect);
		BendAnchor stands;
		const Vec3 anchor = stands.Update(bend.settings, bend.camera, bend.ride, [](Vec3 c) { return c.z - kEyeHeight; });
		const WarpConstants warp = BuildWarp(bend.settings, bend.camera, anchor, 12.25, bend.ride);
		const NativeView native25 = AsNative(view);
		const auto viewCb = MakeBuffer(native25.data, sizeof(native25.data), D3D11_BIND_CONSTANT_BUFFER);
		const auto warpCb = MakeBuffer(&warp, sizeof(warp), D3D11_BIND_CONSTANT_BUFFER);
		std::vector<float> plain;
		struct Texel { float x, y, z, id; };
		std::vector<Texel> native;
		if (bend.identity) {
			draw(bend, view, viewCb.Get(), warpCb.Get(), cullBack.Get(), false);
			native = ReadTarget<Texel>(world.tex.Get());
			draw(bend, view, viewCb.Get(), warpCb.Get(), cullBack.Get(), true);
			const auto got = ReadTarget<Texel>(world.tex.Get());
			size_t differ = 0;
			for (size_t i = 0; i < got.size(); ++i) differ += got[i].id != native[i].id;
			std::printf("identity: %zu pixels of a different surface than the plain pipeline (back faces culled)\n", differ);
			Expect(differ == 0, "a warming draw shows exactly what the game's own pipeline shows");
			// The debug picture must paint the world position the scene itself wrote there.
			WarpConstants painted = warp;
			painted.viewWidth = float(kW); painted.viewHeight = float(kH);
			const auto paintedCb = MakeBuffer(&painted, sizeof(painted), D3D11_BIND_CONSTANT_BUFFER);
			ID3D11Buffer* cbs[2] = { viewCb.Get(), paintedCb.Get() };
			g_ctx->PSSetConstantBuffers(12, 2, cbs);
			std::swap(ps, picture);
			draw(bend, view, viewCb.Get(), paintedCb.Get(), cullBack.Get(), true);
			std::swap(ps, picture);
			const auto paint = ReadTarget<Texel>(world.tex.Get());
			size_t compared = 0, wrong = 0;
			for (size_t i = 0; i < paint.size(); ++i) {
				if (native[i].id == 0) continue;
				const float at[3] = { native[i].x, native[i].y, native[i].z }, shown[3] = { paint[i].x, paint[i].y, paint[i].z };
				bool clear = true, right = true;
				for (int a = 0; a < 3; ++a) {
					const float cell = at[a] / 128.0f - std::floor(at[a] / 128.0f), wide = at[a] / 1024.0f - std::floor(at[a] / 1024.0f);
					clear = clear && cell > 0.05f && cell < 0.95f;
					right = right && std::fabs(shown[a] - (0.15f + 0.75f * wide)) < 0.002f;
				}
				if (clear) { ++compared; wrong += !right; }
			}
			std::printf("debug picture: %zu pixels compared, %zu show another world position\n", compared, wrong);
			Expect(compared > 10000 && wrong == 0, "the debug picture shows the true world position");
			continue;
		}
		g_ctx->Begin(stats.Get());
		draw(bend, view, viewCb.Get(), warpCb.Get(), raster.Get(), true);
		g_ctx->End(stats.Get());
		D3D11_QUERY_DATA_PIPELINE_STATISTICS ps{};
		while (g_ctx->GetData(stats.Get(), &ps, sizeof(ps), 0) == S_FALSE) Sleep(0);
		const auto got = ReadTarget<Texel>(world.tex.Get());
		if (!images.empty()) WriteBmp(images + "/" + bend.name + ".bmp", ReadTarget<uint32_t>(color.tex.Get()), kW, kH);
		// Lost pixels: the pre-pass wrote them, the EQUAL color pass did not. Seen as holes inside surfaces.
		size_t covered = 0, holes = 0, offHalf = 0, off2 = 0;
		float worst = 0;
		double sum = 0;
		for (UINT y = 1; y + 1 < kH; ++y) for (UINT x = 1; x + 1 < kW; ++x) {
			const Texel& t = got[y * kW + x];
			if (t.id == 0) {
				holes += got[y * kW + x - 1].id != 0 && got[y * kW + x + 1].id != 0 && got[(y - 1) * kW + x].id != 0 && got[(y + 1) * kW + x].id != 0;
				continue;
			}
			++covered;
			const Vec3 p{ t.x, t.y, t.z };
			float px = 0, py = 0;
			if (!ProjectPoint(view, p + WarpDelta(warp, p), px, py)) { ++off2; continue; }
			const float e = std::hypot(px - (x + 0.5f), py - (y + 0.5f));
			sum += e; worst = (std::max)(worst, e);
			offHalf += e > 0.5f; off2 += e > 2.0f;
		}
		std::printf("%-16s covered %6zu holes %4zu  error mean %.3f px, over half a pixel %.3f%%, over two %.3f%%, worst %.2f  patches %llu -> triangles %llu\n",
			bend.name, covered, holes, covered ? sum / covered : 0.0, 100.0 * offHalf / (std::max)(covered, size_t(1)),
			100.0 * off2 / (std::max)(covered, size_t(1)), worst, (unsigned long long)ps.IAPrimitives, (unsigned long long)ps.CInvocations);
		char what[128];
		std::snprintf(what, sizeof(what), "%s: surfaces have no holes", bend.name);
		Expect(covered > kW * kH / 10 && holes == 0, what);
		std::snprintf(what, sizeof(what), "%s: the picture shows what the math says", bend.name);
		Expect(off2 * 200 < covered && offHalf * 20 < covered, what);
	}
	Expect(DrainMessages("bends") == 0, "no debug-layer complaints about the draws");
	g_ctx->ClearState();
}

int main(int argc, char** argv) {
	bool hardware = false;
	std::string images, signatures;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--hardware") hardware = true;
		else if (a == "--images" && i + 1 < argc) images = argv[++i];
		else if (a == "--signatures" && i + 1 < argc) signatures = argv[++i];
		else { std::printf("unknown argument %s\n", argv[i]); return 2; }
	}
	const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	const D3D_DRIVER_TYPE type = hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP;
	if (FAILED(D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_DEBUG, &level, 1, D3D11_SDK_VERSION, &g_device, nullptr, &g_ctx))
		&& FAILED(D3D11CreateDevice(nullptr, type, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &g_device, nullptr, &g_ctx))) {
		std::printf("no D3D11 device\n");
		return 2;
	}
	g_device.As(&g_info);
	std::printf("device: %s, debug layer %s\n", hardware ? "hardware" : "WARP", g_info ? "on" : "off");
	g_hullTemplate = Compile(kWarpHlsl, "WarpHS", "hs_5_0");
	g_domainTemplate = Compile(kWarpHlsl, "WarpDS", "ds_5_0");
	if (!g_hullTemplate || !g_domainTemplate) return 1;
	TestSignatures(signatures);
	TestBends(images);
	std::printf(g_failures ? "%d FAILED\n" : "all passed\n", g_failures);
	return g_failures ? 1 : 0;
}
