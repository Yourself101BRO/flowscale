// dxgi1_6.h stub — IDXGIFactory6 / IDXGIOutput5 (real signatures).
#pragma once
#include "dxgi1_5.h"
typedef enum DXGI_GPU_PREFERENCE {
    DXGI_GPU_PREFERENCE_UNSPECIFIED = 0, DXGI_GPU_PREFERENCE_MINIMUM_POWER = 1,
    DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE = 2,
} DXGI_GPU_PREFERENCE;
struct IDXGIFactory6 : IDXGIFactory5 {
    virtual HRESULT EnumAdapterByGpuPreference(UINT Adapter, DXGI_GPU_PREFERENCE GpuPreference,
                                               REFIID riid, void** ppvAdapter) {
        (void)Adapter; (void)GpuPreference; (void)riid; (void)ppvAdapter; return DXGI_ERROR_NOT_FOUND;
    }
};
FS_UUID(IDXGIFactory6, 0xc1b6694f, 0xff09, 0x44a9, 0xb0,0x3c,0x77,0x90,0x0a,0x0a,0x1d,0x17)

typedef struct DXGI_OUTPUT_DESC1 {
    WCHAR DeviceName[32]; RECT DesktopCoordinates; BOOL AttachedToDesktop; DXGI_MODE_ROTATION Rotation;
    HMONITOR Monitor; UINT BitsPerColor; DXGI_COLOR_SPACE_TYPE ColorSpace;
    FLOAT RedPrimary[2]; FLOAT GreenPrimary[2]; FLOAT BluePrimary[2]; FLOAT WhitePoint[2];
    FLOAT MinLuminance; FLOAT MaxLuminance; FLOAT MaxFullFrameLuminance;
} DXGI_OUTPUT_DESC1;
struct IDXGIOutput6 : IDXGIOutput5 {
    virtual HRESULT GetDesc1(DXGI_OUTPUT_DESC1* pDesc) { (void)pDesc; return E_NOTIMPL; }
    virtual HRESULT CheckHardwareCompositionSupport(UINT* pFlags) { (void)pFlags; return E_NOTIMPL; }
};
FS_UUID(IDXGIOutput6, 0x068346e8, 0xaaec, 0x4b84, 0xad,0xd7,0x13,0x7f,0x51,0x3f,0x77,0xa1)
