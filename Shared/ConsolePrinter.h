#pragma once

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

class IConsolePrint {
public:
	virtual void Print(const char * text) = 0;
};

class CConsolePrinter {
public:
	void Print(IConsolePrint * pConsolePrint, const char* fmt, va_list args) {
		if (nullptr == pConsolePrint || nullptr == fmt) return;

		// Format into a stack buffer before acquiring m_Print_Mutex (zero heap allocs for normal lines).
		char stackBuf[1024];
		std::vector<char> heapBuf;
		char * buf = stackBuf;
		size_t bufCap = sizeof(stackBuf);

		va_list argsCopy;
		va_copy(argsCopy, args);
		int chars = vsnprintf(buf, bufCap, fmt, argsCopy);
		va_end(argsCopy);
		if (chars < 0) return;
		if ((size_t)chars >= bufCap) {
			heapBuf.resize((size_t)chars + 1);
			buf = heapBuf.data();
			bufCap = heapBuf.size();
			chars = vsnprintf(buf, bufCap, fmt, args);
			if (chars < 0) return;
		}

		// Compute UTF-8-safe chunk splits and update m_Print_Length under m_Print_Mutex WITHOUT
		// invoking pConsolePrint->Print() while holding the lock (eliminates lock-order nesting
		// m_Print_Mutex -> Tier0 -> LoggingListener -> g_recorderMutex).
		struct Chunk {
			size_t offset;
			size_t length;
			bool appendNewline;
		};
		Chunk stackChunks[16];
		std::vector<Chunk> extraChunks;
		size_t chunkCount = 0;
		auto pushChunk = [&](size_t off, size_t len, bool nl) {
			Chunk c{ off, len, nl };
			if (chunkCount < 16) stackChunks[chunkCount++] = c;
			else {
				if (extraChunks.empty()) extraChunks.assign(stackChunks, stackChunks + 16);
				extraChunks.push_back(c);
				++chunkCount;
			}
		};

		{
			std::unique_lock<std::mutex> lock(m_Print_Mutex);
			size_t base = 0;
			int rem = chars;
			for (int i = 0; true; ) {
				char * ptr = buf + base;
				bool bEndReached = false;
				bool bNewLine = false;
				size_t length = 1;
				size_t size = 1;
				unsigned char lb = (unsigned char)ptr[i];
				if ((lb & 0x80) == 0) {
					switch (lb) {
					case '\0':
						length = 0;
						bEndReached = true;
						break;
					case '\n':
						length = 0;
						bNewLine = true;
						break;
					default:
						length = 1;
					}
				} else if ((lb & 0xE0) == 0xC0) {
					size = 2;
				} else if ((lb & 0xF0) == 0xE0) {
					size = 3;
				} else if ((lb & 0xF8) == 0xF0) {
					size = 4;
				} else {
					bEndReached = true;
					length = 0;
					size = 1;
				}
				if (!bEndReached) {
					if (i + (int)size > rem) {
						bEndReached = true;
						length = 0;
						size = 1;
					} else {
						for (size_t j = 1; j < size; j++) {
							if ((ptr[i + j] & 0xC0) != 0x80) {
								bEndReached = true;
								length = 0;
								size = 1;
								break;
							}
						}
					}
				}
				if (bEndReached) {
					pushChunk(base, (size_t)i, false);
					m_Print_Length += length;
					break;
				}
				bool bSizeLimitReached = (size_t)i + size >= m_Print_SizeLimit;
				if (bSizeLimitReached) {
					pushChunk(base, (size_t)i, false);
					base += (size_t)i;
					m_Print_Length += length;
					rem -= i;
					i = 0;
					continue;
				}
				if (bNewLine) {
					i += (int)size;
					m_Print_Length = 0;
				} else {
					bool bLineLimitReached = 0 < m_Print_LineLimit && m_Print_Length + length >= m_Print_LineLimit;
					if (bLineLimitReached) {
						pushChunk(base, (size_t)i, true);
						base += (size_t)i;
						m_Print_Length = 0;
						rem -= i;
						i = 0;
						continue;
					} else {
						i += (int)size;
						m_Print_Length += length;
					}
				}
			}
		}

		// Emit chunks outside m_Print_Mutex.
		const Chunk * chunks = extraChunks.empty() ? stackChunks : extraChunks.data();
		if (chunkCount == 1 && !chunks[0].appendNewline && chunks[0].offset == 0) {
			buf[chunks[0].length] = '\0';
			pConsolePrint->Print(buf);
			return;
		}
		char chunkBuf[256];
		std::string largeChunk;
		for (size_t k = 0; k < chunkCount; ++k) {
			const Chunk & c = chunks[k];
			const size_t need = c.length + (c.appendNewline ? 2 : 1);
			if (need <= sizeof(chunkBuf)) {
				if (c.length) std::memcpy(chunkBuf, buf + c.offset, c.length);
				size_t p = c.length;
				if (c.appendNewline) chunkBuf[p++] = '\n';
				chunkBuf[p] = '\0';
				pConsolePrint->Print(chunkBuf);
			} else {
				largeChunk.assign(buf + c.offset, c.length);
				if (c.appendNewline) largeChunk.push_back('\n');
				pConsolePrint->Print(largeChunk.c_str());
			}
		}
	}

private:
	std::mutex m_Print_Mutex;
	size_t m_Print_Length = 0;
	size_t m_Print_SizeLimit = 200;
	size_t m_Print_LineLimit = 240; // There's currently a bug with the CS2 console where it won't show text if there's no line-break after 300 characters.
};
