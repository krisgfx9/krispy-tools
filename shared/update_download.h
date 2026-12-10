#pragma once
// Release downloads shared by BatteryHub's own updater (update_win.cpp) and the Krispy Tools hub: HTTPS GET from
// the allowed GitHub hosts with every redirect checked, SHA-256 checks, and the release-key check of a file
// (its hash listed in SHA256SUMS.txt signed with a key in update_public_key.h). Any asset name works.
#include <windows.h>
#include <winhttp.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace updates {

struct Transfer {
    const wchar_t* agent = L"KrispyTools";        // User-Agent
    const std::atomic<bool>* cancelled = nullptr;  // polled between reads
    std::atomic<unsigned>* progress = nullptr;     // 0..100 while a sized download runs
    ULONGLONG deadline = 0;                        // GetTickCount64() limit, 0 = 10 minutes from the call
};

// GET `url` (only AllowedDownloadUrl hosts, at most 5 redirects, each checked). `expected` > 0: exactly that many
// bytes; 0: any size up to `limit`. Each chunk goes to `write`; false from it stops the transfer.
bool HttpGet(std::wstring url, std::uint64_t expected, std::uint64_t limit, const Transfer& transfer,
             const std::function<bool(const char*, DWORD)>& write);
bool GetText(const std::string& url, std::uint64_t expected, std::uint64_t limit, const Transfer& transfer, std::string& out);
// Downloads to `path` (via path + ".part"), keeping it only when the size and SHA-256 match.
bool DownloadFile(const std::wstring& url, std::uint64_t size, const std::string& sha256, const std::wstring& path,
                  const Transfer& transfer);
bool VerifyFile(const std::wstring& file, const std::string& expectedSha256, std::uint64_t expectedSize);
// True when `signature` is a valid release-key signature of `sums` and `sums` lists `fileName` with `sha256`.
bool SignedFile(const std::string& sums, const std::string& signature, const std::string& fileName, const std::string& sha256);
// A new random subfolder root\<32 hex digits>, or empty.
std::wstring NewDownloadDirectoryIn(const std::wstring& root);

std::wstring HttpHeader(HINTERNET request, DWORD kind, const wchar_t* custom = nullptr);
std::uint64_t Decimal(const std::wstring& text);
std::wstring Widen(const std::string& utf8);

}  // namespace updates
