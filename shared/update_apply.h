#pragma once
#include <windows.h>
#include <string>
#include "update_core.h"

namespace updates {
std::wstring QuoteArgument(const std::wstring& argument);
// Verifies the downloaded setup and starts it. Setup closes this instance, installs, and starts BatteryHub again.
bool StartApply(HWND owner, const std::wstring& installer, const ReleaseInfo& release, HANDLE* process);
// Setup exited while this instance kept running (it never got to close the app). Returns a message to show, or null.
const wchar_t* SetupExited(HANDLE process, const std::wstring& installer);
// On the start after an update: the message to show about its result, or null.
const wchar_t* ReportFinishedUpdate(const wchar_t* commandLine);
// Returns -1 for a normal launch, otherwise an exit code (the old --apply-update helper mode is retired).
int RunApplyMode(int argc, wchar_t** argv);
}
