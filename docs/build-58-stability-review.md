# WacOS build 58 stability review

This report covers local testing of the C++ edition of [WacOS build 58](https://github.com/renzyxx/WacOS/releases/tag/build-58). The installed copy was used only to observe the PecoFence window order. Patched binaries were built and tested separately.

## Changes and verification

| Area | Change | Verification |
| --- | --- | --- |
| Launchpad and Spotlight | A refresh requested while the catalog is being scanned stays pending until the current scan finishes. Both catalogs use the same scheduling logic. | An isolated test combined 1,600 concurrent refresh requests, then verified 248 more requests across successive scan completions. Only one scan ran at a time. |
| Finder | Modification-date groups follow the local calendar. Search reads file attributes and tags in the background and cancels outstanding results when the query, location, or window changes. | Tested midnight and year boundaries, missing dates, incremental results, deduplication, and search cancellation. |
| Window compatibility | Listed Adobe editors keep their native title bars. Panels and dialogs owned by another window skip the Shell's open and close animations. | Tested eight executable names against the eligibility code, with an unrelated editor as a control. Also checked normal and owned windows. An end-to-end test with Adobe editors and plug-ins is pending. |
| Graphics and lock screen | The shared renderer checks surface creation, resizing, and presentation errors. It can request a single automatic Shell restart when the graphics device is lost. Closing the lock screen releases its animation workers and event handles. | Removed a private WARP software device during a draw. An isolated replacement process drew a frame on a new device and suppressed a repeat restart. Tested cleanup across 16 active and idle animation windows. A physical driver reset remains untested. |

The Shell, Finder, and 32-bit and 64-bit title-bar DLLs compiled with `build.cmd shell`, `build.cmd finder`, and `build.cmd janelas`. These results cover the C++ edition.

## PecoFence follow-up

The running build placed the WacOS desktop window above the PecoFence panels. The [upstream z-order change](https://github.com/renzyxx/WacOS/commit/7a525064f4f2d371a3e4b7488e935280cd58b9bc) avoids repeatedly moving the desktop, but that ordering can still leave a panel covered.

The separate compatibility patch temporarily uses the Explorer desktop when it detects a visible PecoFence panel behind the WacOS desktop and overlapping a monitor. It restores the WacOS desktop after PecoFence exits. The patched Shell compiled. Isolated Windows tests covered overlapping and non-overlapping panels, panels already in front, other desktop modes, and restoration after exit. A live test of the patched Shell with PecoFence is still pending.

## Review of the earlier contribution

The [build 56 contribution](https://github.com/gatoventas59-ai/WacOS/commit/02e112226434956150f4e684b40d900ca9bec2f4) combined several independent changes. Three follow-ups were prepared locally against upstream main at [a52da5f](https://github.com/renzyxx/WacOS/commit/a52da5fd27a34b568d934afe5b45e5dc2e83dcb1).

| Local branch | Scope |
| --- | --- |
| `fix/finder-work-area` | Keep newly opened Finder windows inside the monitor's work area. |
| `fix/dock-finder-windows` | Open Finder from its Dock icon when the group contains only Explorer windows. |
| `fix/wide-widget-grid` | Align wide widgets to the same columns as small widgets. |

Each follow-up compiled and passed a focused test. The experimental double-click changes for apps with custom title bars and the broader Spotlight icon and layout changes were left out of these follow-ups. The PecoFence compatibility case and build 58 stability fixes are separate work.
