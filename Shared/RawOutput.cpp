#include "stdafx.h"

#include "RawOutput.h"

#include <windows.h>
#include <stdio.h>
#include <vector>

namespace {
void AttachIoBuffer(FILE* pFile) {
	thread_local std::vector<char> s_ioBuf;
	constexpr size_t kBufBytes = 1u << 20;
	if (s_ioBuf.size() < kBufBytes) s_ioBuf.resize(kBufBytes);
	setvbuf(pFile, s_ioBuf.data(), _IOFBF, s_ioBuf.size());
}
} // namespace

int CalcPitch(int width, unsigned char bytePerPixel, int byteAlignment)
{
	if(byteAlignment < 1)
		return 0;

	int pitch = 
		width * (int)bytePerPixel;

	if(0 != pitch % byteAlignment)
		pitch = (1+(pitch / byteAlignment))*byteAlignment;

	return pitch;
}

// see RawOutput.h
bool WriteRawBitmap(
	unsigned char const * pData,
	wchar_t const * fileName,
	unsigned short usWidth,
	unsigned short usHeight,
	unsigned char ucBpp,
	int pitch,
	bool bTopDown
)
{
	if(ucBpp > 24 || usHeight == 0) return false;

	FILE *pFile;
	_wfopen_s(&pFile, fileName, L"wb");
	if (!pFile) return false;
	AttachIoBuffer(pFile);

	BITMAPINFOHEADER bmInfoH;
	BITMAPFILEHEADER bmFileH;

	//
	// Construct the BITMAPINFOHEADER:

	bmInfoH.biSize = sizeof(bmInfoH);
	bmInfoH.biWidth = (LONG)usWidth;
	bmInfoH.biHeight = bTopDown ? -(LONG)usHeight : (LONG)usHeight;
	bmInfoH.biPlanes = 1;
	bmInfoH.biBitCount = ucBpp;
	bmInfoH.biCompression = BI_RGB;

	bmInfoH.biSizeImage =
		// biHeight * 4 * ceil( cClrBits / 8 ) * biWidth
		(((bmInfoH.biWidth * ucBpp +31) & ~31)>>3) * (LONG)usHeight; 


	bmInfoH.biXPelsPerMeter = 0; // dunno
	bmInfoH.biYPelsPerMeter = 0; // dunno
	
	bmInfoH.biClrUsed = 0;
	if( ucBpp < 24 ) bmInfoH.biClrUsed = 1 << ucBpp;

	bmInfoH.biClrImportant = 0; // all color indexies important lol

	//
	// construct the BITMAPFILEHEADER:

	bmFileH.bfType = 0x4d42; // 0x42='B', 0x4d = 'M'
	bmFileH.bfSize = bmInfoH.biSize
		+ bmInfoH.biClrUsed * sizeof(RGBQUAD) + bmInfoH.biSizeImage;

    bmFileH.bfReserved1 = 0; 
    bmFileH.bfReserved2 = 0;
 
    bmFileH.bfOffBits =
		(DWORD)sizeof(BITMAPFILEHEADER) + 
        bmInfoH.biSize + bmInfoH.biClrUsed * sizeof (RGBQUAD);

	//
	//	write out headers:

	bool ok = fwrite(&bmFileH, sizeof(BITMAPFILEHEADER), 1, pFile) == 1
		&& fwrite(&bmInfoH, sizeof(BITMAPINFOHEADER), 1, pFile) == 1;

	//
	//	write out fake pallete if required:

	RGBQUAD rgbquad;
	rgbquad.rgbReserved = 0;
	if( ok && bmInfoH.biClrUsed <= 256)
	{
		// gray fade (okay may have some rounding errors hehe):
		float tmpf = (BYTE)(255.0f / (bmInfoH.biClrUsed-1)); // TODO: check if the BYTE conversion is correct
		for( DWORD cols = 0; ok && cols<bmInfoH.biClrUsed; cols++)
		{
			rgbquad.rgbRed = (BYTE)((float)cols * tmpf);
			rgbquad.rgbGreen = rgbquad.rgbRed;
			rgbquad.rgbBlue = rgbquad.rgbRed;
			ok = fwrite(&rgbquad,sizeof(rgbquad),1,pFile) == 1;
		}
	} else if (ok) {
		// simply encode it into RGB:
		for( DWORD cols = 0; ok && cols<bmInfoH.biClrUsed; cols++)
		{
			rgbquad.rgbRed = (BYTE)(cols & 0xFF0000);
			rgbquad.rgbGreen = (BYTE)(cols & 0x00FF00);
			rgbquad.rgbBlue = (BYTE)(cols & 0x0000FF);
			ok = fwrite(&rgbquad,sizeof(rgbquad),1,pFile) == 1;
		}
	}

	//
	//	write out image data:

	LONG realLineSize = bmInfoH.biSizeImage / usHeight;

	if(ok && pitch == realLineSize)
	{
		ok = fwrite(pData, sizeof(unsigned char), bmInfoH.biSizeImage, pFile) == (size_t)bmInfoH.biSizeImage;
	}
	else if(ok && pitch < realLineSize)
	{
		const size_t iPaddings = (size_t)(realLineSize - pitch);
		static const unsigned char kZeroPad[4] = { 0, 0, 0, 0 };

		for( LONG line=0; ok && line<usHeight; line++)
		{
			ok = fwrite(pData, sizeof(unsigned char), (size_t)pitch, pFile) == (size_t)pitch;
			pData += pitch;
			if (ok && iPaddings > 0) {
				size_t rem = iPaddings;
				while (ok && rem > 0) {
					const size_t chunk = rem > sizeof(kZeroPad) ? sizeof(kZeroPad) : rem;
					ok = fwrite(kZeroPad, 1, chunk, pFile) == chunk;
					rem -= chunk;
				}
			}
		}
	}
	else
	{
		ok = false;
	}

	if (fclose(pFile) != 0) ok = false;
	return ok;
}

// see RawOutput.h
bool WriteRawTarga(
	unsigned char const * pData,
	wchar_t const * fileName,
	unsigned short usWidth,
	unsigned short usHeight,
	unsigned char ucBpp,
	bool bGrayScale,
	int pitch,
	unsigned char ucAlphaBpp,
	bool bTopDown
)
{
	unsigned char ucBppCeilDiv8 =  (ucBpp & 0x07) ? (ucBpp >> 3)+1 : (ucBpp >> 3);
	unsigned char ucGray = (bGrayScale ? 3 : 2);
	unsigned char szTgaheader[12] = { 0, 0, ucGray, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	unsigned char szHeader[6] = { 
		(unsigned char)(usWidth & 0xFF), (unsigned char)(usWidth >> 8), (unsigned char)(usHeight & 0xFF), (unsigned char)(usHeight >> 8), ucBpp, (unsigned char)(ucAlphaBpp & 0xF) | (bTopDown ? ((unsigned char)1<<5) : 0)};
	FILE *pFile;

	_wfopen_s(&pFile, fileName, L"wb");
	if (NULL != pFile)
	{
		AttachIoBuffer(pFile);
		bool ok = fwrite(szTgaheader, sizeof(unsigned char), 12, pFile) == 12
			&& fwrite(szHeader, sizeof(unsigned char), 6, pFile) == 6;

		const size_t rowBytes = (size_t)usWidth * (size_t)ucBppCeilDiv8;
		if(ok && rowBytes == (size_t)pitch)
		{
			// already packed
			const size_t totalBytes = rowBytes * (size_t)usHeight;
			ok = fwrite(pData, sizeof(unsigned char), totalBytes, pFile) == totalBytes;
		}
		else if (ok)
		{
			for(unsigned short i = 0; ok && i<usHeight; i++)
			{
				ok = fwrite(pData, sizeof(unsigned char), rowBytes, pFile) == rowBytes;
				pData += pitch;
			}
		}

		if (fclose(pFile) != 0) ok = false;

		return ok;
	}

	return false;
}
