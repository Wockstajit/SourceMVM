#include "stdafx.h"

#include "ReShadeAdvancedfx.h"

#include "AfxShaders.h"
#include "Filmmaker/Debug/GpuPassProfiler.h"
#include "Filmmaker/Render/PostPassShared.h"

#include "../Shaders/build/afx_drawtexture_vs_5_0.h"
#include "../Shaders/build/afx_blit_ps_5_0.h"

#include <Windows.h>
#include <d3d11.h>
#include <atomic>

#define _XM_NO_INTRINSICS_
#include <DirectXMath.h>

CReShadeAdvancedfx g_ReShadeAdvancedfx;
CReShadeScenePass g_ReShadeScenePass;

namespace {

typedef bool (*MvmReShadeRenderEffects_t)(void* colorTexture, void* depthTexture);

// No loader reference of ours, even for one call (UiInputGate.cpp has the crash that taught this),
// so the lookup and the call both run under the SEH guard: a free in between reads as "not loaded".
// -1 not loaded, 0 loaded but the effects did not run, 1 loaded and, when asked to call, they ran.
int CallRenderEffects(HMODULE addon, void* color, void* depth, bool call) {
	__try {
		auto fn = (MvmReShadeRenderEffects_t)GetProcAddress(addon, "MvmReShadeRenderEffects");
		if (!fn) return -1;
		return !call || fn(color, depth) ? 1 : 0;
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		return -1;
	}
}

HMODULE LookUpAddon() {
	HMODULE m = nullptr;
	return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, L"mvm_reshade_state.addon64", &m) ? m : nullptr;
}

// ReShade loads as a proxy d3d11/dxgi or ReShade64 DLL; once seen it stays loaded, and when absent
// re-probing every 2 s avoids 3-4x/frame PEB loader-lock walks while still detecting late loads.
std::atomic<int> g_reshadeLoadedCache{ -1 }; // -1 unknown, 0 absent, 1 loaded
std::atomic<ULONGLONG> g_reshadeLoadedProbeMs{ 0 };

std::atomic<int> g_addonConnectedCache{ -1 }; // -1 unknown, 0 absent, 1 connected
std::atomic<ULONGLONG> g_addonConnectedProbeMs{ 0 };

} // namespace

bool CReShadeAdvancedfx::IsConnected() {
	const ULONGLONG now = GetTickCount64();
	const int cached = g_addonConnectedCache.load(std::memory_order_acquire);
	const ULONGLONG last = g_addonConnectedProbeMs.load(std::memory_order_relaxed);
	if (cached == 0 && now - last < 2000) return false;
	if (cached == 1 && now - last < 250) return true;
	const HMODULE addon = LookUpAddon();
	const bool connected = addon && CallRenderEffects(addon, nullptr, nullptr, false) > 0;
	g_addonConnectedProbeMs.store(now, std::memory_order_relaxed);
	g_addonConnectedCache.store(connected ? 1 : 0, std::memory_order_release);
	return connected;
}

bool CReShadeAdvancedfx::IsReShadeLoaded() {
	const int cached = g_reshadeLoadedCache.load(std::memory_order_acquire);
	if (cached == 1) return true;
	const ULONGLONG now = GetTickCount64();
	if (cached == 0 && now - g_reshadeLoadedProbeMs.load(std::memory_order_relaxed) < 2000)
		return false;
	// It loads as a proxy d3d11.dll or dxgi.dll, so only its export tells it apart from the real one.
	const wchar_t* const candidates[] = { L"d3d11.dll", L"dxgi.dll", L"ReShade64.dll" };
	bool found = false;
	for (const wchar_t* name : candidates) {
		if (HMODULE m = GetModuleHandleW(name)) {
			if (GetProcAddress(m, "ReShadeRegisterAddon")) { found = true; break; }
		}
	}
	g_reshadeLoadedProbeMs.store(now, std::memory_order_relaxed);
	g_reshadeLoadedCache.store(found ? 1 : 0, std::memory_order_release);
	return found;
}

bool CReShadeAdvancedfx::AdvancedfxRenderEffects(void* pRenderTargetView, void* pDepthTextureResource) {
	const HMODULE addon = LookUpAddon();
	const int rc = addon ? CallRenderEffects(addon, pRenderTargetView, pDepthTextureResource, true) : -1;
	if (rc < 0) {
		g_addonConnectedProbeMs.store(GetTickCount64(), std::memory_order_relaxed);
		g_addonConnectedCache.store(0, std::memory_order_release);
	}
	return rc > 0;
}

// ---- the scene pass ------------------------------------------------------------------------------
namespace {

// The 52-byte vertex afx_drawtexture_vs_5_0 expects; only POSITION (NDC) and TEXCOORD0.xy are read.
struct Vertex {
	float x, y, z;
	DWORD diffuse;
	float t0u, t0v, t0w;
	float t1u, t1v, t1w;
	float t2u, t2v, t2w;
};

struct VsConstants {
	DirectX::XMFLOAT4X4 matrix;
	DirectX::XMFLOAT4 plane0;
	DirectX::XMFLOAT4 planeN;
	DirectX::XMFLOAT4 screenInfo;
};

const Vertex c_Quad[4] = {
	{ -1.0f,  1.0f, 0.0f, 0xffffffff, 0.0f, 0.0f, 0.0f, 0,0,0, 0,0,0 },
	{  1.0f,  1.0f, 0.0f, 0xffffffff, 1.0f, 0.0f, 0.0f, 0,0,0, 0,0,0 },
	{ -1.0f, -1.0f, 0.0f, 0xffffffff, 0.0f, 1.0f, 0.0f, 0,0,0, 0,0,0 },
	{  1.0f, -1.0f, 0.0f, 0xffffffff, 1.0f, 1.0f, 0.0f, 0,0,0, 0,0,0 },
};

DXGI_FORMAT TypedFromTypeless(DXGI_FORMAT f) {
	switch (f) {
	case DXGI_FORMAT_R8G8B8A8_TYPELESS:    return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DXGI_FORMAT_B8G8R8A8_TYPELESS:    return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DXGI_FORMAT_B8G8R8X8_TYPELESS:    return DXGI_FORMAT_B8G8R8X8_UNORM;
	case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
	case DXGI_FORMAT_R16G16B16A16_TYPELESS:return DXGI_FORMAT_R16G16B16A16_FLOAT;
	default:                               return f;
	}
}

template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

} // namespace

CReShadeScenePass::~CReShadeScenePass() { EndDevice(); }

bool CReShadeScenePass::Ready() const {
	return m_Device && m_DeferredContext && m_VertexShader && m_PixelShader && m_InputLayout && m_VertexBuffer
		&& m_VsConstantBuffer && m_SamplerState && m_RasterizerState && m_DepthStencilState && m_BlendState;
}

void CReShadeScenePass::BeginDevice(ID3D11Device* device) {
	EndDevice();
	if (!device) return;
	device->AddRef();
	m_Device = device;
	m_Device->CreateDeferredContext(0, &m_DeferredContext);

	size_t size = 0;
	if (void* so = LoadFromAcsShaderFileInMemory(L"afx_drawtexture_vs_5_0.acs", ShaderCombo_afx_drawtexture_vs_5_0::GetCombo(), size)) {
		m_Device->CreateVertexShader(so, size, NULL, &m_VertexShader);
		const D3D11_INPUT_ELEMENT_DESC inputDesc[5] = {
			{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0},
			{"COLOR",    0, DXGI_FORMAT_B8G8R8A8_UNORM,  0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
			{"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
			{"TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
			{"TEXCOORD", 2, DXGI_FORMAT_R32G32B32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
		};
		m_Device->CreateInputLayout(inputDesc, 5, so, size, &m_InputLayout);
		free(so);
	}
	if (void* so = LoadFromAcsShaderFileInMemory(L"afx_blit_ps_5_0.acs", ShaderCombo_afx_blit_ps_5_0::GetCombo(), size)) {
		m_Device->CreatePixelShader(so, size, NULL, &m_PixelShader);
		free(so);
	}
	{
		D3D11_BUFFER_DESC bd = {};
		bd.ByteWidth = sizeof(c_Quad);
		bd.Usage = D3D11_USAGE_IMMUTABLE;
		bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA srd = {};
		srd.pSysMem = c_Quad;
		m_Device->CreateBuffer(&bd, &srd, &m_VertexBuffer);
	}
	{
		VsConstants cb = {};
		cb.matrix = DirectX::XMFLOAT4X4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
		D3D11_BUFFER_DESC bd = {};
		bd.ByteWidth = sizeof(cb);
		bd.Usage = D3D11_USAGE_IMMUTABLE;
		bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		D3D11_SUBRESOURCE_DATA srd = {};
		srd.pSysMem = &cb;
		m_Device->CreateBuffer(&bd, &srd, &m_VsConstantBuffer);
	}
	{
		D3D11_SAMPLER_DESC sd = {};
		sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; // same size both ways: every pixel maps to itself
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sd.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
		sd.MaxLOD = D3D11_FLOAT32_MAX;
		m_Device->CreateSamplerState(&sd, &m_SamplerState);
	}
	{
		D3D11_RASTERIZER_DESC rd = {};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;
		m_Device->CreateRasterizerState(&rd, &m_RasterizerState);
	}
	{
		D3D11_DEPTH_STENCIL_DESC dd = {};
		dd.DepthEnable = FALSE;
		dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
		m_Device->CreateDepthStencilState(&dd, &m_DepthStencilState);
	}
	{
		D3D11_BLEND_DESC bd = {};
		bd.RenderTarget[0].BlendEnable = FALSE;
		bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		m_Device->CreateBlendState(&bd, &m_BlendState);
	}
}

void CReShadeScenePass::ReleaseCopy() {
	// Shared single-sample scratch texture is owned and idle-evicted by PostPassShared.
}

void CReShadeScenePass::EndDevice() {
	ReleaseCopy();
	SafeRelease(m_BlendState);
	SafeRelease(m_DepthStencilState);
	SafeRelease(m_RasterizerState);
	SafeRelease(m_SamplerState);
	SafeRelease(m_VsConstantBuffer);
	SafeRelease(m_VertexBuffer);
	SafeRelease(m_InputLayout);
	SafeRelease(m_PixelShader);
	SafeRelease(m_VertexShader);
	SafeRelease(m_DeferredContext);
	SafeRelease(m_Device);
}

bool CReShadeScenePass::Apply(ID3D11DeviceContext* pImmediateContext, ID3D11RenderTargetView* pTarget, ID3D11Resource* pDepth) {
	if (!Ready() || !pImmediateContext || !pTarget) return false;
	ID3D11Texture2D* pScene = nullptr;
	D3D11_TEXTURE2D_DESC sceneDesc = {};
	DXGI_FORMAT viewFormat = DXGI_FORMAT_UNKNOWN;
	if (!Filmmaker::PostPassShared::ResolveTargetInfo(pTarget, &pScene, sceneDesc, viewFormat) || !pScene)
		return false;
	const bool ran = Apply(pImmediateContext, pTarget, pScene, sceneDesc, viewFormat, pDepth);
	pScene->Release();
	return ran;
}

bool CReShadeScenePass::Apply(ID3D11DeviceContext* pImmediateContext, ID3D11RenderTargetView* pTarget,
	ID3D11Texture2D* pScene, const D3D11_TEXTURE2D_DESC& sceneDesc, DXGI_FORMAT viewFormat,
	ID3D11Resource* pDepth) {
	if (!Ready() || !pImmediateContext || !pTarget || !pScene) return false;
	if (viewFormat == DXGI_FORMAT_UNKNOWN) viewFormat = TypedFromTypeless(sceneDesc.Format);

	// 1. Copy/resolve the finished scene into the shared single-sample typeless scratch texture
	// directly on the immediate context (CopyResource/ResolveSubresource do not alter pipeline state,
	// avoiding a redundant deferred CommandList + ExecuteCommandList(..., TRUE) round-trip).
	Filmmaker::PostPassShared::ColorCopyView copy{};
	if (!Filmmaker::PostPassShared::AcquireColorCopyFromTexture(
			m_Device, pImmediateContext, pScene, sceneDesc, viewFormat, copy))
		return false;

	// 2. ReShade on the copy. It saves and restores the immediate context's state around this and
	// mutates copy.tex in place, so invalidate the shared scene-colour snapshot immediately.
	// No runtime yet, or it was just destroyed: the scene is left as it is, and this frame reports
	// that the recorder is getting it without the effects.
	Filmmaker::PostPassShared::InvalidateSceneColor();
	if (!g_ReShadeAdvancedfx.AdvancedfxRenderEffects(copy.tex, pDepth))
		return false;

	// 3. The graded copy back over the scene.
	ID3D11RenderTargetView* rtvs[1] = { pTarget };
	m_DeferredContext->OMSetRenderTargets(1, rtvs, nullptr);
	D3D11_VIEWPORT vp = {};
	vp.Width = (float)sceneDesc.Width;
	vp.Height = (float)sceneDesc.Height;
	vp.MaxDepth = 1.0f;
	m_DeferredContext->RSSetViewports(1, &vp);
	m_DeferredContext->IASetInputLayout(m_InputLayout);
	UINT stride = sizeof(Vertex), offset = 0;
	m_DeferredContext->IASetVertexBuffers(0, 1, &m_VertexBuffer, &stride, &offset);
	m_DeferredContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
	m_DeferredContext->VSSetShader(m_VertexShader, nullptr, 0);
	m_DeferredContext->VSSetConstantBuffers(0, 1, &m_VsConstantBuffer);
	m_DeferredContext->PSSetShader(m_PixelShader, nullptr, 0);
	m_DeferredContext->PSSetShaderResources(0, 1, &copy.srv);
	m_DeferredContext->PSSetSamplers(0, 1, &m_SamplerState);
	m_DeferredContext->RSSetState(m_RasterizerState);
	m_DeferredContext->OMSetDepthStencilState(m_DepthStencilState, 0);
	const float blendFactor[4] = { 0, 0, 0, 0 };
	m_DeferredContext->OMSetBlendState(m_BlendState, blendFactor, 0xffffffff);
	m_DeferredContext->Draw(4, 0);
	ID3D11CommandList* pList = nullptr;
	m_DeferredContext->FinishCommandList(FALSE, &pList);
	if (pList) {
		GPU_PASS_SCOPE(pImmediateContext, "reshade");
		pImmediateContext->ExecuteCommandList(pList, TRUE);
		pList->Release();
		return true;
	}
	return false;
}
