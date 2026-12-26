#include "stdafx.h"
#include "ImageTransformer.h"
#include "ImageBufferThreadSafe.h"
#include "RefCountedThreadSafe.h"
#include "AfxConsole.h"

#include <algorithm>
#include <condition_variable>
#include <mutex>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <intrin.h>
#include <tmmintrin.h>
#define AFX_IMG_HAS_X86_SIMD 1
#else
#define AFX_IMG_HAS_X86_SIMD 0
#endif

namespace advancedfx {
namespace ImageTransformer {

#if AFX_IMG_HAS_X86_SIMD
	static bool CpuHasSsse3() {
		static const bool s_has = []() {
			int info[4] = { 0, 0, 0, 0 };
			__cpuid(info, 1);
			return (info[2] & (1 << 9)) != 0;
		}();
		return s_has;
	}
#endif

	static CImageBufferThreadSafe* AquireFormatedImageBuffer(CGrowingBufferPoolThreadSafe * imageBufferPool, const class advancedfx::CImageFormat& format) {
		auto result = new CImageBufferThreadSafe(imageBufferPool);
		result->AddRef();
		if (!result->GrowAlloc(format)) {
			result->Release();
			advancedfx::Warning("AquireFormatedImageBuffer: Failed to GrowAlloc buffer.\n");
			return nullptr;
		}
		return result;
	}

	class ITransform {
	public:
		virtual ~ITransform() {}
		virtual IImageBufferThreadSafe* CreateOutput(CGrowingBufferPoolThreadSafe * imageBufferPool) = 0;
		virtual size_t GetTaskSize() = 0;
		virtual void ExecuteSlice(size_t taskIndex, size_t taskSize) = 0;
	};

	class CTransformAColorBRedAsAlpha
		: public ITransform {
	public:
		CTransformAColorBRedAsAlpha(IImageBufferThreadSafe* aColor, IImageBufferThreadSafe* bRedAsAlpha)
			: m_BufferA(aColor)
			, m_BufferB(bRedAsAlpha)
		{
		}

		virtual IImageBufferThreadSafe* CreateOutput(CGrowingBufferPoolThreadSafe * imageBufferPool) override {
			if (nullptr != m_BufferA && nullptr != m_BufferB) {
				if (const unsigned char* pDataA = static_cast<const unsigned char*>(m_BufferA->GetImageBufferData())) {
					m_pInDataA = pDataA;
					if (const class advancedfx::CImageFormat* pFormatA = m_BufferA->GetImageBufferFormat()) {
						m_InFormatA = *pFormatA;
						if (m_InFormatA.Format == advancedfx::ImageFormat::BGRA || m_InFormatA.Format == advancedfx::ImageFormat::BGR) {
							if (const unsigned char* pDataB = static_cast<const unsigned char*>(m_BufferB->GetImageBufferData())) {
								m_pInDataB = pDataB;
								if (const class advancedfx::CImageFormat* pFormatB = m_BufferB->GetImageBufferFormat()) {
									m_InFormatB = *pFormatB;
									if (
										(m_InFormatB.Format == advancedfx::ImageFormat::BGRA || m_InFormatB.Format == advancedfx::ImageFormat::BGR)
										&& m_InFormatB.Width == m_InFormatA.Width
										&& m_InFormatB.Height == m_InFormatA.Height
										&& m_InFormatB.Origin == m_InFormatA.Origin)
									{
										m_OutFormat = advancedfx::CImageFormat(advancedfx::ImageFormat::BGRA, m_InFormatA.Width, m_InFormatA.Height);
										m_OutFormat.SetOrigin(m_InFormatA.Origin);
										CImageBufferThreadSafe* pOutBuffer = AquireFormatedImageBuffer(imageBufferPool,m_OutFormat);
										if (pOutBuffer) {
											m_pOutData = static_cast<unsigned char*>(pOutBuffer->GetImageBufferData());
										}
										return pOutBuffer;
									}
								}
							}
						}
					}
				}
			}

			return nullptr;
		}

		virtual size_t GetTaskSize() override {
			return (size_t)std::abs(m_OutFormat.Height);
		}

		virtual void ExecuteSlice(size_t taskIndex, size_t taskSize) override {
			const unsigned char* pDataA = m_pInDataA + taskIndex * m_InFormatA.Pitch;
			const size_t pitchA = m_InFormatA.Pitch;
			const size_t pixelPitchA = m_InFormatA.GetPixelStride();
			const unsigned char* pDataB = m_pInDataB + taskIndex * m_InFormatB.Pitch;
			const size_t pitchB = m_InFormatB.Pitch;
			const size_t pixelPitchB = m_InFormatB.GetPixelStride();
			unsigned char* pOutData = m_pOutData + taskIndex * m_OutFormat.Pitch;
			const size_t width = (size_t)m_OutFormat.Width;
			const size_t targetPitch = m_OutFormat.Pitch;
			for (size_t y = 0; y < taskSize; ++y)
			{
				const unsigned char* rowA = pDataA + y * pitchA;
				const unsigned char* rowB = pDataB + y * pitchB;
				unsigned char* rowOut = pOutData + y * targetPitch;
				for (size_t x = 0; x < width; ++x)
				{
					const unsigned char* pInA = rowA + x * pixelPitchA;
					const unsigned char* pInB = rowB + x * pixelPitchB;
					unsigned char* pOut = rowOut + x * 4;

					pOut[0] = pInA[0];
					pOut[1] = pInA[1];
					pOut[2] = pInA[2];
					pOut[3] = pInB[0];
				}
			}
		}

	private:
		IImageBufferThreadSafe* m_BufferA;
		IImageBufferThreadSafe* m_BufferB;
		advancedfx::CImageFormat m_InFormatA;
		advancedfx::CImageFormat m_InFormatB;
		const unsigned char* m_pInDataA;
		const unsigned char* m_pInDataB;
		advancedfx::CImageFormat m_OutFormat;
		unsigned char* m_pOutData;
	};

	class CTransformMatte
		: public ITransform {
	public:
		CTransformMatte(IImageBufferThreadSafe* bufferEntBlack, IImageBufferThreadSafe* bufferEntWhite)
			: m_BufferEntBlack(bufferEntBlack)
			, m_BufferEntWhite(bufferEntWhite)
		{
		}

		virtual IImageBufferThreadSafe* CreateOutput(CGrowingBufferPoolThreadSafe * imageBufferPool) override {
			if (nullptr != m_BufferEntBlack && nullptr != m_BufferEntWhite) {
				if (const unsigned char* pDataEntBlack = static_cast<const unsigned char*>(m_BufferEntBlack->GetImageBufferData())) {
					m_pInDataEntBlack = pDataEntBlack;
					if (const class advancedfx::CImageFormat* pFormatEntBlack = m_BufferEntBlack->GetImageBufferFormat()) {
						m_InFormatEntBlack = *pFormatEntBlack;
						if (m_InFormatEntBlack.Format == advancedfx::ImageFormat::BGRA || m_InFormatEntBlack.Format == advancedfx::ImageFormat::BGR) {
							if (const unsigned char* pDataEntWhite = static_cast<const unsigned char*>(m_BufferEntWhite->GetImageBufferData())) {
								m_pInDataEntWhite = pDataEntWhite;
								if (const class advancedfx::CImageFormat* pFormatEntWhite = m_BufferEntWhite->GetImageBufferFormat()) {
									m_InFormatEntWhite = *pFormatEntWhite;
									if (
										(m_InFormatEntWhite.Format == advancedfx::ImageFormat::BGRA || m_InFormatEntWhite.Format == advancedfx::ImageFormat::BGR)
										&& m_InFormatEntWhite.Width == m_InFormatEntBlack.Width
										&& m_InFormatEntWhite.Height == m_InFormatEntBlack.Height
										&& m_InFormatEntWhite.Origin == m_InFormatEntBlack.Origin)
									{
										m_OutFormat = advancedfx::CImageFormat(advancedfx::ImageFormat::BGRA, m_InFormatEntBlack.Width, m_InFormatEntBlack.Height);
										m_OutFormat.SetOrigin(m_InFormatEntBlack.Origin);
										CImageBufferThreadSafe* pOutBuffer = AquireFormatedImageBuffer(imageBufferPool, m_OutFormat);
										if (pOutBuffer) {
											m_pOutData = static_cast<unsigned char*>(pOutBuffer->GetImageBufferData());
										}
										return pOutBuffer;
									}
								}
							}
						}
					}
				}
			}

			return nullptr;
		}

		virtual size_t GetTaskSize() override {
			return (size_t)std::abs(m_OutFormat.Height);
		}

		virtual void ExecuteSlice(size_t taskIndex, size_t taskSize) override {
			const unsigned char* pDataEntBlack = m_pInDataEntBlack + taskIndex * m_InFormatEntBlack.Pitch;
			const size_t pitchEntBlack = m_InFormatEntBlack.Pitch;
			const size_t pixelPitchEntBlack = m_InFormatEntBlack.GetPixelStride();
			const unsigned char* pDataEntWhite = m_pInDataEntWhite + taskIndex * m_InFormatEntWhite.Pitch;
			const size_t pitchEntWhite = m_InFormatEntWhite.Pitch;
			const size_t pixelPitchEntWhite = m_InFormatEntWhite.GetPixelStride();
			unsigned char* pOutData = m_pOutData + taskIndex * m_OutFormat.Pitch;
			const size_t width = (size_t)m_OutFormat.Width;
			const size_t targetPitch = m_OutFormat.Pitch;
			for (size_t y = 0; y < taskSize; ++y)
			{
				const unsigned char* rowBlack = pDataEntBlack + y * pitchEntBlack;
				const unsigned char* rowWhite = pDataEntWhite + y * pitchEntWhite;
				unsigned char* rowOut = pOutData + y * targetPitch;
				for (size_t x = 0; x < width; ++x)
				{
					const unsigned char* pInEntBlack = rowBlack + x * pixelPitchEntBlack;
					const unsigned char* pInEntWhite = rowWhite + x * pixelPitchEntWhite;
					unsigned char* pOut = rowOut + x * 4;

					unsigned char entBlack_b = pInEntBlack[0];
					unsigned char entBlack_g = pInEntBlack[1];
					unsigned char entBlack_r = pInEntBlack[2];

					unsigned char entWhite_b = pInEntWhite[0];
					unsigned char entWhite_g = pInEntWhite[1];
					unsigned char entWhite_r = pInEntWhite[2];

					pOut[0] = (unsigned char)(((int)entBlack_b + (int)entWhite_b) / 2);
					pOut[1] = (unsigned char)(((int)entBlack_g + (int)entWhite_g) / 2);
					pOut[2] = (unsigned char)(((int)entBlack_r + (int)entWhite_r) / 2);
					pOut[3] = (unsigned char)std::min(std::max((255l - (int)entWhite_b + (int)entBlack_b + 255l - (int)entWhite_g + (int)entBlack_g + 255l - (int)entWhite_r + (int)entBlack_r) / 3l, 0l), 255l);
				}
			}
		}

	private:
		IImageBufferThreadSafe* m_BufferEntBlack;
		IImageBufferThreadSafe* m_BufferEntWhite;
		advancedfx::CImageFormat m_InFormatEntBlack;
		advancedfx::CImageFormat m_InFormatEntWhite;
		const unsigned char* m_pInDataEntBlack;
		const unsigned char* m_pInDataEntWhite;
		advancedfx::CImageFormat m_OutFormat;
		unsigned char* m_pOutData;
	};

	class CTransformStripAlpha
		: public ITransform {
	public:
		CTransformStripAlpha(IImageBufferThreadSafe* buffer)
			: m_Buffer(buffer)
		{
		}

		virtual IImageBufferThreadSafe* CreateOutput(CGrowingBufferPoolThreadSafe * imageBufferPool) override {
			if (nullptr != m_Buffer) {
				if (const unsigned char* pData = static_cast<const unsigned char*>(m_Buffer->GetImageBufferData())) {
					if (const class advancedfx::CImageFormat* pFormat = m_Buffer->GetImageBufferFormat()) {
						m_InFormat = *pFormat;
						if (m_InFormat.Format == advancedfx::ImageFormat::BGRA) {
							m_pInData = pData;
							m_OutFormat = advancedfx::CImageFormat(advancedfx::ImageFormat::BGR, m_InFormat.Width, m_InFormat.Height);
							m_OutFormat.SetOrigin(m_InFormat.Origin);
							CImageBufferThreadSafe* pOutBuffer = AquireFormatedImageBuffer(imageBufferPool, m_OutFormat);
							if (pOutBuffer) {
								m_pOutData = static_cast<unsigned char*>(pOutBuffer->GetImageBufferData());
							}
							return pOutBuffer;
						}
					}
				}
			}

			return nullptr;
		}

		virtual size_t GetTaskSize() override {
			return (size_t)std::abs(m_InFormat.Height);
		}

		virtual void ExecuteSlice(size_t taskIndex, size_t taskSize) override {
			const unsigned char* pData = m_pInData + taskIndex * m_InFormat.Pitch;
			const size_t pitch = m_InFormat.Pitch;
			unsigned char* pOutData = m_pOutData + taskIndex * m_OutFormat.Pitch;
			const size_t width = (size_t)m_OutFormat.Width;
			const size_t targetPitch = m_OutFormat.Pitch;
#if AFX_IMG_HAS_X86_SIMD
			if (CpuHasSsse3()) {
				const __m128i mask = _mm_setr_epi8(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1);
				for (size_t y = 0; y < taskSize; ++y) {
					const unsigned char* srcRow = pData + y * pitch;
					unsigned char* dstRow = pOutData + y * targetPitch;
					size_t x = 0;
					for (; x + 16 <= width; x += 16) {
						const __m128i s0 = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(srcRow + x * 4)), mask);
						const __m128i s1 = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(srcRow + x * 4 + 16)), mask);
						const __m128i s2 = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(srcRow + x * 4 + 32)), mask);
						const __m128i s3 = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(srcRow + x * 4 + 48)), mask);
						const __m128i o0 = _mm_or_si128(s0, _mm_slli_si128(s1, 12));
						const __m128i o1 = _mm_or_si128(_mm_srli_si128(s1, 4), _mm_slli_si128(s2, 8));
						const __m128i o2 = _mm_or_si128(_mm_srli_si128(s2, 8), _mm_slli_si128(s3, 4));
						_mm_storeu_si128(reinterpret_cast<__m128i*>(dstRow + x * 3), o0);
						_mm_storeu_si128(reinterpret_cast<__m128i*>(dstRow + x * 3 + 16), o1);
						_mm_storeu_si128(reinterpret_cast<__m128i*>(dstRow + x * 3 + 32), o2);
					}
					for (; x < width; ++x) {
						const unsigned char* pIn = srcRow + x * 4;
						unsigned char* pOut = dstRow + x * 3;
						pOut[0] = pIn[0];
						pOut[1] = pIn[1];
						pOut[2] = pIn[2];
					}
				}
				return;
			}
#endif
			for (size_t y = 0; y < taskSize; ++y)
			{
				const unsigned char* srcRow = pData + y * pitch;
				unsigned char* dstRow = pOutData + y * targetPitch;
				for (size_t x = 0; x < width; ++x)
				{
					const unsigned char* pIn = srcRow + x * 4;
					unsigned char* pOut = dstRow + x * 3;
					pOut[0] = pIn[0];
					pOut[1] = pIn[1];
					pOut[2] = pIn[2];
				}
			}
		}

	private:
		IImageBufferThreadSafe* m_Buffer;
		advancedfx::CImageFormat m_InFormat;
		const unsigned char* m_pInData;
		advancedfx::CImageFormat m_OutFormat;
		unsigned char* m_pOutData;
	};

	class CTransformRgbaToBgr
		: public ITransform {
	public:
		CTransformRgbaToBgr(IImageBufferThreadSafe* buffer)
			: m_Buffer(buffer)
		{
		}

		virtual IImageBufferThreadSafe* CreateOutput(CGrowingBufferPoolThreadSafe * imageBufferPool) override {
			if (nullptr != m_Buffer) {
				if (const unsigned char* pData = static_cast<const unsigned char*>(m_Buffer->GetImageBufferData())) {
					if (const class advancedfx::CImageFormat* pFormat = m_Buffer->GetImageBufferFormat()) {
						m_InFormat = *pFormat;
						if (m_InFormat.Format == advancedfx::ImageFormat::RGBA) {
							m_pInData = pData;
							m_OutFormat = advancedfx::CImageFormat(advancedfx::ImageFormat::BGR, m_InFormat.Width, m_InFormat.Height);
							m_OutFormat.SetOrigin(m_InFormat.Origin);
							CImageBufferThreadSafe* pOutBuffer = AquireFormatedImageBuffer(imageBufferPool, m_OutFormat);
							if (pOutBuffer) {
								m_pOutData = static_cast<unsigned char*>(pOutBuffer->GetImageBufferData());
							}
							return pOutBuffer;
						}
					}
				}
			}

			return nullptr;
		}

		virtual size_t GetTaskSize() override {
			return (size_t)std::abs(m_InFormat.Height);
		}

		virtual void ExecuteSlice(size_t taskIndex, size_t taskSize) override {
			const unsigned char* pData = m_pInData + taskIndex * m_InFormat.Pitch;
			const size_t pitch = m_InFormat.Pitch;
			unsigned char* pOutData = m_pOutData + taskIndex * m_OutFormat.Pitch;
			const size_t width = (size_t)m_OutFormat.Width;
			const size_t targetPitch = m_OutFormat.Pitch;
#if AFX_IMG_HAS_X86_SIMD
			if (CpuHasSsse3()) {
				const __m128i mask = _mm_setr_epi8(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13, 12, -1, -1, -1, -1);
				for (size_t y = 0; y < taskSize; ++y) {
					const unsigned char* srcRow = pData + y * pitch;
					unsigned char* dstRow = pOutData + y * targetPitch;
					size_t x = 0;
					for (; x + 16 <= width; x += 16) {
						const __m128i s0 = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(srcRow + x * 4)), mask);
						const __m128i s1 = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(srcRow + x * 4 + 16)), mask);
						const __m128i s2 = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(srcRow + x * 4 + 32)), mask);
						const __m128i s3 = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(srcRow + x * 4 + 48)), mask);
						const __m128i o0 = _mm_or_si128(s0, _mm_slli_si128(s1, 12));
						const __m128i o1 = _mm_or_si128(_mm_srli_si128(s1, 4), _mm_slli_si128(s2, 8));
						const __m128i o2 = _mm_or_si128(_mm_srli_si128(s2, 8), _mm_slli_si128(s3, 4));
						_mm_storeu_si128(reinterpret_cast<__m128i*>(dstRow + x * 3), o0);
						_mm_storeu_si128(reinterpret_cast<__m128i*>(dstRow + x * 3 + 16), o1);
						_mm_storeu_si128(reinterpret_cast<__m128i*>(dstRow + x * 3 + 32), o2);
					}
					for (; x < width; ++x) {
						const unsigned char* pIn = srcRow + x * 4;
						unsigned char* pOut = dstRow + x * 3;
						pOut[0] = pIn[2];
						pOut[1] = pIn[1];
						pOut[2] = pIn[0];
					}
				}
				return;
			}
#endif
			for (size_t y = 0; y < taskSize; ++y)
			{
				const unsigned char* srcRow = pData + y * pitch;
				unsigned char* dstRow = pOutData + y * targetPitch;
				for (size_t x = 0; x < width; ++x)
				{
					const unsigned char* pIn = srcRow + x * 4;
					unsigned char* pOut = dstRow + x * 3;
					pOut[0] = pIn[2];
					pOut[1] = pIn[1];
					pOut[2] = pIn[0];
				}
			}
		}

	private:
		IImageBufferThreadSafe* m_Buffer;
		advancedfx::CImageFormat m_InFormat;
		const unsigned char* m_pInData;
		advancedfx::CImageFormat m_OutFormat;
		unsigned char* m_pOutData;
	};

	class CTransformRgbaToBgra
		: public ITransform {
	public:
		CTransformRgbaToBgra(IImageBufferThreadSafe* buffer)
			: m_Buffer(buffer)
		{
		}

		virtual IImageBufferThreadSafe* CreateOutput(CGrowingBufferPoolThreadSafe * imageBufferPool) override {
			if (nullptr != m_Buffer) {
				if (const unsigned char* pData = static_cast<const unsigned char*>(m_Buffer->GetImageBufferData())) {
					if (const class advancedfx::CImageFormat* pFormat = m_Buffer->GetImageBufferFormat()) {
						m_InFormat = *pFormat;
						if (m_InFormat.Format == advancedfx::ImageFormat::RGBA) {
							m_pInData = pData;
							m_OutFormat = advancedfx::CImageFormat(advancedfx::ImageFormat::BGRA, m_InFormat.Width, m_InFormat.Height);
							m_OutFormat.SetOrigin(m_InFormat.Origin);
							CImageBufferThreadSafe* pOutBuffer = AquireFormatedImageBuffer(imageBufferPool, m_OutFormat);
							if (pOutBuffer) {
								m_pOutData = static_cast<unsigned char*>(pOutBuffer->GetImageBufferData());
							}
							return pOutBuffer;
						}
					}
				}
			}

			return nullptr;
		}

		virtual size_t GetTaskSize() override {
			return (size_t)std::abs(m_InFormat.Height);
		}

		virtual void ExecuteSlice(size_t taskIndex, size_t taskSize) override {
			const unsigned char* pData = m_pInData + taskIndex * m_InFormat.Pitch;
			const size_t pitch = m_InFormat.Pitch;
			unsigned char* pOutData = m_pOutData + taskIndex * m_OutFormat.Pitch;
			const size_t width = (size_t)m_OutFormat.Width;
			const size_t targetPitch = m_OutFormat.Pitch;
#if AFX_IMG_HAS_X86_SIMD
			if (CpuHasSsse3()) {
				const __m128i mask = _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
				for (size_t y = 0; y < taskSize; ++y) {
					const unsigned char* srcRow = pData + y * pitch;
					unsigned char* dstRow = pOutData + y * targetPitch;
					size_t x = 0;
					for (; x + 4 <= width; x += 4) {
						const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(srcRow + x * 4));
						_mm_storeu_si128(reinterpret_cast<__m128i*>(dstRow + x * 4), _mm_shuffle_epi8(v, mask));
					}
					for (; x < width; ++x) {
						const unsigned char* pIn = srcRow + x * 4;
						unsigned char* pOut = dstRow + x * 4;
						pOut[0] = pIn[2];
						pOut[1] = pIn[1];
						pOut[2] = pIn[0];
						pOut[3] = pIn[3];
					}
				}
				return;
			}
#endif
			for (size_t y = 0; y < taskSize; ++y)
			{
				const unsigned char* srcRow = pData + y * pitch;
				unsigned char* dstRow = pOutData + y * targetPitch;
				for (size_t x = 0; x < width; ++x)
				{
					const unsigned char* pIn = srcRow + x * 4;
					unsigned char* pOut = dstRow + x * 4;
					pOut[0] = pIn[2];
					pOut[1] = pIn[1];
					pOut[2] = pIn[0];
					pOut[3] = pIn[3];
				}
			}
		}

	private:
		IImageBufferThreadSafe* m_Buffer;
		advancedfx::CImageFormat m_InFormat;
		const unsigned char* m_pInData;
		advancedfx::CImageFormat m_OutFormat;
		unsigned char* m_pOutData;
	};	

	class CTransformDepthF 
		: public ITransform {
	public:
		CTransformDepthF(IImageBufferThreadSafe* buffer, float depthScale, float depthOfs)
			: m_Buffer(buffer)
			, m_DepthScale(depthScale)
			, m_DepthOfs(depthOfs)
		{
		}

		virtual IImageBufferThreadSafe* CreateOutput(CGrowingBufferPoolThreadSafe * imageBufferPool) override {
			if (nullptr != m_Buffer) {
				if (const unsigned char* pData = static_cast<const unsigned char*>(m_Buffer->GetImageBufferData())) {
					if (const class advancedfx::CImageFormat* pFormat = m_Buffer->GetImageBufferFormat()) {
						m_InFormat = *pFormat;
						if (m_InFormat.Format == advancedfx::ImageFormat::ZFloat) {
							m_pInData = pData;
							m_OutFormat = advancedfx::CImageFormat(advancedfx::ImageFormat::ZFloat, m_InFormat.Width, m_InFormat.Height);
							m_OutFormat.SetOrigin(m_InFormat.Origin);
							CImageBufferThreadSafe* pOutBuffer = AquireFormatedImageBuffer(imageBufferPool, m_OutFormat);
							if (pOutBuffer) {
								m_pOutData = static_cast<unsigned char*>(pOutBuffer->GetImageBufferData());
							}
							return pOutBuffer;
						}
					}
				}
			}

			return nullptr;
		}

		virtual size_t GetTaskSize() override {
			return (size_t)std::abs(m_InFormat.Height);
		}

		virtual void ExecuteSlice(size_t taskIndex, size_t taskSize) override {
			const unsigned char* pData = m_pInData + taskIndex * m_InFormat.Pitch;
			const size_t pitch = m_InFormat.Pitch;
			unsigned char* pOutData = m_pOutData + taskIndex * m_OutFormat.Pitch;
			const size_t width = (size_t)m_OutFormat.Width;
			const size_t targetPitch = m_OutFormat.Pitch;
			const float depthScale = m_DepthScale;
			const float depthOfs = m_DepthOfs;
			for (size_t y = 0; y < taskSize; ++y)
			{
				const float* srcRow = reinterpret_cast<const float*>(pData + y * pitch);
				float* dstRow = reinterpret_cast<float*>(pOutData + y * targetPitch);
				for (size_t x = 0; x < width; ++x)
				{
					dstRow[x] = srcRow[x] * depthScale + depthOfs;
				}
			}
		}

	private:
		IImageBufferThreadSafe* m_Buffer;
		advancedfx::CImageFormat m_InFormat;
		const unsigned char* m_pInData;
		advancedfx::CImageFormat m_OutFormat;
		unsigned char* m_pOutData;
		float m_DepthScale;
		float m_DepthOfs;
	};

	class CTransformDepth24
		: public ITransform {
	public:
		CTransformDepth24(IImageBufferThreadSafe* buffer, float depthScale, float depthOfs)
			: m_Buffer(buffer)
			, m_DepthScale(depthScale)
			, m_DepthOfs(depthOfs)
		{
		}

		virtual IImageBufferThreadSafe* CreateOutput(CGrowingBufferPoolThreadSafe * imageBufferPool) override {
			if (nullptr != m_Buffer) {
				if (const unsigned char* pData = static_cast<const unsigned char*>(m_Buffer->GetImageBufferData())) {
					if (const class advancedfx::CImageFormat* pFormat = m_Buffer->GetImageBufferFormat()) {
						m_InFormat = *pFormat;
						if (m_InFormat.Format == advancedfx::ImageFormat::BGR || m_InFormat.Format == advancedfx::ImageFormat::BGRA) {
							m_pInData = pData;
							m_OutFormat = advancedfx::CImageFormat(advancedfx::ImageFormat::ZFloat, m_InFormat.Width, m_InFormat.Height);
							m_OutFormat.SetOrigin(m_InFormat.Origin);
							CImageBufferThreadSafe* pOutBuffer = AquireFormatedImageBuffer(imageBufferPool, m_OutFormat);
							if (pOutBuffer) {
								m_pOutData = static_cast<unsigned char*>(pOutBuffer->GetImageBufferData());
							}
							return pOutBuffer;
						}
					}
				}
			}

			return nullptr;
		}

		virtual size_t GetTaskSize() override {
			return (size_t)std::abs(m_InFormat.Height);
		}

		virtual void ExecuteSlice(size_t taskIndex, size_t taskSize) override {
			const unsigned char* pData = m_pInData + taskIndex * m_InFormat.Pitch;
			const size_t pitch = m_InFormat.Pitch;
			const size_t pixelPitch = m_InFormat.GetPixelStride();
			unsigned char* pOutData = m_pOutData + taskIndex * m_OutFormat.Pitch;
			const size_t width = (size_t)m_OutFormat.Width;
			const size_t targetPitch = m_OutFormat.Pitch;
			const float depthScale = m_DepthScale;
			const float depthOfs = m_DepthOfs;
			for (size_t y = 0; y < taskSize; ++y)
			{
				const unsigned char* srcRow = pData + y * pitch;
				float* dstRow = reinterpret_cast<float*>(pOutData + y * targetPitch);
				for (size_t x = 0; x < width; ++x)
				{
					const unsigned char* px = srcRow + x * pixelPitch;
					const unsigned char b = px[0];
					const unsigned char g = px[1];
					const unsigned char r = px[2];

					float depth = (1.0f / 16777215.0f) * r + (256.0f / 16777215.0f) * g + (65536.0f / 16777215.0f) * b;
					dstRow[x] = depth * depthScale + depthOfs;
				}
			}
		}

	private:
		IImageBufferThreadSafe* m_Buffer;
		advancedfx::CImageFormat m_InFormat;
		const unsigned char* m_pInData;
		advancedfx::CImageFormat m_OutFormat;
		unsigned char* m_pOutData;
		float m_DepthScale;
		float m_DepthOfs;
	};

	struct TransformLatch {
		std::mutex mutex;
		std::condition_variable cv;
		int remaining;

		explicit TransformLatch(int count) : remaining(count) {}

		void Done() {
			std::unique_lock<std::mutex> lock(mutex);
			if (--remaining == 0) {
				cv.notify_one();
			}
		}

		void Wait() {
			std::unique_lock<std::mutex> lock(mutex);
			cv.wait(lock, [this]() { return remaining == 0; });
		}
	};

	class CSliceTask final : public advancedfx::CThreadPool::CTask {
	public:
		ITransform* transform = nullptr;
		size_t startLine = 0;
		size_t lineCount = 0;
		TransformLatch* latch = nullptr;

		virtual void Execute() override {
			transform->ExecuteSlice(startLine, lineCount);
		}

		virtual void Release() override {
			latch->Done();
		}
	};

IImageBufferThreadSafe* Transform(class CThreadPool * threadPool, CGrowingBufferPoolThreadSafe * imageBufferPool, class ITransform* transform) {
    if (IImageBufferThreadSafe* pOutBuffer = transform->CreateOutput(imageBufferPool)) {
        size_t outTaskSize = transform->GetTaskSize();
        if (outTaskSize == 0) return pOutBuffer;

        // Avoid waking 31 threads for small/medium frames; ~256 lines per slice saturates SIMD bandwidth.
        constexpr size_t kMinLinesPerTask = 256;
        constexpr size_t kMaxWorkerTasks = 32;
        size_t maxUseful = (outTaskSize + kMinLinesPerTask - 1) / kMinLinesPerTask;
        if (maxUseful < 1) maxUseful = 1;
        size_t poolThreads = threadPool ? threadPool->GetThreadCount() : 0;
        size_t thread_count = (std::min)((std::min)(poolThreads + 1, outTaskSize), (std::min)(maxUseful, kMaxWorkerTasks + 1));

        if (thread_count <= 1) {
            transform->ExecuteSlice(0, outTaskSize);
            return pOutBuffer;
        }

        size_t lines_per_task = outTaskSize / thread_count;
        size_t lines_per_task_remainder = outTaskSize % thread_count;
        size_t workerCount = thread_count - 1;
        TransformLatch latch(static_cast<int>(workerCount));
        CSliceTask tasks[kMaxWorkerTasks];
        advancedfx::CThreadPool::CTask* taskPtrs[kMaxWorkerTasks];
        size_t line = 0;
        for (size_t i = 0; i < workerCount; i++) {
            size_t cur_task_lines = lines_per_task;
            if (0 < lines_per_task_remainder) {
                cur_task_lines += 1;
                lines_per_task_remainder--;
            }
            tasks[i].transform = transform;
            tasks[i].startLine = line;
            tasks[i].lineCount = cur_task_lines;
            tasks[i].latch = &latch;
            taskPtrs[i] = &tasks[i];
            line += cur_task_lines;
        }
        threadPool->QueueTasks(taskPtrs, workerCount);
        transform->ExecuteSlice(line, outTaskSize - line);
        latch.Wait();

        return pOutBuffer;
    }

    return nullptr;
}

/*
static IImageBufferThreadSafe* DummyBuffer() {
    advancedfx::CImageFormat format(advancedfx::ImageFormat::BGRA, 1280, 720);
    format.SetOrigin(advancedfx::ImageOrigin::TopLeft);
    CImageBufferThreadSafe * result = AquireFormatedImageBuffer(format);
    result->AddRef();
    return result;
}
*/

IImageBufferThreadSafe* StripAlpha(class CThreadPool * threadPool, CGrowingBufferPoolThreadSafe * imageBufferPool, IImageBufferThreadSafe* buffer) {

    if (nullptr == buffer) return nullptr;

	if (const class advancedfx::CImageFormat* pFormat = buffer->GetImageBufferFormat()) {
		if (pFormat->Format == advancedfx::ImageFormat::BGR) {
			buffer->AddRef();
			return buffer;
		}
	}

	CTransformStripAlpha transform(buffer);
    return Transform(threadPool, imageBufferPool, &transform);
}

IImageBufferThreadSafe* RgbaToBgr(class CThreadPool * threadPool, CGrowingBufferPoolThreadSafe * imageBufferPool, IImageBufferThreadSafe* buffer) {
    CTransformRgbaToBgr transform(buffer);
    return Transform(threadPool, imageBufferPool, &transform);
}

IImageBufferThreadSafe* RgbaToBgra(class CThreadPool * threadPool, CGrowingBufferPoolThreadSafe * imageBufferPool, IImageBufferThreadSafe* buffer) {
    CTransformRgbaToBgra transform(buffer);
    return Transform(threadPool, imageBufferPool, &transform);
}

IImageBufferThreadSafe* DepthF(class CThreadPool * threadPool, CGrowingBufferPoolThreadSafe * imageBufferPool, IImageBufferThreadSafe* buffer, float depthScale, float depthOfs) {
    CTransformDepthF transform(buffer, depthScale, depthOfs);
    return Transform(threadPool, imageBufferPool, &transform);
}

IImageBufferThreadSafe* Depth24(class CThreadPool * threadPool, CGrowingBufferPoolThreadSafe * imageBufferPool, IImageBufferThreadSafe* buffer, float depthScale, float depthOfs) {
    CTransformDepth24 transform(buffer, depthScale, depthOfs);
    return Transform(threadPool, imageBufferPool, &transform);
}

IImageBufferThreadSafe* Matte(class CThreadPool * threadPool, CGrowingBufferPoolThreadSafe * imageBufferPool, IImageBufferThreadSafe* bufferEntBlack, IImageBufferThreadSafe* bufferEntWhite) {
    CTransformMatte transform(bufferEntBlack, bufferEntWhite);
    return Transform(threadPool, imageBufferPool, &transform);
}

IImageBufferThreadSafe* AColorBRedAsAlpha(class CThreadPool * threadPool, CGrowingBufferPoolThreadSafe * imageBufferPool, IImageBufferThreadSafe* aColor, IImageBufferThreadSafe* bRedAsAlpha) {
    CTransformAColorBRedAsAlpha transform(aColor, bRedAsAlpha);
    return Transform(threadPool, imageBufferPool, &transform);
}

} // namespace ImageTransformer {
} // namespace advancedfx
