#include "icon_image.h"

#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <map>
#include <utility>

namespace icon_image {
namespace {

// Declared here so no import library is needed: the factory is created through COM.
const CLSID kWicFactory = { 0xcacaf262, 0x9370, 0x4615, { 0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a } };
const IID kIWicFactory = { 0xec5ec8a9, 0xc395, 0x4314, { 0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70 } };
const GUID kBgra32 = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f } };

template <class T>
void Release(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

std::map<std::pair<std::wstring, int>, std::vector<DWORD>> g_cache;  // empty vector: the file could not be read

bool Decode(const std::wstring& path, int size, std::vector<DWORD>& out) {
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(kWicFactory, nullptr, CLSCTX_INPROC_SERVER, kIWicFactory, (void**)&factory)) &&
        SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) {
        // An .ico holds several sizes: take the smallest frame at least as large as wanted, else the largest.
        UINT frames = 0, best = 0, bestW = 0;
        decoder->GetFrameCount(&frames);
        for (UINT i = 0; i < frames && i < 32; i++) {
            IWICBitmapFrameDecode* f = nullptr;
            UINT w = 0, h = 0;
            if (SUCCEEDED(decoder->GetFrame(i, &f)) && SUCCEEDED(f->GetSize(&w, &h))) {
                bool better = bestW == 0 || (bestW < (UINT)size ? w > bestW : (w >= (UINT)size && w < bestW));
                if (better) { best = i; bestW = w; }
            }
            Release(f);
        }
        UINT w = 0, h = 0;
        if (frames && SUCCEEDED(decoder->GetFrame(best, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w && h) {
            // Fit inside size x size, keeping the aspect ratio.
            UINT tw = (UINT)size, th = (UINT)size;
            if (w > h) th = std::max<UINT>(1, (UINT)((unsigned long long)size * h / w));
            else if (h > w) tw = std::max<UINT>(1, (UINT)((unsigned long long)size * w / h));
            if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(frame, tw, th, WICBitmapInterpolationModeFant)) &&
                SUCCEEDED(factory->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(scaler, kBgra32, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                std::vector<DWORD> px((size_t)tw * th);
                if (SUCCEEDED(conv->CopyPixels(nullptr, tw * 4, (UINT)(px.size() * 4), (BYTE*)px.data()))) {
                    out.assign((size_t)size * size, 0);
                    UINT ox = ((UINT)size - tw) / 2, oy = ((UINT)size - th) / 2;
                    for (UINT y = 0; y < th; y++)
                        for (UINT x = 0; x < tw; x++) out[(size_t)(y + oy) * size + x + ox] = px[(size_t)y * tw + x];
                    ok = true;
                }
            }
        }
    }
    Release(conv);
    Release(scaler);
    Release(frame);
    Release(decoder);
    Release(factory);
    if (SUCCEEDED(init)) CoUninitialize();
    return ok;
}

}  // namespace

bool Load(const std::wstring& path, int size, std::vector<DWORD>& argb) {
    if (path.empty() || size <= 0 || size > 512) return false;
    auto key = std::make_pair(path, size);
    auto it = g_cache.find(key);
    if (it == g_cache.end()) {
        std::vector<DWORD> px;
        if (!Decode(path, size, px)) px.clear();
        if (g_cache.size() > 64) g_cache.clear();
        it = g_cache.emplace(key, std::move(px)).first;
    }
    if (it->second.empty()) return false;
    argb = it->second;
    return true;
}

bool Readable(const std::wstring& path) {
    std::vector<DWORD> px;
    return Decode(path, 32, px);
}

void ClearCache() { g_cache.clear(); }

}  // namespace icon_image
