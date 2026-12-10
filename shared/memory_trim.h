#pragma once
// Hands the memory pages the app is not using back to Windows, so the idle footprint stays small.
// The pages that are touched again (the next poll, the next menu) come back on demand from RAM;
// nothing is freed or reallocated, and the app keeps working the same way.
#include <windows.h>

namespace memory_trim {

// Compacts the process heap first (freed blocks coalesce, whole pages become free), then empties the working set.
// Only the default heap: other heaps may belong to libraries that use them without serialization.
inline void Now() {
    HeapCompact(GetProcessHeap(), 0);
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

// Not on a timer: trimming every second makes Windows page the same memory back in each time, which costs more
// CPU than it saves. Trim only after a poll or a closed window (Soon below).

inline void CALLBACK TimerProc(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    Now();
}

// Trims a moment later, once the window or menu that just closed has finished tearing down.
// Must be called from a thread with a message loop (the UI thread); calls in quick succession share one trim.
inline void Soon(UINT ms = 2000) {
    static UINT_PTR timer = 0;
    if (timer) KillTimer(nullptr, timer);
    timer = SetTimer(nullptr, 0, ms, TimerProc);
}

}  // namespace memory_trim
