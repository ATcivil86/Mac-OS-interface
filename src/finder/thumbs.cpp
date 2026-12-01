// Miniaturas e ícones em duas threads de fundo. Os pedidos mais recentes saem primeiro
// (o que acabou de aparecer na tela tem prioridade).
#include "finder.h"
#include <shobjidl.h>
#include <shlobj.h>
#include <propkey.h>
#include <propvarutil.h>
#undef KIND_FOLDER
#undef KIND_DOCUMENT
#undef KIND_IMAGE
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cwctype>
#include <algorithm>

namespace {
struct Req { UINT gen; std::wstring path, key; int px; bool iconOnly; };

std::mutex mu;
std::condition_variable cv;
std::deque<Req> queue;
std::atomic<UINT> curGen{ 0 };
bool stopping = false;
std::vector<std::thread> workers;
HWND notifyWnd;
UINT notifyMsg;

std::wstring Ext(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.'), slash = path.find_last_of(L'\\');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return L"";
    std::wstring e = path.substr(dot + 1);
    for (auto& c : e) c = (wchar_t)towlower(c);
    return e;
}

bool LinkTarget(const std::wstring& lnk, IShellItemImageFactory** target) {
    IShellLinkW* sl = nullptr;
    bool dir = false;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) return false;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf)))) {
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
            wchar_t path[MAX_PATH]{};
            if (SUCCEEDED(sl->GetPath(path, ARRAYSIZE(path), nullptr, 0)) && path[0]) {
                DWORD attr = GetFileAttributesW(path);
                dir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
                if (attr != INVALID_FILE_ATTRIBUTES && !dir && Ext(path) == L"exe")
                    SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(target));
            }
            if (!dir && !*target) {
                IPropertyStore* props = nullptr;
                if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&props)))) {
                    PROPVARIANT appId; PropVariantInit(&appId);
                    if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_ID, &appId)) && appId.vt == VT_LPWSTR && appId.pwszVal) {
                        std::wstring name = appId.pwszVal;
                        if (name.find(L'!') != std::wstring::npos)
                            SHCreateItemFromParsingName((L"shell:AppsFolder\\" + name).c_str(), nullptr, IID_PPV_ARGS(target));
                    }
                    PropVariantClear(&appId);
                    props->Release();
                }
            }
            if (!dir && !*target) {
                PIDLIST_ABSOLUTE id = nullptr;
                if (SUCCEEDED(sl->GetIDList(&id)) && id)
                    SHCreateItemFromIDList(id, IID_PPV_ARGS(target));
                CoTaskMemFree(id);
            }
        }
        pf->Release();
    }
    sl->Release();
    return dir;
}

// Use the installed application's icon for shortcuts and the registered file icon for Office documents.
// Keep genuine previews for other file types when the user enables them.
thumbs::Result* Render(const Req& r) {
    std::wstring ext = Ext(r.path);

    static const wchar_t* apps[] = { L"exe", L"msi", L"lnk", L"url", L"appref-ms", L"scr", L"com" };
    bool app = false;
    for (auto a : apps) if (ext == a) app = true;

    const bool iconOnly = r.iconOnly || app || thumbs::OfficeDocument(r.path);
    IShellItemImageFactory* f = nullptr;
    if (ext == L"lnk" && LinkTarget(r.path, &f))
        return new thumbs::Result{ r.gen, r.key, 0, 0, {}, thumbs::KIND_FOLDER };
    HBITMAP hb = nullptr;
    const SIZE size{ r.px, r.px };
    if (f) {
        f->GetImage(size, SIIGBF_ICONONLY, &hb);
        f->Release();
        f = nullptr;
    }
    if (!hb && SUCCEEDED(SHCreateItemFromParsingName(r.path.c_str(), nullptr, IID_PPV_ARGS(&f)))) {
        f->GetImage(size, iconOnly ? SIIGBF_ICONONLY : SIIGBF_RESIZETOFIT, &hb);
        f->Release();
    }
    if (!hb) return new thumbs::Result{ r.gen, r.key, 0, 0, {}, thumbs::KIND_DOCUMENT };

    BITMAP bm{}; GetObjectW(hb, sizeof(bm), &bm);
    auto* res = new thumbs::Result{ r.gen, r.key, (UINT)bm.bmWidth, (UINT)std::abs(bm.bmHeight), {}, thumbs::KIND_IMAGE };
    BITMAPINFO bi{};
    bi.bmiHeader = { sizeof(BITMAPINFOHEADER), (LONG)res->w, -(LONG)res->h, 1, 32, BI_RGB };
    res->bgra.resize((size_t)res->w * res->h * 4);
    HDC screen = GetDC(nullptr);
    GetDIBits(screen, hb, 0, res->h, res->bgra.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screen);
    DeleteObject(hb);
    // Miniaturas de foto às vezes vêm com alfa zerado: nesse caso a imagem é opaca.
    bool anyAlpha = false;
    for (size_t i = 3; i < res->bgra.size(); i += 4) if (res->bgra[i]) { anyAlpha = true; break; }
    if (!anyAlpha) for (size_t i = 3; i < res->bgra.size(); i += 4) res->bgra[i] = 255;
    return res;
}

void Work() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    for (;;) {
        Req r;
        {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait(lk, [] { return stopping || !queue.empty(); });
            if (stopping) break;
            r = std::move(queue.back());
            queue.pop_back();
        }
        if (r.gen != curGen) continue;
        auto* res = Render(r);
        if (res && !PostMessageW(notifyWnd, notifyMsg, 0, (LPARAM)res)) delete res;
    }
    CoUninitialize();
}
}  // namespace

bool thumbs::OfficeDocument(const std::wstring& path) {
    static const wchar_t* extensions[] = { L"doc", L"docx", L"docm", L"dot", L"dotx", L"dotm",
        L"xls", L"xlsx", L"xlsm", L"xlsb", L"xlt", L"xltx", L"xltm",
        L"ppt", L"pptx", L"pptm", L"pps", L"ppsx", L"pot", L"potx", L"vsdx", L"pub", L"accdb", L"one" };
    const auto ext = Ext(path);
    return std::find(std::begin(extensions), std::end(extensions), ext) != std::end(extensions);
}

void thumbs::Start(HWND notify, UINT msg) {
    notifyWnd = notify;
    notifyMsg = msg;
    // 2 a 4 threads (metade dos núcleos): pastas de fotos e vídeos se enchem mais rápido
    unsigned n = std::clamp(std::thread::hardware_concurrency() / 2, 2u, 4u);
    for (unsigned i = 0; i < n; i++) workers.emplace_back(Work);
    // dentro de outro programa (MacFinder/MacDialogo): soltas. Presas, o destrutor delas na saída do programa
    // (threads já mortas, mas ainda "joinable") chamava terminate() e o programa caía ao fechar (0xc0000409).
    if (g_finderNativo || g_finderEmbutido) for (auto& t : workers) t.detach();
}

void thumbs::SetGeneration(UINT gen) {
    std::lock_guard<std::mutex> lk(mu);
    curGen = gen;
    queue.clear();
}

void thumbs::Request(UINT gen, const std::wstring& path, const std::wstring& key, int px, bool iconOnly) {
    {
        std::lock_guard<std::mutex> lk(mu);
        queue.push_back({ gen, path, key, px, iconOnly });
    }
    cv.notify_one();
}

void thumbs::Stop() {
    {
        std::lock_guard<std::mutex> lk(mu);
        stopping = true;
    }
    cv.notify_all();
    for (auto& t : workers) if (t.joinable()) t.join();
}
