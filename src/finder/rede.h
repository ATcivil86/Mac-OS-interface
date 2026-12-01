// rede.h — Rede Windows (SMB/UNC) e FTP (WinINet) para o WacOS Finder.
// Mantém parsing de endereços, armazenamento de credenciais cifrado via Windows DPAPI e operações
// assíncronas em threads de trabalho para nunca travar a thread da interface.
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace rede {

// Mensagens enviadas para o HWND do Finder ao concluir tarefas em segundo plano.
enum : UINT {
    WM_APP_NET_CONNECT = WM_APP + 40,  // lParam: ConnectResult*
    WM_APP_NET_LIST    = WM_APP + 41,  // lParam: ListResult*
    WM_APP_NET_XFER    = WM_APP + 42,  // wParam: bool done, lParam: TransferSnapshot*
    WM_APP_NET_ACTION  = WM_APP + 43,  // lParam: ActionResult*
    WM_APP_NET_OPEN    = WM_APP + 44,  // lParam: TempOpenResult*
};

enum class TargetKind { Local, SmbServer, SmbPath, Ftp };

struct ParsedTarget {
    TargetKind kind = TargetKind::Local;
    std::wstring canonical;    // Ex.: L"\\\\192.168.1.100\\Shared" ou L"ftp://192.168.1.100/path"
    std::wstring serverKey;    // Ex.: L"smb:\\\\192.168.1.100" ou L"ftp://192.168.1.100:21"
    std::wstring host;
    std::wstring share;
    std::wstring remotePath;   // Caminho FTP normalizado começando com '/'
    std::wstring user;         // Extraído de URL se houver (nunca gravado em histórico/log)
    std::wstring pass;
    unsigned short port = 21;
    bool hasEmbeddedAuth = false;
};

struct RemoteEntry {
    std::wstring name;
    std::wstring path;         // Caminho canônico completo (UNC ou ftp://)
    bool dir = false;
    bool isShare = false;      // Verdadeiro para compartilhamentos na raiz SMB
    ULONGLONG size = 0;
    ULONGLONG mtime = 0;
};

struct ConnectedServer {
    std::wstring serverKey;
    std::wstring label;        // Ex.: L"192.168.1.100" ou L"192.168.1.100:2121"
    std::wstring rootPath;     // Ex.: L"\\\\192.168.1.100" ou L"ftp://192.168.1.100/"
    bool isFtp = false;
    bool guest = true;
    std::wstring username;
};

struct ConnectResult {
    UINT gen = 0;
    bool ok = false;
    bool needsAuth = false;
    bool guestPolicyBlocked = false;
    bool canceled = false;
    std::wstring targetPath;   // Caminho final para navegar ao conectar
    std::wstring serverKey;
    std::wstring host;
    bool isFtp = false;
    std::wstring error;
};

struct ListResult {
    UINT gen = 0;
    bool ok = false;
    bool needsAuth = false;
    bool guestPolicyBlocked = false;
    std::wstring path;
    std::wstring serverKey;
    std::wstring error;
    std::vector<RemoteEntry> entries;
};

struct ActionResult {
    UINT gen = 0;
    bool ok = false;
    bool reload = true;
    std::wstring targetFolder;
    std::wstring selectName;
    std::wstring error;
};

struct TempOpenResult {
    UINT gen = 0;
    bool ok = false;
    bool quickLook = false;
    std::wstring remotePath;
    std::wstring localTempPath;
    std::wstring error;
};

struct TransferSnapshot {
    bool active = false;
    bool upload = false;
    bool done = false;
    bool ok = false;
    bool canceled = false;
    int itemsDone = 0;
    int itemsTotal = 0;
    ULONGLONG bytesDone = 0;
    ULONGLONG bytesTotal = 0;
    std::wstring currentName;
    std::wstring targetFolder;
    std::wstring error;
};

struct TransferControl {
    std::atomic<bool> cancel{ false };
};

// ---- Análise e manipulação de caminhos remotos ----
ParsedTarget ParseTarget(std::wstring_view raw);
bool IsFtpPath(std::wstring_view path);
bool IsUncPath(std::wstring_view path);
bool IsUncServerRoot(std::wstring_view path);
bool IsUncShareRoot(std::wstring_view path);
bool IsRemotePath(std::wstring_view path);
std::wstring UncServer(std::wstring_view path);
std::wstring UncShare(std::wstring_view path);
std::wstring ServerKeyOf(std::wstring_view path);
std::wstring ServerRootOf(std::wstring_view path);
std::wstring RemoteParent(std::wstring_view path);
std::wstring RemoteLeaf(std::wstring_view path);
std::wstring RemoteJoin(std::wstring_view dir, std::wstring_view name);
std::wstring DisplayLabel(std::wstring_view path);
bool SameRemotePath(std::wstring_view a, std::wstring_view b);
bool IsGuestPolicyError(DWORD err);
bool IsSmbAuthError(DWORD err);
std::wstring FriendlySmbError(DWORD err);

// ---- Persistência (favoritos, recentes, servidores conectados e credenciais DPAPI) ----
void LoadStore();
std::vector<std::wstring> Favorites();
void AddFavorite(const std::wstring& addr);
void RemoveFavorite(int idx);
bool IsFavorite(const std::wstring& addr);
std::vector<std::wstring> Recents();
void AddRecent(const std::wstring& addr);
void ClearRecents();

std::vector<ConnectedServer> ConnectedServers();
bool HasSavedCred(const std::wstring& serverKey, bool& outGuest, std::wstring& outUser, std::wstring& outPass);
void DisconnectServer(const std::wstring& serverKeyOrPath);
bool RemoteItemSummary(const std::wstring& path, RemoteEntry& out);  // Cache da última listagem (para Get Info)

// ---- Operações assíncronas ----
void ConnectAsync(HWND notify, UINT gen, std::wstring rawTarget, bool promptCreds,
                  bool guest, std::wstring user, std::wstring pass, bool remember);
void ListAsync(HWND notify, UINT gen, std::wstring path, bool showHidden);

// Ações FTP em segundo plano
void MkdirFtpAsync(HWND notify, UINT gen, std::wstring parentUrl, std::wstring folderName);
void RenameFtpAsync(HWND notify, UINT gen, std::wstring oldUrl, std::wstring newUrl, bool isMove);
void MoveFtpAsync(HWND notify, UINT gen, std::vector<std::wstring> srcUrls, std::wstring destFolderUrl);
void DeleteFtpAsync(HWND notify, UINT gen, std::wstring parentUrl, std::vector<std::wstring> urls);
void DownloadTempFtpAsync(HWND notify, UINT gen, std::wstring remoteUrl, bool quickLook);

std::shared_ptr<TransferControl> UploadFtpAsync(HWND notify, std::wstring destFtpUrl, std::vector<std::wstring> localPaths);
std::shared_ptr<TransferControl> DownloadFtpAsync(HWND notify, std::vector<std::wstring> remoteUrls, std::wstring destLocalDir);

}  // namespace rede
