#include "Theme.h"

#include <dwmapi.h>

#pragma comment(lib, "Dwmapi.lib")

namespace UI::Theme {

void ApplyImmersiveDarkMode(HWND window)
{
    if (!window) {
        return;
    }

    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;
    const BOOL enabled = TRUE;

    HRESULT hr = DwmSetWindowAttribute(window, kDwmwaUseImmersiveDarkMode, &enabled, sizeof(enabled));
    if (FAILED(hr)) {
        DwmSetWindowAttribute(window, kDwmwaUseImmersiveDarkModeLegacy, &enabled, sizeof(enabled));
    }
}

} // namespace UI::Theme

