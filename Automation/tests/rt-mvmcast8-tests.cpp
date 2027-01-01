// Unit tests for RtLightingAbi.h, MapTextures mip-capped/3D readers, and MVMCAST8 RT PBR extraction/loading.
#define NOMINMAX
#include "../../AfxHookSource2/Filmmaker/RtLighting/RtLightingAbi.h"
#include "../../AfxHookSource2/Filmmaker/MapData/MapCasters.h"
#include "../../AfxHookSource2/Filmmaker/MapData/MapDataIo.h"
#include "../../AfxHookSource2/Filmmaker/MapData/MapTextures.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentCasterMath.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace Filmmaker::MapData;
using namespace Filmmaker::Environment;
using namespace Filmmaker::RtLighting;

static int g_failures = 0;
static void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_failures;
}

struct Bytes {
    std::vector<uint8_t> b;
    template <class T> void Put(T v) {
        const auto *p = reinterpret_cast<const uint8_t *>(&v);
        b.insert(b.end(), p, p + sizeof(v));
    }
    void Str(const std::string &s) {
        b.insert(b.end(), s.begin(), s.end());
        b.push_back(0);
    }
    void Raw(const void *p, size_t n) {
        const auto *u = static_cast<const uint8_t *>(p);
        b.insert(b.end(), u, u + n);
    }
    void Pad4() {
        while (b.size() & 3u) b.push_back(0);
    }
};

// Minimal legacy VKV3 encoder for building synthetic Source 2 compiled resources in tests.
struct TestKv {
    enum Kind { Null, Bool, Int, Double, String, Blob, Array, Object } kind = Null;
    bool bv = false;
    int64_t iv = 0;
    double dv = 0.0;
    std::string sv;
    std::vector<uint8_t> blobv;
    std::vector<TestKv> arr;
    std::vector<std::pair<std::string, TestKv>> obj;

    static TestKv MakeBool(bool v) { TestKv k; k.kind = Bool; k.bv = v; return k; }
    static TestKv MakeInt(int64_t v) { TestKv k; k.kind = Int; k.iv = v; return k; }
    static TestKv MakeDouble(double v) { TestKv k; k.kind = Double; k.dv = v; return k; }
    static TestKv MakeStr(std::string v) { TestKv k; k.kind = String; k.sv = std::move(v); return k; }
    static TestKv MakeBlob(std::vector<uint8_t> v) { TestKv k; k.kind = Blob; k.blobv = std::move(v); return k; }
    static TestKv MakeArr(std::vector<TestKv> v = {}) { TestKv k; k.kind = Array; k.arr = std::move(v); return k; }
    static TestKv MakeObj(std::vector<std::pair<std::string, TestKv>> v = {}) { TestKv k; k.kind = Object; k.obj = std::move(v); return k; }
};

static std::vector<uint8_t> EncodeLegacyKv3(const TestKv &root) {
    std::vector<std::string> strings;
    auto intern = [&](const std::string &s) -> int32_t {
        for (size_t i = 0; i < strings.size(); ++i)
            if (strings[i] == s) return int32_t(i);
        strings.push_back(s);
        return int32_t(strings.size() - 1);
    };
    auto collect = [&](auto &self, const TestKv &k) -> void {
        if (k.kind == TestKv::String) { intern(k.sv); return; }
        if (k.kind == TestKv::Array) { for (const auto &e : k.arr) self(self, e); return; }
        if (k.kind == TestKv::Object) {
            for (const auto &[name, val] : k.obj) { intern(name); self(self, val); }
        }
    };
    collect(collect, root);

    static const uint8_t kBinaryGuid[16] = {
        0x00, 0x05, 0x86, 0x1B, 0xD8, 0xF7, 0xC1, 0x40,
        0xAD, 0x82, 0x75, 0xA4, 0x82, 0x67, 0xE7, 0x14};
    Bytes out;
    out.Put<uint32_t>(0x03564B56u); // VKV3
    out.Raw(kBinaryGuid, 16);
    out.Raw(kBinaryGuid, 16);
    out.Put<uint32_t>(uint32_t(strings.size()));
    for (const auto &s : strings) out.Str(s);

    auto writeVal = [&](auto &self, const TestKv &k) -> void {
        switch (k.kind) {
        case TestKv::Null: out.Put<uint8_t>(1); break;
        case TestKv::Bool: out.Put<uint8_t>(2); out.Put<uint8_t>(k.bv ? 1 : 0); break;
        case TestKv::Int: out.Put<uint8_t>(3); out.Put<int64_t>(k.iv); break;
        case TestKv::Double: out.Put<uint8_t>(5); out.Put<double>(k.dv); break;
        case TestKv::String: out.Put<uint8_t>(6); out.Put<int32_t>(intern(k.sv)); break;
        case TestKv::Blob:
            out.Put<uint8_t>(7);
            out.Put<int32_t>(int32_t(k.blobv.size()));
            if (!k.blobv.empty()) out.Raw(k.blobv.data(), k.blobv.size());
            break;
        case TestKv::Array:
            out.Put<uint8_t>(8);
            out.Put<int32_t>(int32_t(k.arr.size()));
            for (const auto &e : k.arr) self(self, e);
            break;
        case TestKv::Object:
            out.Put<uint8_t>(9);
            out.Put<int32_t>(int32_t(k.obj.size()));
            for (const auto &[name, val] : k.obj) {
                out.Put<int32_t>(intern(name));
                self(self, val);
            }
            break;
        }
    };
    writeVal(writeVal, root);
    out.Put<uint32_t>(0xFFFFFFFFu);
    return out.b;
}

static std::vector<uint8_t> MakeCompiledResource(const std::vector<std::pair<std::string, std::vector<uint8_t>>> &blocks,
                                                 const std::vector<uint8_t> &tail = {}) {
    Bytes r;
    r.Put<uint32_t>(0); // declared size filled at end
    r.Put<uint16_t>(12);
    r.Put<uint16_t>(0);
    r.Put<uint32_t>(8); // block table offset from this field
    r.Put<uint32_t>(uint32_t(blocks.size()));
    const size_t tableStart = r.b.size();
    for (size_t i = 0; i < blocks.size(); ++i) {
        r.Raw(blocks[i].first.data(), 4);
        r.Put<uint32_t>(0); // offset placeholder
        r.Put<uint32_t>(uint32_t(blocks[i].second.size()));
    }
    for (size_t i = 0; i < blocks.size(); ++i) {
        r.Pad4();
        const size_t offField = tableStart + i * 12 + 4;
        const uint32_t rel = uint32_t(r.b.size() - offField);
        std::memcpy(r.b.data() + offField, &rel, 4);
        if (!blocks[i].second.empty()) r.Raw(blocks[i].second.data(), blocks[i].second.size());
    }
    if (!tail.empty()) r.Raw(tail.data(), tail.size());
    const uint32_t total = uint32_t(r.b.size());
    std::memcpy(r.b.data(), &total, 4);
    return r.b;
}

static std::vector<uint8_t> MakeVpk(const std::vector<std::pair<std::string, std::vector<uint8_t>>> &files) {
    Bytes tree, data;
    for (const auto &[path, content] : files) {
        const size_t slash = path.rfind('/'), dot = path.rfind('.');
        tree.Str(path.substr(dot + 1));
        tree.Str(path.substr(0, slash));
        tree.Str(path.substr(slash + 1, dot - slash - 1));
        tree.Put<uint32_t>(0);
        tree.Put<uint16_t>(0);
        tree.Put<uint16_t>(0x7FFF);
        tree.Put<uint32_t>(uint32_t(data.b.size()));
        tree.Put<uint32_t>(uint32_t(content.size()));
        tree.Put<uint16_t>(0xFFFF);
        tree.Put<uint8_t>(0);
        tree.Put<uint8_t>(0);
        if (!content.empty()) data.Raw(content.data(), content.size());
    }
    tree.Put<uint8_t>(0);
    Bytes vpk;
    vpk.Put<uint32_t>(0x55AA1234u);
    vpk.Put<uint32_t>(1);
    vpk.Put<uint32_t>(uint32_t(tree.b.size()));
    vpk.Raw(tree.b.data(), tree.b.size());
    vpk.Raw(data.b.data(), data.b.size());
    return vpk.b;
}

static std::vector<uint8_t> MakeMippedTexResource(uint8_t vtexFormat, uint16_t w, uint16_t h, uint16_t d,
                                                  uint16_t flags, uint8_t mips,
                                                  const std::vector<uint8_t> &mipPayloadSmallestFirst) {
    Bytes hdr;
    hdr.Put<uint16_t>(1);
    hdr.Put<uint16_t>(flags);
    for (int k = 0; k < 4; ++k) hdr.Put<float>(0.f);
    hdr.Put<uint16_t>(w);
    hdr.Put<uint16_t>(h);
    hdr.Put<uint16_t>(d);
    hdr.Put<uint8_t>(vtexFormat);
    hdr.Put<uint8_t>(mips);
    hdr.Put<uint32_t>(0);
    hdr.Put<uint32_t>(8);
    hdr.Put<uint32_t>(0);
    return MakeCompiledResource({{"DATA", hdr.b}}, mipPayloadSmallestFirst);
}

static std::vector<uint8_t> MakeRgba8MippedTex(int size, uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool halfAlphaSplit = false) {
    uint8_t mips = 1;
    for (int s = size; s > 1; s >>= 1) ++mips;
    std::vector<uint8_t> payload;
    for (int level = int(mips) - 1; level >= 0; --level) {
        const int mw = std::max(1, size >> level);
        for (int y = 0; y < mw; ++y)
            for (int x = 0; x < mw; ++x) {
                const uint8_t alpha = (halfAlphaSplit && x >= mw / 2) ? 0 : a;
                payload.push_back(r);
                payload.push_back(g);
                payload.push_back(b);
                payload.push_back(alpha);
            }
    }
    return MakeMippedTexResource(4 /*RGBA8888*/, uint16_t(size), uint16_t(size), 1, 0, mips, payload);
}

static std::vector<uint8_t> MakeBcMippedTex(uint8_t fmt, int size, int blockBytes) {
    uint8_t mips = 1;
    for (int s = size; s > 1; s >>= 1) ++mips;
    std::vector<uint8_t> payload;
    for (int level = int(mips) - 1; level >= 0; --level) {
        const int mw = std::max(1, size >> level);
        const int byteCount = (fmt == 21 /*ATI2N*/ && mw < 4) ? (mw * mw) : (((std::max(mw, 4) + 3) / 4) * ((std::max(mw, 4) + 3) / 4) * blockBytes);
        for (int k = 0; k < byteCount; ++k) payload.push_back(uint8_t((level * 37 + k) & 0xFF));
    }
    return MakeMippedTexResource(fmt, uint16_t(size), uint16_t(size), 1, 0, mips, payload);
}

static std::vector<uint8_t> MakeVolumeNoiseTex(int size) {
    std::vector<uint8_t> payload(size_t(size) * size * size * 4, 128);
    payload[0] = 42;
    payload[1] = 99;
    payload[2] = 200;
    payload[3] = 255;
    return MakeMippedTexResource(4 /*RGBA8888*/, uint16_t(size), uint16_t(size), uint16_t(size), 1u << 5 /*kVolume*/, 1, payload);
}

static void TestAbiAndOctNormals() {
    // Canonical 8-bit InstanceMask disjointness & preset composition
    const uint32_t allBits = RT_MASK_STATIC_OPAQUE | RT_MASK_CUTOUT_FOLIAGE | RT_MASK_DYNAMIC_ACTORS | RT_MASK_FP_BODY |
                             RT_MASK_VIEWMODEL | RT_MASK_STAINED_GLASS | RT_MASK_CLEAR_GLASS_WATER | RT_MASK_EMISSIVE_AND_FX;
    Check(allBits == 0xFFu, "canonical 8-bit InstanceMask covers all 8 bits cleanly");
    Check(RT_TRACE_WORLD_SHADOW == 0xAFu && (RT_TRACE_WORLD_SHADOW & RT_MASK_VIEWMODEL) == 0 &&
              (RT_TRACE_WORLD_SHADOW & RT_MASK_CLEAR_GLASS_WATER) == 0,
          "world shadow mask skips viewmodel and clear glass");
    Check(RT_TRACE_REFLECTION_OPAQUE == 0xEFu && (RT_TRACE_REFLECTION_OPAQUE & RT_MASK_VIEWMODEL) == 0 &&
              (RT_TRACE_REFLECTION_OPAQUE & RT_MASK_EMISSIVE_AND_FX) != 0,
          "reflection mask hits emissives/glass/actors and skips viewmodel");
    Check(RT_TRACE_RAIN_ROOF == 0x67u && (RT_TRACE_RAIN_ROOF & RT_MASK_CLEAR_GLASS_WATER) != 0 &&
              (RT_TRACE_RAIN_ROOF & RT_MASK_FP_BODY) == 0,
          "rain roof mask includes glass skylights and excludes FP body");

    // 16-bit pair packing
    const uint32_t pair = RtPackU16Pair(1234u, RT_INVALID_TEX16);
    Check(RtUnpackLo16(pair) == 1234u && RtUnpackHi16(pair) == RT_INVALID_TEX16, "RtPackU16Pair round-trip");

    // Octahedral normal round-trip across axes, diagonals, and negative Z hemisphere
    const RtFloat3 testNormals[] = {
        {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
        {0.5773503f, 0.5773503f, 0.5773503f},
        {-0.5773503f, 0.5773503f, -0.5773503f},
        {0.2f, -0.8f, -0.5656854f},
    };
    float maxErr = 0.0f;
    for (const auto &n : testNormals) {
        const uint32_t p = RtPackOctNormal(n.x, n.y, n.z);
        const RtFloat3 u = RtUnpackOctNormal(p);
        const float err = std::sqrt((u.x - n.x) * (u.x - n.x) + (u.y - n.y) * (u.y - n.y) + (u.z - n.z) * (u.z - n.z));
        maxErr = std::max(maxErr, err);
    }
    Check(maxErr < 0.0005f, "16x16 octahedral normal pack/unpack error < 0.0005");
}

static void TestMipCappedAndVolumeTextures() {
    // 512x512 RGBA8 capped at 256 -> top mip is 256x256 with 9 mips (256..1)
    const auto tex512 = MakeRgba8MippedTex(512, 200, 100, 50, 255);
    const TextureMips capped = ReadTextureMipsCapped(tex512, 256);
    Check(capped.width == 256 && capped.height == 256 && capped.format == TextureMips::Format::RGBA8 && capped.mips.size() == 9,
          "ReadTextureMipsCapped caps 512 RGBA8 to 256x256 (9 mips)");

    // 512x512 BC7 capped at 256
    const auto bc7 = MakeBcMippedTex(20 /*BC7*/, 512, 16);
    const TextureMips bc7Cap = ReadTextureMipsCapped(bc7, 256);
    Check(bc7Cap.width == 256 && bc7Cap.height == 256 && bc7Cap.format == TextureMips::Format::BC7 &&
              bc7Cap.RowPitch(0) == 1024 && bc7Cap.mips[0].size() == 65536,
          "ReadTextureMipsCapped caps 512 BC7 to 256x256 with exact 1024 B row pitch");

    // 512x512 BC4 (ATI1N) capped at 128
    const auto bc4 = MakeBcMippedTex(27 /*ATI1N*/, 512, 8);
    const TextureMips bc4Cap = ReadTextureMipsCapped(bc4, 128);
    Check(bc4Cap.width == 128 && bc4Cap.height == 128 && bc4Cap.format == TextureMips::Format::BC4 &&
              bc4Cap.RowPitch(0) == 256 && bc4Cap.mips[0].size() == 8192,
          "ReadTextureMipsCapped caps 512 BC4 to 128x128");

    // 256x256 BC5 (ATI2N) capped at 128 -> stops at 4x4 tail (128, 64, 32, 16, 8, 4 = 6 mips)
    const auto bc5 = MakeBcMippedTex(21 /*ATI2N*/, 256, 16);
    const TextureMips bc5Cap = ReadTextureMipsCapped(bc5, 128);
    Check(bc5Cap.width == 128 && bc5Cap.height == 128 && bc5Cap.format == TextureMips::Format::BC5 &&
              bc5Cap.RowPitch(0) == 512 && bc5Cap.mips.size() == 6,
          "ReadTextureMipsCapped reads BC5 (ATI2N) capped to 128x128 with 4x4-aligned mip tail");

    // 3D Volume noise texture
    const auto volBytes = MakeVolumeNoiseTex(8);
    VolumeTexture3D vol;
    Check(ReadVolumeTexture3D(volBytes, vol) && vol.width == 8 && vol.height == 8 && vol.depth == 8 &&
              vol.rgba.size() == 8u * 8 * 8 * 4 && vol.rgba[0] == 42 && vol.rgba[2] == 200,
          "ReadVolumeTexture3D decodes 3D foliage noise texture");
}

static std::vector<uint8_t> MakeMaterialRes(const std::string &shader,
                                            const std::vector<std::pair<std::string, int64_t>> &ints,
                                            const std::vector<std::pair<std::string, double>> &floats,
                                            const std::vector<std::pair<std::string, std::array<double, 4>>> &vecs,
                                            const std::vector<std::pair<std::string, std::string>> &texs,
                                            const std::vector<std::pair<std::string, std::string>> &strAttrs) {
    auto kvListInt = [&](const auto &src) {
        std::vector<TestKv> a;
        for (const auto &[k, v] : src) a.push_back(TestKv::MakeObj({{"m_name", TestKv::MakeStr(k)}, {"m_nValue", TestKv::MakeInt(v)}}));
        return TestKv::MakeArr(std::move(a));
    };
    auto kvListFloat = [&](const auto &src) {
        std::vector<TestKv> a;
        for (const auto &[k, v] : src) a.push_back(TestKv::MakeObj({{"m_name", TestKv::MakeStr(k)}, {"m_flValue", TestKv::MakeDouble(v)}}));
        return TestKv::MakeArr(std::move(a));
    };
    auto kvListVec = [&](const auto &src) {
        std::vector<TestKv> a;
        for (const auto &[k, v] : src) {
            a.push_back(TestKv::MakeObj({{"m_name", TestKv::MakeStr(k)},
                                         {"m_value", TestKv::MakeArr({TestKv::MakeDouble(v[0]), TestKv::MakeDouble(v[1]),
                                                                      TestKv::MakeDouble(v[2]), TestKv::MakeDouble(v[3])})}}));
        }
        return TestKv::MakeArr(std::move(a));
    };
    auto kvListTex = [&](const auto &src) {
        std::vector<TestKv> a;
        for (const auto &[k, v] : src) a.push_back(TestKv::MakeObj({{"m_name", TestKv::MakeStr(k)}, {"m_pValue", TestKv::MakeStr(v)}}));
        return TestKv::MakeArr(std::move(a));
    };
    auto kvListStr = [&](const auto &src) {
        std::vector<TestKv> a;
        for (const auto &[k, v] : src) a.push_back(TestKv::MakeObj({{"m_name", TestKv::MakeStr(k)}, {"m_value", TestKv::MakeStr(v)}}));
        return TestKv::MakeArr(std::move(a));
    };
    TestKv data = TestKv::MakeObj({
        {"m_shaderName", TestKv::MakeStr(shader)},
        {"m_intParams", kvListInt(ints)},
        {"m_floatParams", kvListFloat(floats)},
        {"m_vectorParams", kvListVec(vecs)},
        {"m_textureParams", kvListTex(texs)},
        {"m_stringAttributes", kvListStr(strAttrs)},
    });
    return MakeCompiledResource({{"DATA", EncodeLegacyKv3(data)}});
}

struct TestVert {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
    float r, g, b, a;
};

static std::vector<uint8_t> MakeModelRes(const std::vector<TestVert> &verts, const std::vector<uint32_t> &indices,
                                         const std::vector<std::tuple<std::string, uint32_t, uint32_t>> &drawCalls) {
    std::vector<uint8_t> vbData(verts.size() * sizeof(TestVert));
    std::memcpy(vbData.data(), verts.data(), vbData.size());
    std::vector<uint8_t> ibData(indices.size() * 4);
    std::memcpy(ibData.data(), indices.data(), ibData.size());

    auto makeAttr = [](const char *sem, int idx, int fmt, int off) {
        return TestKv::MakeObj({{"m_pSemanticName", TestKv::MakeStr(sem)},
                                {"m_nSemanticIndex", TestKv::MakeInt(idx)},
                                {"m_Format", TestKv::MakeInt(fmt)},
                                {"m_nOffset", TestKv::MakeInt(off)}});
    };
    TestKv vbKv = TestKv::MakeObj({
        {"m_nElementCount", TestKv::MakeInt(int64_t(verts.size()))},
        {"m_nElementSizeInBytes", TestKv::MakeInt(sizeof(TestVert))},
        {"m_inputLayoutFields", TestKv::MakeArr({
                                    makeAttr("POSITION", 0, 6 /*R32G32B32_FLOAT*/, 0),
                                    makeAttr("NORMAL", 0, 6 /*R32G32B32_FLOAT*/, 12),
                                    makeAttr("TEXCOORD", 0, 16 /*R32G32_FLOAT*/, 24),
                                    makeAttr("COLOR", 0, 2 /*R32G32B32A32_FLOAT*/, 32),
                                })},
        {"m_pData", TestKv::MakeBlob(vbData)},
    });
    TestKv ibKv = TestKv::MakeObj({
        {"m_nElementCount", TestKv::MakeInt(int64_t(indices.size()))},
        {"m_nElementSizeInBytes", TestKv::MakeInt(4)},
        {"m_inputLayoutFields", TestKv::MakeArr({})},
        {"m_pData", TestKv::MakeBlob(ibData)},
    });
    TestKv vbibKv = TestKv::MakeObj({
        {"m_vertexBuffers", TestKv::MakeArr({vbKv})},
        {"m_indexBuffers", TestKv::MakeArr({ibKv})},
    });
    std::vector<TestKv> dcArr;
    for (const auto &[matPath, startIdx, idxCount] : drawCalls) {
        dcArr.push_back(TestKv::MakeObj({
            {"m_nPrimitiveType", TestKv::MakeStr("RENDER_PRIM_TRIANGLES")},
            {"m_material", TestKv::MakeStr(matPath)},
            {"m_vertexBuffers", TestKv::MakeArr({TestKv::MakeObj({{"m_hBuffer", TestKv::MakeInt(0)}})})},
            {"m_indexBuffer", TestKv::MakeObj({{"m_hBuffer", TestKv::MakeInt(0)}})},
            {"m_nBaseVertex", TestKv::MakeInt(0)},
            {"m_nStartIndex", TestKv::MakeInt(startIdx)},
            {"m_nIndexCount", TestKv::MakeInt(idxCount)},
        }));
    }
    TestKv meshData = TestKv::MakeObj({
        {"m_sceneObjects", TestKv::MakeArr({TestKv::MakeObj({{"m_drawCalls", TestKv::MakeArr(std::move(dcArr))}})})},
    });
    TestKv modelData = TestKv::MakeObj({
        {"m_refLODGroupMasks", TestKv::MakeArr({TestKv::MakeInt(1)})},
        {"m_refMeshes", TestKv::MakeArr({})},
    });
    // Blocks: 0=DATA (model), 1=CTRL, 2=MDAT (embedded mesh data), 3=VBIB (embedded mesh vbib)
    TestKv ctrl = TestKv::MakeObj({
        {"embedded_meshes", TestKv::MakeArr({TestKv::MakeObj({
                                {"name", TestKv::MakeStr("mesh0")},
                                {"mesh_index", TestKv::MakeInt(0)},
                                {"data_block", TestKv::MakeInt(2)},
                                {"vbib_block", TestKv::MakeInt(3)},
                            })})},
    });
    return MakeCompiledResource({
        {"DATA", EncodeLegacyKv3(modelData)},
        {"CTRL", EncodeLegacyKv3(ctrl)},
        {"MDAT", EncodeLegacyKv3(meshData)},
        {"VBIB", EncodeLegacyKv3(vbibKv)},
    });
}

static void TestMvmCast8EndToEnd() {
    // Build a synthetic CS2 map VPK exercising every MVMCAST8 RT category:
    // 0..2:   Opaque wood deck with large FP32 UVs (+/-2048.5)
    // 3..5:   2-way blend cobble + dirt with vertex COLOR blend weights
    // 6..11:  Animated foliage (2 tris: tri0 in opaque left half u=[0.1..0.4], tri1 in transparent right half u=[0.6..0.9] -> trimmed!)
    // 12..14: Clear architectural glass (csgo_glass.vfx)
    // 15..17: Stained glass window
    // 18..20: Non-shadow-casting emissive doorway light strip (F_DO_NOT_CAST_SHADOWS=1, F_SELF_ILLUM=1)
    // 21..23: Water surface
    const std::vector<TestVert> verts = {
        // Wood deck (tri 0)
        {0, 0, 0, 0, 0, 1, -2048.5f, 1024.25f, 1, 1, 1, 1},
        {64, 0, 0, 0, 0, 1, 2048.5f, 1024.25f, 1, 1, 1, 1},
        {0, 64, 0, 0, 0, 1, -2048.5f, -1024.75f, 1, 1, 1, 1},
        // 2-way blend cobble/dirt (tri 1)
        {0, 0, 10, 0, 0, 1, 0, 0, 0.25f, 0.5f, 0.75f, 0.8f},
        {64, 0, 10, 0, 0, 1, 1, 0, 0.25f, 0.5f, 0.75f, 0.8f},
        {0, 64, 10, 0, 0, 1, 0, 1, 0.25f, 0.5f, 0.75f, 0.8f},
        // Animated foliage tri A (kept: u in [0.1, 0.4] -> opaque half)
        {10, 10, 100, 0, 1, 0, 0.1f, 0.1f, 0.8f, 0.4f, 0.6f, 1.0f},
        {30, 10, 100, 0, 1, 0, 0.4f, 0.1f, 0.8f, 0.4f, 0.6f, 1.0f},
        {10, 10, 120, 0, 1, 0, 0.1f, 0.4f, 0.8f, 0.4f, 0.6f, 1.0f},
        // Animated foliage tri B (trimmed: u in [0.65, 0.9] -> transparent alpha=0 half!)
        {40, 10, 100, 0, 1, 0, 0.65f, 0.1f, 0.8f, 0.4f, 0.6f, 1.0f},
        {60, 10, 100, 0, 1, 0, 0.90f, 0.1f, 0.8f, 0.4f, 0.6f, 1.0f},
        {40, 10, 120, 0, 1, 0, 0.65f, 0.4f, 0.8f, 0.4f, 0.6f, 1.0f},
        // Clear architectural glass
        {100, 0, 0, 1, 0, 0, 0, 0, 1, 1, 1, 1},
        {100, 64, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1},
        {100, 0, 64, 1, 0, 0, 0, 1, 1, 1, 1, 1},
        // Stained glass
        {120, 0, 0, 1, 0, 0, 0, 0, 1, 1, 1, 1},
        {120, 64, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1},
        {120, 0, 64, 1, 0, 0, 0, 1, 1, 1, 1, 1},
        // Non-shadow-casting emissive strip
        {140, 0, 20, -1, 0, 0, 0, 0, 1, 1, 1, 1},
        {140, 16, 20, -1, 0, 0, 1, 0, 1, 1, 1, 1},
        {140, 0, 80, -1, 0, 0, 0, 1, 1, 1, 1, 1},
        // Water surface
        {0, 100, -4, 0, 0, 1, 0, 0, 1, 1, 1, 1},
        {64, 100, -4, 0, 0, 1, 1, 0, 1, 1, 1, 1},
        {0, 164, -4, 0, 0, 1, 0, 1, 1, 1, 1, 1},
    };
    std::vector<uint32_t> indices(verts.size());
    for (uint32_t i = 0; i < verts.size(); ++i) indices[i] = i;

    const auto modelBytes = MakeModelRes(verts, indices, {
        {"materials/wood_deck.vmat", 0, 3},
        {"materials/cobble_blend.vmat", 3, 3},
        {"materials/canopy_leaves.vmat", 6, 6},
        {"materials/storefront_glass.vmat", 12, 3},
        {"materials/church_stained_glass.vmat", 15, 3},
        {"materials/wall_strip_emissive.vmat", 18, 3},
        {"materials/courtyard_water.vmat", 21, 3},
    });

    const auto woodMat = MakeMaterialRes("csgo_environment.vfx", {}, {{"g_flRoughnessScaleFactor", 0.35}}, {},
        {{"g_tColor", "materials/tex/wood_color.vtex"}, {"g_tNormal", "materials/tex/wood_normal.vtex"}},
        {{"PhysicsSurfaceProperties", "wood"}});
    const auto blendMat = MakeMaterialRes("csgo_simple_2way_blend.vfx", {}, {}, {},
        {{"g_tColorA", "materials/tex/cobble_color.vtex"}, {"g_tColorB", "materials/tex/dirt_color.vtex"}},
        {{"PhysicsSurfaceProperties", "cobble"}, {"PhysicsSurfaceProperties2", "dirt"}});
    const auto leafMat = MakeMaterialRes("csgo_foliage.vfx",
        {{"F_ALPHA_TEST", 1}, {"F_VERTEX_ANIMATION", 1}},
        {{"g_flAlphaTestReference", 0.5}, {"g_flSwayAmount", 2.5}, {"g_flSwaySpeed", 1.2}, {"g_flSwayNoiseScale", 1.0}, {"g_flSwayFalloff", 1.0},
         {"g_flFlutterAmount", 0.8}, {"g_flFlutterSpeed", 2.0}, {"g_flFlutterNoiseScale", 1.5}, {"g_flFlutterFalloff", 1.0}},
        {},
        {{"g_tColor", "materials/tex/leaf_cutout.vtex"}, {"g_tNoiseMap", "materials/tex/perlin_a_z000_tga_8c53a467.vtex"}},
        {{"PhysicsSurfaceProperties", "foliage"}});
    const auto glassMat = MakeMaterialRes("csgo_glass.vfx", {{"F_TRANSLUCENT", 1}}, {}, {},
        {{"g_tColor", "materials/tex/glass_tint.vtex"}}, {{"PhysicsSurfaceProperties", "glass"}});
    const auto stainedMat = MakeMaterialRes("csgo_complex.vfx", {}, {}, {},
        {{"g_tColor", "materials/tex/stained_color.vtex"}}, {{"PhysicsSurfaceProperties", "glass"}});
    const auto emissiveMat = MakeMaterialRes("csgo_complex.vfx",
        {{"F_DO_NOT_CAST_SHADOWS", 1}, {"F_SELF_ILLUM", 1}},
        {{"g_flSelfIllumBrightness", 3.0}, {"g_flSelfIllumScale", 1.0}},
        {{"g_vSelfIllumTint", {1.0, 0.9, 0.7, 1.0}}},
        {{"g_tColor", "materials/tex/strip_color.vtex"}, {"g_tSelfIllumMask", "materials/tex/strip_color.vtex"}},
        {{"PhysicsSurfaceProperties", "glass"}});
    const auto waterMat = MakeMaterialRes("csgo_water_fancy.vfx", {}, {}, {}, {}, {{"PhysicsSurfaceProperties", "water"}});

    // Identity 3x4 transform
    TestKv identityXform = TestKv::MakeArr({
        TestKv::MakeArr({TestKv::MakeDouble(1), TestKv::MakeDouble(0), TestKv::MakeDouble(0), TestKv::MakeDouble(0)}),
        TestKv::MakeArr({TestKv::MakeDouble(0), TestKv::MakeDouble(1), TestKv::MakeDouble(0), TestKv::MakeDouble(0)}),
        TestKv::MakeArr({TestKv::MakeDouble(0), TestKv::MakeDouble(0), TestKv::MakeDouble(1), TestKv::MakeDouble(0)}),
    });
    TestKv worldNode = TestKv::MakeObj({
        {"m_sceneObjects", TestKv::MakeArr({TestKv::MakeObj({
                               {"m_renderableModel", TestKv::MakeStr("models/test_scene.vmdl")},
                               {"m_vTransform", identityXform},
                           })})},
        {"m_aggregateSceneObjects", TestKv::MakeArr({})},
        {"m_materialOverrides", TestKv::MakeArr({})},
    });
    const auto worldNodeBytes = MakeCompiledResource({{"DATA", EncodeLegacyKv3(worldNode)}});

    auto vpk = std::make_shared<Vpk>(MakeVpk({
        {"maps/de_test/world_node_0.vwnod_c", worldNodeBytes},
        {"models/test_scene.vmdl_c", modelBytes},
        {"materials/wood_deck.vmat_c", woodMat},
        {"materials/cobble_blend.vmat_c", blendMat},
        {"materials/canopy_leaves.vmat_c", leafMat},
        {"materials/storefront_glass.vmat_c", glassMat},
        {"materials/church_stained_glass.vmat_c", stainedMat},
        {"materials/wall_strip_emissive.vmat_c", emissiveMat},
        {"materials/courtyard_water.vmat_c", waterMat},
        {"materials/tex/wood_color.vtex_c", MakeBcMippedTex(20 /*BC7*/, 512, 16)},
        {"materials/tex/wood_normal.vtex_c", MakeBcMippedTex(21 /*ATI2N*/, 256, 16)},
        {"materials/tex/cobble_color.vtex_c", MakeRgba8MippedTex(512, 120, 115, 110, 255)},
        {"materials/tex/dirt_color.vtex_c", MakeRgba8MippedTex(512, 90, 70, 50, 255)},
        {"materials/tex/leaf_cutout.vtex_c", MakeRgba8MippedTex(64, 60, 140, 40, 255, true /*right half alpha=0*/)},
        {"materials/tex/perlin_a_z000_tga_8c53a467.vtex_c", MakeVolumeNoiseTex(8)},
        {"materials/tex/glass_tint.vtex_c", MakeRgba8MippedTex(64, 200, 220, 230, 128)},
        {"materials/tex/stained_color.vtex_c", MakeRgba8MippedTex(64, 220, 60, 40, 255)},
        {"materials/tex/strip_color.vtex_c", MakeRgba8MippedTex(64, 255, 240, 200, 255)},
    }), "de_test.vpk");

    PackageSet resources;
    resources.Add(vpk);
    CasterStats stats{};
    std::vector<std::string> warnings;
    const std::vector<uint8_t> packed = BuildVisualCasters(*vpk, resources, stats, warnings);
    Check(packed.size() > 8 && std::memcmp(packed.data(), "MVMCAST8", 8) == 0, "BuildVisualCasters emits MVMCAST8 header");
    Check(stats.rtMaterials == 7 && stats.rtBlendMaterials == 1 && stats.rtGlassTriangles == 3 && stats.rtEmissiveTriangles == 1,
          "CasterStats reports RT materials, blend meta, glass/water tris, and emissive tris");

    std::string raw(reinterpret_cast<const char *>(packed.data()), packed.size());
    std::istringstream in(raw, std::ios::binary);
    VisualCasters vc;
    std::string err;
    Check(ReadVisualCasters(in, vc, err), "ReadVisualCasters parses MVMCAST8 cleanly");
    if (!err.empty()) std::printf("  ReadVisualCasters error: %s\n", err.c_str());

    // Legacy MVMCAST7 compatibility preserved
    Check(vc.renderGeometry && vc.rigidIndices.size() == 9 && vc.batches.size() == 1 && vc.glass.size() == 1 && vc.water.size() == 3,
          "Legacy MVMCAST7 rigid/cutout/stained-glass/water fields remain intact inside MVMCAST8");

    // MVMCAST8 RT scene verification
    Check(vc.hasRtScene && vc.rt != nullptr, "VisualCasters::hasRtScene populated");
    const auto &rt = *vc.rt;
    const auto &opPart = rt.partitions[size_t(RtMeshCategory::StaticOpaque)];
    const auto &animPart = rt.partitions[size_t(RtMeshCategory::AnimFoliage)];
    const auto &stainedPart = rt.partitions[size_t(RtMeshCategory::StainedGlass)];
    const auto &clearPart = rt.partitions[size_t(RtMeshCategory::ClearGlassWater)];
    const auto &emisPart = rt.partitions[size_t(RtMeshCategory::EmissiveOnly)];

    Check(opPart.triMaterialIds.size() == 2, "StaticOpaque holds wood + 2-way blend (2 tris)");
    Check(animPart.triMaterialIds.size() == 1 && rt.foliageBatches.size() == 1 &&
              rt.foliageBatches[0].sway.x == 2.5f && rt.foliageBatches[0].vertRange.y == 3u,
          "AnimFoliage trimmed transparent leaf card (2->1 tri) and recorded FoliageAnimBatchParams");
    Check(stainedPart.triMaterialIds.size() == 1, "StainedGlass partition holds 1 tri");
    Check(clearPart.triMaterialIds.size() == 2, "ClearGlassWater partition holds clear glass + water (2 tris)");
    Check(emisPart.triMaterialIds.size() == 1, "EmissiveOnly partition holds non-shadow emissive strip (1 tri)");

    // Verify large FP32 UVs survived bit-exact on wood deck
    bool foundLargeUv = false;
    for (const auto &v : opPart.vertices) {
        if (v.uv.x == -2048.5f && v.uv.y == 1024.25f) foundLargeUv = true;
    }
    Check(foundLargeUv, "FP32 world-tiled UVs (-2048.5, 1024.25) preserved bit-exact in RayVertex");

    // Verify material classes, BlendMaterialMeta, emissive HDR, mip-capped textures, and 3D noise
    bool foundWood = false, foundBlend = false, foundEmissive = false;
    for (size_t i = 0; i < rt.materials.size(); ++i) {
        const auto &m = rt.materials[i];
        const auto &meta = rt.materialMeta[i];
        if (meta.name == "wood_deck") {
            const uint32_t albedoTex = RtUnpackLo16(m.albedo_normalTex);
            const uint32_t normalTex = RtUnpackHi16(m.albedo_normalTex);
            foundWood = meta.materialClass == RT_MAT_CLASS_WOOD &&
                        albedoTex != RT_INVALID_TEX16 && rt.textures[albedoTex].width == 256 &&
                        rt.textures[albedoTex].format == RtTextureFormat::BC7 &&
                        normalTex != RT_INVALID_TEX16 && rt.textures[normalTex].width == 128 &&
                        rt.textures[normalTex].format == RtTextureFormat::BC5;
        }
        if (meta.name == "cobble_blend") {
            foundBlend = m.blendMetaIdx != RT_INVALID_INDEX &&
                         rt.blendMeta[m.blendMetaIdx].layerClasses.x == RT_MAT_CLASS_STONE_COBBLE &&
                         rt.blendMeta[m.blendMetaIdx].layerClasses.y == RT_MAT_CLASS_DIRT_SAND &&
                         rt.blendMeta[m.blendMetaIdx].layerClasses.w == 2u;
        }
        if (meta.name == "wall_strip_emissive") {
            foundEmissive = (m.flagsAndClass & RT_MAT_FLAG_EMISSIVE) != 0 &&
                            (m.flagsAndClass & RT_MAT_FLAG_NO_SHADOW) != 0 &&
                            m.emissiveHdr.x > 7.5f; // pow(2, 3.0) = 8.0
        }
    }
    Check(foundWood, "wood_deck classified WOOD with BC7 256^2 albedo and BC5 128^2 normal");
    Check(foundBlend, "cobble_blend emitted BlendMaterialMeta (STONE_COBBLE + DIRT_SAND)");
    Check(foundEmissive, "wall_strip_emissive preserves NO_SHADOW + HDR emissive radiance");
    Check(rt.foliageNoise.width == 8 && rt.foliageNoise.height == 8 && rt.foliageNoise.depth == 8 &&
              rt.foliageNoise.rgba[0] == 42,
          "3D foliage Perlin noise packed into MVMCAST8");

    // Verify fail-closed on truncated MVMCAST8 (preserves previous VisualCasters!)
    std::string truncated = raw.substr(0, raw.size() - 16);
    std::istringstream badIn(truncated, std::ios::binary);
    std::string badErr;
    Check(!ReadVisualCasters(badIn, vc, badErr) && vc.hasRtScene && vc.rt->materials.size() == 7,
          "Truncated MVMCAST8 rejected cleanly while preserving prior VisualCasters");
}

static void TestDeCacheMaterialClassificationAndRoughInNormalAlpha() {
    // Regression tests from live de_cache forensic audit (#335):
    // 0..2:   factory_window_gate_01 (csgo_environment.vfx, F_ALPHA_TEST, surf=chainlink, BC7 normal) -> METAL + ROUGH_IN_NORMAL_ALPHA
    // 3..5:   ch2_sheet_glass_02 (csgo_simple_3layer_parallax.vfx, opaque, surf=glass, 3 color layers, BC7 normal) -> PLASTIC_TILE, NOT GLASS, NOT 3WAY_BLEND, + ROUGH_IN_NORMAL_ALPHA
    // 6..8:   ch2_window_plastic_01 (csgo_glass.vfx, translucent, surf=glass, BC7 normal) -> GLASS, NO ROUGH_IN_NORMAL_ALPHA, r=0.05
    // 9..11:  dummy_normal_wall (csgo_environment.vfx, opaque, 4x4 BC7 default_normal) -> CONCRETE, NO ROUGH_IN_NORMAL_ALPHA, r=0.70
    // 12..14: legacy_brick (csgo_lightmappedgeneric.vfx, opaque, 16x16 BC7 normal) -> STONE_COBBLE, NO ROUGH_IN_NORMAL_ALPHA
    // 15..17: authored_rough_metal (csgo_environment_blend.vfx, surf=metal, g_flRoughnessScaleFactor=0.45, BC7 normal) -> METAL, ROUGH_IN_NORMAL_ALPHA, r=0.45
    const std::vector<TestVert> verts = {
        {0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1},   {32, 0, 0, 0, 0, 1, 1, 0, 1, 1, 1, 1},   {0, 32, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1},
        {40, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1},  {72, 0, 0, 0, 0, 1, 1, 0, 1, 1, 1, 1},   {40, 32, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1},
        {80, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1},  {112, 0, 0, 0, 0, 1, 1, 0, 1, 1, 1, 1},  {80, 32, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1},
        {120, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1}, {152, 0, 0, 0, 0, 1, 1, 0, 1, 1, 1, 1},  {120, 32, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1},
        {160, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1}, {192, 0, 0, 0, 0, 1, 1, 0, 1, 1, 1, 1},  {160, 32, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1},
        {200, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1}, {232, 0, 0, 0, 0, 1, 1, 0, 1, 1, 1, 1},  {200, 32, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1},
    };
    std::vector<uint32_t> indices(verts.size());
    for (uint32_t i = 0; i < verts.size(); ++i) indices[i] = i;

    const auto modelBytes = MakeModelRes(verts, indices, {
        {"materials/factory_window_gate_01.vmat", 0, 3},
        {"materials/ch2_sheet_glass_02.vmat", 3, 3},
        {"materials/ch2_window_plastic_01.vmat", 6, 3},
        {"materials/dummy_normal_wall.vmat", 9, 3},
        {"materials/legacy_brick.vmat", 12, 3},
        {"materials/authored_rough_metal.vmat", 15, 3},
    });

    const auto gateMat = MakeMaterialRes("csgo_environment.vfx", {{"F_ALPHA_TEST", 1}}, {{"g_flAlphaTestReference", 0.5}}, {},
        {{"g_tColor", "materials/tex/cutout_opaque.vtex"}, {"g_tNormal", "materials/tex/normal_bc7_16.vtex"}},
        {{"PhysicsSurfaceProperties", "chainlink"}});
    const auto parallaxMat = MakeMaterialRes("csgo_simple_3layer_parallax.vfx", {}, {}, {},
        {{"g_tColorA", "materials/tex/opaque_bc7_16.vtex"}, {"g_tColorB", "materials/tex/opaque_bc7_16.vtex"},
         {"g_tColorC", "materials/tex/opaque_bc7_16.vtex"}, {"g_tNormal", "materials/tex/normal_bc7_16.vtex"}},
        {{"PhysicsSurfaceProperties", "glass"}});
    const auto clearGlassMat = MakeMaterialRes("csgo_glass.vfx", {{"F_DO_NOT_CAST_SHADOWS", 1}}, {}, {},
        {{"g_tColor", "materials/tex/opaque_bc7_16.vtex"}, {"g_tNormal", "materials/tex/normal_bc7_16.vtex"}},
        {{"PhysicsSurfaceProperties", "glass"}});
    const auto dummyNormMat = MakeMaterialRes("csgo_environment.vfx", {}, {}, {},
        {{"g_tColor", "materials/tex/opaque_bc7_16.vtex"}, {"g_tNormal", "materials/tex/default_normal_4.vtex"}}, {});
    const auto legacyBrickMat = MakeMaterialRes("csgo_lightmappedgeneric.vfx", {}, {}, {},
        {{"g_tColor", "materials/tex/opaque_bc7_16.vtex"}, {"g_tNormal", "materials/tex/normal_bc7_16.vtex"}}, {});
    const auto authoredRoughMat = MakeMaterialRes("csgo_environment_blend.vfx", {}, {{"g_flRoughnessScaleFactor", 0.45}}, {},
        {{"g_tColorA", "materials/tex/opaque_bc7_16.vtex"}, {"g_tColorB", "materials/tex/opaque_bc7_16.vtex"},
         {"g_tNormal1", "materials/tex/normal_bc7_16.vtex"}},
        {{"PhysicsSurfaceProperties1", "metal"}, {"PhysicsSurfaceProperties2", "dirt"}});

    TestKv identityXform = TestKv::MakeArr({
        TestKv::MakeArr({TestKv::MakeDouble(1), TestKv::MakeDouble(0), TestKv::MakeDouble(0), TestKv::MakeDouble(0)}),
        TestKv::MakeArr({TestKv::MakeDouble(0), TestKv::MakeDouble(1), TestKv::MakeDouble(0), TestKv::MakeDouble(0)}),
        TestKv::MakeArr({TestKv::MakeDouble(0), TestKv::MakeDouble(0), TestKv::MakeDouble(1), TestKv::MakeDouble(0)}),
    });
    TestKv worldNode = TestKv::MakeObj({
        {"m_sceneObjects", TestKv::MakeArr({TestKv::MakeObj({
                               {"m_renderableModel", TestKv::MakeStr("models/cache_mats.vmdl")},
                               {"m_vTransform", identityXform},
                           })})},
        {"m_aggregateSceneObjects", TestKv::MakeArr({})},
        {"m_materialOverrides", TestKv::MakeArr({})},
    });
    const auto worldNodeBytes = MakeCompiledResource({{"DATA", EncodeLegacyKv3(worldNode)}});

    auto vpk = std::make_shared<Vpk>(MakeVpk({
        {"maps/de_cache_test/world_node_0.vwnod_c", worldNodeBytes},
        {"models/cache_mats.vmdl_c", modelBytes},
        {"materials/factory_window_gate_01.vmat_c", gateMat},
        {"materials/ch2_sheet_glass_02.vmat_c", parallaxMat},
        {"materials/ch2_window_plastic_01.vmat_c", clearGlassMat},
        {"materials/dummy_normal_wall.vmat_c", dummyNormMat},
        {"materials/legacy_brick.vmat_c", legacyBrickMat},
        {"materials/authored_rough_metal.vmat_c", authoredRoughMat},
        {"materials/tex/cutout_opaque.vtex_c", MakeRgba8MippedTex(16, 128, 128, 128, 255, true)},
        {"materials/tex/opaque_bc7_16.vtex_c", MakeBcMippedTex(20 /*BC7*/, 16, 16)},
        {"materials/tex/normal_bc7_16.vtex_c", MakeBcMippedTex(20 /*BC7*/, 16, 16)},
        {"materials/tex/default_normal_4.vtex_c", MakeBcMippedTex(20 /*BC7*/, 4, 16)},
    }), "de_cache_test.vpk");

    PackageSet resources;
    resources.Add(vpk);
    CasterStats stats{};
    std::vector<std::string> warnings;
    const std::vector<uint8_t> packed = BuildVisualCasters(*vpk, resources, stats, warnings);

    std::string raw(reinterpret_cast<const char *>(packed.data()), packed.size());
    std::istringstream in(raw, std::ios::binary);
    VisualCasters vc;
    std::string err;
    Check(ReadVisualCasters(in, vc, err) && vc.hasRtScene && vc.rt != nullptr, "de_cache regression VPK builds and loads MVMCAST8");
    if (!vc.rt) return;

    bool okGate = false, okParallax = false, okClear = false, okDummy = false, okLegacy = false, okAuthored = false;
    for (size_t i = 0; i < vc.rt->materials.size(); ++i) {
        const auto &m = vc.rt->materials[i];
        const auto &meta = vc.rt->materialMeta[i];
        const uint32_t fl = m.flagsAndClass & 0x00FFFFFFu;
        const uint32_t mc = (m.flagsAndClass >> 24u) & 0x0Fu;
        if (meta.name == "factory_window_gate_01") {
            okGate = (mc == RT_MAT_CLASS_METAL) && (meta.materialClass == RT_MAT_CLASS_METAL) &&
                     ((fl & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) != 0u) && (std::fabs(m.roughnessScale - 1.0f) < 1e-4f);
        } else if (meta.name == "ch2_sheet_glass_02") {
            okParallax = (mc == RT_MAT_CLASS_PLASTIC_TILE) && (meta.materialClass == RT_MAT_CLASS_PLASTIC_TILE) &&
                         ((fl & (RT_MAT_FLAG_TWO_WAY_BLEND | RT_MAT_FLAG_THREE_WAY_BLEND)) == 0u) &&
                         (m.blendMetaIdx == RT_INVALID_INDEX) &&
                         ((fl & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) != 0u) && (std::fabs(m.roughnessScale - 1.0f) < 1e-4f);
        } else if (meta.name == "ch2_window_plastic_01") {
            okClear = (mc == RT_MAT_CLASS_GLASS) && ((fl & RT_MAT_FLAG_GLASS_CLEAR) != 0u) &&
                      ((fl & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) == 0u) && (std::fabs(m.roughnessScale - 0.05f) < 1e-4f);
        } else if (meta.name == "dummy_normal_wall") {
            okDummy = (mc == RT_MAT_CLASS_CONCRETE) && ((fl & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) == 0u) &&
                      (std::fabs(m.roughnessScale - 0.70f) < 1e-4f);
        } else if (meta.name == "legacy_brick") {
            okLegacy = (mc == RT_MAT_CLASS_STONE_COBBLE) && ((fl & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) == 0u);
        } else if (meta.name == "authored_rough_metal") {
            okAuthored = (mc == RT_MAT_CLASS_METAL) && ((fl & RT_MAT_FLAG_TWO_WAY_BLEND) != 0u) &&
                         ((fl & RT_MAT_FLAG_ROUGH_IN_NORMAL_ALPHA) != 0u) && (std::fabs(m.roughnessScale - 0.45f) < 1e-4f);
        }
    }
    Check(okGate, "factory_window_gate_01 (surf=chainlink) classified METAL (not GLASS) + ROUGH_IN_NORMAL_ALPHA");
    Check(okParallax, "ch2_sheet_glass_02 (csgo_simple_3layer_parallax) classified PLASTIC_TILE, not GLASS/3WAY_BLEND + ROUGH_IN_NORMAL_ALPHA");
    Check(okClear, "ch2_window_plastic_01 (csgo_glass.vfx) stays GLASS with r=0.05 and no ROUGH_IN_NORMAL_ALPHA");
    Check(okDummy, "4x4 placeholder default_normal_tga skips ROUGH_IN_NORMAL_ALPHA and keeps r=0.70");
    Check(okLegacy, "legacy csgo_lightmappedgeneric skips ROUGH_IN_NORMAL_ALPHA");
    Check(okAuthored, "authored g_flRoughnessScaleFactor=0.45 preserved alongside ROUGH_IN_NORMAL_ALPHA");
}

int main() {
    TestAbiAndOctNormals();
    TestMipCappedAndVolumeTextures();
    TestMvmCast8EndToEnd();
    TestDeCacheMaterialClassificationAndRoughInNormalAlpha();
    std::printf(g_failures ? "%d FAILED\n" : "ALL PASSED\n", g_failures);
    return g_failures ? 1 : 0;
}
