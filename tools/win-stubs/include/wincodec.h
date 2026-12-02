// wincodec.h stub — the WIC subset used for offscreen UI screenshots.
#pragma once
#include <windows.h>

typedef GUID WICPixelFormatGUID;
typedef const GUID& REFWICPixelFormatGUID;
typedef BYTE* WICInProcPointer;
struct WICRect { INT X; INT Y; INT Width; INT Height; };
typedef enum WICBitmapCreateCacheOption {
    WICBitmapNoCache = 0, WICBitmapCacheOnDemand = 0x1, WICBitmapCacheOnLoad = 0x2,
} WICBitmapCreateCacheOption;
typedef enum WICBitmapLockFlags { WICBitmapLockRead = 0x1, WICBitmapLockWrite = 0x2 } WICBitmapLockFlags;

inline constexpr GUID GUID_WICPixelFormat32bppPBGRA =
    { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10 } };
inline constexpr GUID CLSID_WICImagingFactory =
    { 0xcacaf262, 0x9370, 0x4615, { 0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a } };

struct IWICBitmapLock : IUnknown {
    virtual HRESULT GetStride(UINT* stride) { (void)stride; return E_NOTIMPL; }
    virtual HRESULT GetDataPointer(UINT* bufferSize, WICInProcPointer* data) { (void)bufferSize; (void)data; return E_NOTIMPL; }
};
struct IWICBitmapSource : IUnknown {};
struct IWICBitmap : IWICBitmapSource {
    virtual HRESULT Lock(const WICRect* lock, DWORD flags, IWICBitmapLock** bitmapLock) {
        (void)lock; (void)flags; (void)bitmapLock; return E_NOTIMPL;
    }
};
struct IWICImagingFactory : IUnknown {
    virtual HRESULT CreateBitmap(UINT width, UINT height, REFWICPixelFormatGUID pixelFormat,
                                 WICBitmapCreateCacheOption option, IWICBitmap** bitmap) {
        (void)width; (void)height; (void)pixelFormat; (void)option; (void)bitmap; return E_NOTIMPL;
    }
};

FS_UUID(IWICImagingFactory, 0xec5ec8a9, 0xc395, 0x4314, 0x9c,0x77,0x54,0xd7,0xa9,0x35,0xff,0x70)
FS_UUID(IWICBitmap,         0x00000121, 0xa8f2, 0x4877, 0xba,0x0a,0xfd,0x2b,0x66,0x45,0xfb,0x94)
