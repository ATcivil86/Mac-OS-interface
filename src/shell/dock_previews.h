#pragma once
#include "shell.h"

namespace dock_previews {

struct Anchor {
    const void* dockId = nullptr;
    std::wstring appId;
    std::wstring appName;
    int itemIndex = -1;
    int dockPos = 0;  // 0 = bottom, 1 = left, 2 = right
    HMONITOR monitor = nullptr;
    RECT iconScreen{};
    RECT dockGlassScreen{};
};

void HoverItem(const Anchor* anchor, const App* app, bool enabled);
void HoverOutside();
void Refresh();
void Close();
bool IsOpen();
bool IsOpenForDock(const void* dockId);
bool IsOpenForApp(const void* dockId, const std::wstring& appId);
void Destroy();

}  // namespace dock_previews
