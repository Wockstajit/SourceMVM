#include "ExrWriter.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstring>
#include <vector>

namespace Filmmaker {

namespace {

// Buffered appender so the writer makes a handful of WriteFile calls, not one per row,
// reusing caller-supplied storage across frames.
struct FileBuf {
	static constexpr size_t kFlushBytes = 1u << 20;
	HANDLE h = INVALID_HANDLE_VALUE;
	std::vector<uint8_t>& buf;
	uint64_t bytesWritten = 0;
	bool ok = true;

	FileBuf(const wchar_t* path, std::vector<uint8_t>& backing) : buf(backing) {
		h = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
			FILE_ATTRIBUTE_NORMAL, nullptr);
		ok = (h != INVALID_HANDLE_VALUE);
		buf.clear();
		if (buf.capacity() < kFlushBytes) buf.reserve(kFlushBytes);
	}
	~FileBuf() {
		Flush();
		if (h != INVALID_HANDLE_VALUE) ::CloseHandle(h);
	}
	uint64_t Tell() const { return bytesWritten + buf.size(); }
	void WriteRaw(const uint8_t* p, size_t n) {
		while (ok && n > 0) {
			const DWORD chunk = n > 0x7fffffffu ? 0x7fffffffu : (DWORD)n;
			DWORD written = 0;
			if (!::WriteFile(h, p, chunk, &written, nullptr) || written != chunk) {
				ok = false;
				return;
			}
			bytesWritten += written;
			p += written;
			n -= written;
		}
	}
	void Flush() {
		if (!ok || buf.empty()) { buf.clear(); return; }
		WriteRaw(buf.data(), buf.size());
		buf.clear();
	}
	void Bytes(const void* p, size_t n) {
		if (!ok || n == 0) return;
		const uint8_t* b = (const uint8_t*)p;
		if (buf.size() + n > kFlushBytes) {
			Flush();
			if (!ok) return;
			if (n >= kFlushBytes) {
				WriteRaw(b, n);
				return;
			}
		}
		const size_t oldSize = buf.size();
		buf.resize(oldSize + n);
		std::memcpy(buf.data() + oldSize, b, n);
		if (buf.size() >= kFlushBytes) Flush();
	}
	void U8(uint8_t v) { Bytes(&v, 1); }
	void I32(int32_t v) { Bytes(&v, 4); }
	void U64(uint64_t v) { Bytes(&v, 8); }
	void F32(float v) { Bytes(&v, 4); }
	void Str(const char* s) { Bytes(s, strlen(s) + 1); } // includes NUL
};

// One EXR attribute: name, type, int32 payload size, payload (written by caller).
void AttrHead(FileBuf& f, const char* name, const char* type, int32_t size) {
	f.Str(name);
	f.Str(type);
	f.I32(size);
}

} // namespace

bool ExrWriteHalfRgbaWithScratch(const wchar_t* path, const uint16_t* rgbaHalf, int width, int height,
	int rowPitchBytes, ExrWriterScratch& scratch) {
	if (!path || !rgbaHalf || width <= 0 || height <= 0 || rowPitchBytes < width * 8)
		return false;

	FileBuf f(path, scratch.fileBuf);
	if (!f.ok) return false;

	// -- magic + version ------------------------------------------------------------------------
	f.I32(0x01312F76); // 'v'/'2f31' magic, little-endian
	f.I32(2);          // version 2, no flags (single-part scanline)

	// -- header ---------------------------------------------------------------------------------
	// channels: chlist entries sorted alphabetically (B, G, R), HALF, sampling 1:1.
	{
		// Each entry: name\0 + int32 pixelType + uchar pLinear + 3 reserved + int32 x/ySampling.
		const char* names[3] = { "B", "G", "R" };
		const int32_t entryBytes = 2 + 4 + 4 + 4 + 4; // "X\0" + type + linear/reserved + samplings
		AttrHead(f, "channels", "chlist", 3 * entryBytes + 1);
		for (const char* n : names) {
			f.Str(n);
			f.I32(1);  // HALF
			f.I32(0);  // pLinear + 3 reserved bytes
			f.I32(1);  // xSampling
			f.I32(1);  // ySampling
		}
		f.U8(0); // chlist terminator
	}
	AttrHead(f, "compression", "compression", 1);
	f.U8(0); // NO_COMPRESSION
	AttrHead(f, "dataWindow", "box2i", 16);
	f.I32(0); f.I32(0); f.I32(width - 1); f.I32(height - 1);
	AttrHead(f, "displayWindow", "box2i", 16);
	f.I32(0); f.I32(0); f.I32(width - 1); f.I32(height - 1);
	AttrHead(f, "lineOrder", "lineOrder", 1);
	f.U8(0); // INCREASING_Y
	AttrHead(f, "pixelAspectRatio", "float", 4);
	f.F32(1.0f);
	AttrHead(f, "screenWindowCenter", "v2f", 8);
	f.F32(0.0f); f.F32(0.0f);
	AttrHead(f, "screenWindowWidth", "float", 4);
	f.F32(1.0f);
	f.U8(0); // end of header

	// -- scanline offset table ------------------------------------------------------------------
	// Every uncompressed block is the same size, so offsets are arithmetic from the current write
	// offset without needing an extra flush or SetFilePointerEx syscall.
	const uint64_t tableBytes = (uint64_t)height * 8;
	const uint64_t rowBlockBytes = 8ull + (uint64_t)width * 2 * 3; // y + size + 3 half channels
	uint64_t firstBlock = f.Tell() + tableBytes;
	for (int y = 0; y < height; ++y)
		f.U64(firstBlock + (uint64_t)y * rowBlockBytes);

	// -- scanline blocks: y, byte count, then planar B, G, R half rows ---------------------------
	std::vector<uint16_t>& plane = scratch.plane;
	plane.resize((size_t)width * 3);
	uint16_t* const b = plane.data();
	uint16_t* const g = b + width;
	uint16_t* const r = g + width;
	const size_t planeBytes = plane.size() * 2;
	const int32_t blockSize = (int32_t)(width * 2 * 3);
	for (int y = 0; y < height; ++y) {
		const uint16_t* row = (const uint16_t*)((const uint8_t*)rgbaHalf + (size_t)y * rowPitchBytes);
		for (int x = 0; x < width; ++x) {
			const uint16_t* px = row + (size_t)x * 4;
			r[x] = px[0];
			g[x] = px[1];
			b[x] = px[2];
		}
		f.I32(y);
		f.I32(blockSize);
		f.Bytes(plane.data(), planeBytes);
	}

	f.Flush();
	return f.ok;
}

bool ExrWriteHalfRgba(const wchar_t* path, const uint16_t* rgbaHalf, int width, int height,
	int rowPitchBytes) {
	ExrWriterScratch scratch;
	return ExrWriteHalfRgbaWithScratch(path, rgbaHalf, width, height, rowPitchBytes, scratch);
}

} // namespace Filmmaker
