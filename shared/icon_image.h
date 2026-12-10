#pragma once
// A device's own icon from an image file (ICO, PNG, BMP, GIF, JPEG ...), scaled to a square of `size` pixels with
// its aspect ratio kept, as straight (not premultiplied) 0xAARRGGBB pixels, row by row. Decoded with the Windows
// Imaging Component; results are cached per file and size. False when the file cannot be read.
#include <windows.h>

#include <string>
#include <vector>

namespace icon_image {

bool Load(const std::wstring& path, int size, std::vector<DWORD>& argb);
// Lets "Custom icon..." check a chosen file before it is saved.
bool Readable(const std::wstring& path);
void ClearCache();

}  // namespace icon_image
