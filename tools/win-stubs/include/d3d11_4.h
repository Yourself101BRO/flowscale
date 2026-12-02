// d3d11_4.h stub — ID3D11Multithread (real signatures).
#pragma once
#include "d3d11.h"
struct ID3D11Multithread : IUnknown {
    virtual void Enter() {}
    virtual void Leave() {}
    virtual BOOL SetMultithreadProtected(BOOL bMTProtect) { (void)bMTProtect; return FALSE; }
    virtual BOOL GetMultithreadProtected() { return FALSE; }
};
FS_UUID(ID3D11Multithread, 0x9b7e4e00, 0x342c, 0x4106, 0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0)
