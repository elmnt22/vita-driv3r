/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
static void g(const char*n,const GUID*x){printf("%s 0x%08lX 0x%04X 0x%04X",n,x->Data1,x->Data2,x->Data3);for(int i=0;i<8;i++)printf(" 0x%02X",x->Data4[i]);printf("\n");}
int main(void){
g("IUnknown",&IID_IUnknown);
g("IDirect3D9",&IID_IDirect3D9);
g("IDirect3DDevice9",&IID_IDirect3DDevice9);
g("IDirect3DResource9",&IID_IDirect3DResource9);
g("IDirect3DBaseTexture9",&IID_IDirect3DBaseTexture9);
g("IDirect3DTexture9",&IID_IDirect3DTexture9);
g("IDirect3DCubeTexture9",&IID_IDirect3DCubeTexture9);
g("IDirect3DSurface9",&IID_IDirect3DSurface9);
g("IDirect3DVertexBuffer9",&IID_IDirect3DVertexBuffer9);
g("IDirect3DIndexBuffer9",&IID_IDirect3DIndexBuffer9);
g("IDirect3DVertexDeclaration9",&IID_IDirect3DVertexDeclaration9);
g("IDirect3DVertexShader9",&IID_IDirect3DVertexShader9);
g("IDirect3DPixelShader9",&IID_IDirect3DPixelShader9);
g("IDirect3DQuery9",&IID_IDirect3DQuery9);
g("IDirect3DStateBlock9",&IID_IDirect3DStateBlock9);
return 0;}
