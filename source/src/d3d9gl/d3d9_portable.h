/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* d3d9_portable.h - the part of Windows' d3d9.h that d3d9gl uses, for hosts
 * without the Windows SDK (the Vita). The constants and interface IDs were
 * read from the SDK's headers by a probe program, and the structures' sizes
 * and field offsets were checked against the SDK's (tools/d3d9_layout_check.c).
 * The guest is 32-bit: handles are 32-bit words, and the only pointer in a
 * structure the guest reads, D3DLOCKED_RECT.pBits, is a guest address. */
#pragma once
#include <stdint.h>
#include <string.h>

/* ---- Windows ---- */
typedef uint8_t  BYTE;
typedef uint16_t WORD;
#if defined(__SIZEOF_LONG__) && __SIZEOF_LONG__ == 4   /* long, as Windows has it, so %lu fits */
typedef unsigned long DWORD;
typedef long          LONG;
typedef unsigned long ULONG;
#else
typedef uint32_t DWORD;
typedef int32_t  LONG;
typedef uint32_t ULONG;
#endif
typedef uint32_t UINT;
typedef int32_t  INT;
typedef int32_t  BOOL;
typedef float    FLOAT;
typedef LONG     HRESULT;
typedef uint32_t HANDLE, HWND, HMONITOR, HDC;
typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { LONG x, y; } POINT;
typedef struct { BYTE peRed, peGreen, peBlue, peFlags; } PALETTEENTRY;
typedef struct RGNDATA RGNDATA;
typedef union { struct { DWORD LowPart; LONG HighPart; } u; int64_t QuadPart; } LARGE_INTEGER;
typedef struct { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } GUID;
typedef GUID IID;
#define REFIID const IID*
#define REFGUID const GUID*
#define IsEqualGUID(a, b) (!memcmp((a), (b), sizeof(GUID)))
#define WINAPI
#define TRUE 1
#define FALSE 0
#define S_OK          ((HRESULT)0x00000000)
#define S_FALSE       ((HRESULT)0x00000001)
#define E_NOTIMPL     ((HRESULT)0x80004001u)
#define E_NOINTERFACE ((HRESULT)0x80004002u)
#define E_POINTER     ((HRESULT)0x80004003u)
#define E_FAIL        ((HRESULT)0x80004005u)
#define E_OUTOFMEMORY ((HRESULT)0x8007000Eu)
#define MAKEFOURCC(a, b, c, d) ((DWORD)(BYTE)(a) | ((DWORD)(BYTE)(b) << 8) | ((DWORD)(BYTE)(c) << 16) | ((DWORD)(BYTE)(d) << 24))

/* ---- interfaces: opaque, the objects are d3d9gl's ---- */
typedef struct IUnknown IUnknown;
typedef struct IDirect3D9 IDirect3D9;
typedef struct IDirect3DDevice9 IDirect3DDevice9;
typedef struct IDirect3DResource9 IDirect3DResource9;
typedef struct IDirect3DBaseTexture9 IDirect3DBaseTexture9;
typedef struct IDirect3DTexture9 IDirect3DTexture9;
typedef struct IDirect3DCubeTexture9 IDirect3DCubeTexture9;
typedef struct IDirect3DVolumeTexture9 IDirect3DVolumeTexture9;
typedef struct IDirect3DSurface9 IDirect3DSurface9;
typedef struct IDirect3DVolume9 IDirect3DVolume9;
typedef struct IDirect3DVertexBuffer9 IDirect3DVertexBuffer9;
typedef struct IDirect3DIndexBuffer9 IDirect3DIndexBuffer9;
typedef struct IDirect3DVertexDeclaration9 IDirect3DVertexDeclaration9;
typedef struct IDirect3DVertexShader9 IDirect3DVertexShader9;
typedef struct IDirect3DPixelShader9 IDirect3DPixelShader9;
typedef struct IDirect3DQuery9 IDirect3DQuery9;
typedef struct IDirect3DStateBlock9 IDirect3DStateBlock9;
typedef struct IDirect3DSwapChain9 IDirect3DSwapChain9;

#define D3D9P_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) \
    static const GUID name = { l, w1, w2, { b1, b2, b3, b4, b5, b6, b7, b8 } }

/* ---- interface IDs ---- */
D3D9P_GUID(IID_IUnknown, 0x00000000, 0x0000, 0x0000, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
D3D9P_GUID(IID_IDirect3D9, 0x81BDCBCA, 0x64D4, 0x426D, 0xAE, 0x8D, 0xAD, 0x01, 0x47, 0xF4, 0x27, 0x5C);
D3D9P_GUID(IID_IDirect3DDevice9, 0xD0223B96, 0xBF7A, 0x43FD, 0x92, 0xBD, 0xA4, 0x3B, 0x0D, 0x82, 0xB9, 0xEB);
D3D9P_GUID(IID_IDirect3DResource9, 0x05EEC05D, 0x8F7D, 0x4362, 0xB9, 0x99, 0xD1, 0xBA, 0xF3, 0x57, 0xC7, 0x04);
D3D9P_GUID(IID_IDirect3DBaseTexture9, 0x580CA87E, 0x1D3C, 0x4D54, 0x99, 0x1D, 0xB7, 0xD3, 0xE3, 0xC2, 0x98, 0xCE);
D3D9P_GUID(IID_IDirect3DTexture9, 0x85C31227, 0x3DE5, 0x4F00, 0x9B, 0x3A, 0xF1, 0x1A, 0xC3, 0x8C, 0x18, 0xB5);
D3D9P_GUID(IID_IDirect3DCubeTexture9, 0xFFF32F81, 0xD953, 0x473A, 0x92, 0x23, 0x93, 0xD6, 0x52, 0xAB, 0xA9, 0x3F);
D3D9P_GUID(IID_IDirect3DSurface9, 0x0CFBAF3A, 0x9FF6, 0x429A, 0x99, 0xB3, 0xA2, 0x79, 0x6A, 0xF8, 0xB8, 0x9B);
D3D9P_GUID(IID_IDirect3DVertexBuffer9, 0xB64BB1B5, 0xFD70, 0x4DF6, 0xBF, 0x91, 0x19, 0xD0, 0xA1, 0x24, 0x55, 0xE3);
D3D9P_GUID(IID_IDirect3DIndexBuffer9, 0x7C9DD65E, 0xD3F7, 0x4529, 0xAC, 0xEE, 0x78, 0x58, 0x30, 0xAC, 0xDE, 0x35);
D3D9P_GUID(IID_IDirect3DVertexDeclaration9, 0xDD13C59C, 0x36FA, 0x4098, 0xA8, 0xFB, 0xC7, 0xED, 0x39, 0xDC, 0x85, 0x46);
D3D9P_GUID(IID_IDirect3DVertexShader9, 0xEFC5557E, 0x6265, 0x4613, 0x8A, 0x94, 0x43, 0x85, 0x78, 0x89, 0xEB, 0x36);
D3D9P_GUID(IID_IDirect3DPixelShader9, 0x6D3BDBDC, 0x5B02, 0x4415, 0xB8, 0x52, 0xCE, 0x5E, 0x8B, 0xCC, 0xB2, 0x89);
D3D9P_GUID(IID_IDirect3DQuery9, 0xD9771460, 0xA695, 0x4F26, 0xBB, 0xD3, 0x27, 0xB8, 0x40, 0xB5, 0x41, 0xCC);
D3D9P_GUID(IID_IDirect3DStateBlock9, 0xB07C4FE5, 0x310D, 0x4BA8, 0xA2, 0x3C, 0x4F, 0x0F, 0x20, 0x6F, 0x21, 0x8B);

/* ---- enumerations: 32-bit values ---- */
typedef DWORD D3DCOLOR;
typedef uint32_t D3DFORMAT, D3DRESOURCETYPE, D3DPOOL, D3DMULTISAMPLE_TYPE, D3DSWAPEFFECT, D3DDEVTYPE,
              D3DPRIMITIVETYPE, D3DRENDERSTATETYPE, D3DSAMPLERSTATETYPE, D3DTEXTURESTAGESTATETYPE,
              D3DTRANSFORMSTATETYPE, D3DTEXTUREFILTERTYPE, D3DQUERYTYPE, D3DSTATEBLOCKTYPE, D3DBACKBUFFER_TYPE,
              D3DCUBEMAP_FACES, D3DCMPFUNC, D3DLIGHTTYPE, D3DBASISTYPE, D3DDEGREETYPE;

#define D3DPS_VERSION(major, minor) (0xFFFF0000u | ((major) << 8) | (minor))
#define D3DVS_VERSION(major, minor) (0xFFFE0000u | ((major) << 8) | (minor))
#define D3DDECL_END() { 0xFF, 0, 17 /* D3DDECLTYPE_UNUSED */, 0, 0, 0 }
#define MAX_DEVICE_IDENTIFIER_STRING 512

/* ---- structures: d3d9types.h packs to 4 (D3DADAPTER_IDENTIFIER9's 64-bit field) ---- */
#pragma pack(push, 4)
typedef struct { float r, g, b, a; } D3DCOLORVALUE;
typedef struct { float x, y, z; } D3DVECTOR;
typedef struct {
    union {
        struct { float _11, _12, _13, _14, _21, _22, _23, _24, _31, _32, _33, _34, _41, _42, _43, _44; };
        float m[4][4];
    };
} D3DMATRIX;
typedef struct { DWORD X, Y, Width, Height; float MinZ, MaxZ; } D3DVIEWPORT9;
typedef struct { D3DCOLORVALUE Diffuse, Ambient, Specular, Emissive; float Power; } D3DMATERIAL9;
typedef struct {
    D3DLIGHTTYPE Type;
    D3DCOLORVALUE Diffuse, Specular, Ambient;
    D3DVECTOR Position, Direction;
    float Range, Falloff, Attenuation0, Attenuation1, Attenuation2, Theta, Phi;
} D3DLIGHT9;
typedef struct { DWORD ClipUnion, ClipIntersection; } D3DCLIPSTATUS9;
typedef struct { LONG x1, y1, x2, y2; } D3DRECT;
typedef struct {
    UINT StartVertexOffsetWidth, StartVertexOffsetHeight, Width, Height, Stride;
    D3DBASISTYPE Basis;
    D3DDEGREETYPE Degree;
} D3DRECTPATCH_INFO;
typedef struct { UINT StartVertexOffset, NumVertices; D3DBASISTYPE Basis; D3DDEGREETYPE Degree; } D3DTRIPATCH_INFO;
typedef struct { WORD Stream, Offset; BYTE Type, Method, Usage, UsageIndex; } D3DVERTEXELEMENT9;
typedef struct { INT Pitch; void* pBits; } D3DLOCKED_RECT;
typedef struct { UINT Width, Height, RefreshRate; D3DFORMAT Format; } D3DDISPLAYMODE;
typedef struct { UINT AdapterOrdinal; D3DDEVTYPE DeviceType; HWND hFocusWindow; DWORD BehaviorFlags; } D3DDEVICE_CREATION_PARAMETERS;
typedef struct { BOOL InVBlank; UINT ScanLine; } D3DRASTER_STATUS;
typedef struct { WORD red[256], green[256], blue[256]; } D3DGAMMARAMP;
typedef struct {
    D3DFORMAT Format; D3DRESOURCETYPE Type; DWORD Usage; D3DPOOL Pool;
    D3DMULTISAMPLE_TYPE MultiSampleType; DWORD MultiSampleQuality; UINT Width, Height;
} D3DSURFACE_DESC;
typedef struct { D3DFORMAT Format; D3DRESOURCETYPE Type; DWORD Usage; D3DPOOL Pool; UINT Size; DWORD FVF; } D3DVERTEXBUFFER_DESC;
typedef struct { D3DFORMAT Format; D3DRESOURCETYPE Type; DWORD Usage; D3DPOOL Pool; UINT Size; } D3DINDEXBUFFER_DESC;
typedef struct {
    UINT BackBufferWidth, BackBufferHeight;
    D3DFORMAT BackBufferFormat;
    UINT BackBufferCount;
    D3DMULTISAMPLE_TYPE MultiSampleType;
    DWORD MultiSampleQuality;
    D3DSWAPEFFECT SwapEffect;
    HWND hDeviceWindow;
    BOOL Windowed, EnableAutoDepthStencil;
    D3DFORMAT AutoDepthStencilFormat;
    DWORD Flags;
    UINT FullScreen_RefreshRateInHz, PresentationInterval;
} D3DPRESENT_PARAMETERS;
typedef struct {
    char Driver[MAX_DEVICE_IDENTIFIER_STRING], Description[MAX_DEVICE_IDENTIFIER_STRING], DeviceName[32];
    LARGE_INTEGER DriverVersion;
    DWORD VendorId, DeviceId, SubSysId, Revision;
    GUID DeviceIdentifier;
    DWORD WHQLLevel;
} D3DADAPTER_IDENTIFIER9;
typedef struct { DWORD Caps; INT DynamicFlowControlDepth, NumTemps, StaticFlowControlDepth; } D3DVSHADERCAPS2_0;
typedef struct { DWORD Caps; INT DynamicFlowControlDepth, NumTemps, StaticFlowControlDepth, NumInstructionSlots; } D3DPSHADERCAPS2_0;
typedef struct {
    D3DDEVTYPE DeviceType;
    UINT AdapterOrdinal;
    DWORD Caps, Caps2, Caps3, PresentationIntervals, CursorCaps, DevCaps, PrimitiveMiscCaps, RasterCaps,
          ZCmpCaps, SrcBlendCaps, DestBlendCaps, AlphaCmpCaps, ShadeCaps, TextureCaps, TextureFilterCaps,
          CubeTextureFilterCaps, VolumeTextureFilterCaps, TextureAddressCaps, VolumeTextureAddressCaps, LineCaps,
          MaxTextureWidth, MaxTextureHeight, MaxVolumeExtent, MaxTextureRepeat, MaxTextureAspectRatio, MaxAnisotropy;
    float MaxVertexW, GuardBandLeft, GuardBandTop, GuardBandRight, GuardBandBottom, ExtentsAdjust;
    DWORD StencilCaps, FVFCaps, TextureOpCaps, MaxTextureBlendStages, MaxSimultaneousTextures,
          VertexProcessingCaps, MaxActiveLights, MaxUserClipPlanes, MaxVertexBlendMatrices, MaxVertexBlendMatrixIndex;
    float MaxPointSize;
    DWORD MaxPrimitiveCount, MaxVertexIndex, MaxStreams, MaxStreamStride, VertexShaderVersion, MaxVertexShaderConst,
          PixelShaderVersion;
    float PixelShader1xMaxValue;
    DWORD DevCaps2;
    float MaxNpatchTessellationLevel;
    DWORD Reserved5;
    UINT MasterAdapterOrdinal, AdapterOrdinalInGroup, NumberOfAdaptersInGroup;
    DWORD DeclTypes, NumSimultaneousRTs, StretchRectFilterCaps;
    D3DVSHADERCAPS2_0 VS20Caps;
    D3DPSHADERCAPS2_0 PS20Caps;
    DWORD VertexTextureFilterCaps, MaxVShaderInstructionsExecuted, MaxPShaderInstructionsExecuted,
          MaxVertexShader30InstructionSlots, MaxPixelShader30InstructionSlots;
} D3DCAPS9;
#pragma pack(pop)

/* ---- constants ---- */
#define D3DBLENDOP_ADD                               0x00000001
#define D3DBLENDOP_MAX                               0x00000005
#define D3DBLENDOP_MIN                               0x00000004
#define D3DBLENDOP_REVSUBTRACT                       0x00000003
#define D3DBLENDOP_SUBTRACT                          0x00000002
#define D3DBLEND_BOTHINVSRCALPHA                     0x0000000D
#define D3DBLEND_BOTHSRCALPHA                        0x0000000C
#define D3DBLEND_INVSRCALPHA                         0x00000006
#define D3DBLEND_ONE                                 0x00000002
#define D3DBLEND_SRCALPHA                            0x00000005
#define D3DBLEND_ZERO                                0x00000001
#define D3DCAPS2_DYNAMICTEXTURES                     0x20000000
#define D3DCAPS2_FULLSCREENGAMMA                     0x00020000
#define D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD    0x00000020
#define D3DCAPS3_COPY_TO_SYSTEMMEM                   0x00000200
#define D3DCAPS3_COPY_TO_VIDMEM                      0x00000100
#define D3DCLEAR_STENCIL                             0x00000004
#define D3DCLEAR_TARGET                              0x00000001
#define D3DCLEAR_ZBUFFER                             0x00000002
#define D3DCMP_ALWAYS                                0x00000008
#define D3DCMP_LESSEQUAL                             0x00000004
#define D3DCMP_NEVER                                 0x00000001
#define D3DCULL_CCW                                  0x00000003
#define D3DCULL_CW                                   0x00000002
#define D3DCULL_NONE                                 0x00000001
#define D3DDECLTYPE_D3DCOLOR                         0x00000004
#define D3DDECLTYPE_FLOAT1                           0x00000000
#define D3DDECLTYPE_FLOAT16_2                        0x0000000F
#define D3DDECLTYPE_FLOAT16_4                        0x00000010
#define D3DDECLTYPE_FLOAT2                           0x00000001
#define D3DDECLTYPE_FLOAT3                           0x00000002
#define D3DDECLTYPE_FLOAT4                           0x00000003
#define D3DDECLTYPE_SHORT2                           0x00000006
#define D3DDECLTYPE_SHORT2N                          0x00000009
#define D3DDECLTYPE_SHORT4                           0x00000007
#define D3DDECLTYPE_SHORT4N                          0x0000000A
#define D3DDECLTYPE_UBYTE4                           0x00000005
#define D3DDECLTYPE_UBYTE4N                          0x00000008
#define D3DDECLTYPE_USHORT2N                         0x0000000B
#define D3DDECLTYPE_USHORT4N                         0x0000000C
#define D3DDEGREE_CUBIC                              0x00000003
#define D3DDEGREE_LINEAR                             0x00000001
#define D3DDEVCAPS2_STREAMOFFSET                     0x00000001
#define D3DDEVCAPS_CANBLTSYSTONONLOCAL               0x00020000
#define D3DDEVCAPS_CANRENDERAFTERFLIP                0x00000800
#define D3DDEVCAPS_DRAWPRIMITIVES2                   0x00002000
#define D3DDEVCAPS_DRAWPRIMITIVES2EX                 0x00008000
#define D3DDEVCAPS_DRAWPRIMTLVERTEX                  0x00000400
#define D3DDEVCAPS_EXECUTESYSTEMMEMORY               0x00000010
#define D3DDEVCAPS_EXECUTEVIDEOMEMORY                0x00000020
#define D3DDEVCAPS_HWRASTERIZATION                   0x00080000
#define D3DDEVCAPS_HWTRANSFORMANDLIGHT               0x00010000
#define D3DDEVCAPS_TEXTURENONLOCALVIDMEM             0x00001000
#define D3DDEVCAPS_TEXTUREVIDEOMEMORY                0x00000200
#define D3DDEVCAPS_TLVERTEXSYSTEMMEMORY              0x00000040
#define D3DDEVCAPS_TLVERTEXVIDEOMEMORY               0x00000080
#define D3DDEVTYPE_HAL                               0x00000001
#define D3DDTCAPS_SHORT2N                            0x00000004
#define D3DDTCAPS_SHORT4N                            0x00000008
#define D3DDTCAPS_UBYTE4                             0x00000001
#define D3DDTCAPS_UBYTE4N                            0x00000002
#define D3DERR_INVALIDCALL                           ((HRESULT)0x8876086Cu)
#define D3DERR_MOREDATA                              ((HRESULT)0x88760867u)
#define D3DERR_NOTAVAILABLE                          ((HRESULT)0x8876086Au)
#define D3DERR_NOTFOUND                              ((HRESULT)0x88760866u)
#define D3DFILL_SOLID                                0x00000003
#define D3DFMT_A1R5G5B5                              0x00000019
#define D3DFMT_A4R4G4B4                              0x0000001A
#define D3DFMT_A8                                    0x0000001C
#define D3DFMT_A8B8G8R8                              0x00000020
#define D3DFMT_A8L8                                  0x00000033
#define D3DFMT_A8R8G8B8                              0x00000015
#define D3DFMT_D16                                   0x00000050
#define D3DFMT_D24S8                                 0x0000004B
#define D3DFMT_D24X8                                 0x0000004D
#define D3DFMT_DXT1                                  0x31545844
#define D3DFMT_DXT2                                  0x32545844
#define D3DFMT_DXT3                                  0x33545844
#define D3DFMT_DXT4                                  0x34545844
#define D3DFMT_DXT5                                  0x35545844
#define D3DFMT_INDEX16                               0x00000065
#define D3DFMT_L8                                    0x00000032
#define D3DFMT_R5G6B5                                0x00000017
#define D3DFMT_UNKNOWN                               0x00000000
#define D3DFMT_VERTEXDATA                            0x00000064
#define D3DFMT_X1R5G5B5                              0x00000018
#define D3DFMT_X8B8G8R8                              0x00000021
#define D3DFMT_X8R8G8B8                              0x00000016
#define D3DFOG_NONE                                  0x00000000
#define D3DLINECAPS_ALPHACMP                         0x00000008
#define D3DLINECAPS_BLEND                            0x00000004
#define D3DLINECAPS_FOG                              0x00000010
#define D3DLINECAPS_TEXTURE                          0x00000001
#define D3DLINECAPS_ZTEST                            0x00000002
#define D3DLOCK_DISCARD                              0x00002000
#define D3DLOCK_READONLY                             0x00000010
#define D3DLOCK_NOOVERWRITE                          0x00001000
#define D3DMCS_COLOR1                                0x00000001
#define D3DMCS_COLOR2                                0x00000002
#define D3DMULTISAMPLE_NONE                          0x00000000
#define D3DOK_NOAUTOGEN                              ((HRESULT)0x0876086Fu)
#define D3DPMISCCAPS_BLENDOP                         0x00000800
#define D3DPMISCCAPS_CLIPTLVERTS                     0x00000200
#define D3DPMISCCAPS_COLORWRITEENABLE                0x00000080
#define D3DPMISCCAPS_CULLCCW                         0x00000040
#define D3DPMISCCAPS_CULLCW                          0x00000020
#define D3DPMISCCAPS_CULLNONE                        0x00000010
#define D3DPMISCCAPS_MASKZ                           0x00000002
#define D3DPMISCCAPS_SEPARATEALPHABLEND              0x00020000
#define D3DPMISCCAPS_TSSARGTEMP                      0x00000400
#define D3DPOOL_DEFAULT                              0x00000000
#define D3DPOOL_SCRATCH                              0x00000003
#define D3DPOOL_SYSTEMMEM                            0x00000002
#define D3DPRASTERCAPS_ANISOTROPY                    0x00020000
#define D3DPRASTERCAPS_DEPTHBIAS                     0x04000000
#define D3DPRASTERCAPS_DITHER                        0x00000001
#define D3DPRASTERCAPS_FOGTABLE                      0x00000100
#define D3DPRASTERCAPS_FOGVERTEX                     0x00000080
#define D3DPRASTERCAPS_MIPMAPLODBIAS                 0x00002000
#define D3DPRASTERCAPS_SCISSORTEST                   0x01000000
#define D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS           0x02000000
#define D3DPRASTERCAPS_ZFOG                          0x00200000
#define D3DPRASTERCAPS_ZTEST                         0x00000010
#define D3DPRESENT_INTERVAL_IMMEDIATE                0x80000000
#define D3DPRESENT_INTERVAL_ONE                      0x00000001
#define D3DPSHADECAPS_ALPHAGOURAUDBLEND              0x00004000
#define D3DPSHADECAPS_COLORGOURAUDRGB                0x00000008
#define D3DPSHADECAPS_FOGGOURAUD                     0x00080000
#define D3DPSHADECAPS_SPECULARGOURAUDRGB             0x00000200
#define D3DPTADDRESSCAPS_CLAMP                       0x00000004
#define D3DPTADDRESSCAPS_INDEPENDENTUV               0x00000010
#define D3DPTADDRESSCAPS_MIRROR                      0x00000002
#define D3DPTADDRESSCAPS_WRAP                        0x00000001
#define D3DPTEXTURECAPS_ALPHA                        0x00000004
#define D3DPTEXTURECAPS_CUBEMAP                      0x00000800
#define D3DPTEXTURECAPS_MIPCUBEMAP                   0x00010000
#define D3DPTEXTURECAPS_MIPMAP                       0x00004000
#define D3DPTEXTURECAPS_PERSPECTIVE                  0x00000001
#define D3DPTEXTURECAPS_PROJECTED                    0x00000400
#define D3DPTFILTERCAPS_MAGFLINEAR                   0x02000000
#define D3DPTFILTERCAPS_MAGFPOINT                    0x01000000
#define D3DPTFILTERCAPS_MINFANISOTROPIC              0x00000400
#define D3DPTFILTERCAPS_MINFLINEAR                   0x00000200
#define D3DPTFILTERCAPS_MINFPOINT                    0x00000100
#define D3DPTFILTERCAPS_MIPFLINEAR                   0x00020000
#define D3DPTFILTERCAPS_MIPFPOINT                    0x00010000
#define D3DPT_LINELIST                               0x00000002
#define D3DPT_LINESTRIP                              0x00000003
#define D3DPT_POINTLIST                              0x00000001
#define D3DPT_TRIANGLEFAN                            0x00000006
#define D3DPT_TRIANGLELIST                           0x00000004
#define D3DPT_TRIANGLESTRIP                          0x00000005
#define D3DQUERYTYPE_EVENT                           0x00000008
#define D3DRS_ALPHABLENDENABLE                       0x0000001B
#define D3DRS_ALPHAFUNC                              0x00000019
#define D3DRS_ALPHAREF                               0x00000018
#define D3DRS_ALPHATESTENABLE                        0x0000000F
#define D3DRS_BLENDFACTOR                            0x000000C1
#define D3DRS_BLENDOP                                0x000000AB
#define D3DRS_BLENDOPALPHA                           0x000000D1
#define D3DRS_CCW_STENCILFAIL                        0x000000BA
#define D3DRS_CCW_STENCILFUNC                        0x000000BD
#define D3DRS_CCW_STENCILPASS                        0x000000BC
#define D3DRS_CCW_STENCILZFAIL                       0x000000BB
#define D3DRS_CLIPPING                               0x00000088
#define D3DRS_CLIPPLANEENABLE                        0x00000098
#define D3DRS_COLORVERTEX                            0x0000008D
#define D3DRS_COLORWRITEENABLE                       0x000000A8
#define D3DRS_COLORWRITEENABLE1                      0x000000BE
#define D3DRS_COLORWRITEENABLE2                      0x000000BF
#define D3DRS_COLORWRITEENABLE3                      0x000000C0
#define D3DRS_CULLMODE                               0x00000016
#define D3DRS_DEPTHBIAS                              0x000000C3
#define D3DRS_DESTBLEND                              0x00000014
#define D3DRS_DESTBLENDALPHA                         0x000000D0
#define D3DRS_DIFFUSEMATERIALSOURCE                  0x00000091
#define D3DRS_FILLMODE                               0x00000008
#define D3DRS_FOGCOLOR                               0x00000022
#define D3DRS_FOGDENSITY                             0x00000026
#define D3DRS_FOGENABLE                              0x0000001C
#define D3DRS_FOGEND                                 0x00000025
#define D3DRS_FOGTABLEMODE                           0x00000023
#define D3DRS_LASTPIXEL                              0x00000010
#define D3DRS_LIGHTING                               0x00000089
#define D3DRS_LOCALVIEWER                            0x0000008E
#define D3DRS_MAXTESSELLATIONLEVEL                   0x000000B3
#define D3DRS_MINTESSELLATIONLEVEL                   0x000000B2
#define D3DRS_MULTISAMPLEANTIALIAS                   0x000000A1
#define D3DRS_MULTISAMPLEMASK                        0x000000A2
#define D3DRS_NORMALDEGREE                           0x000000AD
#define D3DRS_POINTSCALE_A                           0x0000009E
#define D3DRS_POINTSIZE                              0x0000009A
#define D3DRS_POINTSIZE_MAX                          0x000000A6
#define D3DRS_POINTSIZE_MIN                          0x0000009B
#define D3DRS_POSITIONDEGREE                         0x000000AC
#define D3DRS_SCISSORTESTENABLE                      0x000000AE
#define D3DRS_SEPARATEALPHABLENDENABLE               0x000000CE
#define D3DRS_SHADEMODE                              0x00000009
#define D3DRS_SLOPESCALEDEPTHBIAS                    0x000000AF
#define D3DRS_SPECULARENABLE                         0x0000001D
#define D3DRS_SPECULARMATERIALSOURCE                 0x00000092
#define D3DRS_SRCBLEND                               0x00000013
#define D3DRS_SRCBLENDALPHA                          0x000000CF
#define D3DRS_STENCILENABLE                          0x00000034
#define D3DRS_STENCILFAIL                            0x00000035
#define D3DRS_STENCILFUNC                            0x00000038
#define D3DRS_STENCILMASK                            0x0000003A
#define D3DRS_STENCILPASS                            0x00000037
#define D3DRS_STENCILREF                             0x00000039
#define D3DRS_STENCILWRITEMASK                       0x0000003B
#define D3DRS_STENCILZFAIL                           0x00000036
#define D3DRS_TEXTUREFACTOR                          0x0000003C
#define D3DRS_TWOSIDEDSTENCILMODE                    0x000000B9
#define D3DRS_ZENABLE                                0x00000007
#define D3DRS_ZFUNC                                  0x00000017
#define D3DRS_ZWRITEENABLE                           0x0000000E
#define D3DRTYPE_CUBETEXTURE                         0x00000005
#define D3DRTYPE_INDEXBUFFER                         0x00000007
#define D3DRTYPE_SURFACE                             0x00000001
#define D3DRTYPE_TEXTURE                             0x00000003
#define D3DRTYPE_VERTEXBUFFER                        0x00000006
#define D3DRTYPE_VOLUME                              0x00000002
#define D3DRTYPE_VOLUMETEXTURE                       0x00000004
#define D3DSAMP_ADDRESSU                             0x00000001
#define D3DSAMP_ADDRESSV                             0x00000002
#define D3DSAMP_ADDRESSW                             0x00000003
#define D3DSAMP_BORDERCOLOR                          0x00000004
#define D3DSAMP_MAGFILTER                            0x00000005
#define D3DSAMP_MAXANISOTROPY                        0x0000000A
#define D3DSAMP_MAXMIPLEVEL                          0x00000009
#define D3DSAMP_MINFILTER                            0x00000006
#define D3DSAMP_MIPFILTER                            0x00000007
#define D3DSAMP_MIPMAPLODBIAS                        0x00000008
#define D3DSBT_ALL                                   0x00000001
#define D3DSBT_PIXELSTATE                            0x00000002
#define D3DSBT_VERTEXSTATE                           0x00000003
#define D3DSHADE_GOURAUD                             0x00000002
#define D3DSPD_IUNKNOWN                              0x00000001
#define D3DSTENCILOP_KEEP                            0x00000001
#define D3DTADDRESS_BORDER                           0x00000004
#define D3DTADDRESS_CLAMP                            0x00000003
#define D3DTADDRESS_MIRROR                           0x00000002
#define D3DTADDRESS_MIRRORONCE                       0x00000005
#define D3DTADDRESS_WRAP                             0x00000001
#define D3DTA_CURRENT                                0x00000001
#define D3DTA_TEMP                                   0x00000005
#define D3DTA_TEXTURE                                0x00000002
#define D3DTEXF_ANISOTROPIC                          0x00000003
#define D3DTEXF_LINEAR                               0x00000002
#define D3DTEXF_NONE                                 0x00000000
#define D3DTEXF_POINT                                0x00000001
#define D3DTOP_ADD                                   0x00000007
#define D3DTOP_ADDSIGNED                             0x00000008
#define D3DTOP_ADDSIGNED2X                           0x00000009
#define D3DTOP_ADDSMOOTH                             0x0000000B
#define D3DTOP_BLENDCURRENTALPHA                     0x00000010
#define D3DTOP_BLENDDIFFUSEALPHA                     0x0000000C
#define D3DTOP_BLENDFACTORALPHA                      0x0000000E
#define D3DTOP_BLENDTEXTUREALPHA                     0x0000000D
#define D3DTOP_BLENDTEXTUREALPHAPM                   0x0000000F
#define D3DTOP_DISABLE                               0x00000001
#define D3DTOP_DOTPRODUCT3                           0x00000018
#define D3DTOP_MODULATE                              0x00000004
#define D3DTOP_MODULATE2X                            0x00000005
#define D3DTOP_MODULATE4X                            0x00000006
#define D3DTOP_SELECTARG1                            0x00000002
#define D3DTOP_SELECTARG2                            0x00000003
#define D3DTOP_SUBTRACT                              0x0000000A
#define D3DTSS_ALPHAARG0                             0x0000001B
#define D3DTSS_ALPHAARG1                             0x00000005
#define D3DTSS_ALPHAARG2                             0x00000006
#define D3DTSS_ALPHAOP                               0x00000004
#define D3DTSS_COLORARG0                             0x0000001A
#define D3DTSS_COLORARG1                             0x00000002
#define D3DTSS_COLORARG2                             0x00000003
#define D3DTSS_COLOROP                               0x00000001
#define D3DTSS_RESULTARG                             0x0000001C
#define D3DTSS_TEXCOORDINDEX                         0x0000000B
#define D3DTS_PROJECTION                             0x00000003
#define D3DTS_VIEW                                   0x00000002
#define D3DTS_WORLD                                  0x00000100
#define D3DUSAGE_AUTOGENMIPMAP                       0x00000400
#define D3DUSAGE_DEPTHSTENCIL                        0x00000002
#define D3DUSAGE_DMAP                                0x00004000
#define D3DUSAGE_DYNAMIC                             0x00000200
#define D3DUSAGE_QUERY_LEGACYBUMPMAP                 0x00008000
#define D3DUSAGE_QUERY_SRGBREAD                      0x00010000
#define D3DUSAGE_QUERY_SRGBWRITE                     0x00040000
#define D3DUSAGE_QUERY_VERTEXTEXTURE                 0x00100000
#define D3DUSAGE_RENDERTARGET                        0x00000001
#define D3DVTXPCAPS_DIRECTIONALLIGHTS                0x00000008
#define D3DVTXPCAPS_LOCALVIEWER                      0x00000020
#define D3DVTXPCAPS_MATERIALSOURCE7                  0x00000002
#define D3DVTXPCAPS_POSITIONALLIGHTS                 0x00000010
#define D3DVTXPCAPS_TEXGEN                           0x00000001
#define D3DZB_FALSE                                  0x00000000
#define D3DZB_TRUE                                   0x00000001
#define D3D_OK                                       0x00000000
