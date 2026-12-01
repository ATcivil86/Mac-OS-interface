// rede.cpp — Implementação nativa Win32 (MPR/NetAPI para SMB e WinINet para FTP) + cofre DPAPI.
#include "rede.h"
#include "finder.h"
#include <winnetwk.h>
#include <lm.h>
#include <wininet.h>
#include <wincrypt.h>
#include <shlobj.h>
#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace rede {
namespace {

// ---- Guardas RAII ----
struct HInternetGuard {
    HINTERNET h = nullptr;
    HInternetGuard() = default;
    explicit HInternetGuard(HINTERNET v) : h(v) {}
    HInternetGuard(const HInternetGuard&) = delete;
    HInternetGuard& operator=(const HInternetGuard&) = delete;
    HInternetGuard(HInternetGuard&& o) noexcept : h(o.h) { o.h = nullptr; }
    HInternetGuard& operator=(HInternetGuard&& o) noexcept {
        if (this != &o) { reset(); h = o.h; o.h = nullptr; }
        return *this;
    }
    ~HInternetGuard() { reset(); }
    void reset(HINTERNET v = nullptr) { if (h) InternetCloseHandle(h); h = v; }
    explicit operator bool() const { return h != nullptr; }
    HINTERNET get() const { return h; }
};

struct NetBufGuard {
    LPBYTE p = nullptr;
    ~NetBufGuard() { if (p) NetApiBufferFree(p); }
};

struct FileGuard {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~FileGuard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
};

struct FindGuard {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~FindGuard() { if (h != INVALID_HANDLE_VALUE) FindClose(h); }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
};

// ---- Helpers de string e hex ----
std::wstring Trim(std::wstring_view sv) {
    while (!sv.empty() && iswspace(sv.front())) sv.remove_prefix(1);
    while (!sv.empty() && iswspace(sv.back())) sv.remove_suffix(1);
    if (sv.size() >= 2 && sv.front() == L'"' && sv.back() == L'"') {
        sv.remove_prefix(1);
        sv.remove_suffix(1);
    }
    return std::wstring(sv);
}

std::wstring LowerStr(std::wstring_view sv) {
    std::wstring s(sv);
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

bool StartsWithNoCase(std::wstring_view s, std::wstring_view prefix) {
    if (s.size() < prefix.size()) return false;
    return _wcsnicmp(s.data(), prefix.data(), prefix.size()) == 0;
}

std::wstring BytesToHex(const BYTE* data, size_t n) {
    static constexpr wchar_t kHex[] = L"0123456789ABCDEF";
    std::wstring out;
    out.reserve(n * 2);
    for (size_t i = 0; i < n; i++) {
        out.push_back(kHex[(data[i] >> 4) & 0xF]);
        out.push_back(kHex[data[i] & 0xF]);
    }
    return out;
}

std::vector<BYTE> HexToBytes(std::wstring_view hex) {
    auto val = [](wchar_t c) -> int {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c >= L'A' && c <= L'F') return c - L'A' + 10;
        if (c >= L'a' && c <= L'f') return c - L'a' + 10;
        return -1;
    };
    std::vector<BYTE> out;
    if (hex.size() % 2 != 0) return out;
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        int hi = val(hex[i]), lo = val(hex[i + 1]);
        if (hi < 0 || lo < 0) return {};
        out.push_back((BYTE)((hi << 4) | lo));
    }
    return out;
}

std::wstring EncodeWideHex(const std::wstring& s) {
    return BytesToHex(reinterpret_cast<const BYTE*>(s.data()), s.size() * sizeof(wchar_t));
}

std::wstring DecodeWideHex(std::wstring_view hex) {
    auto b = HexToBytes(hex);
    if (b.empty() || b.size() % sizeof(wchar_t) != 0) return L"";
    return std::wstring(reinterpret_cast<const wchar_t*>(b.data()), b.size() / sizeof(wchar_t));
}

std::wstring ProtectDpapiHex(const std::wstring& plain) {
    if (plain.empty()) return L"";
    DATA_BLOB in{ (DWORD)(plain.size() * sizeof(wchar_t)), reinterpret_cast<BYTE*>(const_cast<wchar_t*>(plain.data())) };
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"WacOS Finder Rede", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return L"";
    std::wstring hex = BytesToHex(out.pbData, out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return hex;
}

std::wstring UnprotectDpapiHex(std::wstring_view hex) {
    auto b = HexToBytes(hex);
    if (b.empty()) return L"";
    DATA_BLOB in{ (DWORD)b.size(), b.data() };
    DATA_BLOB out{};
    std::wstring plain;
    if (CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        if (out.cbData % sizeof(wchar_t) == 0)
            plain.assign(reinterpret_cast<const wchar_t*>(out.pbData), out.cbData / sizeof(wchar_t));
        SecureZeroMemory(out.pbData, out.cbData);
        LocalFree(out.pbData);
    }
    return plain;
}

// ---- Estado persistido (%APPDATA%\Arquivos\servidores.dat) ----
struct ServerCred {
    std::wstring serverKey;
    std::wstring rootPath;
    std::wstring label;
    bool isFtp = false;
    bool guest = true;
    bool connected = false;
    bool remember = false;
    std::wstring username;
    std::wstring password;     // só em memória durante a sessão (quando !remember)
    std::wstring encPassHex;   // DPAPI no disco (quando remember)
};

std::mutex g_storeMx;
bool g_storeLoaded = false;
std::vector<std::wstring> g_favServers;
std::vector<std::wstring> g_recServers;
std::vector<ServerCred> g_creds;

std::mutex g_cacheMx;
std::unordered_map<std::wstring, RemoteEntry> g_entryCache;

std::wstring StorePath() {
    PWSTR p = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p)) && p) {
        dir = std::wstring(p) + L"\\Arquivos";
        CoTaskMemFree(p);
    }
    if (dir.empty()) return L"";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\servidores.dat";
}

void SaveStoreLocked() {
    std::wstring path = StorePath();
    if (path.empty()) return;
    std::wstring tmp = path + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"w, ccs=UTF-8") || !f) return;
    for (const auto& s : g_favServers) fwprintf(f, L"FAV\t%ls\n", s.c_str());
    for (const auto& s : g_recServers) fwprintf(f, L"REC\t%ls\n", s.c_str());
    for (const auto& c : g_creds) {
        std::wstring passHex = c.remember ? c.encPassHex : L"";
        if (c.remember && passHex.empty() && !c.password.empty()) passHex = ProtectDpapiHex(c.password);
        fwprintf(f, L"SRV\t%ls\t%ls\t%ls\t%d\t%d\t%d\t%d\t%ls\t%ls\n",
                 c.serverKey.c_str(), c.rootPath.c_str(), c.label.c_str(),
                 c.isFtp ? 1 : 0, c.guest ? 1 : 0, c.connected ? 1 : 0, c.remember ? 1 : 0,
                 EncodeWideHex(c.username).c_str(), passHex.c_str());
    }
    fclose(f);
    MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

void EnsureLoadedLocked() {
    if (g_storeLoaded) return;
    g_storeLoaded = true;
    std::wstring path = StorePath();
    if (path.empty()) return;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"r, ccs=UTF-8") || !f) return;
    wchar_t line[4096];
    while (fgetws(line, 4096, f)) {
        std::wstring s = line;
        while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r')) s.pop_back();
        if (s.empty()) continue;
        std::vector<std::wstring> cols;
        size_t pos = 0;
        while (pos <= s.size()) {
            size_t tab = s.find(L'\t', pos);
            if (tab == std::wstring::npos) { cols.push_back(s.substr(pos)); break; }
            cols.push_back(s.substr(pos, tab - pos));
            pos = tab + 1;
        }
        if (cols.size() >= 2 && cols[0] == L"FAV") {
            g_favServers.push_back(cols[1]);
        } else if (cols.size() >= 2 && cols[0] == L"REC") {
            g_recServers.push_back(cols[1]);
        } else if (cols.size() >= 10 && cols[0] == L"SRV") {
            ServerCred c;
            c.serverKey = cols[1];
            c.rootPath = cols[2];
            c.label = cols[3];
            c.isFtp = _wtoi(cols[4].c_str()) != 0;
            c.guest = _wtoi(cols[5].c_str()) != 0;
            c.connected = _wtoi(cols[6].c_str()) != 0;
            c.remember = _wtoi(cols[7].c_str()) != 0;
            c.username = DecodeWideHex(cols[8]);
            c.encPassHex = cols[9];
            if (c.remember && !c.encPassHex.empty()) c.password = UnprotectDpapiHex(c.encPassHex);
            g_creds.push_back(std::move(c));
        }
    }
    fclose(f);
}

void RecordRecentLocked(const std::wstring& addr) {
    if (addr.empty()) return;
    g_recServers.erase(std::remove_if(g_recServers.begin(), g_recServers.end(),
        [&](const std::wstring& x) { return SameRemotePath(x, addr); }), g_recServers.end());
    g_recServers.insert(g_recServers.begin(), addr);
    if (g_recServers.size() > 25) g_recServers.resize(25);
}

ServerCred* FindCredLocked(const std::wstring& serverKey) {
    for (auto& c : g_creds) {
        if (!_wcsicmp(c.serverKey.c_str(), serverKey.c_str())) return &c;
    }
    return nullptr;
}

std::wstring SanitizeCredText(std::wstring s) {
    if (s.size() > 280) s.resize(280);
    return s;
}

constexpr DWORD kErrGuestPolicyBlocked  = 1272;  // Windows policy blocks unauthenticated SMB guest access
constexpr DWORD kErrNoLogonServers      = 1311;
constexpr DWORD kErrAccountRestriction  = 1327;
constexpr DWORD kErrLogonTypeNotGranted = 1385;

std::wstring WinErrText(DWORD err) {
    wchar_t* msg = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, err, 0, (LPWSTR)&msg, 0, nullptr);
    std::wstring out;
    if (n && msg) {
        out.assign(msg, n);
        while (!out.empty() && (out.back() == L'\r' || out.back() == L'\n' || out.back() == L' ')) out.pop_back();
    }
    if (msg) LocalFree(msg);
    if (out.empty()) out = L"erro " + std::to_wstring(err);
    return out;
}

bool IsGuestPolicyErrorImpl(DWORD err) {
    return err == kErrGuestPolicyBlocked;
}

std::wstring FriendlySmbErrorImpl(DWORD err) {
    if (IsGuestPolicyErrorImpl(err)) {
        return Tr(L"O Windows bloqueou o acesso de convidado sem senha. Entre com um usuário registrado ou ative logons de convidado no Windows.");
    }
    return WinErrText(err);
}

std::wstring FtpLastRespText(DWORD err) {
    DWORD code = 0, len = 0;
    InternetGetLastResponseInfoW(&code, nullptr, &len);
    if (len > 0 && len < 2048) {
        std::wstring buf(len + 1, L'\0');
        DWORD sz = len + 1;
        if (InternetGetLastResponseInfoW(&code, buf.data(), &sz) && sz > 0) {
            buf.resize(wcslen(buf.c_str()));
            while (!buf.empty() && (buf.back() == L'\r' || buf.back() == L'\n' || buf.back() == L' ')) buf.pop_back();
            if (!buf.empty()) return buf;
        }
    }
    if (err == ERROR_INTERNET_TIMEOUT) return Tr(L"Tempo esgotado ao conectar ao servidor");
    if (err == ERROR_INTERNET_NAME_NOT_RESOLVED) return Tr(L"Servidor não encontrado");
    if (err == ERROR_INTERNET_CANNOT_CONNECT) return Tr(L"Não foi possível conectar ao servidor");
    if (err == ERROR_INTERNET_LOGIN_FAILURE) return Tr(L"Credenciais inválidas");
    return WinErrText(err);
}

bool IsAuthError(DWORD err, const std::wstring& resp = L"") {
    if (err == ERROR_ACCESS_DENIED || err == ERROR_LOGON_FAILURE || err == ERROR_BAD_USERNAME ||
        err == ERROR_INVALID_PASSWORD || err == ERROR_NOT_AUTHENTICATED ||
        err == ERROR_INTERNET_LOGIN_FAILURE || err == kErrGuestPolicyBlocked ||
        err == kErrNoLogonServers || err == kErrAccountRestriction ||
        err == kErrLogonTypeNotGranted) return true;
    if (resp.find(L"530") != std::wstring::npos) return true;
    return false;
}

// Extrai usuário:senha@host[:porta] de uma autoridade URL.
void ParseAuthority(std::wstring_view auth, unsigned short defaultPort,
                    std::wstring& host, unsigned short& port,
                    std::wstring& user, std::wstring& pass, bool& hasAuth) {
    hasAuth = false;
    size_t at = auth.rfind(L'@');
    std::wstring_view hostPart = auth;
    if (at != std::wstring_view::npos) {
        std::wstring_view up = auth.substr(0, at);
        hostPart = auth.substr(at + 1);
        hasAuth = true;
        size_t colon = up.find(L':');
        if (colon == std::wstring_view::npos) {
            user = std::wstring(up);
        } else {
            user = std::wstring(up.substr(0, colon));
            pass = std::wstring(up.substr(colon + 1));
        }
    }
    port = defaultPort;
    if (!hostPart.empty() && hostPart.front() == L'[') {
        size_t rb = hostPart.find(L']');
        if (rb != std::wstring_view::npos) {
            host = std::wstring(hostPart.substr(0, rb + 1));
            if (rb + 1 < hostPart.size() && hostPart[rb + 1] == L':') {
                int p = _wtoi(std::wstring(hostPart.substr(rb + 2)).c_str());
                if (p > 0 && p <= 65535) port = (unsigned short)p;
            }
            return;
        }
    }
    size_t colon = hostPart.rfind(L':');
    if (colon != std::wstring_view::npos) {
        int p = _wtoi(std::wstring(hostPart.substr(colon + 1)).c_str());
        if (p > 0 && p <= 65535) {
            port = (unsigned short)p;
            host = std::wstring(hostPart.substr(0, colon));
            return;
        }
    }
    host = std::wstring(hostPart);
}

std::wstring NormalizeFtpSubpath(std::wstring_view p) {
    std::wstring s(p);
    for (auto& c : s) if (c == L'\\') c = L'/';
    std::wstring out;
    out.reserve(s.size() + 1);
    for (wchar_t c : s) {
        if (c == L'/' && !out.empty() && out.back() == L'/') continue;
        out.push_back(c);
    }
    if (out.empty() || out.front() != L'/') out.insert(out.begin(), L'/');
    while (out.size() > 1 && out.back() == L'/') out.pop_back();
    return out;
}

std::wstring CanonicalFtpUrl(const std::wstring& host, unsigned short port, const std::wstring& remotePath) {
    std::wstring p = NormalizeFtpSubpath(remotePath);
    std::wstring url = L"ftp://" + host;
    if (port != 21) url += L":" + std::to_wstring(port);
    url += p;
    return url;
}

// Abre conexão WinINet com timeout e modo passivo (com fallback para ativo se o servidor recusar).
struct FtpConn {
    HInternetGuard net;
    HInternetGuard conn;
    std::wstring error;
    bool needsAuth = false;
};

FtpConn OpenFtpConn(const ParsedTarget& tgt, bool useExplicitCred, bool guest,
                    const std::wstring& expUser, const std::wstring& expPass) {
    FtpConn res;
    std::wstring user = expUser, pass = expPass;
    bool useGuest = guest;
    if (!useExplicitCred) {
        if (tgt.hasEmbeddedAuth) {
            user = tgt.user;
            pass = tgt.pass;
            useGuest = user.empty() || !_wcsicmp(user.c_str(), L"anonymous");
        } else {
            bool sg = true;
            std::wstring su, sp;
            if (HasSavedCred(tgt.serverKey, sg, su, sp)) {
                useGuest = sg;
                user = su;
                pass = sp;
            }
        }
    }
    std::wstring host = tgt.host;
    if (host.size() >= 2 && host.front() == L'[' && host.back() == L']')
        host = host.substr(1, host.size() - 2);

    res.net.reset(InternetOpenW(L"WacOSFinder/1.0", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0));
    if (!res.net) {
        res.error = WinErrText(GetLastError());
        return res;
    }
    DWORD tConn = 10000, tIo = 20000;
    InternetSetOptionW(res.net.get(), INTERNET_OPTION_CONNECT_TIMEOUT, &tConn, sizeof(tConn));
    InternetSetOptionW(res.net.get(), INTERNET_OPTION_RECEIVE_TIMEOUT, &tIo, sizeof(tIo));
    InternetSetOptionW(res.net.get(), INTERNET_OPTION_SEND_TIMEOUT, &tIo, sizeof(tIo));

    const wchar_t* uPtr = useGuest ? L"anonymous" : (user.empty() ? nullptr : user.c_str());
    const wchar_t* pPtr = useGuest ? L"anonymous@wacos.local" : (pass.empty() ? L"" : pass.c_str());

    for (int attempt = 0; attempt < 2; attempt++) {
        DWORD flags = attempt == 0 ? INTERNET_FLAG_PASSIVE : 0;
        res.conn.reset(InternetConnectW(res.net.get(), host.c_str(), tgt.port, uPtr, pPtr, INTERNET_SERVICE_FTP, flags, 0));
        if (res.conn) {
            FtpCommandW(res.conn.get(), FALSE, FTP_TRANSFER_TYPE_ASCII, L"OPTS UTF8 ON", 0, nullptr);
            if (tgt.remotePath.size() > 1 && !FtpSetCurrentDirectoryW(res.conn.get(), tgt.remotePath.c_str())) {
                DWORD e = GetLastError();
                std::wstring resp = FtpLastRespText(e);
                if (attempt == 0 && !IsAuthError(e, resp)) { res.conn.reset(); continue; }
                res.error = resp;
                res.needsAuth = IsAuthError(e, resp);
                res.conn.reset();
                return res;
            }
            return res;
        }
        DWORD e = GetLastError();
        std::wstring resp = FtpLastRespText(e);
        if (IsAuthError(e, resp)) {
            res.needsAuth = true;
            res.error = resp;
            return res;
        }
        res.error = resp;
    }
    return res;
}

std::vector<RemoteEntry> EnumFtpCurrentDir(HINTERNET conn, const std::wstring& dirUrl) {
    std::vector<RemoteEntry> out;
    WIN32_FIND_DATAW fd{};
    HInternetGuard find(FtpFindFirstFileW(conn, L"*", &fd, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0));
    if (!find) return out;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        RemoteEntry e;
        e.name = fd.cFileName;
        e.path = RemoteJoin(dirUrl, e.name);
        e.dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e.size = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        e.mtime = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        out.push_back(std::move(e));
    } while (InternetFindNextFileW(find.get(), &fd));
    return out;
}

void CacheEntries(const std::vector<RemoteEntry>& entries) {
    std::lock_guard<std::mutex> lk(g_cacheMx);
    for (const auto& e : entries) {
        g_entryCache[LowerStr(e.path)] = e;
    }
}

bool ListSmbSharesSync(const std::wstring& serverUnc, bool showHidden, std::vector<RemoteEntry>& out, bool& needsAuth, std::wstring& err, DWORD* outErr = nullptr) {
    out.clear();
    needsAuth = false;
    if (outErr) *outErr = NO_ERROR;
    std::wstring host = UncServer(serverUnc);
    if (host.empty()) { err = Tr(L"Servidor inválido"); return false; }

    NetBufGuard buf;
    DWORD read = 0, total = 0, resume = 0;
    NET_API_STATUS st = NetShareEnum(const_cast<LPWSTR>(host.c_str()), 1, &buf.p, MAX_PREFERRED_LENGTH, &read, &total, &resume);
    if ((st == NERR_Success || st == ERROR_MORE_DATA) && buf.p) {
        auto* arr = reinterpret_cast<SHARE_INFO_1*>(buf.p);
        for (DWORD i = 0; i < read; i++) {
            const SHARE_INFO_1& s = arr[i];
            if (!s.shi1_netname || !s.shi1_netname[0]) continue;
            if ((s.shi1_type & 0xFF) != STYPE_DISKTREE) continue;
            bool hiddenShare = (s.shi1_type & STYPE_SPECIAL) != 0 || s.shi1_netname[wcslen(s.shi1_netname) - 1] == L'$';
            if (hiddenShare && !showHidden) continue;
            RemoteEntry e;
            e.name = s.shi1_netname;
            e.path = serverUnc + L"\\" + e.name;
            e.dir = true;
            e.isShare = true;
            out.push_back(std::move(e));
        }
        std::sort(out.begin(), out.end(), [](const RemoteEntry& a, const RemoteEntry& b) {
            return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
        });
        return true;
    }

    // Fallback via WNetOpenEnumW (útil quando NetShareEnum RPC não responde, ex.: Samba com guest)
    if (IsAuthError(st)) needsAuth = true;
    NETRESOURCEW root{};
    root.dwScope = RESOURCE_GLOBALNET;
    root.dwType = RESOURCETYPE_DISK;
    root.dwDisplayType = RESOURCEDISPLAYTYPE_SERVER;
    root.dwUsage = RESOURCEUSAGE_CONTAINER;
    root.lpRemoteName = const_cast<LPWSTR>(serverUnc.c_str());
    HANDLE hEnum = nullptr;
    DWORD werr = WNetOpenEnumW(RESOURCE_GLOBALNET, RESOURCETYPE_DISK, 0, &root, &hEnum);
    if (werr == NO_ERROR && hEnum) {
        std::vector<BYTE> mem(32768);
        for (;;) {
            DWORD cnt = (DWORD)-1, sz = (DWORD)mem.size();
            DWORD r = WNetEnumResourceW(hEnum, &cnt, mem.data(), &sz);
            if (r == ERROR_MORE_DATA) { mem.resize(sz); continue; }
            if (r != NO_ERROR || cnt == 0) break;
            auto* nr = reinterpret_cast<NETRESOURCEW*>(mem.data());
            for (DWORD i = 0; i < cnt; i++) {
                if (!nr[i].lpRemoteName) continue;
                std::wstring p = nr[i].lpRemoteName;
                std::wstring leaf = RemoteLeaf(p);
                if (leaf.empty()) continue;
                if (leaf.back() == L'$' && !showHidden) continue;
                RemoteEntry e;
                e.name = leaf;
                e.path = p;
                e.dir = true;
                e.isShare = true;
                out.push_back(std::move(e));
            }
        }
        WNetCloseEnum(hEnum);
        needsAuth = false;
        std::sort(out.begin(), out.end(), [](const RemoteEntry& a, const RemoteEntry& b) {
            return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
        });
        return true;
    }
    DWORD finalErr = (werr != NO_ERROR && werr != ERROR_NO_MORE_ITEMS) ? werr : st;
    if (IsAuthError(finalErr) || IsAuthError(st)) needsAuth = true;
    DWORD bestErr = IsGuestPolicyErrorImpl(finalErr) ? finalErr : (IsGuestPolicyErrorImpl(st) ? st : finalErr);
    if (outErr) *outErr = bestErr;
    err = FriendlySmbErrorImpl(bestErr);
    return false;
}

DWORD ConnectSmbSync(const ParsedTarget& tgt, bool useExplicitCred, bool guest,
                     const std::wstring& user, const std::wstring& pass) {
    // WNetAddConnection2W exige \\servidor\compartilhamento (ou \\servidor\IPC$ quando na raiz).
    std::wstring remote = tgt.share.empty()
        ? (L"\\\\" + tgt.host + L"\\IPC$")
        : (L"\\\\" + tgt.host + L"\\" + tgt.share);

    NETRESOURCEW nr{};
    nr.dwType = RESOURCETYPE_DISK;
    nr.lpRemoteName = const_cast<LPWSTR>(remote.c_str());

    bool effUseCred = useExplicitCred;
    bool effGuest = guest;
    std::wstring effUser = user;
    std::wstring effPass = pass;
    if (!useExplicitCred) {
        if (tgt.hasEmbeddedAuth) {
            effUseCred = true;
            effUser = tgt.user;
            effPass = tgt.pass;
            effGuest = effUser.empty() || !_wcsicmp(effUser.c_str(), L"guest");
        } else {
            bool sg = true;
            std::wstring su, sp;
            if (HasSavedCred(tgt.serverKey, sg, su, sp) && !sg && !su.empty()) {
                effUseCred = true;
                effGuest = false;
                effUser = su;
                effPass = sp;
            }
        }
    }

    if (!effUseCred) {
        // Primeiro tenta sessão atual do Windows; se na raiz SMB, tenta listar shares diretamente.
        if (tgt.share.empty()) {
            std::vector<RemoteEntry> dummy;
            bool needAuth = false;
            std::wstring err;
            DWORD listErr = NO_ERROR;
            if (ListSmbSharesSync(tgt.canonical, false, dummy, needAuth, err, &listErr)) return NO_ERROR;
            if (IsGuestPolicyErrorImpl(listErr)) return listErr;
            if (needAuth) return listErr != NO_ERROR ? listErr : ERROR_ACCESS_DENIED;
        } else {
            DWORD attr = GetFileAttributesW(tgt.canonical.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) return NO_ERROR;
        }
        DWORD r = WNetAddConnection2W(&nr, nullptr, nullptr, 0);
        if (r == ERROR_SESSION_CREDENTIAL_CONFLICT && !tgt.share.empty()) {
            DWORD attr = GetFileAttributesW(tgt.canonical.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES) return NO_ERROR;
        }
        return r;
    }

    const wchar_t* uPtr = effGuest ? L"Guest" : (effUser.empty() ? nullptr : effUser.c_str());
    const wchar_t* pPtr = effGuest ? L"" : (effPass.empty() ? L"" : effPass.c_str());
    DWORD r = WNetAddConnection2W(&nr, pPtr, uPtr, 0);
    if (r == ERROR_SESSION_CREDENTIAL_CONFLICT) {
        // Se já houver conexão anterior conflitando com outro usuário, desconecta IPC$/host/share antigo e reconecta.
        WNetCancelConnection2W(remote.c_str(), 0, FALSE);
        WNetCancelConnection2W((L"\\\\" + tgt.host + L"\\IPC$").c_str(), 0, FALSE);
        WNetCancelConnection2W((L"\\\\" + tgt.host).c_str(), 0, FALSE);
        r = WNetAddConnection2W(&nr, pPtr, uPtr, 0);
    }
    return r;
}

void RecordConnection(const ParsedTarget& tgt, bool guest, const std::wstring& user,
                      const std::wstring& pass, bool remember) {
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
    RecordRecentLocked(tgt.canonical);
    ServerCred* existing = FindCredLocked(tgt.serverKey);
    ServerCred next;
    if (existing) next = *existing;
    next.serverKey = tgt.serverKey;
    next.isFtp = (tgt.kind == TargetKind::Ftp);
    next.rootPath = next.isFtp ? CanonicalFtpUrl(tgt.host, tgt.port, L"/") : (L"\\\\" + tgt.host);
    next.label = tgt.host + (next.isFtp && tgt.port != 21 ? L":" + std::to_wstring(tgt.port) : L"");
    next.guest = guest;
    next.connected = true;
    next.remember = remember;
    next.username = guest ? L"" : user;
    next.password = guest ? L"" : pass;
    next.encPassHex = (remember && !guest && !pass.empty()) ? ProtectDpapiHex(pass) : L"";
    if (existing) *existing = std::move(next);
    else g_creds.push_back(std::move(next));
    SaveStoreLocked();
}

std::wstring TempCachePathForFtp(const std::wstring& remoteUrl) {
    ParsedTarget t = ParseTarget(remoteUrl);
    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring base = std::wstring(tmp) + L"WacOSFinderFTP";
    CreateDirectoryW(base.c_str(), nullptr);
    std::wstring srv = t.host + L"_" + std::to_wstring(t.port);
    for (auto& c : srv) if (wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    base += L"\\" + srv;
    CreateDirectoryW(base.c_str(), nullptr);
    std::wstring rel = t.remotePath;
    if (!rel.empty() && rel.front() == L'/') rel.erase(0, 1);
    std::wstring cur = base;
    size_t pos = 0;
    while (pos < rel.size()) {
        size_t sl = rel.find(L'/', pos);
        if (sl == std::wstring::npos) {
            std::wstring leaf = rel.substr(pos);
            for (auto& c : leaf) if (wcschr(L"\\/:*?\"<>|", c)) c = L'_';
            return cur + L"\\" + leaf;
        }
        std::wstring seg = rel.substr(pos, sl - pos);
        for (auto& c : seg) if (wcschr(L"\\/:*?\"<>|", c)) c = L'_';
        if (!seg.empty()) {
            cur += L"\\" + seg;
            CreateDirectoryW(cur.c_str(), nullptr);
        }
        pos = sl + 1;
    }
    return cur + L"\\arquivo";
}

struct XferFileItem {
    std::wstring src;
    std::wstring dst;
    ULONGLONG size = 0;
};

void CollectLocalUploadItems(const std::wstring& localPath, const std::wstring& remoteDestDir,
                             std::vector<std::wstring>& dirsToCreate, std::vector<XferFileItem>& files,
                             ULONGLONG& totalBytes) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(localPath.c_str(), GetFileExInfoStandard, &fad)) return;
    std::wstring leaf = localPath.substr(localPath.find_last_of(L'\\') + 1);
    std::wstring remoteItem = RemoteJoin(remoteDestDir, leaf);
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        dirsToCreate.push_back(remoteItem);
        WIN32_FIND_DATAW fd{};
        FindGuard fg{ FindFirstFileW((localPath + L"\\*").c_str(), &fd) };
        if (!fg) return;
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            CollectLocalUploadItems(localPath + L"\\" + fd.cFileName, remoteItem, dirsToCreate, files, totalBytes);
        } while (FindNextFileW(fg.h, &fd));
    } else {
        ULONGLONG sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        files.push_back({ localPath, remoteItem, sz });
        totalBytes += sz;
    }
}

void CollectFtpDownloadItems(HINTERNET conn, const std::wstring& remoteUrl, const std::wstring& localDestDir,
                             std::vector<std::wstring>& dirsToCreate, std::vector<XferFileItem>& files,
                             ULONGLONG& totalBytes, const std::atomic<bool>& cancel) {
    if (cancel.load()) return;
    ParsedTarget t = ParseTarget(remoteUrl);
    std::wstring leaf = RemoteLeaf(remoteUrl);
    if (leaf.empty()) leaf = t.host;
    std::wstring localTarget = localDestDir + (localDestDir.back() == L'\\' ? L"" : L"\\") + leaf;

    // Verifica se é pasta tentando entrar nela no FTP
    if (FtpSetCurrentDirectoryW(conn, t.remotePath.c_str())) {
        dirsToCreate.push_back(localTarget);
        auto children = EnumFtpCurrentDir(conn, remoteUrl);
        for (const auto& ch : children) {
            if (cancel.load()) return;
            if (ch.dir) {
                CollectFtpDownloadItems(conn, ch.path, localTarget, dirsToCreate, files, totalBytes, cancel);
            } else {
                files.push_back({ ch.path, localTarget + L"\\" + ch.name, ch.size });
                totalBytes += ch.size;
            }
        }
        return;
    }

    // Arquivo simples: tenta obter o tamanho no diretório pai se possível
    ULONGLONG sz = 0;
    {
        RemoteEntry cached;
        if (RemoteItemSummary(remoteUrl, cached)) sz = cached.size;
    }
    files.push_back({ remoteUrl, localTarget, sz });
    totalBytes += sz;
}

bool DeleteFtpRecursive(HINTERNET conn, const std::wstring& remoteUrl) {
    ParsedTarget t = ParseTarget(remoteUrl);
    if (FtpSetCurrentDirectoryW(conn, t.remotePath.c_str())) {
        auto children = EnumFtpCurrentDir(conn, remoteUrl);
        for (const auto& ch : children) {
            if (ch.dir) {
                if (!DeleteFtpRecursive(conn, ch.path)) return false;
            } else {
                ParsedTarget ct = ParseTarget(ch.path);
                if (!FtpDeleteFileW(conn, ct.remotePath.c_str())) return false;
            }
        }
        FtpSetCurrentDirectoryW(conn, L"/");
        return FtpRemoveDirectoryW(conn, t.remotePath.c_str()) != FALSE;
    }
    return FtpDeleteFileW(conn, t.remotePath.c_str()) != FALSE;
}

void PostXferProgress(HWND notify, const TransferSnapshot& snap) {
    auto* p = new TransferSnapshot(snap);
    if (!PostMessageW(notify, WM_APP_NET_XFER, snap.done ? 1 : 0, (LPARAM)p)) delete p;
}

}  // namespace

// ---- API Pública ----

ParsedTarget ParseTarget(std::wstring_view raw) {
    ParsedTarget out;
    std::wstring s = Trim(raw);
    if (s.empty()) return out;

    if (StartsWithNoCase(s, L"ftp://")) {
        out.kind = TargetKind::Ftp;
        std::wstring rest = s.substr(6);
        for (auto& c : rest) if (c == L'\\') c = L'/';
        size_t slash = rest.find(L'/');
        std::wstring auth = slash == std::wstring::npos ? rest : rest.substr(0, slash);
        std::wstring sub = slash == std::wstring::npos ? L"/" : rest.substr(slash);
        ParseAuthority(auth, 21, out.host, out.port, out.user, out.pass, out.hasEmbeddedAuth);
        out.remotePath = NormalizeFtpSubpath(sub);
        out.canonical = CanonicalFtpUrl(out.host, out.port, out.remotePath);
        out.serverKey = L"ftp://" + LowerStr(out.host) + L":" + std::to_wstring(out.port);
        return out;
    }

    if (StartsWithNoCase(s, L"smb://")) {
        std::wstring rest = s.substr(6);
        for (auto& c : rest) if (c == L'/') c = L'\\';
        size_t sl = rest.find(L'\\');
        std::wstring auth = sl == std::wstring::npos ? rest : rest.substr(0, sl);
        std::wstring sub = sl == std::wstring::npos ? L"" : rest.substr(sl + 1);
        ParseAuthority(auth, 445, out.host, out.port, out.user, out.pass, out.hasEmbeddedAuth);
        while (!sub.empty() && sub.back() == L'\\') sub.pop_back();
        if (sub.empty()) {
            out.kind = TargetKind::SmbServer;
            out.canonical = L"\\\\" + out.host;
        } else {
            out.kind = TargetKind::SmbPath;
            size_t shEnd = sub.find(L'\\');
            out.share = shEnd == std::wstring::npos ? sub : sub.substr(0, shEnd);
            out.canonical = L"\\\\" + out.host + L"\\" + sub;
        }
        out.serverKey = L"smb:\\\\" + LowerStr(out.host);
        return out;
    }

    if (s.rfind(L"\\\\", 0) == 0) {
        std::wstring body = s.substr(2);
        for (auto& c : body) if (c == L'/') c = L'\\';
        while (!body.empty() && body.back() == L'\\') body.pop_back();
        if (body.empty()) return out;
        size_t sl = body.find(L'\\');
        if (sl == std::wstring::npos) {
            out.kind = TargetKind::SmbServer;
            out.host = body;
            out.canonical = L"\\\\" + out.host;
        } else {
            out.kind = TargetKind::SmbPath;
            out.host = body.substr(0, sl);
            std::wstring sub = body.substr(sl + 1);
            size_t shEnd = sub.find(L'\\');
            out.share = shEnd == std::wstring::npos ? sub : sub.substr(0, shEnd);
            out.canonical = L"\\\\" + out.host + L"\\" + sub;
        }
        out.serverKey = L"smb:\\\\" + LowerStr(out.host);
        return out;
    }

    return out;
}

bool IsFtpPath(std::wstring_view path) { return StartsWithNoCase(path, L"ftp://"); }
bool IsUncPath(std::wstring_view path) { return path.size() > 2 && path[0] == L'\\' && path[1] == L'\\'; }
bool IsUncServerRoot(std::wstring_view path) {
    if (!IsUncPath(path)) return false;
    std::wstring_view body = path.substr(2);
    while (!body.empty() && body.back() == L'\\') body.remove_suffix(1);
    return !body.empty() && body.find(L'\\') == std::wstring_view::npos;
}
bool IsUncShareRoot(std::wstring_view path) {
    if (!IsUncPath(path)) return false;
    std::wstring_view body = path.substr(2);
    while (!body.empty() && body.back() == L'\\') body.remove_suffix(1);
    size_t sl = body.find(L'\\');
    if (sl == std::wstring_view::npos) return false;
    return body.find(L'\\', sl + 1) == std::wstring_view::npos;
}
bool IsRemotePath(std::wstring_view path) { return IsFtpPath(path) || IsUncPath(path); }

std::wstring UncServer(std::wstring_view path) {
    if (!IsUncPath(path)) return L"";
    std::wstring_view body = path.substr(2);
    size_t sl = body.find(L'\\');
    return std::wstring(sl == std::wstring_view::npos ? body : body.substr(0, sl));
}

std::wstring UncShare(std::wstring_view path) {
    if (!IsUncPath(path)) return L"";
    std::wstring_view body = path.substr(2);
    size_t sl = body.find(L'\\');
    if (sl == std::wstring_view::npos) return L"";
    body.remove_prefix(sl + 1);
    size_t sl2 = body.find(L'\\');
    return std::wstring(sl2 == std::wstring_view::npos ? body : body.substr(0, sl2));
}

std::wstring ServerKeyOf(std::wstring_view path) { return ParseTarget(path).serverKey; }

std::wstring ServerRootOf(std::wstring_view path) {
    ParsedTarget t = ParseTarget(path);
    if (t.kind == TargetKind::Ftp) return CanonicalFtpUrl(t.host, t.port, L"/");
    if (t.kind == TargetKind::SmbServer || t.kind == TargetKind::SmbPath) return L"\\\\" + t.host;
    return L"";
}

std::wstring RemoteParent(std::wstring_view path) {
    if (IsFtpPath(path)) {
        ParsedTarget t = ParseTarget(path);
        if (t.remotePath.size() <= 1) return L"";
        size_t sl = t.remotePath.rfind(L'/');
        std::wstring parentSub = (sl == 0 || sl == std::wstring::npos) ? L"/" : t.remotePath.substr(0, sl);
        return CanonicalFtpUrl(t.host, t.port, parentSub);
    }
    if (IsUncPath(path)) {
        std::wstring s(path);
        while (s.size() > 2 && s.back() == L'\\') s.pop_back();
        if (IsUncServerRoot(s)) return L"";
        size_t sl = s.find_last_of(L'\\');
        if (sl == std::wstring::npos || sl < 2) return L"";
        return s.substr(0, sl);
    }
    return L"";
}

std::wstring RemoteLeaf(std::wstring_view path) {
    if (IsFtpPath(path)) {
        ParsedTarget t = ParseTarget(path);
        if (t.remotePath.size() <= 1) return t.host + (t.port != 21 ? L":" + std::to_wstring(t.port) : L"");
        size_t sl = t.remotePath.rfind(L'/');
        return sl == std::wstring::npos ? t.remotePath : t.remotePath.substr(sl + 1);
    }
    if (IsUncPath(path)) {
        std::wstring s(path);
        while (s.size() > 2 && s.back() == L'\\') s.pop_back();
        if (IsUncServerRoot(s)) return s.substr(2);
        size_t sl = s.find_last_of(L'\\');
        return sl == std::wstring::npos ? s : s.substr(sl + 1);
    }
    return L"";
}

std::wstring RemoteJoin(std::wstring_view dir, std::wstring_view name) {
    if (IsFtpPath(dir)) {
        ParsedTarget t = ParseTarget(dir);
        std::wstring sub = t.remotePath;
        if (sub.back() != L'/') sub.push_back(L'/');
        sub += name;
        return CanonicalFtpUrl(t.host, t.port, sub);
    }
    std::wstring out(dir);
    if (!out.empty() && out.back() != L'\\') out.push_back(L'\\');
    out += name;
    return out;
}

std::wstring DisplayLabel(std::wstring_view path) {
    if (IsFtpPath(path)) {
        ParsedTarget t = ParseTarget(path);
        if (t.remotePath.size() <= 1) return t.host + (t.port != 21 ? L":" + std::to_wstring(t.port) : L"");
        return RemoteLeaf(path);
    }
    if (IsUncPath(path)) return RemoteLeaf(path);
    return std::wstring(path);
}

bool SameRemotePath(std::wstring_view a, std::wstring_view b) {
    if (IsFtpPath(a) && IsFtpPath(b)) {
        ParsedTarget pa = ParseTarget(a), pb = ParseTarget(b);
        return _wcsicmp(pa.serverKey.c_str(), pb.serverKey.c_str()) == 0 && pa.remotePath == pb.remotePath;
    }
    return _wcsicmp(std::wstring(a).c_str(), std::wstring(b).c_str()) == 0;
}

bool IsGuestPolicyError(DWORD err) { return IsGuestPolicyErrorImpl(err); }
bool IsSmbAuthError(DWORD err) { return IsAuthError(err); }
std::wstring FriendlySmbError(DWORD err) { return FriendlySmbErrorImpl(err); }

void LoadStore() {
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
}

std::vector<std::wstring> Favorites() {
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
    return g_favServers;
}

void AddFavorite(const std::wstring& addr) {
    ParsedTarget t = ParseTarget(addr);
    std::wstring clean = t.kind == TargetKind::Local ? Trim(addr) : t.canonical;
    if (clean.empty()) return;
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
    if (std::any_of(g_favServers.begin(), g_favServers.end(), [&](const std::wstring& x) { return SameRemotePath(x, clean); }))
        return;
    g_favServers.push_back(clean);
    SaveStoreLocked();
}

void RemoveFavorite(int idx) {
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
    if (idx >= 0 && idx < (int)g_favServers.size()) {
        g_favServers.erase(g_favServers.begin() + idx);
        SaveStoreLocked();
    }
}

bool IsFavorite(const std::wstring& addr) {
    ParsedTarget t = ParseTarget(addr);
    std::wstring clean = t.kind == TargetKind::Local ? Trim(addr) : t.canonical;
    if (clean.empty()) return false;
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
    return std::any_of(g_favServers.begin(), g_favServers.end(), [&](const std::wstring& x) { return SameRemotePath(x, clean); });
}

std::vector<std::wstring> Recents() {
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
    return g_recServers;
}

void AddRecent(const std::wstring& addr) {
    ParsedTarget t = ParseTarget(addr);
    if (t.kind == TargetKind::Local || t.host.empty()) return;
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
    RecordRecentLocked(t.canonical);
    SaveStoreLocked();
}

void ClearRecents() {
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
    g_recServers.clear();
    SaveStoreLocked();
}

std::vector<ConnectedServer> ConnectedServers() {
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
    std::vector<ConnectedServer> out;
    for (const auto& c : g_creds) {
        if (!c.connected) continue;
        out.push_back({ c.serverKey, c.label, c.rootPath, c.isFtp, c.guest, c.username });
    }
    return out;
}

bool HasSavedCred(const std::wstring& serverKey, bool& outGuest, std::wstring& outUser, std::wstring& outPass) {
    std::lock_guard<std::mutex> lk(g_storeMx);
    EnsureLoadedLocked();
    if (ServerCred* c = FindCredLocked(serverKey)) {
        outGuest = c->guest;
        outUser = c->username;
        outPass = c->password;
        return true;
    }
    return false;
}

void DisconnectServer(const std::wstring& serverKeyOrPath) {
    std::wstring key = serverKeyOrPath;
    if (IsRemotePath(serverKeyOrPath)) key = ServerKeyOf(serverKeyOrPath);
    std::wstring root;
    bool isFtp = false;
    {
        std::lock_guard<std::mutex> lk(g_storeMx);
        EnsureLoadedLocked();
        if (ServerCred* c = FindCredLocked(key)) {
            c->connected = false;
            root = c->rootPath;
            isFtp = c->isFtp;
            SaveStoreLocked();
        }
    }
    if (!isFtp && !root.empty()) {
        std::thread([root] {
            WNetCancelConnection2W((root + L"\\IPC$").c_str(), 0, FALSE);
            WNetCancelConnection2W(root.c_str(), 0, FALSE);
        }).detach();
    }
    Log(L"rede: desconectado de %ls", key.c_str());
}

bool RemoteItemSummary(const std::wstring& path, RemoteEntry& out) {
    std::lock_guard<std::mutex> lk(g_cacheMx);
    auto it = g_entryCache.find(LowerStr(path));
    if (it == g_entryCache.end()) return false;
    out = it->second;
    return true;
}

void ConnectAsync(HWND notify, UINT gen, std::wstring rawTarget, bool promptCreds,
                  bool guest, std::wstring user, std::wstring pass, bool remember) {
    std::thread([notify, gen, rawTarget = std::move(rawTarget), promptCreds, guest,
                 user = std::move(user), pass = std::move(pass), remember]() {
        auto* r = new ConnectResult;
        r->gen = gen;
        ParsedTarget tgt = ParseTarget(rawTarget);
        if (tgt.kind == TargetKind::Local || tgt.host.empty()) {
            r->error = Tr(L"Endereço de servidor inválido");
            if (!PostMessageW(notify, WM_APP_NET_CONNECT, 0, (LPARAM)r)) delete r;
            return;
        }
        r->targetPath = tgt.canonical;
        r->serverKey = tgt.serverKey;
        r->host = tgt.host;
        r->isFtp = (tgt.kind == TargetKind::Ftp);

        if (tgt.kind == TargetKind::Ftp) {
            FtpConn fc = OpenFtpConn(tgt, promptCreds, guest, user, pass);
            if (!fc.conn) {
                r->needsAuth = fc.needsAuth;
                r->error = SanitizeCredText(fc.error);
            } else {
                r->ok = true;
                bool effGuest = promptCreds ? guest : (tgt.hasEmbeddedAuth ? (tgt.user.empty() || !_wcsicmp(tgt.user.c_str(), L"anonymous")) : true);
                std::wstring effUser = promptCreds ? user : tgt.user;
                std::wstring effPass = promptCreds ? pass : tgt.pass;
                bool effRemember = remember;
                if (!promptCreds && !tgt.hasEmbeddedAuth) {
                    std::lock_guard<std::mutex> lk(g_storeMx);
                    EnsureLoadedLocked();
                    if (ServerCred* sc = FindCredLocked(tgt.serverKey)) {
                        effGuest = sc->guest; effUser = sc->username; effPass = sc->password; effRemember = sc->remember;
                    }
                }
                RecordConnection(tgt, effGuest, effUser, effPass, effRemember);
                Log(L"rede: conectado FTP em %ls", tgt.canonical.c_str());
            }
        } else {
            DWORD err = ConnectSmbSync(tgt, promptCreds, guest, user, pass);
            if (err == NO_ERROR) {
                r->ok = true;
                bool effGuest = promptCreds ? guest : (tgt.hasEmbeddedAuth ? tgt.user.empty() : true);
                std::wstring effUser = promptCreds ? user : tgt.user;
                std::wstring effPass = promptCreds ? pass : tgt.pass;
                bool effRemember = remember;
                if (!promptCreds && !tgt.hasEmbeddedAuth) {
                    std::lock_guard<std::mutex> lk(g_storeMx);
                    EnsureLoadedLocked();
                    if (ServerCred* sc = FindCredLocked(tgt.serverKey)) {
                        effGuest = sc->guest; effUser = sc->username; effPass = sc->password; effRemember = sc->remember;
                    }
                }
                RecordConnection(tgt, effGuest, effUser, effPass, effRemember);
                Log(L"rede: conectado SMB em %ls", tgt.canonical.c_str());
            } else {
                r->needsAuth = IsAuthError(err);
                r->guestPolicyBlocked = IsGuestPolicyErrorImpl(err);
                r->error = SanitizeCredText(FriendlySmbErrorImpl(err));
            }
        }
        if (!PostMessageW(notify, WM_APP_NET_CONNECT, 0, (LPARAM)r)) delete r;
    }).detach();
}

void ListAsync(HWND notify, UINT gen, std::wstring path, bool showHidden) {
    std::thread([notify, gen, path = std::move(path), showHidden]() {
        auto* r = new ListResult;
        r->gen = gen;
        r->path = path;
        ParsedTarget tgt = ParseTarget(path);
        r->serverKey = tgt.serverKey;

        if (tgt.kind == TargetKind::SmbServer) {
            DWORD listErr = NO_ERROR;
            r->ok = ListSmbSharesSync(tgt.canonical, showHidden, r->entries, r->needsAuth, r->error, &listErr);
            r->guestPolicyBlocked = IsGuestPolicyErrorImpl(listErr);
            if (r->ok) CacheEntries(r->entries);
        } else if (tgt.kind == TargetKind::Ftp) {
            FtpConn fc = OpenFtpConn(tgt, false, true, L"", L"");
            if (!fc.conn) {
                r->needsAuth = fc.needsAuth;
                r->error = SanitizeCredText(fc.error);
            } else {
                auto all = EnumFtpCurrentDir(fc.conn.get(), tgt.canonical);
                for (auto& e : all) {
                    if (!showHidden && !e.name.empty() && e.name.front() == L'.') continue;
                    r->entries.push_back(std::move(e));
                }
                std::sort(r->entries.begin(), r->entries.end(), [](const RemoteEntry& a, const RemoteEntry& b) {
                    if (a.dir != b.dir) return a.dir;
                    return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
                });
                CacheEntries(r->entries);
                r->ok = true;
            }
        } else {
            r->error = Tr(L"Caminho remoto inválido");
        }
        if (!PostMessageW(notify, WM_APP_NET_LIST, 0, (LPARAM)r)) delete r;
    }).detach();
}

void MkdirFtpAsync(HWND notify, UINT gen, std::wstring parentUrl, std::wstring folderName) {
    std::thread([notify, gen, parentUrl = std::move(parentUrl), folderName = std::move(folderName)]() {
        auto* r = new ActionResult;
        r->gen = gen;
        r->targetFolder = parentUrl;
        r->selectName = folderName;
        ParsedTarget tgt = ParseTarget(parentUrl);
        ParsedTarget root = tgt;
        root.remotePath = L"/";
        FtpConn fc = OpenFtpConn(root, false, true, L"", L"");
        if (!fc.conn) {
            r->error = SanitizeCredText(fc.error);
        } else {
            std::wstring newRemote = ParseTarget(RemoteJoin(parentUrl, folderName)).remotePath;
            if (FtpCreateDirectoryW(fc.conn.get(), newRemote.c_str())) {
                r->ok = true;
            } else if (FtpSetCurrentDirectoryW(fc.conn.get(), tgt.remotePath.c_str()) &&
                       FtpCreateDirectoryW(fc.conn.get(), folderName.c_str())) {
                r->ok = true;
            } else {
                r->error = SanitizeCredText(FtpLastRespText(GetLastError()));
            }
        }
        if (!PostMessageW(notify, WM_APP_NET_ACTION, 0, (LPARAM)r)) delete r;
    }).detach();
}

void RenameFtpAsync(HWND notify, UINT gen, std::wstring oldUrl, std::wstring newUrl, bool isMove) {
    std::thread([notify, gen, oldUrl = std::move(oldUrl), newUrl = std::move(newUrl), isMove]() {
        auto* r = new ActionResult;
        r->gen = gen;
        r->targetFolder = isMove ? RemoteParent(newUrl) : RemoteParent(oldUrl);
        r->selectName = RemoteLeaf(newUrl);
        ParsedTarget tOld = ParseTarget(oldUrl), tNew = ParseTarget(newUrl);
        ParsedTarget root = tOld;
        root.remotePath = L"/";
        FtpConn fc = OpenFtpConn(root, false, true, L"", L"");
        if (!fc.conn) {
            r->error = SanitizeCredText(fc.error);
        } else {
            if (FtpRenameFileW(fc.conn.get(), tOld.remotePath.c_str(), tNew.remotePath.c_str())) r->ok = true;
            else r->error = SanitizeCredText(FtpLastRespText(GetLastError()));
        }
        if (!PostMessageW(notify, WM_APP_NET_ACTION, 0, (LPARAM)r)) delete r;
    }).detach();
}

void MoveFtpAsync(HWND notify, UINT gen, std::vector<std::wstring> srcUrls, std::wstring destFolderUrl) {
    std::thread([notify, gen, srcUrls = std::move(srcUrls), destFolderUrl = std::move(destFolderUrl)]() {
        auto* r = new ActionResult;
        r->gen = gen;
        r->targetFolder = destFolderUrl;
        ParsedTarget root = ParseTarget(destFolderUrl);
        root.remotePath = L"/";
        FtpConn fc = OpenFtpConn(root, false, true, L"", L"");
        if (!fc.conn) {
            r->error = SanitizeCredText(fc.error);
        } else {
            r->ok = true;
            for (const auto& u : srcUrls) {
                std::wstring dstUrl = RemoteJoin(destFolderUrl, RemoteLeaf(u));
                if (SameRemotePath(u, dstUrl)) continue;
                ParsedTarget tOld = ParseTarget(u), tNew = ParseTarget(dstUrl);
                if (!FtpRenameFileW(fc.conn.get(), tOld.remotePath.c_str(), tNew.remotePath.c_str())) {
                    r->ok = false;
                    r->error = SanitizeCredText(FtpLastRespText(GetLastError()));
                    break;
                }
                r->selectName = RemoteLeaf(dstUrl);
            }
        }
        if (!PostMessageW(notify, WM_APP_NET_ACTION, 0, (LPARAM)r)) delete r;
    }).detach();
}

void DeleteFtpAsync(HWND notify, UINT gen, std::wstring parentUrl, std::vector<std::wstring> urls) {
    std::thread([notify, gen, parentUrl = std::move(parentUrl), urls = std::move(urls)]() {
        auto* r = new ActionResult;
        r->gen = gen;
        r->targetFolder = parentUrl;
        ParsedTarget root = ParseTarget(parentUrl);
        root.remotePath = L"/";
        FtpConn fc = OpenFtpConn(root, false, true, L"", L"");
        if (!fc.conn) {
            r->error = SanitizeCredText(fc.error);
        } else {
            r->ok = true;
            for (const auto& u : urls) {
                if (!DeleteFtpRecursive(fc.conn.get(), u)) {
                    r->ok = false;
                    r->error = SanitizeCredText(FtpLastRespText(GetLastError()));
                    break;
                }
            }
        }
        if (!PostMessageW(notify, WM_APP_NET_ACTION, 0, (LPARAM)r)) delete r;
    }).detach();
}

void DownloadTempFtpAsync(HWND notify, UINT gen, std::wstring remoteUrl, bool quickLook) {
    std::thread([notify, gen, remoteUrl = std::move(remoteUrl), quickLook]() {
        auto* r = new TempOpenResult;
        r->gen = gen;
        r->remotePath = remoteUrl;
        r->quickLook = quickLook;
        r->localTempPath = TempCachePathForFtp(remoteUrl);
        ParsedTarget tgt = ParseTarget(remoteUrl);
        ParsedTarget root = tgt;
        root.remotePath = L"/";
        FtpConn fc = OpenFtpConn(root, false, true, L"", L"");
        if (!fc.conn) {
            r->error = SanitizeCredText(fc.error);
        } else {
            HInternetGuard hf(FtpOpenFileW(fc.conn.get(), tgt.remotePath.c_str(), GENERIC_READ, FTP_TRANSFER_TYPE_BINARY | INTERNET_FLAG_RELOAD, 0));
            if (!hf) {
                r->error = SanitizeCredText(FtpLastRespText(GetLastError()));
            } else {
                FileGuard out{ CreateFileW(r->localTempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr) };
                if (!out) {
                    r->error = WinErrText(GetLastError());
                } else {
                    std::vector<BYTE> buf(65536);
                    DWORD got = 0, written = 0;
                    bool ok = true;
                    while (InternetReadFile(hf.get(), buf.data(), (DWORD)buf.size(), &got)) {
                        if (got == 0) break;
                        if (!WriteFile(out.h, buf.data(), got, &written, nullptr) || written != got) {
                            ok = false;
                            r->error = WinErrText(GetLastError());
                            break;
                        }
                    }
                    r->ok = ok;
                    if (!ok && r->error.empty()) r->error = SanitizeCredText(FtpLastRespText(GetLastError()));
                }
            }
        }
        if (!PostMessageW(notify, WM_APP_NET_OPEN, 0, (LPARAM)r)) delete r;
    }).detach();
}

std::shared_ptr<TransferControl> UploadFtpAsync(HWND notify, std::wstring destFtpUrl, std::vector<std::wstring> localPaths) {
    auto ctrl = std::make_shared<TransferControl>();
    std::thread([notify, ctrl, destFtpUrl = std::move(destFtpUrl), localPaths = std::move(localPaths)]() {
        TransferSnapshot snap;
        snap.active = true;
        snap.upload = true;
        snap.targetFolder = destFtpUrl;

        std::vector<std::wstring> dirsToCreate;
        std::vector<XferFileItem> files;
        for (const auto& lp : localPaths) {
            CollectLocalUploadItems(lp, destFtpUrl, dirsToCreate, files, snap.bytesTotal);
        }
        snap.itemsTotal = (int)files.size();
        PostXferProgress(notify, snap);

        ParsedTarget root = ParseTarget(destFtpUrl);
        root.remotePath = L"/";
        FtpConn fc = OpenFtpConn(root, false, true, L"", L"");
        if (!fc.conn) {
            snap.done = true; snap.active = false; snap.ok = false; snap.error = SanitizeCredText(fc.error);
            PostXferProgress(notify, snap);
            return;
        }

        for (const auto& d : dirsToCreate) {
            if (ctrl->cancel.load()) break;
            FtpCreateDirectoryW(fc.conn.get(), ParseTarget(d).remotePath.c_str());
        }

        bool ok = true;
        std::vector<BYTE> buf(65536);
        ULONGLONG lastTick = GetTickCount64();
        for (size_t i = 0; i < files.size() && ok && !ctrl->cancel.load(); i++) {
            const auto& f = files[i];
            snap.currentName = RemoteLeaf(f.dst);
            snap.itemsDone = (int)i;
            PostXferProgress(notify, snap);

            FileGuard in{ CreateFileW(f.src.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr) };
            if (!in) { ok = false; snap.error = WinErrText(GetLastError()); break; }

            HInternetGuard hf(FtpOpenFileW(fc.conn.get(), ParseTarget(f.dst).remotePath.c_str(), GENERIC_WRITE, FTP_TRANSFER_TYPE_BINARY | INTERNET_FLAG_RELOAD, 0));
            if (!hf) { ok = false; snap.error = SanitizeCredText(FtpLastRespText(GetLastError())); break; }

            DWORD got = 0, written = 0;
            while (!ctrl->cancel.load() && ReadFile(in.h, buf.data(), (DWORD)buf.size(), &got, nullptr)) {
                if (got == 0) break;
                if (!InternetWriteFile(hf.get(), buf.data(), got, &written) || written != got) {
                    ok = false;
                    snap.error = SanitizeCredText(FtpLastRespText(GetLastError()));
                    break;
                }
                snap.bytesDone += written;
                ULONGLONG now = GetTickCount64();
                if (now - lastTick >= 60) {
                    lastTick = now;
                    PostXferProgress(notify, snap);
                }
            }
            if (ok && !ctrl->cancel.load()) snap.itemsDone = (int)i + 1;
        }

        snap.done = true;
        snap.active = false;
        snap.canceled = ctrl->cancel.load();
        snap.ok = ok && !snap.canceled;
        PostXferProgress(notify, snap);
    }).detach();
    return ctrl;
}

std::shared_ptr<TransferControl> DownloadFtpAsync(HWND notify, std::vector<std::wstring> remoteUrls, std::wstring destLocalDir) {
    auto ctrl = std::make_shared<TransferControl>();
    std::thread([notify, ctrl, remoteUrls = std::move(remoteUrls), destLocalDir = std::move(destLocalDir)]() {
        TransferSnapshot snap;
        snap.active = true;
        snap.upload = false;
        snap.targetFolder = destLocalDir;
        PostXferProgress(notify, snap);

        if (remoteUrls.empty()) {
            snap.done = true; snap.active = false; snap.ok = true;
            PostXferProgress(notify, snap);
            return;
        }

        ParsedTarget root = ParseTarget(remoteUrls[0]);
        root.remotePath = L"/";
        FtpConn fc = OpenFtpConn(root, false, true, L"", L"");
        if (!fc.conn) {
            snap.done = true; snap.active = false; snap.ok = false; snap.error = SanitizeCredText(fc.error);
            PostXferProgress(notify, snap);
            return;
        }

        std::vector<std::wstring> dirsToCreate;
        std::vector<XferFileItem> files;
        for (const auto& u : remoteUrls) {
            if (ctrl->cancel.load()) break;
            CollectFtpDownloadItems(fc.conn.get(), u, destLocalDir, dirsToCreate, files, snap.bytesTotal, ctrl->cancel);
        }
        snap.itemsTotal = (int)files.size();
        PostXferProgress(notify, snap);

        for (const auto& d : dirsToCreate) {
            if (ctrl->cancel.load()) break;
            CreateDirectoryW(d.c_str(), nullptr);
        }
        FtpSetCurrentDirectoryW(fc.conn.get(), L"/");

        bool ok = true;
        std::vector<BYTE> buf(65536);
        ULONGLONG lastTick = GetTickCount64();
        for (size_t i = 0; i < files.size() && ok && !ctrl->cancel.load(); i++) {
            const auto& f = files[i];
            snap.currentName = RemoteLeaf(f.src);
            snap.itemsDone = (int)i;
            PostXferProgress(notify, snap);

            HInternetGuard hf(FtpOpenFileW(fc.conn.get(), ParseTarget(f.src).remotePath.c_str(), GENERIC_READ, FTP_TRANSFER_TYPE_BINARY | INTERNET_FLAG_RELOAD, 0));
            if (!hf) { ok = false; snap.error = SanitizeCredText(FtpLastRespText(GetLastError())); break; }

            FileGuard out{ CreateFileW(f.dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr) };
            if (!out) { ok = false; snap.error = WinErrText(GetLastError()); break; }

            DWORD got = 0, written = 0;
            while (!ctrl->cancel.load() && InternetReadFile(hf.get(), buf.data(), (DWORD)buf.size(), &got)) {
                if (got == 0) break;
                if (!WriteFile(out.h, buf.data(), got, &written, nullptr) || written != got) {
                    ok = false;
                    snap.error = WinErrText(GetLastError());
                    break;
                }
                snap.bytesDone += written;
                ULONGLONG now = GetTickCount64();
                if (now - lastTick >= 60) {
                    lastTick = now;
                    PostXferProgress(notify, snap);
                }
            }
            if (ok && !ctrl->cancel.load()) snap.itemsDone = (int)i + 1;
        }

        snap.done = true;
        snap.active = false;
        snap.canceled = ctrl->cancel.load();
        snap.ok = ok && !snap.canceled;
        PostXferProgress(notify, snap);
    }).detach();
    return ctrl;
}

}  // namespace rede
