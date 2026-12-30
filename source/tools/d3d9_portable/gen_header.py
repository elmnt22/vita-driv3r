# SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md
"""Writes driv3r-recomp/src/d3d9gl/d3d9_portable.h from values.txt and iids.txt
(dumped from the Windows SDK by probe.c and iid.c) and the hand-written types."""
import os
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, '..', '..', 'src', 'd3d9gl', 'd3d9_portable.h')

head = r'''/* d3d9_portable.h - the part of Windows' d3d9.h that d3d9gl uses, for hosts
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
'''

types = r'''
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
'''

vals = [l.split() for l in open(os.path.join(HERE, 'values.txt'))]
consts = []
for n, v in vals:
    if n.startswith(('D3DERR_', 'D3DOK_')):
        v = '((HRESULT)%su)' % v
    consts.append('#define %-44s %s' % (n, v))
guids = ['D3D9P_GUID(IID_%s, %s, %s, %s, %s);' % (g[0], g[1], g[2], g[3], ', '.join(g[4:]))
         for g in (l.split() for l in open(os.path.join(HERE, 'iids.txt')))]
with open(OUT, 'w', newline='\n') as f:
    f.write(head + '\n/* ---- interface IDs ---- */\n' + '\n'.join(guids) + '\n' + types
            + '\n/* ---- constants ---- */\n' + '\n'.join(consts) + '\n')
print(OUT, len(consts), 'constants', len(guids), 'IIDs')
