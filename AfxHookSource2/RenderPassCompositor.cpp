#include "stdafx.h"
#include "Filmmaker/Debug/GpuPassProfiler.h"

#include "RenderPassCompositor.h"

#include "AfxShaders.h"
#include "Filmmaker/Debug/MvmDebugLog.h"
#include "Filmmaker/Render/RenderPlayerMatte.h"

#include "../Shaders/build/afx_drawtexture_vs_5_0.h"
#include "../Shaders/build/afx_depthms_ps_5_0.h"
#include "../Shaders/build/afx_render_pass_ps_5_0.h"

#define _XM_NO_INTRINSICS_
#include <DirectXMath.h>

#include <atomic>
#include <cstdlib>
#include <cstring>

using Filmmaker::MvmDebugLog_Active;
using Filmmaker::MvmDebugLog_LinefAlways;

namespace AfxRenderPass {
namespace {

struct Vertex {
	float x, y, z;
	DWORD diffuse;
	float t0u, t0v, t0w;
	float t1u, t1v, t1w;
	float t2u, t2v, t2w;
};

const Vertex c_Quad[4] = {
	{ -1.0f,  1.0f, 0.0f, 0xffffffff, 0.0f, 0.0f, 0.0f, 0,0,0, 0,0,0 },
	{  1.0f,  1.0f, 0.0f, 0xffffffff, 1.0f, 0.0f, 0.0f, 0,0,0, 0,0,0 },
	{ -1.0f, -1.0f, 0.0f, 0xffffffff, 0.0f, 1.0f, 0.0f, 0,0,0, 0,0,0 },
	{  1.0f, -1.0f, 0.0f, 0xffffffff, 1.0f, 1.0f, 0.0f, 0,0,0, 0,0,0 },
};

struct VS_CONSTANT_BUFFER {
	DirectX::XMFLOAT4X4 matrix;
	DirectX::XMFLOAT4 plane0;
	DirectX::XMFLOAT4 planeN;
	DirectX::XMFLOAT4 screenInfo;
};

struct PS_CONSTANT_BUFFER {
	int modeMask[4];
	float keyIn[4];
	float keyOut[4];
	float nearFar[4];
	float camera[4];
	float depthRange[4];
	float forward[4];
	float right[4];
	float up[4];
	float invViewProj[16];
	float texel[4];
	float diff[4];
};

struct PS_PLAYER_MATTE_BUFFER {
	int pmCounts[4];           // hasTarget, targetBoneCount, otherCount, highlightOn
	float pmTargetBounds[4];
	float pmTargetCapsule[4];
	float pmHighlight[4];
	float pmHighlightTint[4];
	float pmTargetBones[16][4];
	float pmOtherCapsules[16][4];
};

DXGI_FORMAT TypedFromTypeless(DXGI_FORMAT f) {
	switch (f) {
	case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DXGI_FORMAT_B8G8R8X8_TYPELESS: return DXGI_FORMAT_B8G8R8X8_UNORM;
	case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
	case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
	default: return f;
	}
}

DXGI_FORMAT DepthTypeless(DXGI_FORMAT f) {
	switch (f) {
	case DXGI_FORMAT_D24_UNORM_S8_UINT:
	case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24G8_TYPELESS;
	case DXGI_FORMAT_D32_FLOAT:
	case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_TYPELESS;
	case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
	case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32G8X24_TYPELESS;
	case DXGI_FORMAT_D16_UNORM:
	case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_TYPELESS;
	default: return DXGI_FORMAT_UNKNOWN;
	}
}

DXGI_FORMAT DepthSrvFormat(DXGI_FORMAT f) {
	switch (DepthTypeless(f)) {
	case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
	case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
	case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
	case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_UNORM;
	default: return DXGI_FORMAT_UNKNOWN;
	}
}

template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

// One texture we own, with whichever views it needs.
struct Surface {
	ID3D11Texture2D* tex = nullptr;
	ID3D11ShaderResourceView* srv = nullptr;
	ID3D11RenderTargetView* rtv = nullptr;
	UINT w = 0, h = 0;
	DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;

	void Release() { SafeRelease(rtv); SafeRelease(srv); SafeRelease(tex); w = h = 0; fmt = DXGI_FORMAT_UNKNOWN; }

	// `texFormat` is the storage format, `viewFormat` the SRV/RTV format (typed).
	bool Ensure(ID3D11Device* dev, UINT width, UINT height, DXGI_FORMAT texFormat, DXGI_FORMAT viewFormat, bool renderTarget) {
		if (tex && w == width && h == height && fmt == texFormat) return true;
		Release();
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = width; td.Height = height; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = texFormat; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (renderTarget ? D3D11_BIND_RENDER_TARGET : 0);
		if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || !tex) { Release(); return false; }
		D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
		sd.Format = viewFormat; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
		if (FAILED(dev->CreateShaderResourceView(tex, &sd, &srv)) || !srv) { Release(); return false; }
		if (renderTarget) {
			D3D11_RENDER_TARGET_VIEW_DESC rd = {};
			rd.Format = viewFormat; rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			if (FAILED(dev->CreateRenderTargetView(tex, &rd, &rtv)) || !rtv) { Release(); return false; }
		}
		w = width; h = height; fmt = texFormat;
		return true;
	}
};

// Raw depth as a plain Texture2D<float>: MSAA depth is reduced to sample 0 by afx_depthms into an
// R32F target; single-sample depth is copied into a typeless twin that has a shader view.
struct DepthSurface {
	Surface extracted; // R32F render target (MSAA source)
	Surface copied;    // typeless copy (single-sample source)
	ID3D11ShaderResourceView* srv = nullptr; // whichever one holds the current frame (borrowed)
	void Release() { extracted.Release(); copied.Release(); srv = nullptr; }
};

// 1-entry cached MSAA depth SRV (Guardrail #7): avoids CreateShaderResourceView/Release per pass
// while guaranteeing immediate eviction on texture ptr/desc change, resize, EndDevice, or any
// render that does not touch MSAA depth (zero idle-frame pinning of CS2 depth targets).
struct MsaaDepthSrvCache {
	ID3D11Texture2D* texPtr = nullptr; // non-owning identity check
	UINT w = 0, h = 0, samples = 0;
	DXGI_FORMAT srvFmt = DXGI_FORMAT_UNKNOWN;
	ID3D11ShaderResourceView* srv = nullptr;

	void Evict() {
		SafeRelease(srv);
		texPtr = nullptr;
		w = h = samples = 0;
		srvFmt = DXGI_FORMAT_UNKNOWN;
	}

	ID3D11ShaderResourceView* GetOrCreate(ID3D11Device* dev, ID3D11Texture2D* tex,
		const D3D11_TEXTURE2D_DESC& d, DXGI_FORMAT fmt) {
		if (srv && texPtr == tex && w == d.Width && h == d.Height
			&& samples == d.SampleDesc.Count && srvFmt == fmt)
			return srv;
		Evict();
		D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
		sd.Format = fmt;
		sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
		if (FAILED(dev->CreateShaderResourceView(tex, &sd, &srv)) || !srv) {
			Evict();
			return nullptr;
		}
		texPtr = tex;
		w = d.Width;
		h = d.Height;
		samples = d.SampleDesc.Count;
		srvFmt = fmt;
		return srv;
	}
};

// Per-render-epoch cache of resolved colour, extracted depth, and face normals so multipass
// renders (e.g. NoGun feeding Key + Matte + Depth + Normal) resolve/extract once instead of 4x.
// Always invalidated at DropCleanColor(), NoteRenderEnded(), ReleaseTransientSurfaces(),
// EndDevice(), and whenever ComposeInto() draws in-place over a live target.
struct RenderEpochCache {
	ID3D11Texture2D* colorSrc = nullptr;
	UINT colorW = 0, colorH = 0;
	DXGI_FORMAT colorFmt = DXGI_FORMAT_UNKNOWN;

	ID3D11Texture2D* colorWideSrc = nullptr;
	UINT colorWideW = 0, colorWideH = 0;
	DXGI_FORMAT colorWideFmt = DXGI_FORMAT_UNKNOWN;

	ID3D11Texture2D* refColorSrc = nullptr;
	UINT refColorW = 0, refColorH = 0;
	DXGI_FORMAT refColorFmt = DXGI_FORMAT_UNKNOWN;

	ID3D11DepthStencilView* depthDsv = nullptr;
	bool depthReversed = false;

	ID3D11DepthStencilView* refDepthDsv = nullptr;
	bool refDepthReversed = false;

	ID3D11ShaderResourceView* faceNormalDepthSrv = nullptr;
	UINT faceNormalW = 0, faceNormalH = 0;
	bool faceNormalReversed = false;
	float faceNormalKey[30] = {};

	void Reset() {
		colorSrc = nullptr; colorW = colorH = 0; colorFmt = DXGI_FORMAT_UNKNOWN;
		colorWideSrc = nullptr; colorWideW = colorWideH = 0; colorWideFmt = DXGI_FORMAT_UNKNOWN;
		refColorSrc = nullptr; refColorW = refColorH = 0; refColorFmt = DXGI_FORMAT_UNKNOWN;
		depthDsv = nullptr; depthReversed = false;
		refDepthDsv = nullptr; refDepthReversed = false;
		faceNormalDepthSrv = nullptr; faceNormalW = faceNormalH = 0; faceNormalReversed = false;
	}
};

class Compositor {
public:
	void BeginDevice(ID3D11Device* device) {
		EndDevice();
		if (!device) return;
		device->AddRef();
		m_Device = device;
		m_PipelineAttempted = false;
		MvmDebugLog_LinefAlways("render.pass.compositor", "BeginDevice device=%p (lazy init)", (void*)device);
	}

	void ReleaseTransientSurfaces() {
		m_Color.Release(); m_ColorWide.Release(); m_Depth.Release();
		m_RefColor.Release(); m_RefDepth.Release(); m_Out.Release();
		m_FaceNormals.Release(); m_WorldDepth.Release();
		SafeRelease(m_Clean);
		m_MsaaDepthCache.Evict();
		m_Epoch.Reset();
		m_RefValid = false; m_WorldRefValid = false; m_CleanValid = false;
		m_UsedMsaaDepthThisRender = false;
		m_IdleRenders = 0;
		m_HasTransientSurfaces = false;
	}

	void EndDevice() {
		ReleaseTransientSurfaces();
		SafeRelease(m_Bs); SafeRelease(m_Ds); SafeRelease(m_Rs);
		SafeRelease(m_PlayerMatteCb); SafeRelease(m_PsCb); SafeRelease(m_VsCb); SafeRelease(m_Vb); SafeRelease(m_Layout);
		SafeRelease(m_PsPass); SafeRelease(m_PsDepthMs); SafeRelease(m_Vs);
		SafeRelease(m_Ctx); SafeRelease(m_Device);
		m_PipelineAttempted = false;
	}

	bool Ready() const {
		return m_Device && m_Ctx && m_Vs && m_Layout && m_PsDepthMs && m_PsPass && m_Vb && m_VsCb && m_PsCb && m_PlayerMatteCb && m_Rs && m_Ds && m_Bs;
	}

	// A plain copy of the scene target, MSAA and format as they are: the compositor's own capture
	// resolves it later exactly like the live target.
	bool KeepCleanColor(ID3D11DeviceContext* immediate, ID3D11Texture2D* color) {
		m_CleanValid = false;
		if (!m_Device || !immediate || !color) return Fail("clean colour: not ready");
		m_IdleRenders = 0;
		m_HasTransientSurfaces = true;
		D3D11_TEXTURE2D_DESC d;
		color->GetDesc(&d);
		if (m_Clean) {
			D3D11_TEXTURE2D_DESC c;
			m_Clean->GetDesc(&c);
			if (c.Width != d.Width || c.Height != d.Height || c.Format != d.Format || c.MipLevels != d.MipLevels
				|| c.SampleDesc.Count != d.SampleDesc.Count || c.SampleDesc.Quality != d.SampleDesc.Quality)
				SafeRelease(m_Clean);
		}
		if (!m_Clean) {
			D3D11_TEXTURE2D_DESC c = d;
			c.Usage = D3D11_USAGE_DEFAULT;
			c.BindFlags = d.BindFlags & (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
			c.CPUAccessFlags = 0;
			c.MiscFlags = 0;
			if (FAILED(m_Device->CreateTexture2D(&c, nullptr, &m_Clean)) || !m_Clean) {
				SafeRelease(m_Clean);
				return Fail("clean colour: surface");
			}
		}
		immediate->CopyResource(m_Clean, color);
		if (m_Epoch.colorSrc == m_Clean) m_Epoch.colorSrc = nullptr;
		if (m_Epoch.colorWideSrc == m_Clean) m_Epoch.colorWideSrc = nullptr;
		if (m_Epoch.refColorSrc == m_Clean) m_Epoch.refColorSrc = nullptr;
		m_CleanValid = true;
		return true;
	}

	ID3D11Texture2D* CleanColor(ID3D11Texture2D* color) const { return m_CleanValid && m_Clean ? m_Clean : color; }
	void DropCleanColor() {
		m_CleanValid = false;
		m_Epoch.Reset();
		// Guardrail #7: evict the cached MSAA depth SRV immediately on any render that did not
		// use MSAA depth so CS2 depth buffers are never pinned while idle or across mode switches.
		if (!m_UsedMsaaDepthThisRender && m_MsaaDepthCache.srv)
			m_MsaaDepthCache.Evict();
		m_UsedMsaaDepthThisRender = false;
	}

	bool StoreReference(ID3D11DeviceContext* immediate, ID3D11Texture2D* color, ID3D11DepthStencilView* depth) {
		m_RefValid = false;
		m_Epoch.refColorSrc = nullptr;
		m_Epoch.refDepthDsv = nullptr;
		if (m_Epoch.faceNormalDepthSrv == m_RefDepth.srv) m_Epoch.faceNormalDepthSrv = nullptr;
		if (!EnsurePipeline() || !immediate || !color || !depth) return Fail("reference: not ready");
		m_IdleRenders = 0;
		m_HasTransientSurfaces = true;
		// The depth reduction needs the depth direction: the last frame's (it never changes mid-take).
		PS_CONSTANT_BUFFER cb = {};
		cb.camera[3] = m_Reversed ? 1.0f : 0.0f;
		m_Ctx->UpdateSubresource(m_PsCb, 0, nullptr, &cb, 0, 0);
		D3D11_TEXTURE2D_DESC cd;
		color->GetDesc(&cd);
		if (!CaptureColor(color, m_RefColor) || !CaptureDepth(depth, m_RefDepth)) { Discard(); return false; }
		if (!Submit(immediate)) return Fail("reference: submit");
		m_RefValid = true;
		m_Epoch.refColorSrc = color;
		m_Epoch.refColorW = cd.Width;
		m_Epoch.refColorH = cd.Height;
		m_Epoch.refColorFmt = cd.Format;
		m_Epoch.refDepthDsv = depth;
		m_Epoch.refDepthReversed = m_Reversed;
		return true;
	}

	// `target` null: into the owned RGBA8 output (returned). Otherwise drawn straight over it.
	ID3D11Texture2D* Compose(ID3D11DeviceContext* immediate, ID3D11Texture2D* color, ID3D11DepthStencilView* depth, const ComposeParams& p,
		ID3D11RenderTargetView* target = nullptr) {
		if (!EnsurePipeline() || !immediate || !color) { Fail("compose: not ready"); return nullptr; }
		m_IdleRenders = 0;
		m_HasTransientSurfaces = true;
		// The players mask keys the sky by depth; the live gun mask (4) is the viewmodel depth band;
		// the green-screen sky (5) finds the sky by depth too.
		const bool needDepth = p.mode != 0 || p.mask == 1 || p.mask == 4 || p.mask == 5 || p.mask == 6;
		const bool needRef = p.mask == 2;
		if (needRef && !m_RefValid) { Fail("compose: gun pass without a Main reference this frame"); return nullptr; }
		const bool singlePlayer = p.mask == 6;
		const bool worldRef = (p.mask == 1 || singlePlayer) && p.worldRef && m_WorldRefValid;
		if (p.mask == 1 && p.worldRef && !m_WorldRefValid) Fail("compose: players pass without a World Only reference, colour key only");
		const int effectiveMask = singlePlayer ? 6 : (worldRef ? 3 : p.mask);
		// Depth, Normal, Alpha Matte and Raw Depth do not sample colorTex unless chroma-keying.
		const bool needColor = (p.mode == 0 || p.mode == 3 || p.mode == 5 || effectiveMask == 1);
		// GunDiff (mask == 2) reads refDepthTex exclusively, never this render's own depthTex.
		const bool needOwnDepth = needDepth && !needRef;
		// Constants first: the MSAA depth reduction reads the depth direction from them.
		D3D11_TEXTURE2D_DESC cd;
		color->GetDesc(&cd);
		const bool isWideColor = TypedFromTypeless(cd.Format) == DXGI_FORMAT_R16G16B16A16_FLOAT;
		Surface& colorCopy = isWideColor ? m_ColorWide : m_Color;
		PS_CONSTANT_BUFFER cb = {};
		cb.modeMask[0] = p.mode;
		cb.modeMask[1] = effectiveMask;
		cb.modeMask[2] = p.keySky ? 1 : 0;
		cb.modeMask[3] = worldRef ? 1 : 0;
		for (int k = 0; k < 4; ++k) cb.keyIn[k] = p.keyIn[k];
		cb.keyOut[0] = p.keyOut[0]; cb.keyOut[1] = p.keyOut[1]; cb.keyOut[2] = p.keyOut[2]; cb.keyOut[3] = 1.0f;
		cb.nearFar[0] = p.nearUnits; cb.nearFar[1] = p.farUnits; cb.nearFar[2] = p.skyCutoff;
		for (int k = 0; k < 3; ++k) {
			cb.camera[k] = p.camera[k]; cb.forward[k] = p.forward[k]; cb.right[k] = p.right[k]; cb.up[k] = p.up[k];
		}
		cb.camera[3] = p.reversedDepth ? 1.0f : 0.0f;
		cb.depthRange[0] = p.depthMin; cb.depthRange[1] = p.depthMax;
		for (int k = 0; k < 16; ++k) cb.invViewProj[k] = p.invViewProj[k];
		cb.texel[0] = 1.0f / (float)cd.Width; cb.texel[1] = 1.0f / (float)cd.Height;
		cb.texel[2] = (float)cd.Width; cb.texel[3] = (float)cd.Height;
		cb.diff[0] = p.diffLo; cb.diff[1] = p.diffHi;
		// Drawn straight into an sRGB view (the live game view): the colour read from it is already
		// encoded, so write it linear and let the view encode it once, not twice (pale live plates).
		if (target) {
			D3D11_RENDER_TARGET_VIEW_DESC rd;
			target->GetDesc(&rd);
			cb.diff[2] = (rd.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || rd.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
				|| rd.Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB) ? 1.0f : 0.0f;
		}
		m_Ctx->UpdateSubresource(m_PsCb, 0, nullptr, &cb, 0, 0);
		if (singlePlayer || p.mode == 5) {
			const auto pm = Filmmaker::RenderPlayerMatte_Snapshot();
			PS_PLAYER_MATTE_BUFFER pmCb = {};
			pmCb.pmCounts[0] = pm.hasTarget ? 1 : 0;
			pmCb.pmCounts[1] = pm.targetBoneCount;
			pmCb.pmCounts[2] = pm.otherCount;
			pmCb.pmCounts[3] = pm.highlight.enabled ? 1 : 0;
			for (int k = 0; k < 4; ++k) {
				pmCb.pmTargetBounds[k] = pm.targetBoundsCenter[k];
				pmCb.pmTargetCapsule[k] = pm.targetCapsule[k];
			}
			pmCb.pmHighlight[0] = pm.highlight.dimWorld;
			pmCb.pmHighlight[1] = pm.highlight.desaturateWorld;
			pmCb.pmHighlight[2] = pm.highlight.outlineStrength;
			pmCb.pmHighlightTint[0] = pm.highlight.tint[0];
			pmCb.pmHighlightTint[1] = pm.highlight.tint[1];
			pmCb.pmHighlightTint[2] = pm.highlight.tint[2];
			pmCb.pmHighlightTint[3] = 1.0f;
			for (int i = 0; i < 16; ++i) {
				for (int k = 0; k < 4; ++k) {
					pmCb.pmTargetBones[i][k] = pm.targetBones[i][k];
					pmCb.pmOtherCapsules[i][k] = pm.otherCapsules[i][k];
				}
			}
			m_Ctx->UpdateSubresource(m_PlayerMatteCb, 0, nullptr, &pmCb, 0, 0);
		}
		m_Reversed = p.reversedDepth;

		ID3D11ShaderResourceView* colorSrv = nullptr;
		if (needColor) {
			if (m_RefValid && m_Epoch.refColorSrc == color && m_RefColor.srv
				&& m_Epoch.refColorW == cd.Width && m_Epoch.refColorH == cd.Height && m_Epoch.refColorFmt == cd.Format) {
				colorSrv = m_RefColor.srv;
			} else if (!isWideColor && m_Epoch.colorSrc == color && m_Color.srv
				&& m_Epoch.colorW == cd.Width && m_Epoch.colorH == cd.Height && m_Epoch.colorFmt == cd.Format) {
				colorSrv = m_Color.srv;
			} else if (isWideColor && m_Epoch.colorWideSrc == color && m_ColorWide.srv
				&& m_Epoch.colorWideW == cd.Width && m_Epoch.colorWideH == cd.Height && m_Epoch.colorWideFmt == cd.Format) {
				colorSrv = m_ColorWide.srv;
			} else {
				if (!CaptureColor(color, colorCopy)) { Discard(); return nullptr; }
				colorSrv = colorCopy.srv;
				if (isWideColor) {
					m_Epoch.colorWideSrc = color; m_Epoch.colorWideW = cd.Width;
					m_Epoch.colorWideH = cd.Height; m_Epoch.colorWideFmt = cd.Format;
				} else {
					m_Epoch.colorSrc = color; m_Epoch.colorW = cd.Width;
					m_Epoch.colorH = cd.Height; m_Epoch.colorFmt = cd.Format;
				}
			}
		}

		ID3D11ShaderResourceView* depthSrv = nullptr;
		if (needOwnDepth) {
			if (!depth) { Discard(); Fail("compose: no depth"); return nullptr; }
			if (m_Epoch.depthDsv == depth && m_Epoch.depthReversed == p.reversedDepth && m_Depth.srv) {
				depthSrv = m_Depth.srv;
			} else if (m_RefValid && m_Epoch.refDepthDsv == depth && m_Epoch.refDepthReversed == p.reversedDepth && m_RefDepth.srv) {
				depthSrv = m_RefDepth.srv;
			} else {
				if (!CaptureDepth(depth, m_Depth)) { Discard(); Fail("compose: no depth"); return nullptr; }
				depthSrv = m_Depth.srv;
				m_Epoch.depthDsv = depth;
				m_Epoch.depthReversed = p.reversedDepth;
			}
		}

		if (!target && !m_Out.Ensure(m_Device, cd.Width, cd.Height, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, true)) {
			Discard(); Fail("compose: output"); return nullptr;
		}

		// Two-pass normal smoothing: precompute face normals once per pixel into an FP16 surface
		// (mode 7) so mode 2 runs 5 + <=25 taps instead of 150 taps + 150 unprojections per pixel.
		ID3D11ShaderResourceView* faceNormalSrv = nullptr;
		if (p.mode == 2) {
			ID3D11ShaderResourceView* normalDepthSrv = needRef ? m_RefDepth.srv : depthSrv;
			if (normalDepthSrv && m_FaceNormals.Ensure(m_Device, cd.Width, cd.Height,
					DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, true)) {
				float key[30];
				key[0] = p.depthMin; key[1] = p.depthMax;
				for (int k = 0; k < 3; ++k) {
					key[2 + k] = p.camera[k];
					key[5 + k] = p.forward[k];
					key[8 + k] = p.right[k];
					key[11 + k] = p.up[k];
				}
				std::memcpy(&key[14], p.invViewProj, sizeof(float) * 16);
				const bool cached = (m_Epoch.faceNormalDepthSrv == normalDepthSrv
					&& m_Epoch.faceNormalW == cd.Width && m_Epoch.faceNormalH == cd.Height
					&& m_Epoch.faceNormalReversed == p.reversedDepth
					&& std::memcmp(m_Epoch.faceNormalKey, key, sizeof(key)) == 0);
				if (!cached) {
					PS_CONSTANT_BUFFER cbPass1 = cb;
					cbPass1.modeMask[0] = 7;
					cbPass1.diff[2] = 0.0f;
					cbPass1.diff[3] = 0.0f;
					m_Ctx->UpdateSubresource(m_PsCb, 0, nullptr, &cbPass1, 0, 0);
					ID3D11ShaderResourceView* p1Srvs[6] = {
						nullptr,
						needOwnDepth ? depthSrv : nullptr,
						nullptr,
						needRef ? m_RefDepth.srv : nullptr,
						nullptr,
						nullptr };
					Draw(m_PsPass, m_FaceNormals.rtv, cd.Width, cd.Height, p1Srvs, 6);
					m_Epoch.faceNormalDepthSrv = normalDepthSrv;
					m_Epoch.faceNormalW = cd.Width;
					m_Epoch.faceNormalH = cd.Height;
					m_Epoch.faceNormalReversed = p.reversedDepth;
					std::memcpy(m_Epoch.faceNormalKey, key, sizeof(key));
				}
				cb.diff[3] = 1.0f;
				m_Ctx->UpdateSubresource(m_PsCb, 0, nullptr, &cb, 0, 0);
				faceNormalSrv = m_FaceNormals.srv;
			}
		}

		ID3D11ShaderResourceView* srvs[6] = {
			colorSrv,
			needOwnDepth ? depthSrv : nullptr,
			needRef ? m_RefColor.srv : nullptr,
			needRef ? m_RefDepth.srv : nullptr,
			worldRef ? m_WorldDepth.srv : nullptr,
			faceNormalSrv };
		Draw(m_PsPass, target ? target : m_Out.rtv, cd.Width, cd.Height, srvs, 6);
		if (!Submit(immediate)) { Fail("compose: submit"); return nullptr; }
		if (target) m_Epoch.Reset();
		return target ? color : m_Out.tex;
	}

	bool StoreWorldReference(ID3D11DeviceContext* immediate, ID3D11DepthStencilView* depth, const WorldReferenceView& view) {
		m_WorldRefValid = false;
		if (!EnsurePipeline() || !immediate || !depth) return Fail("world reference: not ready");
		m_IdleRenders = 0;
		m_HasTransientSurfaces = true;
		PS_CONSTANT_BUFFER cb = {};
		cb.camera[3] = m_Reversed ? 1.0f : 0.0f;
		m_Ctx->UpdateSubresource(m_PsCb, 0, nullptr, &cb, 0, 0);
		if (!CaptureDepth(depth, m_WorldDepth)) { Discard(); return false; }
		if (!Submit(immediate)) return Fail("world reference: submit");
		m_WorldRefValid = true;
		m_WorldRefView = view;
		m_WorldRefAge = 0;
		return true;
	}

	ID3D11ShaderResourceView* WorldDepthSrv(WorldReferenceView& view) {
		if (!m_WorldRefValid || m_WorldRefAge > kWorldRefMaxAge || !m_WorldRefView.valid) return nullptr;
		m_IdleRenders = 0;
		view = m_WorldRefView;
		return m_WorldDepth.srv;
	}

	void NoteRenderEnded() {
		if (m_WorldRefAge <= kWorldRefMaxAge) ++m_WorldRefAge;
		m_Epoch.Reset();
		if (!m_UsedMsaaDepthThisRender && m_MsaaDepthCache.srv)
			m_MsaaDepthCache.Evict();
		m_UsedMsaaDepthThisRender = false;
		if (m_HasTransientSurfaces && ++m_IdleRenders >= kIdleReleaseRenders)
			ReleaseTransientSurfaces();
	}

private:
	bool EnsurePipeline() {
		if (Ready()) return true;
		if (!m_Device || m_PipelineAttempted) return false;
		m_PipelineAttempted = true;
		m_Device->CreateDeferredContext(0, &m_Ctx);
		{
			size_t size = 0;
			void* so = LoadFromAcsShaderFileInMemory(L"afx_drawtexture_vs_5_0.acs", ShaderCombo_afx_drawtexture_vs_5_0::GetCombo(), size);
			if (so) {
				m_Device->CreateVertexShader(so, size, nullptr, &m_Vs);
				D3D11_INPUT_ELEMENT_DESC in[5] = {
					{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0},
					{"COLOR",    0, DXGI_FORMAT_B8G8R8A8_UNORM,  0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
					{"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
					{"TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
					{"TEXCOORD", 2, DXGI_FORMAT_R32G32B32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
				};
				m_Device->CreateInputLayout(in, 5, so, size, &m_Layout);
				free(so);
			}
		}
		{
			size_t size = 0;
			void* so = LoadFromAcsShaderFileInMemory(L"afx_depthms_ps_5_0.acs", ShaderCombo_afx_depthms_ps_5_0::GetCombo(), size);
			if (so) { m_Device->CreatePixelShader(so, size, nullptr, &m_PsDepthMs); free(so); }
		}
		{
			size_t size = 0;
			void* so = LoadFromAcsShaderFileInMemory(L"afx_render_pass_ps_5_0.acs", ShaderCombo_afx_render_pass_ps_5_0::GetCombo(), size);
			if (so) { m_Device->CreatePixelShader(so, size, nullptr, &m_PsPass); free(so); }
		}
		{
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = sizeof(c_Quad); bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			D3D11_SUBRESOURCE_DATA init = {}; init.pSysMem = c_Quad;
			m_Device->CreateBuffer(&bd, &init, &m_Vb);
		}
		{
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = sizeof(VS_CONSTANT_BUFFER); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			VS_CONSTANT_BUFFER cb = {};
			DirectX::XMStoreFloat4x4(&cb.matrix, DirectX::XMMatrixIdentity());
			D3D11_SUBRESOURCE_DATA init = {}; init.pSysMem = &cb;
			m_Device->CreateBuffer(&bd, &init, &m_VsCb);
		}
		{
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = sizeof(PS_CONSTANT_BUFFER); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			m_Device->CreateBuffer(&bd, nullptr, &m_PsCb);
		}
		{
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = sizeof(PS_PLAYER_MATTE_BUFFER); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			m_Device->CreateBuffer(&bd, nullptr, &m_PlayerMatteCb);
		}
		{
			D3D11_RASTERIZER_DESC rd = {};
			rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
			m_Device->CreateRasterizerState(&rd, &m_Rs);
			D3D11_DEPTH_STENCIL_DESC dd = {};
			dd.DepthEnable = FALSE; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
			m_Device->CreateDepthStencilState(&dd, &m_Ds);
			D3D11_BLEND_DESC bd = {};
			bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
			m_Device->CreateBlendState(&bd, &m_Bs);
		}
		MvmDebugLog_LinefAlways("render.pass.compositor", "EnsurePipeline ready=%d", Ready() ? 1 : 0);
		return Ready();
	}

	bool Fail(const char* why) {
		static std::atomic<unsigned> s_n{0};
		if (MvmDebugLog_Active() && s_n.fetch_add(1, std::memory_order_relaxed) < 32)
			MvmDebugLog_LinefAlways("render.pass.compositor", "FAIL %s", why);
		return false;
	}

	void Discard() {
		ID3D11CommandList* cl = nullptr;
		m_Ctx->FinishCommandList(FALSE, &cl);
		SafeRelease(cl);
	}

	bool Submit(ID3D11DeviceContext* immediate) {
		ID3D11CommandList* cl = nullptr;
		m_Ctx->FinishCommandList(FALSE, &cl);
		if (!cl) return false;
		{ GPU_PASS_SCOPE(immediate, "render pass compositor"); immediate->ExecuteCommandList(cl, TRUE); }
		cl->Release();
		return true;
	}

	bool CaptureColor(ID3D11Texture2D* color, Surface& dst) {
		D3D11_TEXTURE2D_DESC d;
		color->GetDesc(&d);
		const DXGI_FORMAT typed = TypedFromTypeless(d.Format);
		if (!dst.Ensure(m_Device, d.Width, d.Height, typed, typed, false)) return Fail("color: surface");
		if (d.SampleDesc.Count > 1) m_Ctx->ResolveSubresource(dst.tex, 0, color, 0, typed);
		else m_Ctx->CopyResource(dst.tex, color);
		return true;
	}

	bool CaptureDepth(ID3D11DepthStencilView* dsv, DepthSurface& dst) {
		ID3D11Resource* res = nullptr;
		dsv->GetResource(&res);
		if (!res) return Fail("depth: no resource");
		ID3D11Texture2D* tex = nullptr;
		res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex);
		res->Release();
		if (!tex) return Fail("depth: not a texture");
		D3D11_TEXTURE2D_DESC d;
		tex->GetDesc(&d);
		const DXGI_FORMAT srvFmt = DepthSrvFormat(d.Format);
		bool ok = false;
		if (srvFmt == DXGI_FORMAT_UNKNOWN) {
			Fail("depth: unsupported format");
		} else if (d.SampleDesc.Count > 1) {
			// Sample 0 of the MSAA buffer into an R32F target using the 1-entry cached SRV.
			m_UsedMsaaDepthThisRender = true;
			ID3D11ShaderResourceView* src = m_MsaaDepthCache.GetOrCreate(m_Device, tex, d, srvFmt);
			if (src && dst.extracted.Ensure(m_Device, d.Width, d.Height, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, true)) {
				ID3D11ShaderResourceView* srvs[1] = { src };
				Draw(m_PsDepthMs, dst.extracted.rtv, d.Width, d.Height, srvs, 1);
				dst.srv = dst.extracted.srv;
				ok = true;
			} else Fail("depth: msaa view");
		} else {
			if (m_MsaaDepthCache.srv) m_MsaaDepthCache.Evict();
			if (dst.copied.Ensure(m_Device, d.Width, d.Height, DepthTypeless(d.Format), srvFmt, false)) {
				m_Ctx->CopyResource(dst.copied.tex, tex);
				dst.srv = dst.copied.srv;
				ok = true;
			} else Fail("depth: copy surface");
		}
		tex->Release();
		return ok;
	}

	void Draw(ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv, UINT w, UINT h, ID3D11ShaderResourceView* const* srvs, UINT srvCount) {
		ID3D11RenderTargetView* rtvs[1] = { rtv };
		m_Ctx->OMSetRenderTargets(1, rtvs, nullptr);
		D3D11_VIEWPORT vp = {};
		vp.Width = (float)w; vp.Height = (float)h; vp.MaxDepth = 1.0f;
		m_Ctx->RSSetViewports(1, &vp);
		m_Ctx->IASetInputLayout(m_Layout);
		UINT stride = sizeof(Vertex), offset = 0;
		m_Ctx->IASetVertexBuffers(0, 1, &m_Vb, &stride, &offset);
		m_Ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
		m_Ctx->VSSetShader(m_Vs, nullptr, 0);
		m_Ctx->VSSetConstantBuffers(0, 1, &m_VsCb);
		m_Ctx->PSSetShader(ps, nullptr, 0);
		ID3D11Buffer* psCbs[2] = { m_PsCb, m_PlayerMatteCb };
		m_Ctx->PSSetConstantBuffers(0, 2, psCbs);
		m_Ctx->PSSetShaderResources(0, srvCount, srvs);
		m_Ctx->RSSetState(m_Rs);
		m_Ctx->OMSetDepthStencilState(m_Ds, 0);
		const float bf[4] = {0, 0, 0, 0};
		m_Ctx->OMSetBlendState(m_Bs, bf, 0xffffffff);
		m_Ctx->Draw(4, 0);
		ID3D11ShaderResourceView* nulls[6] = {};
		m_Ctx->PSSetShaderResources(0, srvCount, nulls);
		ID3D11RenderTargetView* nullRt[1] = {};
		m_Ctx->OMSetRenderTargets(1, nullRt, nullptr);
	}

	ID3D11Device* m_Device = nullptr;
	ID3D11DeviceContext* m_Ctx = nullptr;
	ID3D11VertexShader* m_Vs = nullptr;
	ID3D11InputLayout* m_Layout = nullptr;
	ID3D11PixelShader* m_PsDepthMs = nullptr;
	ID3D11PixelShader* m_PsPass = nullptr;
	ID3D11Buffer* m_Vb = nullptr;
	ID3D11Buffer* m_VsCb = nullptr;
	ID3D11Buffer* m_PsCb = nullptr;
	ID3D11Buffer* m_PlayerMatteCb = nullptr;
	ID3D11RasterizerState* m_Rs = nullptr;
	ID3D11DepthStencilState* m_Ds = nullptr;
	ID3D11BlendState* m_Bs = nullptr;
	bool m_PipelineAttempted = false;

	// m_ColorWide: a float frame's copy (the EXR capture's green-screen sky), kept apart so the 8-bit
	// and the float frame of one recorded frame do not reallocate one surface in turn.
	Surface m_Color, m_ColorWide, m_RefColor, m_Out, m_FaceNormals;
	DepthSurface m_Depth, m_RefDepth, m_WorldDepth;
	ID3D11Texture2D* m_Clean = nullptr; // this render's colour before the lens (KeepCleanColor)
	MsaaDepthSrvCache m_MsaaDepthCache;
	RenderEpochCache m_Epoch;
	bool m_RefValid = false;
	bool m_WorldRefValid = false;
	// Renders since the reference: the most one frame draws (Main and the extra passes) with room to spare.
	static constexpr int kWorldRefMaxAge = 24;
	static constexpr int kIdleReleaseRenders = 120;
	WorldReferenceView m_WorldRefView;
	int m_WorldRefAge = 0;
	int m_IdleRenders = 0;
	bool m_HasTransientSurfaces = false;
	bool m_UsedMsaaDepthThisRender = false;
	bool m_CleanValid = false;
	bool m_Reversed = false;
};

Compositor g_Compositor;

} // namespace

void BeginDevice(ID3D11Device* device) { g_Compositor.BeginDevice(device); }
void EndDevice() { g_Compositor.EndDevice(); }
void ReleaseTransientSurfaces() { g_Compositor.ReleaseTransientSurfaces(); }

bool KeepCleanColor(ID3D11DeviceContext* immediate, ID3D11Texture2D* color) {
	return g_Compositor.KeepCleanColor(immediate, color);
}

ID3D11Texture2D* CleanColor(ID3D11Texture2D* color) { return g_Compositor.CleanColor(color); }

void DropCleanColor() { g_Compositor.DropCleanColor(); }

bool StoreReference(ID3D11DeviceContext* immediate, ID3D11Texture2D* color, ID3D11DepthStencilView* depth) {
	return g_Compositor.StoreReference(immediate, color, depth);
}

bool StoreWorldReference(ID3D11DeviceContext* immediate, ID3D11DepthStencilView* depth, const WorldReferenceView& view) {
	return g_Compositor.StoreWorldReference(immediate, depth, view);
}

ID3D11ShaderResourceView* WorldDepthReferenceSrv(WorldReferenceView& view) {
	return g_Compositor.WorldDepthSrv(view);
}

void NoteRenderEnded() { g_Compositor.NoteRenderEnded(); }

ID3D11Texture2D* Compose(ID3D11DeviceContext* immediate, ID3D11Texture2D* color,
	ID3D11DepthStencilView* depth, const ComposeParams& params) {
	return g_Compositor.Compose(immediate, color, depth, params);
}

bool ComposeInto(ID3D11DeviceContext* immediate, ID3D11Texture2D* color,
	ID3D11DepthStencilView* depth, const ComposeParams& params, ID3D11RenderTargetView* target) {
	return target && g_Compositor.Compose(immediate, color, depth, params, target) != nullptr;
}

} // namespace AfxRenderPass
