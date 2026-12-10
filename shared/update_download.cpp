#include "update_download.h"
#include "update_core.h"
#include "update_signature.h"
#include <bcrypt.h>
#include <vector>

namespace updates {

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    std::wstring out(n, 0);
    if (n) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), out.data(), n);
    return out;
}

std::wstring HttpHeader(HINTERNET req, DWORD kind, const wchar_t* custom) {
    DWORD bytes = 0;
    WinHttpQueryHeaders(req, kind, custom, nullptr, &bytes, WINHTTP_NO_HEADER_INDEX);
    if (!bytes || bytes > 8192) return {};
    std::wstring text(bytes / sizeof(wchar_t), 0);
    if (!WinHttpQueryHeaders(req, kind, custom, text.data(), &bytes, WINHTTP_NO_HEADER_INDEX)) return {};
    text.resize(bytes / sizeof(wchar_t));
    while (!text.empty() && text.back() == 0) text.pop_back();
    return text;
}

std::uint64_t Decimal(const std::wstring& text) {
    if (text.empty() || text.size() > 18) return 0;
    std::uint64_t out = 0;
    for (wchar_t c : text) { if (c < L'0' || c > L'9') return 0; out = out * 10 + c - L'0'; }
    return out;
}

// Synchronous handles belong to the calling thread. Cancellation is cooperative between finite-timeout calls.
bool HttpGet(std::wstring url, std::uint64_t expected, std::uint64_t limit, const Transfer& t,
             const std::function<bool(const char*, DWORD)>& write) {
    auto cancelled = [&] { return t.cancelled && t.cancelled->load(); };
    ULONGLONG deadline = t.deadline ? t.deadline : GetTickCount64() + 600000;
    if (limit > MaxDownloadBytes || !limit) limit = MaxDownloadBytes;
    if (expected > limit) return false;
    HINTERNET session = WinHttpOpen(t.agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (session && !WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000)) {
        WinHttpCloseHandle(session);
        session = nullptr;
    }
    std::uint64_t total = 0;
    bool complete = false;
    for (unsigned redirects = 0; session && !cancelled() && redirects <= 5; ++redirects) {
        if (!AllowedDownloadUrl(url) || GetTickCount64() >= deadline) break;
        URL_COMPONENTS parts{ sizeof(parts) };
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = (DWORD)-1;
        if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) break;
        std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        HINTERNET connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
        HINTERNET req = connection ? WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        bool configured = req && WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
        DWORD status = 0, size = sizeof(status);
        bool sent = configured && !cancelled() && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && !cancelled() && GetTickCount64() < deadline && WinHttpReceiveResponse(req, nullptr);
        if (sent) WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
        std::wstring next;
        if (sent && (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)) {
            next = HttpHeader(req, WINHTTP_QUERY_LOCATION);
        } else if (sent && status == 200) {
            std::wstring length = HttpHeader(req, WINHTTP_QUERY_CONTENT_LENGTH);
            bool validLength = length.empty() || (expected ? Decimal(length) == expected : Decimal(length) <= limit);
            char buffer[32768];
            DWORD read = 0;
            while (validLength && !cancelled() && GetTickCount64() < deadline) {
                if (!WinHttpReadData(req, buffer, sizeof(buffer), &read)) break;
                if (!read) { complete = expected ? total == expected : total > 0; break; }
                if (total + read > (expected ? expected : limit)) break;
                if (!write(buffer, read)) break;
                total += read;
                if (t.progress && expected) *t.progress = (unsigned)(total * 100 / expected);
            }
        }
        if (req) WinHttpCloseHandle(req);
        if (connection) WinHttpCloseHandle(connection);
        if (next.empty()) break;
        url = std::move(next);
    }
    if (session) WinHttpCloseHandle(session);
    return complete && !cancelled();
}

bool GetText(const std::string& url, std::uint64_t expected, std::uint64_t limit, const Transfer& t, std::string& out) {
    out.clear();
    return HttpGet(Widen(url), expected, limit, t, [&](const char* data, DWORD n) {
        out.append(data, n);
        return true;
    });
}

bool DownloadFile(const std::wstring& url, std::uint64_t size, const std::string& sha256, const std::wstring& path,
                  const Transfer& t) {
    std::wstring partial = path + L".part";
    HANDLE file = CreateFileW(partial.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    bool complete = size && HttpGet(url, size, size, t, [&](const char* data, DWORD n) {
        DWORD written = 0;
        return WriteFile(file, data, n, &written, nullptr) && written == n;
    });
    CloseHandle(file);
    if (complete && VerifyFile(partial, sha256, size) && MoveFileW(partial.c_str(), path.c_str())) return true;
    DeleteFileW(partial.c_str());
    return false;
}

bool SignedFile(const std::string& sums, const std::string& signature, const std::string& fileName, const std::string& sha256) {
    std::string listed;
    return sha256.size() == 64 && VerifyReleaseSignature(sums, signature) && SignedHash(sums, fileName, listed) &&
           listed == sha256;
}

std::wstring NewDownloadDirectoryIn(const std::wstring& root) {
    if (root.empty()) return {};
    unsigned char bytes[16];
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return {};
    std::wstring directory = root + L"\\";
    for (auto b : bytes) { directory += L"0123456789abcdef"[b >> 4]; directory += L"0123456789abcdef"[b & 15]; }
    return CreateDirectoryW(directory.c_str(), nullptr) ? directory : L"";
}

bool VerifyFile(const std::wstring& path, const std::string& hash, std::uint64_t expectedSize) {
    if (hash.size() != 64 || !expectedSize || expectedSize > MaxDownloadBytes) return false;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(file, &size) && (std::uint64_t)size.QuadPart == expectedSize;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE state = nullptr;
    DWORD objectSize = 0, returned = 0;
    std::vector<unsigned char> object;
    if (ok) ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0;
    if (ok) ok = BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objectSize, sizeof(objectSize), &returned, 0) >= 0;
    if (ok) { object.resize(objectSize); ok = BCryptCreateHash(algorithm, &state, object.data(), objectSize, nullptr, 0, 0) >= 0; }
    unsigned char buffer[32768], digest[32];
    DWORD read = 0;
    while (ok) {
        if (!ReadFile(file, buffer, sizeof(buffer), &read, nullptr)) { ok = false; break; }
        if (!read) break;
        ok = BCryptHashData(state, buffer, read, 0) >= 0;
    }
    if (ok) ok = BCryptFinishHash(state, digest, sizeof(digest), 0) >= 0;
    std::string computed;
    if (ok) for (unsigned char b : digest) { computed += "0123456789abcdef"[b >> 4]; computed += "0123456789abcdef"[b & 15]; }
    if (state) BCryptDestroyHash(state);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);
    return ok && computed == hash;
}

}  // namespace updates
