#define NOMINMAX
#include "RtDxrContext.h"

#ifdef GAME_CS2
#include "../Debug/MvmDebugLog.h"
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <stdexcept>

namespace Filmmaker::RtLighting {
using Microsoft::WRL::ComPtr;

namespace {

void RequireHr(HRESULT hr, const char *op) {
    if (FAILED(hr)) {
        std::ostringstream oss;
        oss << op << " failed (HRESULT=0x" << std::hex << uint32_t(hr) << ")";
        throw std::runtime_error(oss.str());
    }
}

void SetDebugNameA(ID3D12Object *obj, const char *name) {
    if (!obj || !name || !*name) {
        return;
    }
    wchar_t wbuf[128]{};
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wbuf, 128);
    obj->SetName(wbuf);
}

std::string WideToUtf8(const wchar_t *w) {
    if (!w || !*w) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(size_t(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::string DredName(const char *a, const wchar_t *w) {
    if (a && *a) {
        return a;
    }
    if (w && *w) {
        return WideToUtf8(w);
    }
    return "<unnamed>";
}

const char *HrRemovedName(HRESULT hr) {
    switch (hr) {
    case S_OK: return "S_OK";
    case DXGI_ERROR_DEVICE_HUNG: return "DXGI_ERROR_DEVICE_HUNG";
    case DXGI_ERROR_DEVICE_REMOVED: return "DXGI_ERROR_DEVICE_REMOVED";
    case DXGI_ERROR_DEVICE_RESET: return "DXGI_ERROR_DEVICE_RESET";
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
    case DXGI_ERROR_INVALID_CALL: return "DXGI_ERROR_INVALID_CALL";
    case DXGI_ERROR_ACCESS_DENIED: return "DXGI_ERROR_ACCESS_DENIED";
    default: return "HRESULT";
    }
}

const char *DredOpName(D3D12_AUTO_BREADCRUMB_OP op) {
    switch (op) {
    case D3D12_AUTO_BREADCRUMB_OP_SETMARKER: return "SETMARKER";
    case D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT: return "BEGINEVENT";
    case D3D12_AUTO_BREADCRUMB_OP_ENDEVENT: return "ENDEVENT";
    case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED: return "DRAWINSTANCED";
    case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED: return "DRAWINDEXEDINSTANCED";
    case D3D12_AUTO_BREADCRUMB_OP_EXECUTEINDIRECT: return "EXECUTEINDIRECT";
    case D3D12_AUTO_BREADCRUMB_OP_DISPATCH: return "DISPATCH";
    case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION: return "COPYBUFFERREGION";
    case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION: return "COPYTEXTUREREGION";
    case D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE: return "COPYRESOURCE";
    case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCE: return "RESOLVESUBRESOURCE";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW: return "CLEARRENDERTARGETVIEW";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW: return "CLEARDEPTHSTENCILVIEW";
    case D3D12_AUTO_BREADCRUMB_OP_CLEARUNORDEREDACCESSVIEW: return "CLEARUNORDEREDACCESSVIEW";
    case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER: return "RESOURCEBARRIER";
    case D3D12_AUTO_BREADCRUMB_OP_EXECUTEBUNDLE: return "EXECUTEBUNDLE";
    case D3D12_AUTO_BREADCRUMB_OP_BUILDRAYTRACINGACCELERATIONSTRUCTURE: return "BUILD_RT_AS";
    case D3D12_AUTO_BREADCRUMB_OP_EMITRAYTRACINGACCELERATIONSTRUCTUREPOSTBUILDINFO: return "EMIT_RT_AS_POSTBUILD";
    case D3D12_AUTO_BREADCRUMB_OP_COPYRAYTRACINGACCELERATIONSTRUCTURE: return "COPY_RT_AS";
    case D3D12_AUTO_BREADCRUMB_OP_DISPATCHRAYS: return "DISPATCHRAYS";
    default: return "OP";
    }
}

const char *DredAllocTypeName(D3D12_DRED_ALLOCATION_TYPE t) {
    switch (t) {
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_QUEUE: return "COMMAND_QUEUE";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_ALLOCATOR: return "COMMAND_ALLOCATOR";
    case D3D12_DRED_ALLOCATION_TYPE_PIPELINE_STATE: return "PIPELINE_STATE";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_LIST: return "COMMAND_LIST";
    case D3D12_DRED_ALLOCATION_TYPE_FENCE: return "FENCE";
    case D3D12_DRED_ALLOCATION_TYPE_DESCRIPTOR_HEAP: return "DESCRIPTOR_HEAP";
    case D3D12_DRED_ALLOCATION_TYPE_HEAP: return "HEAP";
    case D3D12_DRED_ALLOCATION_TYPE_QUERY_HEAP: return "QUERY_HEAP";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_SIGNATURE: return "COMMAND_SIGNATURE";
    case D3D12_DRED_ALLOCATION_TYPE_PIPELINE_LIBRARY: return "PIPELINE_LIBRARY";
    case D3D12_DRED_ALLOCATION_TYPE_RESOURCE: return "RESOURCE";
    case D3D12_DRED_ALLOCATION_TYPE_PASS: return "PASS";
    default: return "OTHER";
    }
}

int ParseEnvIntFlag(const char *name, int defaultValue) {
    char buf[32]{};
    const DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) {
        return defaultValue;
    }
    if (buf[0] == '0' || _stricmp(buf, "false") == 0 || _stricmp(buf, "off") == 0) {
        return 0;
    }
    if (buf[0] == '2') {
        return 2;
    }
    return 1;
}

void EmitDiagLine(const char *category, const std::string &msg) {
    if (msg.empty()) {
        return;
    }
    std::string line = "[RtDxrContext/";
    line += category;
    line += "] ";
    line += msg;
    line += "\n";
    OutputDebugStringA(line.c_str());
#ifdef GAME_CS2
    Filmmaker::MvmDebugLog_LinefAlways(category, "%s", msg.c_str());
#endif
}

} // namespace

RtDxrContext::~RtDxrContext() {
    Shutdown();
}

void RtDxrContext::SetLastError(const std::string &msg) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    lastError_ = msg;
}

std::string RtDxrContext::CaptureDredReport() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!d3d12Device_) {
        return {};
    }

    const HRESULT removedReason = d3d12Device_->GetDeviceRemovedReason();
    std::ostringstream oss;
    oss << "DeviceRemovedReason=" << HrRemovedName(removedReason)
        << "(0x" << std::hex << uint32_t(removedReason) << std::dec << ")";

    // 1. DRED Page Fault VA + Existing/Recently-Freed Allocation Nodes
    ComPtr<ID3D12DeviceRemovedExtendedData1> dred1;
    ComPtr<ID3D12DeviceRemovedExtendedData> dred0;
    const bool hasDred1 = SUCCEEDED(d3d12Device_.As(&dred1));
    const bool hasDred0 = !hasDred1 && SUCCEEDED(d3d12Device_.As(&dred0));

    auto formatAllocList = [&](const auto *head, const char *label) {
        if (!head) {
            return;
        }
        oss << " " << label << "=[";
        int count = 0;
        for (const auto *node = head; node && count < 8; node = node->pNext, ++count) {
            if (count > 0) oss << ", ";
            oss << DredName(node->ObjectNameA, node->ObjectNameW)
                << "(" << DredAllocTypeName(node->AllocationType) << ")";
        }
        oss << "]";
    };

    if (hasDred1) {
        D3D12_DRED_PAGE_FAULT_OUTPUT1 pf{};
        if (SUCCEEDED(dred1->GetPageFaultAllocationOutput1(&pf)) &&
            (pf.PageFaultVA != 0 || pf.pHeadExistingAllocationNode || pf.pHeadRecentFreedAllocationNode)) {
            oss << " | DRED_PageFault VA=0x" << std::hex << pf.PageFaultVA << std::dec;
            formatAllocList(pf.pHeadExistingAllocationNode, "existing");
            formatAllocList(pf.pHeadRecentFreedAllocationNode, "recentFreed");
        }

        D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 bc{};
        if (SUCCEEDED(dred1->GetAutoBreadcrumbsOutput1(&bc)) && bc.pHeadAutoBreadcrumbNode) {
            auto logNode1 = [&](const D3D12_AUTO_BREADCRUMB_NODE1 *node) {
                const UINT32 lastVal = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0u;
                oss << " | DRED_Breadcrumb list=" << DredName(node->pCommandListDebugNameA, node->pCommandListDebugNameW)
                    << " queue=" << DredName(node->pCommandQueueDebugNameA, node->pCommandQueueDebugNameW)
                    << " completed=" << lastVal << "/" << node->BreadcrumbCount;
                if (node->pCommandHistory && node->BreadcrumbCount > 0) {
                    const UINT32 startIdx = (lastVal >= 2u) ? (lastVal - 2u) : 0u;
                    const UINT32 endIdx = std::min<UINT32>(node->BreadcrumbCount, lastVal + 2u);
                    oss << " ops=[";
                    for (UINT32 idx = startIdx; idx < endIdx; ++idx) {
                        if (idx > startIdx) oss << ", ";
                        if (idx == lastVal) oss << ">>>";
                        oss << idx << ":" << DredOpName(node->pCommandHistory[idx])
                            << "(" << uint32_t(node->pCommandHistory[idx]) << ")";
                        if (idx == lastVal) oss << "<<<";
                    }
                    oss << "]";
                }
                if (node->pBreadcrumbContexts && node->BreadcrumbContextsCount > 0) {
                    for (UINT32 c = 0; c < node->BreadcrumbContextsCount; ++c) {
                        const auto &ctxItem = node->pBreadcrumbContexts[c];
                        if (ctxItem.BreadcrumbIndex == lastVal ||
                            (lastVal > 0 && ctxItem.BreadcrumbIndex == lastVal - 1u)) {
                            oss << " ctx[" << ctxItem.BreadcrumbIndex << "]=\""
                                << WideToUtf8(ctxItem.pContextString) << "\"";
                        }
                    }
                }
            };
            // Pass 1: log incomplete (hung/in-flight) command lists first so they are never hidden.
            int nodesLogged = 0;
            for (const auto *node = bc.pHeadAutoBreadcrumbNode; node && nodesLogged < 6; node = node->pNext) {
                const UINT32 lastVal = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0u;
                if (lastVal < node->BreadcrumbCount) {
                    logNode1(node);
                    ++nodesLogged;
                }
            }
            // Pass 2: if all lists completed (e.g. cross-device TDR or post-op flush hang), log recent nodes.
            if (nodesLogged == 0) {
                for (const auto *node = bc.pHeadAutoBreadcrumbNode; node && nodesLogged < 2; node = node->pNext) {
                    logNode1(node);
                    ++nodesLogged;
                }
            }
        }
    } else if (hasDred0) {
        D3D12_DRED_PAGE_FAULT_OUTPUT pf{};
        if (SUCCEEDED(dred0->GetPageFaultAllocationOutput(&pf)) &&
            (pf.PageFaultVA != 0 || pf.pHeadExistingAllocationNode || pf.pHeadRecentFreedAllocationNode)) {
            oss << " | DRED_PageFault VA=0x" << std::hex << pf.PageFaultVA << std::dec;
            formatAllocList(pf.pHeadExistingAllocationNode, "existing");
            formatAllocList(pf.pHeadRecentFreedAllocationNode, "recentFreed");
        }

        D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT bc{};
        if (SUCCEEDED(dred0->GetAutoBreadcrumbsOutput(&bc)) && bc.pHeadAutoBreadcrumbNode) {
            auto logNode0 = [&](const D3D12_AUTO_BREADCRUMB_NODE *node) {
                const UINT32 lastVal = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0u;
                oss << " | DRED_Breadcrumb list=" << DredName(node->pCommandListDebugNameA, node->pCommandListDebugNameW)
                    << " completed=" << lastVal << "/" << node->BreadcrumbCount;
                if (node->pCommandHistory && node->BreadcrumbCount > 0) {
                    const UINT32 startIdx = (lastVal >= 2u) ? (lastVal - 2u) : 0u;
                    const UINT32 endIdx = std::min<UINT32>(node->BreadcrumbCount, lastVal + 2u);
                    oss << " ops=[";
                    for (UINT32 idx = startIdx; idx < endIdx; ++idx) {
                        if (idx > startIdx) oss << ", ";
                        if (idx == lastVal) oss << ">>>";
                        oss << idx << ":" << DredOpName(node->pCommandHistory[idx])
                            << "(" << uint32_t(node->pCommandHistory[idx]) << ")";
                        if (idx == lastVal) oss << "<<<";
                    }
                    oss << "]";
                }
            };
            int nodesLogged = 0;
            for (const auto *node = bc.pHeadAutoBreadcrumbNode; node && nodesLogged < 6; node = node->pNext) {
                const UINT32 lastVal = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0u;
                if (lastVal < node->BreadcrumbCount) {
                    logNode0(node);
                    ++nodesLogged;
                }
            }
            if (nodesLogged == 0) {
                for (const auto *node = bc.pHeadAutoBreadcrumbNode; node && nodesLogged < 2; node = node->pNext) {
                    logNode0(node);
                    ++nodesLogged;
                }
            }
        }
    } else {
        oss << " | DRED=unavailable";
    }

    // 2. Append recent D3D12 Debug Layer errors if MVM_RT_D3D12_DEBUG was enabled.
    ComPtr<ID3D12InfoQueue> infoQueue;
    if (debugLayerEnabled_ && SUCCEEDED(d3d12Device_.As(&infoQueue))) {
        const UINT64 numMsgs = infoQueue->GetNumStoredMessages();
        int logged = 0;
        for (UINT64 i = 0; i < numMsgs && logged < 8; ++i) {
            SIZE_T msgLen = 0;
            if (FAILED(infoQueue->GetMessage(i, nullptr, &msgLen)) || msgLen == 0) {
                continue;
            }
            std::vector<uint8_t> buf(msgLen);
            auto *msg = reinterpret_cast<D3D12_MESSAGE *>(buf.data());
            if (SUCCEEDED(infoQueue->GetMessage(i, msg, &msgLen)) &&
                msg->Severity <= D3D12_MESSAGE_SEVERITY_ERROR && msg->pDescription) {
                oss << " | D3D12_ERR[" << msg->ID << "]: " << msg->pDescription;
                ++logged;
            }
        }
        infoQueue->ClearStoredMessages();
    }

    return oss.str();
}

void RtDxrContext::LogDebugErrorsIfEnabled() const {
    if (!debugLayerEnabled_ || !d3d12Device_) {
        return;
    }
    ComPtr<ID3D12InfoQueue> infoQueue;
    if (FAILED(d3d12Device_.As(&infoQueue))) {
        return;
    }
    const UINT64 numMsgs = infoQueue->GetNumStoredMessages();
    if (numMsgs == 0) {
        return;
    }
    for (UINT64 i = 0; i < numMsgs; ++i) {
        SIZE_T msgLen = 0;
        if (FAILED(infoQueue->GetMessage(i, nullptr, &msgLen)) || msgLen == 0) {
            continue;
        }
        std::vector<uint8_t> buf(msgLen);
        auto *msg = reinterpret_cast<D3D12_MESSAGE *>(buf.data());
        if (SUCCEEDED(infoQueue->GetMessage(i, msg, &msgLen)) &&
            msg->Severity <= D3D12_MESSAGE_SEVERITY_ERROR && msg->pDescription) {
            std::ostringstream oss;
            oss << "ID=" << msg->ID << " " << msg->pDescription;
            EmitDiagLine("rt.d3d12.debug", oss.str());
        }
    }
    infoQueue->ClearStoredMessages();
}

void RtDxrContext::LatchSubmissionFailure(const std::string &reason) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    failedSubmission_ = true;
    activePhase_ = SyncPhase::Idle;
    activeList_ = nullptr;
    std::string full = reason;
    if (d3d12Device_) {
        const HRESULT rem = d3d12Device_->GetDeviceRemovedReason();
        if (FAILED(rem) || reason.find("removed") != std::string::npos ||
            reason.find("timeout") != std::string::npos || reason.find("timed out") != std::string::npos) {
            const std::string dred = CaptureDredReport();
            if (!dred.empty()) {
                full += " | " + dred;
            }
        }
    }
    lastError_ = full;
    EmitDiagLine("rt.dred", full);
}

std::string RtDxrContext::AdapterName() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return adapterName_;
}

std::string RtDxrContext::LastError() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return lastError_;
}

std::string RtDxrContext::StatusSummary() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    std::ostringstream oss;
    oss << "ready=" << (IsReady() ? 1 : 0)
        << " failed=" << (failedSubmission_ ? 1 : 0)
        << " tier3=" << (supportsTier3Bindless_ ? 1 : 0)
        << " dred=" << (dredEnabled_ ? 1 : 0)
        << " dbg=" << (debugLayerEnabled_ ? 1 : 0)
        << " target=" << width_ << "x" << height_
        << " slot=" << nextSlot_
        << " fence=" << fenceValue_;
    if (!adapterName_.empty()) {
        oss << " adapter=\"" << adapterName_ << "\"";
    }
    if (!lastError_.empty()) {
        oss << " error=\"" << lastError_ << "\"";
    }
    return oss.str();
}

void RtDxrContext::InitDescriptorAllocators() {
    generalUsed_.assign(kGeneralDescCapacity, 0u);
    geoUsed_.assign(kBindlessGeoCapacity, 0u);
    texUsed_.assign(kBindlessTexCapacity, 0u);
    geoCursor_ = 0u;
    texCursor_ = 0u;
}

bool RtDxrContext::Initialize(ID3D11Device *d3d11Device) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    ReleaseD3D12Objects(/*keepD3D11Device=*/false);
    releaseRequested_.store(false, std::memory_order_relaxed);
    failedSubmission_ = false;
    lastError_.clear();

    if (!d3d11Device) {
        SetLastError("RtDxrContext::Initialize called with null ID3D11Device");
        return false;
    }

    try {
        d3d11Device_ = d3d11Device;
        RequireHr(d3d11Device_.As(&d3d11Device5_), "Query ID3D11Device5");

        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        RequireHr(d3d11Device_.As(&dxgiDevice), "Query IDXGIDevice");
        RequireHr(dxgiDevice->GetAdapter(&adapter), "IDXGIDevice::GetAdapter");
        adapter.As(&adapter_);

        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(adapter->GetDesc(&desc))) {
            char nameBuf[256]{};
            WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nameBuf, sizeof(nameBuf), nullptr, nullptr);
            adapterName_ = nameBuf;
        }

        // Enable D3D12 DRED (auto-breadcrumbs + page-fault VA/allocation tracking) before
        // D3D12CreateDevice so any GPU hang/MMU fault reports the exact VA, object, and op.
        // Opt-out via MVM_RT_DRED=0; opt-in D3D12 Debug Layer via MVM_RT_D3D12_DEBUG=1 (or 2 for GBV).
        const int debugLevel = ParseEnvIntFlag("MVM_RT_D3D12_DEBUG", 0);
        if (debugLevel > 0) {
            ComPtr<ID3D12Debug> dbg;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) {
                dbg->EnableDebugLayer();
                debugLayerEnabled_ = true;
                if (debugLevel >= 2) {
                    ComPtr<ID3D12Debug1> dbg1;
                    if (SUCCEEDED(dbg.As(&dbg1))) {
                        dbg1->SetEnableGPUBasedValidation(TRUE);
                    }
                }
                EmitDiagLine("rt.d3d12.debug",
                             debugLevel >= 2 ? "D3D12 Debug Layer + GPU-Based Validation enabled (MVM_RT_D3D12_DEBUG=2)"
                                             : "D3D12 Debug Layer enabled (MVM_RT_D3D12_DEBUG=1)");
            }
        }

        if (ParseEnvIntFlag("MVM_RT_DRED", 1) != 0) {
            ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dredSettings;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dredSettings)))) {
                dredSettings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                dredSettings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                ComPtr<ID3D12DeviceRemovedExtendedDataSettings1> dredSettings1;
                if (SUCCEEDED(dredSettings.As(&dredSettings1))) {
                    dredSettings1->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                }
                dredEnabled_ = true;
            }
        }

        // Same-adapter ID3D12Device5 (delay-loaded d3d12.dll).
        RequireHr(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&d3d12Device_)),
                  "D3D12CreateDevice(ID3D12Device5)");
        SetDebugNameA(d3d12Device_.Get(), "RtDxrDevice5");

        D3D12_FEATURE_DATA_D3D12_OPTIONS5 opt5{};
        RequireHr(d3d12Device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opt5, sizeof(opt5)),
                  "CheckFeatureSupport(OPTIONS5)");
        if (opt5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) {
            throw std::runtime_error("DXR 1.1 (D3D12_RAYTRACING_TIER_1_1) not supported on adapter");
        }

        D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_5};
        if (FAILED(d3d12Device_->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))) ||
            sm.HighestShaderModel < D3D_SHADER_MODEL_6_5) {
            throw std::runtime_error("Shader Model 6.5 not supported on adapter");
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS opt0{};
        if (SUCCEEDED(d3d12Device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opt0, sizeof(opt0)))) {
            supportsTier3Bindless_ = (opt0.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3);
            if (opt0.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_2) {
                throw std::runtime_error("ResourceBindingTier >= 2 required for bindless descriptors");
            }
        }

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        RequireHr(d3d12Device_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_)), "CreateCommandQueue");
        SetDebugNameA(queue_.Get(), "RtDxrQueue");

        const UINT64 cbTotalSize = 2ull * kFrameParamsSliceBytes;
        for (UINT s = 0; s < kFrameSlots; ++s) {
            RequireHr(d3d12Device_->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&slots_[s].allocA)),
                      "CreateCommandAllocator(allocA)");
            RequireHr(d3d12Device_->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&slots_[s].allocB)),
                      "CreateCommandAllocator(allocB)");
            slots_[s].frameParamsUpload = CreateBuffer(
                cbTotalSize, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
            char cbName[48]{};
            snprintf(cbName, sizeof(cbName), "RtFrameParamsUpload_%u", s);
            SetDebugNameA(slots_[s].frameParamsUpload.Get(), cbName);
            D3D12_RANGE readNone{};
            void *mapped = nullptr;
            RequireHr(slots_[s].frameParamsUpload->Map(0, &readNone, &mapped), "Map frameParamsUpload");
            slots_[s].frameParamsMapped = static_cast<uint8_t *>(mapped);
            std::memset(slots_[s].frameParamsMapped, 0, size_t(cbTotalSize));
            slots_[s].cachedFrameParamsA = RtLightingFrameParams{};
            slots_[s].fenceValueA = 0;
            slots_[s].fenceValueB = 0;
            slots_[s].fenceValue = 0;
        }

        RequireHr(d3d12Device_->CreateCommandList(
                      0, qd.Type, slots_[0].allocA.Get(), nullptr, IID_PPV_ARGS(&listA_)),
                  "CreateCommandList(listA)");
        SetDebugNameA(listA_.Get(), "RtSyncA_CmdList");
        RequireHr(listA_->Close(), "Close initial listA");

        RequireHr(d3d12Device_->CreateCommandList(
                      0, qd.Type, slots_[0].allocB.Get(), nullptr, IID_PPV_ARGS(&listB_)),
                  "CreateCommandList(listB)");
        SetDebugNameA(listB_.Get(), "RtSyncB_CmdList");
        RequireHr(listB_->Close(), "Close initial listB");

        RequireHr(d3d12Device_->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&uploadAllocator_)),
                  "CreateCommandAllocator(upload)");
        RequireHr(d3d12Device_->CreateCommandList(
                      0, qd.Type, uploadAllocator_.Get(), nullptr, IID_PPV_ARGS(&uploadList_)),
                  "CreateCommandList(upload)");
        SetDebugNameA(uploadList_.Get(), "RtUpload_CmdList");
        RequireHr(uploadList_->Close(), "Close initial uploadList");

        // Shared NT fence for zero-stall GPU-to-GPU Sync A & Sync B handoffs.
        RequireHr(d3d12Device_->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&sharedFenceD3D12_)),
                  "CreateFence(SHARED)");
        HANDLE fenceHandle = nullptr;
        RequireHr(d3d12Device_->CreateSharedHandle(
                      sharedFenceD3D12_.Get(), nullptr, GENERIC_ALL, nullptr, &fenceHandle),
                  "CreateSharedHandle(fence)");
        const HRESULT openHr = d3d11Device5_->OpenSharedFence(fenceHandle, IID_PPV_ARGS(&sharedFenceD3D11_));
        CloseHandle(fenceHandle);
        RequireHr(openHr, "OpenSharedFence");

        fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!fenceEvent_) {
            throw std::runtime_error("CreateEventW failed");
        }

        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = kTotalDescCount;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        RequireHr(d3d12Device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvUavHeap_)),
                  "CreateDescriptorHeap(Bindless)");
        SetDebugNameA(srvUavHeap_.Get(), "RtBindlessSrvUavHeap");
        descriptorSize_ = d3d12Device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        InitDescriptorAllocators();
        profiler_.Initialize(d3d12Device_.Get(), queue_.Get());

        nextSlot_ = 0;
        fenceValue_ = 0;
        lastD3D12Submitted_ = 0;
        activePhase_ = SyncPhase::Idle;
        activeList_ = nullptr;
        d3d12Ready_ = true;
        return true;
    } catch (const std::exception &e) {
        const std::string err = e.what();
        ReleaseD3D12Objects(/*keepD3D11Device=*/true);
        SetLastError(err);
        return false;
    }
}

void RtDxrContext::ReleaseD3D12Objects(bool keepD3D11Device) {
    Drain();
    profiler_.Shutdown();

    activeList_ = nullptr;
    activePhase_ = SyncPhase::Idle;

    for (UINT s = 0; s < kFrameSlots; ++s) {
        if (slots_[s].frameParamsUpload && slots_[s].frameParamsMapped) {
            slots_[s].frameParamsUpload->Unmap(0, nullptr);
        }
        slots_[s].frameParamsMapped = nullptr;
        slots_[s].frameParamsUpload.Reset();
        slots_[s].allocA.Reset();
        slots_[s].allocB.Reset();
        slots_[s].fenceValueA = 0;
        slots_[s].fenceValueB = 0;
        slots_[s].fenceValue = 0;
    }

    listA_.Reset();
    listB_.Reset();
    uploadList_.Reset();
    uploadAllocator_.Reset();
    srvUavHeap_.Reset();
    sharedFenceD3D11_.Reset();
    sharedFenceD3D12_.Reset();
    queue_.Reset();
    d3d12Device_.Reset();
    adapter_.Reset();

    if (fenceEvent_) {
        CloseHandle(fenceEvent_);
        fenceEvent_ = nullptr;
    }

    if (!keepD3D11Device) {
        d3d11Device5_.Reset();
        d3d11Device_.Reset();
    }

    descriptorSize_ = 0;
    nextSlot_ = 0;
    fenceValue_ = 0;
    lastD3D12Submitted_ = 0;
    width_ = 0;
    height_ = 0;
    d3d12Ready_ = false;
    supportsTier3Bindless_ = false;
    dredEnabled_ = false;
    debugLayerEnabled_ = false;
    generalUsed_.clear();
    geoUsed_.clear();
    texUsed_.clear();
    geoCursor_ = 0;
    texCursor_ = 0;
}

void RtDxrContext::Shutdown() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    releaseRequested_.store(false, std::memory_order_relaxed);
    ReleaseD3D12Objects(/*keepD3D11Device=*/false);
    failedSubmission_ = false;
    adapterName_.clear();
    lastError_.clear();
}

void RtDxrContext::RequestRelease() {
    releaseRequested_.store(true, std::memory_order_release);
}

bool RtDxrContext::PollRelease() {
    if (!releaseRequested_.exchange(false, std::memory_order_acquire)) {
        return false;
    }
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!d3d12Device_ && !d3d12Ready_) {
        return false;
    }
    ReleaseD3D12Objects(/*keepD3D11Device=*/true);
    failedSubmission_ = false;
    lastError_.clear();
    return true;
}

void RtDxrContext::WaitForFence(UINT64 target) {
    if (!sharedFenceD3D12_ || target == 0) {
        return;
    }
    auto isComplete = [&]() {
        const UINT64 v = sharedFenceD3D12_->GetCompletedValue();
        if (v == UINT64_MAX) {
            throw std::runtime_error("DXR device removed during fence wait");
        }
        return v >= target;
    };
    if (isComplete()) {
        return;
    }
    RequireHr(sharedFenceD3D12_->SetEventOnCompletion(target, fenceEvent_), "SetEventOnCompletion");
    const DWORD waitRes = WaitForSingleObject(fenceEvent_, 2000);
    if (waitRes != WAIT_OBJECT_0 || !isComplete()) {
        throw std::runtime_error(waitRes == WAIT_TIMEOUT ? "DXR fence wait timed out" : "DXR fence wait failed");
    }
}

void RtDxrContext::WaitIdle() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    WaitForFence(lastD3D12Submitted_);
    if (activePhase_ == SyncPhase::BetweenAAndB && activeList_ == nullptr) {
        activePhase_ = SyncPhase::Idle;
    }
}

void RtDxrContext::Drain() noexcept {
    if (!sharedFenceD3D12_) {
        return;
    }
    if (lastD3D12Submitted_ != 0) {
        for (;;) {
            const UINT64 completed = sharedFenceD3D12_->GetCompletedValue();
            if (completed == UINT64_MAX || completed >= lastD3D12Submitted_) {
                break;
            }
            if (FAILED(sharedFenceD3D12_->SetEventOnCompletion(lastD3D12Submitted_, nullptr))) {
                Sleep(1);
            }
        }
    }
    // Reset stale mid-frame BetweenAAndB phase once GPU is drained (e.g. mirv_rt mode off or
    // map unload after SyncA_End), keeping nextSlot_ intact so either SyncA_Begin or SyncB_Begin
    // remains valid immediately afterward.
    if (activePhase_ == SyncPhase::BetweenAAndB && activeList_ == nullptr) {
        activePhase_ = SyncPhase::Idle;
    }
}

bool RtDxrContext::OnResize(UINT width, UINT height) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (width == 0 || height == 0) {
        return false;
    }
    if (width == width_ && height == height_) {
        return true;
    }
    if (!IsReady()) {
        width_ = width;
        height_ = height;
        ++resizeGeneration_;
        return true;
    }
    try {
        WaitIdle();
        width_ = width;
        height_ = height;
        ++resizeGeneration_;
        return true;
    } catch (const std::exception &e) {
        LatchSubmissionFailure(e.what());
        return false;
    }
}

bool RtDxrContext::SyncA_Begin(ID3D11DeviceContext *immediate, const RtLightingFrameParams &frameParams) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!IsReady() || !immediate) {
        return false;
    }
    if (activePhase_ == SyncPhase::SyncA || activePhase_ == SyncPhase::SyncB) {
        LatchSubmissionFailure("SyncA_Begin called while another sync command list is still open");
        return false;
    }
    // If previous frame ended after Sync A without calling Sync B, advance ring slot now.
    if (activePhase_ == SyncPhase::BetweenAAndB) {
        nextSlot_ = (nextSlot_ + 1u) % kFrameSlots;
        activePhase_ = SyncPhase::Idle;
    }

    ComPtr<ID3D11DeviceContext4> ctx4;
    if (FAILED(immediate->QueryInterface(IID_PPV_ARGS(&ctx4)))) {
        SetLastError("Query ID3D11DeviceContext4 failed in SyncA_Begin");
        return false;
    }

    try {
        auto &slot = slots_[nextSlot_];
        // Wait only on frame N - 3 completion -> 0.00 ms CPU stall in steady state.
        WaitForFence(slot.fenceValue);
        profiler_.CollectCompletedSlot(nextSlot_);

        // Write Sync A CBV into slice 0 and cache in CPU RAM (avoiding write-combined reads in Sync B).
        std::memcpy(slot.frameParamsMapped, &frameParams, sizeof(RtLightingFrameParams));
        slot.cachedFrameParamsA = frameParams;

        const UINT64 sigAIn = ++fenceValue_;
        RequireHr(ctx4->Signal(sharedFenceD3D11_.Get(), sigAIn), "D3D11 Signal(SyncA_in)");
        immediate->Flush();

        RequireHr(queue_->Wait(sharedFenceD3D12_.Get(), sigAIn), "D3D12 Queue::Wait(SyncA_in)");
        RequireHr(slot.allocA->Reset(), "Reset allocA");
        RequireHr(listA_->Reset(slot.allocA.Get(), nullptr), "Reset listA");

        ID3D12DescriptorHeap *heaps[] = {srvUavHeap_.Get()};
        listA_->SetDescriptorHeaps(1, heaps);

        activePhase_ = SyncPhase::SyncA;
        activeList_ = listA_.Get();
        profiler_.BeginSyncPass(listA_.Get(), nextSlot_, /*isSyncB=*/false);
        return true;
    } catch (const std::exception &e) {
        LatchSubmissionFailure(e.what());
        return false;
    }
}

bool RtDxrContext::UpdateActiveFrameParams(const RtLightingFrameParams &frameParams) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!IsReady()) {
        return false;
    }
    auto &slot = slots_[nextSlot_];
    if (!slot.frameParamsMapped) {
        return false;
    }
    if (activePhase_ == SyncPhase::SyncA) {
        std::memcpy(slot.frameParamsMapped, &frameParams, sizeof(RtLightingFrameParams));
        slot.cachedFrameParamsA = frameParams;
        return true;
    }
    if (activePhase_ == SyncPhase::SyncB) {
        std::memcpy(slot.frameParamsMapped + kFrameParamsSliceBytes, &frameParams, sizeof(RtLightingFrameParams));
        return true;
    }
    return false;
}

bool RtDxrContext::SubmitOfflineChunkAndReset(const RtLightingFrameParams *nextChunkFrameParams) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!IsReady() || !activeList_ ||
        (activePhase_ != SyncPhase::SyncA && activePhase_ != SyncPhase::SyncB)) {
        return false;
    }

    try {
        auto &slot = slots_[nextSlot_];
        ID3D12CommandAllocator *alloc =
            (activePhase_ == SyncPhase::SyncA) ? slot.allocA.Get() : slot.allocB.Get();
        if (!alloc) {
            throw std::runtime_error("SubmitOfflineChunkAndReset: null active command allocator");
        }

        const bool isSyncB = (activePhase_ == SyncPhase::SyncB);
        profiler_.EndAndResolveSyncPass(activeList_, nextSlot_, isSyncB, /*preserveOpenScopesForNextChunk=*/true);

        RequireHr(activeList_->Close(), "Close activeList (offline chunk)");
        ID3D12CommandList *lists[] = {activeList_};
        queue_->ExecuteCommandLists(1, lists);

        const UINT64 chunkFence = ++fenceValue_;
        RequireHr(queue_->Signal(sharedFenceD3D12_.Get(), chunkFence), "Signal fence (offline chunk)");
        if (activePhase_ == SyncPhase::SyncA) {
            slot.fenceValueA = chunkFence;
        } else {
            slot.fenceValueB = chunkFence;
        }
        slot.fenceValue = chunkFence;
        lastD3D12Submitted_ = chunkFence;

        // Wait for this <=4-spp chunk to finish on GPU so each submission stays well below Windows'
        // 2s TDR limit and resetting the active allocator + updating FrameParams CBV is 100% race-free.
        // Check UINT64_MAX (device removed) BEFORE comparing < chunkFence!
        const UINT64 completedNow = sharedFenceD3D12_->GetCompletedValue();
        if (completedNow == UINT64_MAX) {
            throw std::runtime_error("DXR device removed during offline chunk");
        }
        if (completedNow < chunkFence) {
            RequireHr(sharedFenceD3D12_->SetEventOnCompletion(chunkFence, fenceEvent_),
                      "SetEventOnCompletion(offline chunk)");
            int waitIntervals = 0;
            while (WaitForSingleObject(fenceEvent_, 2000) == WAIT_TIMEOUT) {
                if (sharedFenceD3D12_->GetCompletedValue() == UINT64_MAX) {
                    throw std::runtime_error("DXR device removed during offline chunk");
                }
                RequireHr(d3d12Device_->GetDeviceRemovedReason(), "DXR offline chunk device removed");
                if (++waitIntervals >= 5) {
                    throw std::runtime_error("DXR offline chunk fence wait timed out (>10s)");
                }
            }
            if (sharedFenceD3D12_->GetCompletedValue() == UINT64_MAX) {
                throw std::runtime_error("DXR device removed during offline chunk");
            }
        }
        RequireHr(d3d12Device_->GetDeviceRemovedReason(), "DXR offline chunk device removed");

        LogDebugErrorsIfEnabled();

        RequireHr(alloc->Reset(), "Reset allocator (offline chunk)");
        RequireHr(activeList_->Reset(alloc, nullptr), "Reset activeList (offline chunk)");

        ID3D12DescriptorHeap *heaps[] = {srvUavHeap_.Get()};
        activeList_->SetDescriptorHeaps(1, heaps);

        profiler_.AccumulateOfflineChunk(nextSlot_);
        profiler_.BeginSyncPass(activeList_, nextSlot_, isSyncB);

        if (nextChunkFrameParams) {
            UpdateActiveFrameParams(*nextChunkFrameParams);
        }
        return true;
    } catch (const std::exception &e) {
        LatchSubmissionFailure(e.what());
        return false;
    }
}

bool RtDxrContext::SyncA_End(ID3D11DeviceContext *immediate) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!IsReady() || !immediate || activePhase_ != SyncPhase::SyncA) {
        return false;
    }

    ComPtr<ID3D11DeviceContext4> ctx4;
    if (FAILED(immediate->QueryInterface(IID_PPV_ARGS(&ctx4)))) {
        LatchSubmissionFailure("Query ID3D11DeviceContext4 failed in SyncA_End");
        return false;
    }

    try {
        profiler_.EndAndResolveSyncPass(listA_.Get(), nextSlot_, /*isSyncB=*/false);
        RequireHr(listA_->Close(), "Close listA");
        ID3D12CommandList *lists[] = {listA_.Get()};
        queue_->ExecuteCommandLists(1, lists);

        const UINT64 sigAOut = ++fenceValue_;
        RequireHr(queue_->Signal(sharedFenceD3D12_.Get(), sigAOut), "D3D12 Queue::Signal(SyncA_out)");

        auto &slot = slots_[nextSlot_];
        slot.fenceValueA = sigAOut;
        slot.fenceValue = sigAOut;
        lastD3D12Submitted_ = sigAOut;

        RequireHr(ctx4->Wait(sharedFenceD3D11_.Get(), sigAOut), "D3D11 Context::Wait(SyncA_out)");
        LogDebugErrorsIfEnabled();

        activePhase_ = SyncPhase::BetweenAAndB;
        activeList_ = nullptr;
        return true;
    } catch (const std::exception &e) {
        LatchSubmissionFailure(e.what());
        return false;
    }
}

bool RtDxrContext::SyncB_Begin(ID3D11DeviceContext *immediate, const RtLightingFrameParams *optionalFrameParams) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!IsReady() || !immediate) {
        return false;
    }
    if (activePhase_ == SyncPhase::SyncA || activePhase_ == SyncPhase::SyncB) {
        LatchSubmissionFailure("SyncB_Begin called while another sync command list is still open");
        return false;
    }

    ComPtr<ID3D11DeviceContext4> ctx4;
    if (FAILED(immediate->QueryInterface(IID_PPV_ARGS(&ctx4)))) {
        SetLastError("Query ID3D11DeviceContext4 failed in SyncB_Begin");
        return false;
    }

    try {
        auto &slot = slots_[nextSlot_];
        // If Sync B runs standalone without Sync A on this frame, ensure the slot's N - 3 fence completed.
        if (activePhase_ == SyncPhase::Idle) {
            WaitForFence(slot.fenceValue);
            profiler_.CollectCompletedSlot(nextSlot_);
        }
        // Write Sync B CBV exclusively into slice 1 so in-flight Sync A GPU work reading slice 0 never races.
        if (slot.frameParamsMapped) {
            const RtLightingFrameParams &srcParams =
                optionalFrameParams ? *optionalFrameParams : slot.cachedFrameParamsA;
            std::memcpy(slot.frameParamsMapped + kFrameParamsSliceBytes, &srcParams, sizeof(RtLightingFrameParams));
        }

        const UINT64 sigBIn = ++fenceValue_;
        RequireHr(ctx4->Signal(sharedFenceD3D11_.Get(), sigBIn), "D3D11 Signal(SyncB_in)");
        immediate->Flush();

        RequireHr(queue_->Wait(sharedFenceD3D12_.Get(), sigBIn), "D3D12 Queue::Wait(SyncB_in)");
        RequireHr(slot.allocB->Reset(), "Reset allocB");
        RequireHr(listB_->Reset(slot.allocB.Get(), nullptr), "Reset listB");

        ID3D12DescriptorHeap *heaps[] = {srvUavHeap_.Get()};
        listB_->SetDescriptorHeaps(1, heaps);

        activePhase_ = SyncPhase::SyncB;
        activeList_ = listB_.Get();
        profiler_.BeginSyncPass(listB_.Get(), nextSlot_, /*isSyncB=*/true);
        return true;
    } catch (const std::exception &e) {
        LatchSubmissionFailure(e.what());
        return false;
    }
}

bool RtDxrContext::SyncB_End(ID3D11DeviceContext *immediate) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!IsReady() || !immediate || activePhase_ != SyncPhase::SyncB) {
        return false;
    }

    ComPtr<ID3D11DeviceContext4> ctx4;
    if (FAILED(immediate->QueryInterface(IID_PPV_ARGS(&ctx4)))) {
        LatchSubmissionFailure("Query ID3D11DeviceContext4 failed in SyncB_End");
        return false;
    }

    try {
        profiler_.EndAndResolveSyncPass(listB_.Get(), nextSlot_, /*isSyncB=*/true);
        RequireHr(listB_->Close(), "Close listB");
        ID3D12CommandList *lists[] = {listB_.Get()};
        queue_->ExecuteCommandLists(1, lists);

        const UINT64 sigBOut = ++fenceValue_;
        RequireHr(queue_->Signal(sharedFenceD3D12_.Get(), sigBOut), "D3D12 Queue::Signal(SyncB_out)");

        auto &slot = slots_[nextSlot_];
        slot.fenceValueB = sigBOut;
        slot.fenceValue = sigBOut;
        lastD3D12Submitted_ = sigBOut;
        nextSlot_ = (nextSlot_ + 1u) % kFrameSlots;

        RequireHr(ctx4->Wait(sharedFenceD3D11_.Get(), sigBOut), "D3D11 Context::Wait(SyncB_out)");
        LogDebugErrorsIfEnabled();

        activePhase_ = SyncPhase::Idle;
        activeList_ = nullptr;
        return true;
    } catch (const std::exception &e) {
        LatchSubmissionFailure(e.what());
        return false;
    }
}

bool RtDxrContext::IsAllowedSharedTextureFormat(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_UNKNOWN:
    // Depth-stencil & typeless formats are strictly forbidden for SHARED_NTHANDLE (#49).
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R8_TYPELESS:
    case DXGI_FORMAT_R8G8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return false;
    default:
        return true;
    }
}

bool RtDxrContext::CreateSharedTexture2D(UINT width, UINT height, DXGI_FORMAT format, bool createD3D11Rtv,
                                         SharedTexture2D &out, const char *debugName) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    ReleaseSharedTexture2D(out);

    if (!IsReady() || width == 0 || height == 0) {
        SetLastError("CreateSharedTexture2D: context not ready or zero dimension");
        return false;
    }
    if (!IsAllowedSharedTextureFormat(format)) {
        SetLastError("CreateSharedTexture2D: forbidden depth-stencil or typeless format");
        return false;
    }

    uint32_t srvSlot = RT_INVALID_INDEX;
    try {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = width;
        td.Height = height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = format;
        td.SampleDesc.Count = 1; // Strict 1x single-sample rule
        td.SampleDesc.Quality = 0;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (createD3D11Rtv ? D3D11_BIND_RENDER_TARGET : 0u);
        // If createD3D11Rtv is false, still include D3D11_BIND_RENDER_TARGET when compatible for
        // broadest WDDM SHARED_NTHANDLE driver compatibility (matching EnvironmentRaySun.cpp).
        if (!createD3D11Rtv) {
            UINT fmtSupport = 0;
            if (SUCCEEDED(d3d11Device_->CheckFormatSupport(format, &fmtSupport)) &&
                (fmtSupport & D3D11_FORMAT_SUPPORT_RENDER_TARGET) != 0) {
                td.BindFlags |= D3D11_BIND_RENDER_TARGET;
            }
        }
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

        ComPtr<ID3D11Texture2D> tex11;
        RequireHr(d3d11Device_->CreateTexture2D(&td, nullptr, &tex11), "CreateTexture2D(SHARED_NTHANDLE)");

        ComPtr<ID3D11ShaderResourceView> srv11;
        RequireHr(d3d11Device_->CreateShaderResourceView(tex11.Get(), nullptr, &srv11),
                  "CreateShaderResourceView(shared)");

        ComPtr<ID3D11RenderTargetView> rtv11;
        if (createD3D11Rtv) {
            RequireHr(d3d11Device_->CreateRenderTargetView(tex11.Get(), nullptr, &rtv11),
                      "CreateRenderTargetView(shared)");
        }

        ComPtr<IDXGIResource1> dxgiRes;
        RequireHr(tex11.As(&dxgiRes), "Query IDXGIResource1(shared Texture2D)");
        HANDLE ntHandle = nullptr;
        RequireHr(dxgiRes->CreateSharedHandle(
                      nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &ntHandle),
                  "CreateSharedHandle(Texture2D)");

        ComPtr<ID3D12Resource> res12;
        const HRESULT openHr = d3d12Device_->OpenSharedHandle(ntHandle, IID_PPV_ARGS(&res12));
        CloseHandle(ntHandle);
        RequireHr(openHr, "ID3D12Device::OpenSharedHandle(Texture2D)");
        SetDebugNameA(res12.Get(), debugName);

        srvSlot = AllocateGeneralDescriptor();
        if (srvSlot == RT_INVALID_INDEX) {
            throw std::runtime_error("General descriptor pool exhausted in CreateSharedTexture2D");
        }

        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = format;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels = 1;
        d3d12Device_->CreateShaderResourceView(res12.Get(), &srvDesc, CpuHandle(srvSlot));

        out.d3d11Tex = std::move(tex11);
        out.d3d11Srv = std::move(srv11);
        out.d3d11Rtv = std::move(rtv11);
        out.d3d12Res = std::move(res12);
        out.format = format;
        out.width = width;
        out.height = height;
        out.srvHeapIndex = srvSlot;
        out.state = D3D12_RESOURCE_STATE_COMMON;
        return true;
    } catch (const std::exception &e) {
        if (srvSlot != RT_INVALID_INDEX) {
            FreeGeneralDescriptor(srvSlot);
        }
        SetLastError(e.what());
        return false;
    }
}

bool RtDxrContext::ImportSharedTexture2D(ID3D11Texture2D *existingSharedD3D11Tex, SharedTexture2D &out,
                                         const char *debugName) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    ReleaseSharedTexture2D(out);

    if (!IsReady() || !existingSharedD3D11Tex) {
        SetLastError("ImportSharedTexture2D: context not ready or null texture");
        return false;
    }

    D3D11_TEXTURE2D_DESC td{};
    existingSharedD3D11Tex->GetDesc(&td);
    if (td.SampleDesc.Count != 1) {
        SetLastError("ImportSharedTexture2D: MSAA textures cannot be shared via SHARED_NTHANDLE");
        return false;
    }
    if ((td.BindFlags & D3D11_BIND_DEPTH_STENCIL) != 0 || !IsAllowedSharedTextureFormat(td.Format)) {
        SetLastError("ImportSharedTexture2D: depth-stencil or typeless textures are forbidden");
        return false;
    }
    if ((td.MiscFlags & D3D11_RESOURCE_MISC_SHARED_NTHANDLE) == 0) {
        SetLastError("ImportSharedTexture2D: source texture missing D3D11_RESOURCE_MISC_SHARED_NTHANDLE");
        return false;
    }

    uint32_t srvSlot = RT_INVALID_INDEX;
    try {
        ComPtr<ID3D11ShaderResourceView> srv11;
        if ((td.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0) {
            RequireHr(d3d11Device_->CreateShaderResourceView(existingSharedD3D11Tex, nullptr, &srv11),
                      "CreateShaderResourceView(imported)");
        }

        ComPtr<IDXGIResource1> dxgiRes;
        RequireHr(existingSharedD3D11Tex->QueryInterface(IID_PPV_ARGS(&dxgiRes)), "Query IDXGIResource1(import)");
        HANDLE ntHandle = nullptr;
        RequireHr(dxgiRes->CreateSharedHandle(
                      nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &ntHandle),
                  "CreateSharedHandle(import)");

        ComPtr<ID3D12Resource> res12;
        const HRESULT openHr = d3d12Device_->OpenSharedHandle(ntHandle, IID_PPV_ARGS(&res12));
        CloseHandle(ntHandle);
        RequireHr(openHr, "OpenSharedHandle(import)");
        SetDebugNameA(res12.Get(), debugName);

        srvSlot = AllocateGeneralDescriptor();
        if (srvSlot == RT_INVALID_INDEX) {
            throw std::runtime_error("General descriptor pool exhausted in ImportSharedTexture2D");
        }

        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = td.Format;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels = td.MipLevels;
        d3d12Device_->CreateShaderResourceView(res12.Get(), &srvDesc, CpuHandle(srvSlot));

        out.d3d11Tex = existingSharedD3D11Tex;
        out.d3d11Srv = std::move(srv11);
        out.d3d11Rtv.Reset();
        out.d3d12Res = std::move(res12);
        out.format = td.Format;
        out.width = td.Width;
        out.height = td.Height;
        out.srvHeapIndex = srvSlot;
        out.state = D3D12_RESOURCE_STATE_COMMON;
        return true;
    } catch (const std::exception &e) {
        if (srvSlot != RT_INVALID_INDEX) {
            FreeGeneralDescriptor(srvSlot);
        }
        SetLastError(e.what());
        return false;
    }
}

void RtDxrContext::ReleaseSharedTexture2D(SharedTexture2D &tex) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (tex.srvHeapIndex != RT_INVALID_INDEX) {
        FreeGeneralDescriptor(tex.srvHeapIndex);
        tex.srvHeapIndex = RT_INVALID_INDEX;
    }
    tex.d3d12Res.Reset();
    tex.d3d11Rtv.Reset();
    tex.d3d11Srv.Reset();
    tex.d3d11Tex.Reset();
    tex.format = DXGI_FORMAT_UNKNOWN;
    tex.width = 0;
    tex.height = 0;
    tex.state = D3D12_RESOURCE_STATE_COMMON;
}

bool RtDxrContext::CreatePrivateTexture2D(UINT width, UINT height, DXGI_FORMAT format, bool allowUav,
                                          PrivateTexture2D &out, const char *debugName) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    ReleasePrivateTexture2D(out);

    if (!IsReady() || width == 0 || height == 0) {
        SetLastError("CreatePrivateTexture2D: context not ready or zero dimension");
        return false;
    }

    uint32_t srvSlot = RT_INVALID_INDEX;
    uint32_t uavSlot = RT_INVALID_INDEX;
    try {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = width;
        rd.Height = height;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = format;
        rd.SampleDesc.Count = 1;
        rd.Flags = allowUav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;

        const D3D12_RESOURCE_STATES initialState =
            allowUav ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COMMON;

        ComPtr<ID3D12Resource> res;
        RequireHr(d3d12Device_->CreateCommittedResource(
                      &hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&res)),
                  "CreateCommittedResource(PrivateTexture2D)");
        SetDebugNameA(res.Get(), debugName);

        srvSlot = AllocateGeneralDescriptor();
        if (srvSlot == RT_INVALID_INDEX) {
            throw std::runtime_error("General descriptor pool exhausted (PrivateTexture2D SRV)");
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = format;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels = 1;
        d3d12Device_->CreateShaderResourceView(res.Get(), &srvDesc, CpuHandle(srvSlot));

        if (allowUav) {
            uavSlot = AllocateGeneralDescriptor();
            if (uavSlot == RT_INVALID_INDEX) {
                throw std::runtime_error("General descriptor pool exhausted (PrivateTexture2D UAV)");
            }
            D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
            uavDesc.Format = format;
            uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            d3d12Device_->CreateUnorderedAccessView(res.Get(), nullptr, &uavDesc, CpuHandle(uavSlot));
        }

        out.res = std::move(res);
        out.format = format;
        out.width = width;
        out.height = height;
        out.srvHeapIndex = srvSlot;
        out.uavHeapIndex = uavSlot;
        out.state = initialState;
        return true;
    } catch (const std::exception &e) {
        if (srvSlot != RT_INVALID_INDEX) FreeGeneralDescriptor(srvSlot);
        if (uavSlot != RT_INVALID_INDEX) FreeGeneralDescriptor(uavSlot);
        SetLastError(e.what());
        return false;
    }
}

void RtDxrContext::ReleasePrivateTexture2D(PrivateTexture2D &tex) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (tex.srvHeapIndex != RT_INVALID_INDEX) {
        FreeGeneralDescriptor(tex.srvHeapIndex);
        tex.srvHeapIndex = RT_INVALID_INDEX;
    }
    if (tex.uavHeapIndex != RT_INVALID_INDEX) {
        FreeGeneralDescriptor(tex.uavHeapIndex);
        tex.uavHeapIndex = RT_INVALID_INDEX;
    }
    tex.res.Reset();
    tex.format = DXGI_FORMAT_UNKNOWN;
    tex.width = 0;
    tex.height = 0;
    tex.state = D3D12_RESOURCE_STATE_COMMON;
}

void RtDxrContext::CopyPrivateToShared(ID3D12GraphicsCommandList4 *cmdList, PrivateTexture2D &src,
                                       SharedTexture2D &dst) {
    if (!cmdList || !src.res || !dst.d3d12Res) {
        return;
    }
    const D3D12_RESOURCE_STATES prevSrcState = src.state;
    D3D12_RESOURCE_BARRIER pre[2]{};
    UINT preCount = 0;
    if (prevSrcState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        pre[preCount++] = Transition(src.res.Get(), prevSrcState, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    if (dst.state != D3D12_RESOURCE_STATE_COPY_DEST) {
        pre[preCount++] = Transition(dst.d3d12Res.Get(), dst.state, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    if (preCount > 0) {
        cmdList->ResourceBarrier(preCount, pre);
    }

    cmdList->CopyResource(dst.d3d12Res.Get(), src.res.Get());

    // Restore private texture to its prior state and shared texture to COMMON for D3D11 consumption.
    D3D12_RESOURCE_BARRIER post[2]{};
    UINT postCount = 0;
    if (prevSrcState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        post[postCount++] = Transition(src.res.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, prevSrcState);
    }
    post[postCount++] = Transition(dst.d3d12Res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    cmdList->ResourceBarrier(postCount, post);

    src.state = prevSrcState;
    dst.state = D3D12_RESOURCE_STATE_COMMON;
}

bool RtDxrContext::ExecuteUploadAndWait(const std::function<void(ID3D12GraphicsCommandList4 *)> &recordFn) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!IsReady() || !recordFn) {
        return false;
    }
    if (activePhase_ == SyncPhase::SyncA || activePhase_ == SyncPhase::SyncB) {
        SetLastError("ExecuteUploadAndWait cannot be called while a frame Sync command list is open");
        return false;
    }
    try {
        WaitIdle();
        RequireHr(uploadAllocator_->Reset(), "Reset uploadAllocator");
        RequireHr(uploadList_->Reset(uploadAllocator_.Get(), nullptr), "Reset uploadList");

        recordFn(uploadList_.Get());

        RequireHr(uploadList_->Close(), "Close uploadList");
        ID3D12CommandList *lists[] = {uploadList_.Get()};
        queue_->ExecuteCommandLists(1, lists);

        const UINT64 target = ++fenceValue_;
        RequireHr(queue_->Signal(sharedFenceD3D12_.Get(), target), "Signal fence (upload)");
        lastD3D12Submitted_ = target;

        // One-time map/BLAS/texture uploads on huge maps (e.g. 9M-tri de_ancient) or slower GPUs
        // must not spuriously trip the 2s per-frame timeout; check UINT64_MAX (device removed)
        // BEFORE comparing < target so device removal is never silently missed.
        const UINT64 completedNow = sharedFenceD3D12_->GetCompletedValue();
        if (completedNow == UINT64_MAX) {
            throw std::runtime_error("DXR device removed during upload");
        }
        if (completedNow < target) {
            RequireHr(sharedFenceD3D12_->SetEventOnCompletion(target, fenceEvent_), "SetEventOnCompletion(upload)");
            int waitIntervals = 0;
            while (WaitForSingleObject(fenceEvent_, 2000) == WAIT_TIMEOUT) {
                if (sharedFenceD3D12_->GetCompletedValue() == UINT64_MAX) {
                    throw std::runtime_error("DXR device removed during upload");
                }
                RequireHr(d3d12Device_->GetDeviceRemovedReason(), "DXR upload device removed");
                if (++waitIntervals >= 15) {
                    throw std::runtime_error("DXR upload fence wait timed out (>30s)");
                }
            }
            if (sharedFenceD3D12_->GetCompletedValue() == UINT64_MAX) {
                throw std::runtime_error("DXR device removed during upload");
            }
        }
        RequireHr(d3d12Device_->GetDeviceRemovedReason(), "DXR upload device removed");
        LogDebugErrorsIfEnabled();
        return true;
    } catch (const std::exception &e) {
        LatchSubmissionFailure(e.what());
        return false;
    }
}

ComPtr<ID3D12Resource> RtDxrContext::CreateBuffer(UINT64 bytes, D3D12_HEAP_TYPE heapType,
                                                  D3D12_RESOURCE_STATES initialState,
                                                  D3D12_RESOURCE_FLAGS flags,
                                                  const void *initialData) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = heapType;

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = std::max<UINT64>(bytes, 16ull);
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = flags;

    ComPtr<ID3D12Resource> res;
    RequireHr(d3d12Device_->CreateCommittedResource(
                  &hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&res)),
              "CreateCommittedResource(buffer)");

    if (initialData && bytes > 0) {
        void *mapped = nullptr;
        D3D12_RANGE empty{};
        RequireHr(res->Map(0, &empty, &mapped), "Map upload buffer");
        std::memcpy(mapped, initialData, size_t(bytes));
        res->Unmap(0, nullptr);
    }
    return res;
}

D3D12_RESOURCE_BARRIER RtDxrContext::Transition(ID3D12Resource *res, D3D12_RESOURCE_STATES before,
                                                D3D12_RESOURCE_STATES after, UINT subresource) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = subresource;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

D3D12_RESOURCE_BARRIER RtDxrContext::UavBarrier(ID3D12Resource *res) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    return b;
}

uint32_t RtDxrContext::AllocateGeneralDescriptor() {
    return AllocateGeneralRange(1u);
}

uint32_t RtDxrContext::AllocateGeneralRange(uint32_t count) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (count == 0 || count > generalUsed_.size()) {
        return RT_INVALID_INDEX;
    }
    uint32_t run = 0;
    uint32_t start = 0;
    for (uint32_t i = 0; i < uint32_t(generalUsed_.size()); ++i) {
        if (generalUsed_[i] == 0u) {
            if (run == 0u) {
                start = i;
            }
            if (++run == count) {
                for (uint32_t k = 0; k < count; ++k) {
                    generalUsed_[start + k] = 1u;
                }
                return kGeneralDescBase + start;
            }
        } else {
            run = 0u;
        }
    }
    return RT_INVALID_INDEX;
}

void RtDxrContext::FreeGeneralDescriptor(uint32_t heapIdx) {
    FreeGeneralRange(heapIdx, 1u);
}

void RtDxrContext::FreeGeneralRange(uint32_t heapBase, uint32_t count) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (heapBase == RT_INVALID_INDEX || heapBase < kGeneralDescBase) {
        return;
    }
    const uint32_t local = heapBase - kGeneralDescBase;
    for (uint32_t k = 0; k < count; ++k) {
        if (local + k < generalUsed_.size()) {
            generalUsed_[local + k] = 0u;
        }
    }
}

uint32_t RtDxrContext::AllocateGeoDescriptor() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const uint32_t cap = uint32_t(geoUsed_.size());
    for (uint32_t probe = 0; probe < cap; ++probe) {
        const uint32_t idx = (geoCursor_ + probe) % cap;
        if (geoUsed_[idx] == 0u) {
            geoUsed_[idx] = 1u;
            geoCursor_ = (idx + 1u) % cap;
            return idx;
        }
    }
    return RT_INVALID_INDEX;
}

void RtDxrContext::FreeGeoDescriptor(uint32_t localIdx) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (localIdx < geoUsed_.size()) {
        geoUsed_[localIdx] = 0u;
    }
}

void RtDxrContext::ResetGeoDescriptors() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    std::fill(geoUsed_.begin(), geoUsed_.end(), uint8_t(0u));
    geoCursor_ = 0u;
}

uint32_t RtDxrContext::AllocateTexDescriptor() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const uint32_t cap = uint32_t(texUsed_.size());
    for (uint32_t probe = 0; probe < cap; ++probe) {
        const uint32_t idx = (texCursor_ + probe) % cap;
        if (texUsed_[idx] == 0u) {
            texUsed_[idx] = 1u;
            texCursor_ = (idx + 1u) % cap;
            return idx;
        }
    }
    return RT_INVALID_INDEX;
}

void RtDxrContext::FreeTexDescriptor(uint32_t localIdx) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (localIdx < texUsed_.size()) {
        texUsed_[localIdx] = 0u;
    }
}

void RtDxrContext::ResetTexDescriptors() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    std::fill(texUsed_.begin(), texUsed_.end(), uint8_t(0u));
    texCursor_ = 0u;
}

D3D12_CPU_DESCRIPTOR_HANDLE RtDxrContext::CpuHandle(uint32_t heapIndex) const {
    D3D12_CPU_DESCRIPTOR_HANDLE h = srvUavHeap_->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(heapIndex) * SIZE_T(descriptorSize_);
    return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE RtDxrContext::GpuHandle(uint32_t heapIndex) const {
    D3D12_GPU_DESCRIPTOR_HANDLE h = srvUavHeap_->GetGPUDescriptorHandleForHeapStart();
    h.ptr += UINT64(heapIndex) * UINT64(descriptorSize_);
    return h;
}

D3D12_CPU_DESCRIPTOR_HANDLE RtDxrContext::GeoCpuHandle(uint32_t localIdx) const {
    return CpuHandle(kBindlessGeoBase + localIdx);
}

D3D12_CPU_DESCRIPTOR_HANDLE RtDxrContext::TexCpuHandle(uint32_t localIdx) const {
    return CpuHandle(kBindlessTexBase + localIdx);
}

D3D12_GPU_DESCRIPTOR_HANDLE RtDxrContext::BindlessGeoTableGpuHandle() const {
    return GpuHandle(kBindlessGeoBase);
}

D3D12_GPU_DESCRIPTOR_HANDLE RtDxrContext::BindlessTexTableGpuHandle() const {
    return GpuHandle(kBindlessTexBase);
}

D3D12_GPU_VIRTUAL_ADDRESS RtDxrContext::FrameParamsGpuAddress() const {
    if (!slots_[nextSlot_].frameParamsUpload) {
        return 0;
    }
    const UINT64 base = slots_[nextSlot_].frameParamsUpload->GetGPUVirtualAddress();
    return (activePhase_ == SyncPhase::SyncB) ? (base + kFrameParamsSliceBytes) : base;
}

void RtDxrContext::BeginProfileScope(RtGpuScope scope) {
    if (activeList_) {
        profiler_.BeginScope(activeList_, nextSlot_, scope);
    }
}

void RtDxrContext::EndProfileScope(RtGpuScope scope) {
    if (activeList_) {
        profiler_.EndScope(activeList_, nextSlot_, scope);
    }
}

ScopedRtGpuProfile RtDxrContext::ScopeProfile(RtGpuScope scope) {
    return ScopedRtGpuProfile(&profiler_, activeList_, nextSlot_, scope);
}

} // namespace Filmmaker::RtLighting
