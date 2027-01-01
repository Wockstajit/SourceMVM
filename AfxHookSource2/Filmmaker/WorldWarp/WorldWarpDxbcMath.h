#pragma once

// DXBC work for WorldWarp (Inception, Rolling Horizon, World Wave, World Fold).
//
// Triangle lists (nearly everything): BuildTessellationDxbc turns the compiled WarpHS / WarpDS
// templates (WorldWarpShader.h, position only) into a hull and domain shader that sit behind one of
// CS2's own vertex shaders. The game's output signature is copied over, every other output is carried
// through, and only the position is bent. One pair serves every vertex shader with that signature.
//
// Everything else (strips): PatchVertexShaderDxbc splices the same bend into the vertex shader
// itself, right before `ret`. No subdivision there.
//
// Both read CS2's live PerViewConstantBuffer_t (registers 0-3 world to clip by columns, register 24
// world to camera offset) and WarpConstants in b13.

#include "../Environment/EnvironmentDxbcHash.h"
#include "../Relight/RelightIrradianceMath.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace Filmmaker::WorldWarpDxbc {

using Words = Relight::IrradianceDxbc::Words;
using Operand = Relight::IrradianceDxbc::Operand;

constexpr unsigned kSnippetNativeViewSlot = 12; // placeholder slot in WarpSnippetVS, rewritten to perViewSlot
constexpr unsigned kNativeViewRows = 25;        // rows of PerViewConstantBuffer_t the bend reads
constexpr unsigned kWarpConstantSlot = 13;      // live WarpConstants bound during WorldWarp draws
constexpr unsigned kWarpConstantRows = 10;

// SM4/SM5 opcode numbers (from d3d11TokenizedProgramFormat.hpp).
constexpr unsigned kOpRet = 62;
constexpr unsigned kOpCustomData = 53;
constexpr unsigned kOpDclConstantBuffer = 89;
constexpr unsigned kOpDclOutputSiv = 103;
constexpr unsigned kOpDclTemps = 104;
constexpr unsigned kOpDclIndexableTemp = 105;
constexpr unsigned kOpDclGlobalFlags = 106;
constexpr unsigned kSbNamePosition = 1; // D3D10_SB_NAME_POSITION

struct WarpSnippet {
	Words body;
	unsigned tempCount = 0;
	bool valid = false;
};

inline bool IsDeclarationOpcode(unsigned op) {
	// DCL_RESOURCE (88) .. DCL_GLOBAL_FLAGS (106), plus SM5 DCL_STREAM..DCL_THREAD_GROUP_SHARED_MEMORY (141..164)
	return (op >= 88 && op <= 106) || (op >= 141 && op <= 165);
}

inline uint32_t ReadU32(const uint8_t* p, size_t at) {
	uint32_t v = 0;
	std::memcpy(&v, p + at, 4);
	return v;
}

inline bool ExtractProgramChunk(const void* data, size_t size, size_t& outChunkAt, Words& outCode) {
	outChunkAt = 0;
	outCode.clear();
	if (!data || size < 32 || size > 16u * 1024u * 1024u)
		return false;
	const auto* p = static_cast<const uint8_t*>(data);
	if (ReadU32(p, 0) != 0x43425844u || ReadU32(p, 24) != size) // 'DXBC'
		return false;
	const unsigned chunks = ReadU32(p, 28);
	if (chunks == 0 || chunks > (size - 32) / 4)
		return false;
	for (unsigned i = 0; i < chunks; ++i) {
		const size_t at = ReadU32(p, 32 + i * 4);
		if (at < 32 + chunks * 4 || at > size - 8)
			return false;
		const uint32_t tag = ReadU32(p, at);
		const uint32_t len = ReadU32(p, at + 4);
		if (len > size - at - 8)
			return false;
		if (tag == 0x52444853u || tag == 0x58454853u) { // 'SHDR' or 'SHEX'
			if (outChunkAt || len < 8 || (len % 4) != 0)
				return false;
			outChunkAt = at;
			outCode.resize(len / 4);
			std::memcpy(outCode.data(), p + at + 8, len);
		}
	}
	if (!outChunkAt || outCode.size() < 2 || outCode[1] != outCode.size())
		return false;
	return true;
}

// The container again with a new program (its length word set here) and, when given, new input and
// output signatures, signed with the retail checksum.
inline void RebuildContainer(const void* data, size_t programChunkAt, Words code,
	const std::vector<uint8_t>* input, const std::vector<uint8_t>* output, std::vector<uint8_t>& out) {
	code[1] = static_cast<uint32_t>(code.size());
	const auto* p = static_cast<const uint8_t*>(data);
	const unsigned chunks = ReadU32(p, 28);
	out.assign(p, p + 32 + chunks * 4);
	auto put = [&](size_t at, uint32_t value) { std::memcpy(out.data() + at, &value, 4); };
	for (unsigned i = 0; i < chunks; ++i) {
		const size_t at = ReadU32(p, 32 + i * 4);
		const uint32_t tag = ReadU32(p, at);
		const size_t dst = out.size();
		put(32 + i * 4, static_cast<uint32_t>(dst));
		out.insert(out.end(), p + at, p + at + 8);
		const std::vector<uint8_t>* swap = tag == 0x4e475349u ? input : tag == 0x4e47534fu ? output : nullptr;
		if (at == programChunkAt) {
			out.resize(dst + 8 + code.size() * 4);
			std::memcpy(out.data() + dst + 8, code.data(), code.size() * 4);
		} else if (swap) {
			out.insert(out.end(), swap->begin(), swap->end());
		} else {
			out.insert(out.end(), p + at + 8, p + at + 8 + ReadU32(p, at + 4));
		}
		put(dst + 4, static_cast<uint32_t>(out.size() - dst - 8));
	}
	put(24, static_cast<uint32_t>(out.size()));
	Environment::DxbcHash::ComputeHashRetail(
		out.data() + 20, static_cast<uint32_t>(out.size() - 20), out.data() + 4);
}

// Finds the word index of the first immediate dimension index inside an operand (skipping
// any extended operand modifier tokens). Returns 0 if the operand has no 1D/2D immediate index.
inline size_t OperandIndexWord(const Words& code, const Operand& o) {
	size_t idx = o.start + 1;
	uint32_t ext = code[o.start];
	while (ext & 0x80000000u) {
		if (idx >= o.end) return 0;
		ext = code[idx++];
	}
	return idx < o.end ? idx : 0;
}

// Extracts the executable instruction body from a D3DCompile-compiled WarpSnippetVS (`vs_5_0`).
// Requirements on WarpSnippetVS:
//   - Input v0 = float4 clipIn (SV_Position from the original shader)
//   - Output o0 = float4 outPos (SV_Position)
//   - cb12 = NativeView (kNativeViewRows rows)
//   - cb13 = WarpConstants (kWarpConstantRows rows)
//   - Single return at the end, no immediate constant buffers or indexable temps.
inline bool ExtractWarpSnippet(const void* data, size_t size, WarpSnippet& out) {
	out = {};
	size_t chunkAt = 0;
	Words code;
	if (!ExtractProgramChunk(data, size, chunkAt, code))
		return false;
	if ((code[0] >> 16) != 1) // must be Vertex Shader
		return false;

	size_t bodyStart = 0;
	size_t bodyEnd = 0;
	for (size_t at = 2; at < code.size();) {
		const unsigned op = code[at] & 2047u;
		size_t count = (code[at] >> 24) & 127u;
		if (op == kOpCustomData)
			return false; // snippet must not contain immediate constant buffers
		if (count == 0 || count > code.size() - at)
			return false;
		const size_t end = at + count;
		if (op == kOpDclIndexableTemp)
			return false;
		if (op == kOpDclTemps) {
			if (count != 2) return false;
			out.tempCount = code[at + 1];
		} else if (IsDeclarationOpcode(op)) {
			// skip other declarations
		} else {
			if (bodyStart == 0) bodyStart = at;
			if (op == kOpRet) {
				if (end != code.size()) return false; // snippet must have a single ret at the end
				bodyEnd = at;
				break;
			}
		}
		at = end;
	}
	if (bodyStart == 0 || bodyEnd <= bodyStart || out.tempCount == 0)
		return false;
	out.body.assign(code.begin() + bodyStart, code.begin() + bodyEnd);
	out.valid = true;
	return true;
}

// Relocates the extracted snippet body for a specific target CS2 Vertex Shader:
//   v0   -> r[savedPosTemp]
//   r[t] -> r[snippetTempBase + t]
//   o0   -> o[posReg]
//   cb12 -> cb[perViewSlot]
inline bool RelocateSnippetBody(const WarpSnippet& snippet, unsigned savedPosTemp,
	unsigned snippetTempBase, unsigned posReg, unsigned perViewSlot, Words& outBody) {
	outBody = snippet.body;
	for (size_t at = 0; at < outBody.size();) {
		const unsigned op = outBody[at] & 2047u;
		const size_t count = (outBody[at] >> 24) & 127u;
		if (count == 0 || count > outBody.size() - at)
			return false;
		const size_t end = at + count;
		size_t cursor = at;
		uint32_t ext = outBody[cursor];
		while (ext & 0x80000000u) {
			if (++cursor >= end) return false;
			ext = outBody[cursor];
		}
		++cursor;

		while (cursor < end) {
			Operand o;
			if (!Relight::IrradianceDxbc::ReadOperand(outBody, cursor, end, o))
				return false;
			const size_t idxWord = OperandIndexWord(outBody, o);
			if (o.type == 0) { // TEMP r[t]
				if (!idxWord) return false;
				outBody[idxWord] = snippetTempBase + outBody[idxWord];
			} else if (o.type == 1) { // INPUT v0 -> TEMP r[savedPosTemp]
				if (!idxWord || o.index != 0) return false;
				outBody[o.start] = (outBody[o.start] & ~(0xFFu << 12)) | (0u << 12);
				outBody[idxWord] = savedPosTemp;
			} else if (o.type == 2) { // OUTPUT o0 -> OUTPUT o[posReg]
				if (!idxWord || o.index != 0) return false;
				outBody[idxWord] = posReg;
			} else if (o.type == 8) { // CONSTANT_BUFFER cb[slot][row]
				if (!idxWord) return false;
				if (outBody[idxWord] == kSnippetNativeViewSlot)
					outBody[idxWord] = perViewSlot;
			}
		}
		at = end;
	}
	return true;
}

// Patches a native CS2 3D Vertex Shader DXBC container so its SV_Position output is deformed
// by `snippet` right before every `ret`. Preserves all other outputs (normals, UVs, world pos,
// tangent basis, color) and re-signs the DXBC retail MD5 checksum.
inline bool PatchVertexShaderDxbc(const void* origData, size_t origSize,
	unsigned perViewSlot, const WarpSnippet& snippet, std::vector<uint8_t>& outDxbc) {
	outDxbc.clear();
	if (!snippet.valid || perViewSlot >= kWarpConstantSlot)
		return false;

	size_t programChunkAt = 0;
	Words code;
	if (!ExtractProgramChunk(origData, origSize, programChunkAt, code))
		return false;
	if ((code[0] >> 16) != 1) // Vertex Shader only
		return false;

	unsigned posReg = ~0u;
	unsigned origTemps = 0;
	size_t tempsDeclAt = 0;
	size_t perViewCbDeclAt = 0;
	size_t lastCbDeclEnd = 0;
	size_t declEnd = 0;

	// Pass 1: inspect declarations.
	for (size_t at = 2; at < code.size();) {
		const unsigned op = code[at] & 2047u;
		size_t count = (code[at] >> 24) & 127u;
		if (op == kOpCustomData) {
			if (at + 1 >= code.size()) return false;
			count = code[at + 1];
		}
		if (count == 0 || count > code.size() - at)
			return false;
		const size_t end = at + count;

		if (op == kOpDclConstantBuffer) {
			if (count != 4) return false;
			const unsigned slot = code[at + 2];
			if (slot == kWarpConstantSlot)
				return false; // b13 already occupied by this shader
			if (slot == perViewSlot)
				perViewCbDeclAt = at;
			lastCbDeclEnd = end;
		} else if (op == kOpDclOutputSiv) {
			if (count >= 4 && code[end - 1] == kSbNamePosition) {
				size_t c = at + 1;
				Operand o;
				if (!Relight::IrradianceDxbc::ReadOperand(code, c, end - 1, o))
					return false;
				if (o.type == 2 && o.index != ~0u)
					posReg = o.index;
			}
		} else if (op == kOpDclTemps) {
			if (count != 2) return false;
			tempsDeclAt = at;
			origTemps = code[at + 1];
		} else if (!IsDeclarationOpcode(op) && op != kOpCustomData) {
			declEnd = at;
			break;
		}
		at = end;
	}

	if (posReg == ~0u || perViewCbDeclAt == 0 || declEnd == 0)
		return false;
	if (origTemps + 1u + snippet.tempCount > 4096u)
		return false;

	const unsigned savedPosTemp = origTemps;
	const unsigned snippetTempBase = origTemps + 1u;
	const unsigned newTotalTemps = origTemps + 1u + snippet.tempCount;

	// Ensure the PerViewConstantBuffer_t declaration covers every row the bend reads.
	if (code[perViewCbDeclAt + 3] < kNativeViewRows)
		code[perViewCbDeclAt + 3] = kNativeViewRows;

	// Update dcl_temps in place if it exists.
	if (tempsDeclAt != 0)
		code[tempsDeclAt + 1] = newTotalTemps;

	// Relocate snippet for this shader's registers & perViewSlot.
	Words relocated;
	if (!RelocateSnippetBody(snippet, savedPosTemp, snippetTempBase, posReg, perViewSlot, relocated))
		return false;

	// Pass 2: redirect every write to o[posReg] in the body into r[savedPosTemp], and collect `ret` sites.
	std::vector<size_t> retPositions;
	for (size_t at = declEnd; at < code.size();) {
		const unsigned op = code[at] & 2047u;
		size_t count = (code[at] >> 24) & 127u;
		if (op == kOpCustomData) {
			if (at + 1 >= code.size()) return false;
			count = code[at + 1];
			if (count == 0 || count > code.size() - at) return false;
			at += count;
			continue;
		}
		if (count == 0 || count > code.size() - at)
			return false;
		const size_t end = at + count;
		if (op == kOpRet) {
			retPositions.push_back(at);
			at = end;
			continue;
		}
		size_t cursor = at;
		uint32_t ext = code[cursor];
		while (ext & 0x80000000u) {
			if (++cursor >= end) return false;
			ext = code[cursor];
		}
		++cursor;
		while (cursor < end) {
			Operand o;
			if (!Relight::IrradianceDxbc::ReadOperand(code, cursor, end, o))
				return false;
			if (o.type == 2 && o.index == posReg) {
				const size_t idxWord = OperandIndexWord(code, o);
				if (!idxWord) return false;
				code[o.start] = (code[o.start] & ~(0xFFu << 12)) | (0u << 12); // OUTPUT -> TEMP
				code[idxWord] = savedPosTemp;
			}
		}
		at = end;
	}
	if (retPositions.empty())
		return false;

	// Splice relocated snippet before every `ret` (from back to front so earlier indices stay valid).
	for (auto it = retPositions.rbegin(); it != retPositions.rend(); ++it) {
		code.insert(code.begin() + *it, relocated.begin(), relocated.end());
	}

	// Insert `mov r[savedPosTemp].xyzw, l(0,0,0,1)` at body start so partial writes never leave garbage.
	{
		Words initPos;
		Relight::IrradianceDxbc::Emit(initPos, 54u, {
			Relight::IrradianceDxbc::Dest(savedPosTemp, 15u),
			Relight::IrradianceDxbc::Literal(0.0f, 0.0f, 0.0f, 1.0f)
		});
		code.insert(code.begin() + declEnd, initPos.begin(), initPos.end());
	}

	// Insert dcl_constantbuffer cb13[kWarpConstantRows] (and dcl_temps if original lacked one).
	const size_t cbInsertAt = lastCbDeclEnd ? lastCbDeclEnd : 2;
	Words extraDecls = { 0x04000059u, 0x00208e46u, kWarpConstantSlot, kWarpConstantRows };
	if (tempsDeclAt == 0) {
		extraDecls.push_back(0x02000068u); // dcl_temps (op 104, len 2)
		extraDecls.push_back(newTotalTemps);
	}
	code.insert(code.begin() + cbInsertAt, extraDecls.begin(), extraDecls.end());

	RebuildContainer(origData, programChunkAt, code, nullptr, nullptr, outDxbc);
	return true;
}

// ---- hull and domain shaders ----------------------------------------------------------------------

constexpr uint32_t kTagIsgn = 0x4e475349u;
constexpr uint32_t kTagOsgn = 0x4e47534fu;
constexpr unsigned kOpDclInput = 95;
constexpr unsigned kOpDclOutput = 101;
constexpr unsigned kOperandInputControlPoint = 25;

struct SignatureElement {
	uint32_t systemValue = 0;   // 0 none, 1 position, 2 clip distance, 3 cull distance
	uint32_t componentType = 0; // 1 uint, 2 int, 3 float
	uint32_t reg = 0;
	uint8_t mask = 0;
};

// The body of the shader's output signature chunk, and what is in it. False when the shader has no
// plain OSGN (geometry streams, min precision) or no whole float4 position.
inline bool ReadOutputSignature(const void* data, size_t size, std::vector<uint8_t>& outChunk,
	std::vector<SignatureElement>& outElements, unsigned& outPosition) {
	outChunk.clear();
	outElements.clear();
	outPosition = ~0u;
	size_t programAt = 0;
	Words code;
	if (!ExtractProgramChunk(data, size, programAt, code)) return false; // also proves the chunk table
	const auto* p = static_cast<const uint8_t*>(data);
	for (unsigned i = 0, chunks = ReadU32(p, 28); i < chunks; ++i) {
		const size_t at = ReadU32(p, 32 + i * 4);
		if (ReadU32(p, at) != kTagOsgn) continue;
		const uint32_t len = ReadU32(p, at + 4);
		if (len < 8) return false;
		outChunk.assign(p + at + 8, p + at + 8 + len);
		break;
	}
	if (outChunk.empty()) return false;
	const uint32_t count = ReadU32(outChunk.data(), 0);
	if (count == 0 || count > 32 || 8 + count * 24 > outChunk.size()) return false;
	for (uint32_t i = 0; i < count; ++i) {
		const size_t at = 8 + i * 24;
		SignatureElement e;
		e.systemValue = ReadU32(outChunk.data(), at + 8);
		e.componentType = ReadU32(outChunk.data(), at + 12);
		e.reg = ReadU32(outChunk.data(), at + 16);
		e.mask = outChunk[at + 20] & 15;
		if (e.reg > 31 || e.mask == 0) return false;
		if (e.systemValue == kSbNamePosition) {
			if (outPosition != ~0u || e.mask != 15 || e.componentType != 3) return false;
			outPosition = e.reg;
		} else if (e.systemValue > 3) {
			return false; // render target or viewport index: not something a hull shader can carry
		}
		outElements.push_back(e);
	}
	return outPosition != ~0u;
}

namespace detail {
// Components of a read that a write with `mask` uses; the rest repeat one that is declared. Naming an
// undeclared component made the NVIDIA compiler fault (see RelightIrradianceMath.h, InputXyz).
inline unsigned SwizzleFor(unsigned mask) {
	unsigned first = 0, out = 0;
	while (!(mask & (1u << first))) ++first;
	for (unsigned i = 0; i < 4; ++i) out |= ((mask & (1u << i)) ? i : first) << (2 * i);
	return out;
}
inline Words Corner(unsigned corner, unsigned reg, unsigned swizzle, bool negate = false) {
	const uint32_t token = 0x00219006u | (swizzle << 4);
	return negate ? Words{ token | 0x80000000u, 0x00000041u, corner, reg } : Words{ token, corner, reg };
}
inline Words Out(unsigned reg, unsigned mask) { return { 0x00102002u | (mask << 4), reg }; }
inline Words DomainAxis(unsigned axis) { return { 0x0001c006u | ((axis * 0x55u) << 4) }; }

// The signature chunk as an input: the last byte of an element lists what is read, not what is
// left unwritten.
inline std::vector<uint8_t> AsInput(std::vector<uint8_t> chunk, size_t count) {
	for (size_t i = 0; i < count; ++i) chunk[8 + i * 24 + 21] = chunk[8 + i * 24 + 20];
	return chunk;
}
inline std::vector<uint8_t> AsOutput(std::vector<uint8_t> chunk, size_t count) {
	for (size_t i = 0; i < count; ++i) chunk[8 + i * 24 + 21] = 15 & ~chunk[8 + i * 24 + 20];
	return chunk;
}

// Points the template's only signature register (0, the position) at the game's position register.
inline bool RetargetPosition(Words& code, unsigned position, bool domain) {
	for (size_t at = 2; at < code.size();) {
		const unsigned op = code[at] & 2047u;
		const size_t count = op == kOpCustomData ? (at + 1 < code.size() ? code[at + 1] : 0) : (code[at] >> 24) & 127u;
		if (op == kOpCustomData || count == 0 || count > code.size() - at) return false;
		const size_t end = at + count;
		const bool declaration = IsDeclarationOpcode(op);
		if (!declaration || op == kOpDclInput || op == kOpDclOutputSiv) {
			size_t cursor = at;
			for (uint32_t ext = code[cursor]; ext & 0x80000000u;) {
				if (++cursor >= end) return false;
				ext = code[cursor];
			}
			++cursor;
			const size_t operandsEnd = op == kOpDclOutputSiv ? end - 1 : end;
			while (cursor < operandsEnd) {
				Operand o;
				if (!Relight::IrradianceDxbc::ReadOperand(code, cursor, operandsEnd, o)) return false;
				if (o.type == kOperandInputControlPoint) {
					// vicp[corner][register], both immediate
					if (((code[o.start] >> 20) & 3) != 2 || ((code[o.start] >> 22) & 63) != 0 || code[o.end - 1] != 0) return false;
					code[o.end - 1] = position;
				} else if (domain && o.type == 2) {
					if (o.index != 0) return false;
					code[o.end - 1] = position;
				}
			}
		}
		at = end;
	}
	return true;
}
} // namespace detail

// Builds the hull and domain shader for one output signature out of the compiled templates.
inline bool BuildTessellationDxbc(const void* hullTemplate, size_t hullSize, const void* domainTemplate, size_t domainSize,
	const std::vector<uint8_t>& signature, const std::vector<SignatureElement>& elements, unsigned position,
	std::vector<uint8_t>& outHull, std::vector<uint8_t>& outDomain) {
	using namespace Relight::IrradianceDxbc;
	const std::vector<uint8_t> input = detail::AsInput(signature, elements.size());
	const std::vector<uint8_t> output = detail::AsOutput(signature, elements.size());

	size_t programAt = 0;
	Words code;
	if (!ExtractProgramChunk(hullTemplate, hullSize, programAt, code) || (code[0] >> 16) != 3) return false;
	if (!detail::RetargetPosition(code, position, false)) return false;
	RebuildContainer(hullTemplate, programAt, code, &input, &output, outHull);

	if (!ExtractProgramChunk(domainTemplate, domainSize, programAt, code) || (code[0] >> 16) != 4) return false;
	if (!detail::RetargetPosition(code, position, true)) return false;

	// Where the declarations end, where the last `ret` is, and the template's own temps.
	size_t tempsAt = 0, body = 0, ret = 0;
	for (size_t at = 2; at < code.size();) {
		const unsigned op = code[at] & 2047u;
		if (op == kOpDclTemps) tempsAt = at;
		else if (!body && !IsDeclarationOpcode(op)) body = at;
		if (op == kOpRet) ret = at;
		at += (code[at] >> 24) & 127u;
	}
	if (!tempsAt || !body || !ret || ret + 1 != code.size()) return false;
	const unsigned temp = code[tempsAt + 1];
	code[tempsAt + 1] = temp + 2;

	Words carry, inputs, outputs;
	for (const SignatureElement& e : elements) {
		if (e.systemValue == kSbNamePosition) continue;
		const unsigned swizzle = detail::SwizzleFor(e.mask);
		Emit(inputs, kOpDclInput, { { 0x00219002u | (uint32_t(e.mask) << 4), 3u, e.reg } });
		if (e.systemValue) Emit(outputs, kOpDclOutputSiv, { detail::Out(e.reg, e.mask), { e.systemValue } });
		else Emit(outputs, kOpDclOutput, { detail::Out(e.reg, e.mask) });
		if (e.componentType != 3) {
			// Integers cannot be blended; the pixel shader reads the first corner's anyway.
			Emit(carry, 54u, { detail::Out(e.reg, e.mask), detail::Corner(0, e.reg, swizzle) });
			continue;
		}
		// a + (b - a) v + (c - a) w: exact where the corners agree, whatever v and w round to.
		Emit(carry, 0u, { Dest(temp, e.mask), detail::Corner(0, e.reg, swizzle, true), detail::Corner(1, e.reg, swizzle) });
		Emit(carry, 50u, { Dest(temp, e.mask), Temp(temp, swizzle), detail::DomainAxis(1), detail::Corner(0, e.reg, swizzle) });
		Emit(carry, 0u, { Dest(temp + 1, e.mask), detail::Corner(0, e.reg, swizzle, true), detail::Corner(2, e.reg, swizzle) });
		Emit(carry, 50u, { detail::Out(e.reg, e.mask), Temp(temp + 1, swizzle), detail::DomainAxis(2), Temp(temp, swizzle) });
	}
	code.insert(code.begin() + ret, carry.begin(), carry.end());
	code.insert(code.begin() + tempsAt, outputs.begin(), outputs.end());
	code.insert(code.begin() + tempsAt, inputs.begin(), inputs.end());
	RebuildContainer(domainTemplate, programAt, code, &input, &output, outDomain);
	return true;
}

// A pixel shader whose only input is SV_Position in register 0, moved to the register the stage before
// it writes the position to.
inline bool RetargetPixelPosition(const void* data, size_t size, unsigned position, std::vector<uint8_t>& out) {
	constexpr unsigned kOpDclInputPsSiv = 100, kOperandInput = 1;
	size_t programAt = 0;
	Words code;
	if (!ExtractProgramChunk(data, size, programAt, code) || (code[0] >> 16) != 0) return false;
	for (size_t at = 2; at < code.size();) {
		const unsigned op = code[at] & 2047u;
		const size_t count = (code[at] >> 24) & 127u;
		if (op == kOpCustomData || count == 0 || count > code.size() - at) return false;
		const size_t end = at + count;
		if (!IsDeclarationOpcode(op) || op == kOpDclInputPsSiv) {
			size_t cursor = at;
			for (uint32_t ext = code[cursor]; ext & 0x80000000u;) {
				if (++cursor >= end) return false;
				ext = code[cursor];
			}
			++cursor;
			const size_t operandsEnd = op == kOpDclInputPsSiv ? end - 1 : end;
			while (cursor < operandsEnd) {
				Operand o;
				if (!Relight::IrradianceDxbc::ReadOperand(code, cursor, operandsEnd, o)) return false;
				if (o.type != kOperandInput) continue;
				const size_t index = OperandIndexWord(code, o);
				if (!index || code[index] != 0) return false;
				code[index] = position;
			}
		}
		at = end;
	}
	const auto* p = static_cast<const uint8_t*>(data);
	std::vector<uint8_t> input;
	for (unsigned i = 0, chunks = ReadU32(p, 28); i < chunks; ++i) {
		const size_t at = ReadU32(p, 32 + i * 4);
		if (ReadU32(p, at) == kTagIsgn) input.assign(p + at + 8, p + at + 8 + ReadU32(p, at + 4));
	}
	if (input.size() < 32 || ReadU32(input.data(), 0) != 1) return false;
	std::memcpy(input.data() + 8 + 16, &position, 4);
	RebuildContainer(data, programAt, code, &input, nullptr, out);
	return true;
}

} // namespace Filmmaker::WorldWarpDxbc
