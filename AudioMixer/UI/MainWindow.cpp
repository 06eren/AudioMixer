#include "MainWindow.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>

#include <commctrl.h>

#include "../Resource.h"
#include "Theme.h"

#pragma comment(lib, "Comctl32.lib")

namespace {

constexpr wchar_t kWindowClassName[] = L"AudioMixerMainWindow";

constexpr int kControlMargin = 12;
constexpr int kButtonWidth = 120;
constexpr int kButtonHeight = 30;
constexpr int kControlGap = 8;

constexpr WORD kButtonStartId = 1001;
constexpr WORD kButtonStopId = 1002;
constexpr WORD kButtonRefreshId = 1003;
constexpr WORD kListDevicesId = 1101;
constexpr WORD kEditLogId = 1201;
constexpr WORD kComboModeId = 1301;
constexpr WORD kSliderGainId = 1302;
constexpr WORD kComboQualityId = 1303;
constexpr WORD kSliderLatencyId = 1304;
constexpr WORD kSliderSyncId = 1305;
constexpr WORD kCheckLimiterId = 1306;
constexpr WORD kSliderLimiterId = 1307;
constexpr WORD kCheckAutoRefreshId = 1308;
constexpr WORD kCheckEqEnableId = 1309;
constexpr WORD kCheckDelayEnableId = 1310;
constexpr WORD kSliderDelayTimeId = 1311;
constexpr WORD kSliderDelayFeedbackId = 1312;
constexpr WORD kSliderDelayMixId = 1313;
constexpr WORD kSliderEqBaseId = 1400;

constexpr std::array<int, Core::kEqBandCount> kEqBandHz{
    31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000
};

std::wstring LogLevelToText(Utils::LogLevel level)
{
    switch (level) {
    case Utils::LogLevel::Success:
        return L"SUCCESS";
    case Utils::LogLevel::Warning:
        return L"WARN";
    case Utils::LogLevel::Error:
        return L"ERROR";
    case Utils::LogLevel::Info:
    default:
        return L"INFO";
    }
}

std::wstring FormatDbTenth(int dbTenth)
{
    std::wstringstream ss;
    const int absValue = std::abs(dbTenth);
    if (dbTenth > 0) {
        ss << L"+";
    } else if (dbTenth < 0) {
        ss << L"-";
    }
    ss << (absValue / 10) << L"." << (absValue % 10) << L" dB";
    return ss.str();
}

} // namespace

namespace UI {

MainWindow::MainWindow(HINSTANCE instance)
    : instance_(instance)
{
}

MainWindow::~MainWindow()
{
    OnDestroy();
}

bool MainWindow::CreateAndShow(int commandShow)
{
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = StaticWindowProc;
    windowClass.hInstance = instance_;
    windowClass.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_AUDIOMIXER));
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = nullptr;
    windowClass.lpszClassName = kWindowClassName;
    windowClass.hIconSm = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_SMALL));

    if (!RegisterClassExW(&windowClass)) {
        return false;
    }

    hwnd_ = CreateWindowExW(
        0,
        kWindowClassName,
        L"AudioMixer Pro",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        1180,
        760,
        nullptr,
        nullptr,
        instance_,
        this);

    if (!hwnd_) {
        return false;
    }

    ShowWindow(hwnd_, commandShow);
    UpdateWindow(hwnd_);
    return true;
}

LRESULT CALLBACK MainWindow::StaticWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    MainWindow* window = nullptr;

    if (message == WM_NCCREATE) {
        const auto* createInfo = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        window = reinterpret_cast<MainWindow*>(createInfo->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
        window->hwnd_ = hwnd;
    } else {
        window = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (window) {
        return window->WindowProc(message, wParam, lParam);
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT MainWindow::WindowProc(UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE:
        return OnCreate() ? 0 : -1;
    case WM_SIZE:
        OnResize(LOWORD(lParam), HIWORD(lParam));
        return 0;
    case WM_COMMAND:
        OnCommand(LOWORD(wParam), HIWORD(wParam));
        return 0;
    case WM_HSCROLL:
        OnHScroll(reinterpret_cast<HWND>(lParam));
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC targetDc = BeginPaint(hwnd_, &paint);
        RECT clientRect{};
        GetClientRect(hwnd_, &clientRect);

        const int width = clientRect.right - clientRect.left;
        const int height = clientRect.bottom - clientRect.top;
        HDC memoryDc = CreateCompatibleDC(targetDc);
        HBITMAP backBuffer = CreateCompatibleBitmap(targetDc, width, height);
        HGDIOBJ oldBitmap = SelectObject(memoryDc, backBuffer);

        FillRect(memoryDc, &clientRect, backgroundBrush_);
        BitBlt(targetDc, 0, 0, width, height, memoryDc, 0, 0, SRCCOPY);

        SelectObject(memoryDc, oldBitmap);
        DeleteObject(backBuffer);
        DeleteDC(memoryDc);
        EndPaint(hwnd_, &paint);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, RGB(230, 230, 230));
        SetBkColor(dc, RGB(28, 28, 28));
        return reinterpret_cast<LRESULT>(surfaceBrush_);
    }
    case kMessageAppendLog: {
        std::unique_ptr<Utils::LogEntry> entry(reinterpret_cast<Utils::LogEntry*>(lParam));
        if (entry) {
            AppendLog(*entry);
        }
        return 0;
    }
    case kMessageDeviceGraphChanged:
        if (autoRefreshEnabled_) {
            RefreshDeviceList();
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_NCDESTROY: {
        const HWND windowHandle = hwnd_;
        OnDestroy();
        return DefWindowProcW(windowHandle, message, wParam, lParam);
    }
    default:
        return DefWindowProcW(hwnd_, message, wParam, lParam);
    }
}

bool MainWindow::OnCreate()
{
    backgroundBrush_ = CreateSolidBrush(RGB(18, 18, 18));
    surfaceBrush_ = CreateSolidBrush(RGB(28, 28, 28));

    uiFont_ = CreateFontW(
        18,
        0,
        0,
        0,
        FW_NORMAL,
        FALSE,
        FALSE,
        FALSE,
        DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY,
        VARIABLE_PITCH,
        L"Segoe UI");

    statusLabel_ = CreateWindowExW(
        0,
        L"STATIC",
        L"Engine: idle",
        WS_CHILD | WS_VISIBLE,
        0,
        0,
        10,
        10,
        hwnd_,
        nullptr,
        instance_,
        nullptr);

    modeLabel_ = CreateWindowExW(
        0,
        L"STATIC",
        L"Mode:",
        WS_CHILD | WS_VISIBLE,
        0,
        0,
        10,
        10,
        hwnd_,
        nullptr,
        instance_,
        nullptr);

    modeCombo_ = CreateWindowExW(
        0,
        L"COMBOBOX",
        nullptr,
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kComboModeId)),
        instance_,
        nullptr);

    qualityLabel_ = CreateWindowExW(
        0,
        L"STATIC",
        L"Quality:",
        WS_CHILD | WS_VISIBLE,
        0,
        0,
        10,
        10,
        hwnd_,
        nullptr,
        instance_,
        nullptr);

    qualityCombo_ = CreateWindowExW(
        0,
        L"COMBOBOX",
        nullptr,
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kComboQualityId)),
        instance_,
        nullptr);

    syncLabel_ = CreateWindowExW(
        0,
        L"STATIC",
        L"Sync: 5",
        WS_CHILD | WS_VISIBLE,
        0,
        0,
        10,
        10,
        hwnd_,
        nullptr,
        instance_,
        nullptr);

    syncSlider_ = CreateWindowExW(
        0,
        TRACKBAR_CLASSW,
        nullptr,
        WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_HORZ,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSliderSyncId)),
        instance_,
        nullptr);

    gainLabel_ = CreateWindowExW(
        0,
        L"STATIC",
        L"Gain: 0.0 dB",
        WS_CHILD | WS_VISIBLE,
        0,
        0,
        10,
        10,
        hwnd_,
        nullptr,
        instance_,
        nullptr);

    gainSlider_ = CreateWindowExW(
        0,
        TRACKBAR_CLASSW,
        nullptr,
        WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_HORZ,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSliderGainId)),
        instance_,
        nullptr);

    limiterCheck_ = CreateWindowExW(
        0,
        L"BUTTON",
        L"Limiter",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCheckLimiterId)),
        instance_,
        nullptr);

    limiterLabel_ = CreateWindowExW(
        0,
        L"STATIC",
        L"Limiter: 6",
        WS_CHILD | WS_VISIBLE,
        0,
        0,
        10,
        10,
        hwnd_,
        nullptr,
        instance_,
        nullptr);

    limiterSlider_ = CreateWindowExW(
        0,
        TRACKBAR_CLASSW,
        nullptr,
        WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_HORZ,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSliderLimiterId)),
        instance_,
        nullptr);

    eqEnableCheck_ = CreateWindowExW(
        0,
        L"BUTTON",
        L"EQ (10-Band)",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCheckEqEnableId)),
        instance_,
        nullptr);

    latencyLabel_ = CreateWindowExW(
        0,
        L"STATIC",
        L"Latency: 12 ms",
        WS_CHILD | WS_VISIBLE,
        0,
        0,
        10,
        10,
        hwnd_,
        nullptr,
        instance_,
        nullptr);

    latencySlider_ = CreateWindowExW(
        0,
        TRACKBAR_CLASSW,
        nullptr,
        WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_HORZ,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSliderLatencyId)),
        instance_,
        nullptr);

    delayEnableCheck_ = CreateWindowExW(
        0,
        L"BUTTON",
        L"Delay FX",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCheckDelayEnableId)),
        instance_,
        nullptr);

    delayTimeLabel_ = CreateWindowExW(
        0,
        L"STATIC",
        L"Delay: 140 ms",
        WS_CHILD | WS_VISIBLE,
        0,
        0,
        10,
        10,
        hwnd_,
        nullptr,
        instance_,
        nullptr);

    delayTimeSlider_ = CreateWindowExW(
        0,
        TRACKBAR_CLASSW,
        nullptr,
        WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_HORZ,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSliderDelayTimeId)),
        instance_,
        nullptr);

    delayFeedbackLabel_ = CreateWindowExW(
        0,
        L"STATIC",
        L"Feedback: 25%",
        WS_CHILD | WS_VISIBLE,
        0,
        0,
        10,
        10,
        hwnd_,
        nullptr,
        instance_,
        nullptr);

    delayFeedbackSlider_ = CreateWindowExW(
        0,
        TRACKBAR_CLASSW,
        nullptr,
        WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_HORZ,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSliderDelayFeedbackId)),
        instance_,
        nullptr);

    delayMixLabel_ = CreateWindowExW(
        0,
        L"STATIC",
        L"Mix: 15%",
        WS_CHILD | WS_VISIBLE,
        0,
        0,
        10,
        10,
        hwnd_,
        nullptr,
        instance_,
        nullptr);

    delayMixSlider_ = CreateWindowExW(
        0,
        TRACKBAR_CLASSW,
        nullptr,
        WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_HORZ,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSliderDelayMixId)),
        instance_,
        nullptr);

    for (size_t i = 0; i < Core::kEqBandCount; ++i) {
        std::wstringstream labelText;
        labelText << kEqBandHz[i] << L" Hz: 0.0 dB";
        eqLabels_[i] = CreateWindowExW(
            0,
            L"STATIC",
            labelText.str().c_str(),
            WS_CHILD | WS_VISIBLE,
            0,
            0,
            10,
            10,
            hwnd_,
            nullptr,
            instance_,
            nullptr);

        const WORD sliderId = static_cast<WORD>(kSliderEqBaseId + i);
        eqSliders_[i] = CreateWindowExW(
            0,
            TRACKBAR_CLASSW,
            nullptr,
            WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_HORZ,
            0,
            0,
            10,
            10,
            hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(sliderId)),
            instance_,
            nullptr);
    }

    autoRefreshCheck_ = CreateWindowExW(
        0,
        L"BUTTON",
        L"Auto Refresh Devices",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCheckAutoRefreshId)),
        instance_,
        nullptr);

    startButton_ = CreateWindowExW(
        0,
        L"BUTTON",
        L"Start",
        WS_TABSTOP | WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kButtonStartId)),
        instance_,
        nullptr);

    stopButton_ = CreateWindowExW(
        0,
        L"BUTTON",
        L"Stop",
        WS_TABSTOP | WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kButtonStopId)),
        instance_,
        nullptr);

    refreshButton_ = CreateWindowExW(
        0,
        L"BUTTON",
        L"Refresh Devices",
        WS_TABSTOP | WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kButtonRefreshId)),
        instance_,
        nullptr);

    devicesList_ = CreateWindowExW(
        WS_EX_CLIENTEDGE,
        L"LISTBOX",
        nullptr,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_EXTENDEDSEL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kListDevicesId)),
        instance_,
        nullptr);

    logEdit_ = CreateWindowExW(
        WS_EX_CLIENTEDGE,
        L"EDIT",
        nullptr,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_LEFT | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        0,
        0,
        10,
        10,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditLogId)),
        instance_,
        nullptr);

    for (HWND control : {statusLabel_, modeLabel_, modeCombo_, qualityLabel_, qualityCombo_, syncLabel_, gainLabel_, limiterLabel_, latencyLabel_, startButton_, stopButton_, refreshButton_, devicesList_, logEdit_, limiterCheck_, autoRefreshCheck_}) {
        if (control) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);
        }
    }

    if (modeCombo_) {
        SendMessageW(modeCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Stereo"));
        SendMessageW(modeCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Mono"));
        SendMessageW(modeCombo_, CB_SETCURSEL, 0, 0);
    }
    if (qualityCombo_) {
        SendMessageW(qualityCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"High (Recommended)"));
        SendMessageW(qualityCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Standard"));
        SendMessageW(qualityCombo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Ultra Low Latency"));
        SendMessageW(qualityCombo_, CB_SETCURSEL, 2, 0);
    }
    if (syncSlider_) {
        SendMessageW(syncSlider_, TBM_SETRANGE, TRUE, MAKELPARAM(1, 10));
        SendMessageW(syncSlider_, TBM_SETPOS, TRUE, 7);
        SendMessageW(syncSlider_, TBM_SETTICFREQ, 1, 0);
    }
    if (gainSlider_) {
        SendMessageW(gainSlider_, TBM_SETRANGE, TRUE, MAKELPARAM(0, 36));
        SendMessageW(gainSlider_, TBM_SETPOS, TRUE, 21);
        SendMessageW(gainSlider_, TBM_SETTICFREQ, 3, 0);
    }
    if (limiterSlider_) {
        SendMessageW(limiterSlider_, TBM_SETRANGE, TRUE, MAKELPARAM(1, 10));
        SendMessageW(limiterSlider_, TBM_SETPOS, TRUE, 6);
        SendMessageW(limiterSlider_, TBM_SETTICFREQ, 1, 0);
    }
    if (latencySlider_) {
        SendMessageW(latencySlider_, TBM_SETRANGE, TRUE, MAKELPARAM(4, 120));
        SendMessageW(latencySlider_, TBM_SETPOS, TRUE, 8);
        SendMessageW(latencySlider_, TBM_SETTICFREQ, 6, 0);
    }
    if (limiterCheck_) {
        SendMessageW(limiterCheck_, BM_SETCHECK, BST_CHECKED, 0);
    }
    if (autoRefreshCheck_) {
        SendMessageW(autoRefreshCheck_, BM_SETCHECK, BST_UNCHECKED, 0);
        autoRefreshEnabled_ = false;
    }

    UI::Theme::ApplyImmersiveDarkMode(hwnd_);

    logger_ = std::make_shared<Utils::Logger>();
    logger_->AddSink([this](const Utils::LogEntry& entry) {
        if (!hwnd_) {
            return;
        }

        auto* heapEntry = new Utils::LogEntry(entry);
        PostMessageW(hwnd_, kMessageAppendLog, 0, reinterpret_cast<LPARAM>(heapEntry));
    });

    if (!engine_.Initialize(logger_)) {
        MessageBoxW(hwnd_, L"Audio engine baslatilamadi.", L"AudioMixer", MB_ICONERROR | MB_OK);
        return false;
    }

    engine_.SetDevicesChangedCallback([this]() {
        if (hwnd_) {
            PostMessageW(hwnd_, kMessageDeviceGraphChanged, 0, 0);
        }
    });

    ApplyPlaybackOptionsFromUi();

    logger_->Info(L"Arayuz online. Cihaz taramasi basladi.");
    RefreshDeviceList();
    UpdateButtons();
    return true;
}

void MainWindow::OnDestroy()
{
    if (!hwnd_) {
        return;
    }

    StopEngine();
    engine_.Shutdown();
    hwnd_ = nullptr;

    if (uiFont_) {
        DeleteObject(uiFont_);
        uiFont_ = nullptr;
    }

    if (backgroundBrush_) {
        DeleteObject(backgroundBrush_);
        backgroundBrush_ = nullptr;
    }

    if (surfaceBrush_) {
        DeleteObject(surfaceBrush_);
        surfaceBrush_ = nullptr;
    }
}

void MainWindow::OnResize(int width, int height)
{
    if (!statusLabel_) {
        return;
    }

    const int usableWidth = std::max(300, width - (2 * kControlMargin));
    const int topRowY = kControlMargin;
    const int statusWidth = std::max(220, usableWidth - ((kButtonWidth + kControlGap) * 3));

    MoveWindow(statusLabel_, kControlMargin, topRowY + 5, statusWidth, 24, TRUE);

    int buttonX = kControlMargin + usableWidth - ((kButtonWidth + kControlGap) * 3);
    MoveWindow(startButton_, buttonX, topRowY, kButtonWidth, kButtonHeight, TRUE);
    buttonX += kButtonWidth + kControlGap;
    MoveWindow(stopButton_, buttonX, topRowY, kButtonWidth, kButtonHeight, TRUE);
    buttonX += kButtonWidth + kControlGap;
    MoveWindow(refreshButton_, buttonX, topRowY, kButtonWidth, kButtonHeight, TRUE);

    const int secondRowY = topRowY + kButtonHeight + 6;
    MoveWindow(modeLabel_, kControlMargin, secondRowY + 4, 56, 24, TRUE);
    MoveWindow(modeCombo_, kControlMargin + 58, secondRowY, 130, 260, TRUE);
    MoveWindow(qualityLabel_, kControlMargin + 196, secondRowY + 4, 64, 24, TRUE);
    MoveWindow(qualityCombo_, kControlMargin + 262, secondRowY, 190, 260, TRUE);
    MoveWindow(syncLabel_, kControlMargin + 460, secondRowY + 4, 72, 24, TRUE);
    MoveWindow(syncSlider_, kControlMargin + 534, secondRowY + 2, std::max(120, usableWidth - 546), 26, TRUE);

    const int thirdRowY = secondRowY + 32;
    MoveWindow(gainLabel_, kControlMargin, thirdRowY + 4, 100, 24, TRUE);
    MoveWindow(gainSlider_, kControlMargin + 104, thirdRowY + 2, 220, 26, TRUE);
    MoveWindow(limiterCheck_, kControlMargin + 330, thirdRowY + 4, 80, 24, TRUE);
    MoveWindow(limiterLabel_, kControlMargin + 414, thirdRowY + 4, 86, 24, TRUE);
    MoveWindow(limiterSlider_, kControlMargin + 502, thirdRowY + 2, 150, 26, TRUE);
    MoveWindow(latencyLabel_, kControlMargin + 658, thirdRowY + 4, 110, 24, TRUE);
    MoveWindow(latencySlider_, kControlMargin + 770, thirdRowY + 2, std::max(120, usableWidth - 782), 26, TRUE);

    const int fourthRowY = thirdRowY + 30;
    MoveWindow(autoRefreshCheck_, kControlMargin, fourthRowY + 4, 180, 24, TRUE);

    const int topSectionY = fourthRowY + 28 + kControlMargin;
    const int midGap = kControlMargin;
    const int listHeight = std::max(140, (height - topSectionY - (3 * kControlMargin)) / 2);
    const int logY = topSectionY + listHeight + midGap;
    const int logHeight = std::max(120, height - logY - kControlMargin);

    MoveWindow(devicesList_, kControlMargin, topSectionY, usableWidth, listHeight, TRUE);
    MoveWindow(logEdit_, kControlMargin, logY, usableWidth, logHeight, TRUE);
}

void MainWindow::OnCommand(WORD commandId, WORD)
{
    switch (commandId) {
    case kButtonStartId:
        StartEngine();
        break;
    case kButtonStopId:
        StopEngine();
        break;
    case kButtonRefreshId:
        RefreshDeviceList();
        break;
    case kComboModeId:
        ApplyPlaybackOptionsFromUi();
        break;
    case kComboQualityId:
        ApplyPlaybackOptionsFromUi();
        break;
    case kCheckLimiterId:
        ApplyPlaybackOptionsFromUi();
        break;
    case kCheckAutoRefreshId:
        autoRefreshEnabled_ = (SendMessageW(autoRefreshCheck_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        if (autoRefreshEnabled_) {
            RefreshDeviceList();
        }
        break;
    default:
        break;
    }
}

void MainWindow::RefreshDeviceList()
{
    if (!devicesList_) {
        return;
    }

    devices_ = engine_.EnumerateOutputDevices();

    SendMessageW(devicesList_, LB_RESETCONTENT, 0, 0);
    bool hasNonDefaultSelection = false;

    for (size_t i = 0; i < devices_.size(); ++i) {
        const auto& device = devices_[i];
        std::wstringstream line;
        if (device.isDefault) {
            line << L"[Default] ";
        }
        line << device.friendlyName << L" | " << device.sampleRate << L"Hz | " << device.channels << L"ch";

        SendMessageW(devicesList_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.str().c_str()));

        if (!device.isDefault) {
            SendMessageW(devicesList_, LB_SETSEL, TRUE, static_cast<LPARAM>(i));
            hasNonDefaultSelection = true;
        }
    }

    if (!devices_.empty() && !hasNonDefaultSelection) {
        SendMessageW(devicesList_, LB_SETSEL, TRUE, 0);
    }

    UpdateStatusText(L"Engine: " + std::to_wstring(devices_.size()) + L" aktif cikis bulundu");
    if (logger_) {
        logger_->Info(L"Cihaz listesi guncellendi. Toplam aktif cikis: " + std::to_wstring(devices_.size()));
    }
}

std::vector<std::wstring> MainWindow::GetSelectedDeviceIds() const
{
    std::vector<std::wstring> ids;
    if (!devicesList_) {
        return ids;
    }

    const LRESULT selectedCount = SendMessageW(devicesList_, LB_GETSELCOUNT, 0, 0);
    if (selectedCount <= 0) {
        return ids;
    }

    std::vector<int> selected(static_cast<size_t>(selectedCount), 0);
    SendMessageW(
        devicesList_,
        LB_GETSELITEMS,
        static_cast<WPARAM>(selected.size()),
        reinterpret_cast<LPARAM>(selected.data()));

    ids.reserve(selected.size());
    for (int index : selected) {
        if (index >= 0 && static_cast<size_t>(index) < devices_.size()) {
            ids.push_back(devices_[static_cast<size_t>(index)].id);
        }
    }
    return ids;
}

void MainWindow::StartEngine()
{
    const auto selectedIds = GetSelectedDeviceIds();
    if (selectedIds.empty()) {
        if (logger_) {
            logger_->Error(L"Baslatma reddedildi: en az bir cikis secmelisin.");
        }
        return;
    }

    if (!engine_.SetActiveDeviceIds(selectedIds)) {
        return;
    }

    if (engine_.Start()) {
        isRunning_ = true;
        UpdateButtons();
        UpdateStatusText(L"Engine: RUNNING (" + std::to_wstring(selectedIds.size()) + L" cikis)");
    }
}

void MainWindow::StopEngine()
{
    if (!isRunning_) {
        return;
    }

    engine_.Stop();
    isRunning_ = false;
    UpdateButtons();
    UpdateStatusText(L"Engine: idle");
}

void MainWindow::OnHScroll(HWND control)
{
    if (control == gainSlider_ || control == latencySlider_ || control == syncSlider_ || control == limiterSlider_) {
        ApplyPlaybackOptionsFromUi();
    }
}

void MainWindow::ApplyPlaybackOptionsFromUi()
{
    if (!modeCombo_ || !gainSlider_ || !qualityCombo_ || !latencySlider_ || !syncSlider_ || !limiterCheck_ || !limiterSlider_) {
        return;
    }

    const LRESULT modeIndex = SendMessageW(modeCombo_, CB_GETCURSEL, 0, 0);
    const LRESULT qualityIndex = SendMessageW(qualityCombo_, CB_GETCURSEL, 0, 0);
    const LRESULT sliderValue = SendMessageW(gainSlider_, TBM_GETPOS, 0, 0);
    const LRESULT latencyMs = SendMessageW(latencySlider_, TBM_GETPOS, 0, 0);
    const LRESULT syncAgg = SendMessageW(syncSlider_, TBM_GETPOS, 0, 0);
    const bool limiterEnabled = (SendMessageW(limiterCheck_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    const LRESULT limiterStrength = SendMessageW(limiterSlider_, TBM_GETPOS, 0, 0);
    const int gainDbTenth = (static_cast<int>(sliderValue) - 24) * 10;
    const float gainDb = static_cast<float>(gainDbTenth) / 10.0f;

    Core::PlaybackOptions options;
    options.channelMode = (modeIndex == 1) ? Core::ChannelMode::Mono : Core::ChannelMode::Stereo;
    options.gain = std::pow(10.0f, gainDb / 20.0f);
    if (qualityIndex == 2) {
        options.quality = Core::ResampleQuality::UltraLow;
    } else if (qualityIndex == 1) {
        options.quality = Core::ResampleQuality::Standard;
    } else {
        options.quality = Core::ResampleQuality::High;
    }
    options.targetLatencyMs = static_cast<int>(latencyMs);
    options.syncAggressiveness = static_cast<int>(syncAgg);
    options.limiterEnabled = limiterEnabled;
    options.limiterStrength = static_cast<int>(limiterStrength);
    engine_.SetPlaybackOptions(options);

    if (gainLabel_) {
        std::wstringstream text;
        text << L"Gain: " << std::fixed << std::setprecision(1) << gainDb << L" dB";
        SetWindowTextW(gainLabel_, text.str().c_str());
    }
    if (latencyLabel_) {
        SetWindowTextW(latencyLabel_, (L"Latency: " + std::to_wstring(latencyMs) + L" ms").c_str());
    }
    if (syncLabel_) {
        SetWindowTextW(syncLabel_, (L"Sync: " + std::to_wstring(syncAgg)).c_str());
    }
    if (limiterLabel_) {
        SetWindowTextW(limiterLabel_, (L"Limiter: " + std::to_wstring(limiterStrength)).c_str());
    }
}

void MainWindow::AppendLog(const Utils::LogEntry& entry)
{
    if (!logEdit_) {
        return;
    }

    std::wstringstream line;
    line << L"[";
    line << std::setfill(L'0') << std::setw(2) << entry.timestamp.wHour << L":";
    line << std::setfill(L'0') << std::setw(2) << entry.timestamp.wMinute << L":";
    line << std::setfill(L'0') << std::setw(2) << entry.timestamp.wSecond << L"] ";
    line << L"[" << LogLevelToText(entry.level) << L"] ";
    line << entry.message << L"\r\n";

    const int length = GetWindowTextLengthW(logEdit_);
    SendMessageW(logEdit_, EM_SETSEL, length, length);
    SendMessageW(logEdit_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(line.str().c_str()));
}

void MainWindow::UpdateStatusText(const std::wstring& status)
{
    if (statusLabel_) {
        SetWindowTextW(statusLabel_, status.c_str());
    }
}

void MainWindow::UpdateButtons()
{
    if (startButton_) {
        EnableWindow(startButton_, isRunning_ ? FALSE : TRUE);
    }
    if (stopButton_) {
        EnableWindow(stopButton_, isRunning_ ? TRUE : FALSE);
    }
}

} // namespace UI
