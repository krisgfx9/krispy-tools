#pragma once
// Whether BatteryHub runs as an MSIX package (the Microsoft Store build). The same exe is used for
// the Inno Setup installer, the portable zip and the Store; only the package changes. A packaged app
// is updated by the Store and starts with Windows through the manifest's startup task, so the
// self-updater and the Run-key autostart stay out of the way.
#include <windows.h>

namespace packaged {

inline bool IsPackaged() {
    static const int cached = [] {
        // GetCurrentPackageFullName: Windows 8+, in kernel32. Looked up so no newer import library is needed.
        using Fn = LONG(WINAPI*)(UINT32*, PWSTR);
        auto fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(
            GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetCurrentPackageFullName")));
        if (!fn) return 0;
        UINT32 length = 0;
        // ERROR_INSUFFICIENT_BUFFER (122): there is a package name; APPMODEL_ERROR_NO_PACKAGE (15700): none.
        return fn(&length, nullptr) == ERROR_INSUFFICIENT_BUFFER ? 1 : 0;
    }();
    return cached != 0;
}

}  // namespace packaged
