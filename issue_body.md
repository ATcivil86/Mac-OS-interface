## Problem

Icon glyphs in the lockscreen top-right area (power button, keyboard/input indicator, battery) and Finder UI were not rendering correctly. They appeared as blank boxes, wrong characters, or missing entirely.

## Root Cause

The CJK font fallback system (`src/comum/fonte_cjk.h`) was being applied to **all** text formats, including icon fonts (Segoe Fluent Icons / Segoe MDL2 Assets). These icon fonts use Private Use Area (PUA) codepoints in the range **E700-E7E8** (e.g., PowerButton = E7E8, KeyboardClassic = E765).

The CJK fallback includes Unicode range mappings that overlap with the PUA range, causing DirectWrite to attempt mapping these icon codepoints to CJK fonts (Malgun Gothic, Yu Gothic UI, Microsoft YaHei UI, etc.) which don't contain the icon glyphs.

## Solution

Modified the text format creation to skip the CJK fallback when using icon fonts:

1. **`src/shell/bloqueio.cpp`** - `Glyph()` function now creates text format directly via `CreateTextFormat` with empty locale `""` instead of using `cjk::Format`
2. **`src/shell/ui.cpp`** - `ui::Format()` skips CJK fallback when `icons=true` parameter is passed
3. **`src/finder/main.cpp`** - Added `FormatIcon()` helper function; updated `g_tfGlyph`, `g_tfQlGlyph`, `g_tfEmblem`, and `tfGlyph` to use it

## Testing

- Lockscreen top-right icons (power, keyboard, battery) now render correctly
- Finder folder/file type icons render correctly
- QuickLook preview icons (play, volume) render correctly
- Regular text (SF Pro Display, SF Pro Text) continues to work with CJK fallback for Korean/Japanese/Chinese