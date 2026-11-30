#pragma once
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <new>

namespace zoom_area {
inline constexpr UINT_PTR Id = 0x5A4F4F4D;
inline constexpr wchar_t Expanded[] = L"MacJanelaAmpliada";
inline void InsetWorkArea(RECT& work) {
    // A borda visível do DWM precisa ficar dentro da área útil.
    InflateRect(&work, -2, -2);
}
struct State { RECT before{}, target{}; bool expanded = false, moving = false, own = false; };

inline void Clear(HWND h, State& state) {
    if (state.expanded) RemovePropW(h, Expanded);
    state.expanded = false;
}

inline bool Toggle(HWND h, State& state) {
    if (state.moving || IsIconic(h) || !(GetWindowLongW(h, GWL_STYLE) & WS_MAXIMIZEBOX)) return false;
    MONITORINFO monitor{ sizeof(monitor) };
    RECT bounds{}, frame{};
    if (!GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &monitor) ||
        !GetWindowRect(h, &bounds)) return false;
    const bool restoring = state.expanded;
    if (!restoring && !IsZoomed(h) && EqualRect(&bounds, &monitor.rcMonitor) &&
        !(GetWindowLongW(h, GWL_STYLE) & WS_CAPTION)) return false;

    state.moving = true;
    if (IsZoomed(h)) {
        ShowWindow(h, SW_RESTORE);
        GetWindowRect(h, &bounds);
    }
    if (!restoring) {
        state.before = bounds;
        if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) frame = bounds;
        RECT work = monitor.rcWork;
        InsetWorkArea(work);
        state.target = { work.left - (frame.left - bounds.left), work.top - (frame.top - bounds.top),
                         work.right + (bounds.right - frame.right), work.bottom + (bounds.bottom - frame.bottom) };
        state.expanded = SetPropW(h, Expanded, reinterpret_cast<HANDLE>(1)) != FALSE;
        if (!state.expanded) { state.moving = false; return false; }
    }
    RECT destination = restoring ? state.before : state.target;
    bool placed = SetWindowPos(h, nullptr, destination.left, destination.top,
                               destination.right - destination.left, destination.bottom - destination.top,
                               SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER) != FALSE;
    if (placed && !restoring) GetWindowRect(h, &state.target);
    if ((placed && restoring) || (!placed && !restoring)) Clear(h, state);
    state.moving = false;
    return placed;
}

inline LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR ref) {
    auto& state = *reinterpret_cast<State*>(ref);
    static const UINT zoom = RegisterWindowMessageW(L"MacJanelaAmpliar");
    static const UINT undo = RegisterWindowMessageW(L"MacJanelaDesfazer");
    if (m == WM_NCDESTROY || (!state.own && m == undo && undo)) {
        Clear(h, state);
        RemoveWindowSubclass(h, Proc, Id);
        delete &state;
    } else if (m == zoom && zoom && (w == 0 || (w == 1 && IsZoomed(h))) &&
               (state.own || !GetPropW(h, L"MacJanela"))) {
        if (Toggle(h, state)) return 1;
    } else if (m == WM_WINDOWPOSCHANGED && state.expanded && !state.moving && !IsIconic(h)) {
        RECT bounds{};
        if (!IsZoomed(h) && GetWindowRect(h, &bounds) && !EqualRect(&bounds, &state.target)) Clear(h, state);
    }
    return DefSubclassProc(h, m, w, l);
}

inline State* Attach(HWND h, bool own) {
    DWORD_PTR ref = 0;
    if (GetWindowSubclass(h, Proc, Id, &ref)) return reinterpret_cast<State*>(ref);
    auto* state = new (std::nothrow) State;
    if (!state) return nullptr;
    state->own = own;
    if (SetWindowSubclass(h, Proc, Id, reinterpret_cast<DWORD_PTR>(state))) return state;
    delete state;
    return nullptr;
}
}  // namespace zoom_area
