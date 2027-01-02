#pragma once
// F3 options window. Everything here runs on its own thread and never touches game objects;
// the two options that need the game (build immediately, edit hold) are applied in Client.cpp.
#include <atomic>
#include <string>
#include <Xinput.h>
#include <shlobj.h>
#include "DualSense.h"
#include "CrashLog.h"
#include <mutex>
#include <vector>
#include <dwmapi.h>
#include <uxtheme.h>
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "xinput9_1_0.lib")

namespace GameOptions
{
    inline std::atomic<bool> bBuildImmediately{ false };
    inline std::atomic<bool> bAutoRun{ false };
    inline std::atomic<bool> bSprintByDefault{ false };
    inline std::atomic<int> EditHoldMs{ 0 };
    inline std::atomic<bool> bBuilderPro{ false };
    inline std::atomic<bool> bAutoMaterial{ false };
    inline std::atomic<bool> bHud16{ true };
    inline std::atomic<bool> bTurboBuild{ false };   // also toggled by F7
    inline std::atomic<int> EditButton{ 0 };         // index into EditButtons
    inline std::atomic<int> Potato{ 0 };             // potato graphics, 0 (off) to 15 (worst)
    inline HWND Menu = nullptr;

    // Bot training. The menu thread asks, the game thread sends it to the server.
    inline std::atomic<int> TrainStyle{ 0 };         // 0 90s, 1 ramp rush, 2 skybase
    inline std::atomic<int> TrainRequest{ 0 };       // 1 start, 2 stop, 3 forget
    inline std::atomic<bool> bTraining{ false };
    inline std::mutex RateLock;
    inline std::wstring RateText;                    // a rating waiting to be sent
    inline std::atomic<int> TrainNote{ 0 };          // what the status line says

    // Buttons that can be the controller edit button when there is a hold time.
    inline constexpr WORD EditButtons[] = { XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_A,
        XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB, XINPUT_GAMEPAD_DPAD_DOWN };
    inline constexpr const wchar_t* EditButtonNames[] = { L"B", L"X", L"Y", L"A", L"L3 (left stick)", L"R3 (right stick)", L"D-pad down" };
    inline constexpr int EditButtonCount = 7;

    // Set by Client.cpp. Writes the list to the file and returns how many lines, or -1 if it failed.
    inline int (*DumpHud)(const wchar_t* Path) = nullptr;

    inline int (*DumpAim)(const wchar_t* Path) = nullptr;

    inline void RunAimDump()
    {
        wchar_t Desktop[MAX_PATH] = L".";
        SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, Desktop);
        const std::wstring Path = std::wstring(Desktop) + L"\\FourEZeroH_aim.txt";

        const int Lines = DumpAim ? DumpAim(Path.c_str()) : -1;
        const std::wstring Text = Lines < 0 ? L"The list could not be written to:\n" + Path
            : L"Wrote " + std::to_wstring(Lines) + L" lines to:\n" + Path;
        MessageBoxW(Menu, Text.c_str(), L"Aim assist list", MB_OK | MB_TOPMOST);
    }

    inline void RunHudDump()
    {
        wchar_t Desktop[MAX_PATH] = L".";
        SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, Desktop);
        const std::wstring Path = std::wstring(Desktop) + L"\\FourEZeroH_hud.txt";

        const int Lines = DumpHud ? DumpHud(Path.c_str()) : -1;
        const std::wstring Text = Lines < 0 ? L"The list could not be written to:\n" + Path
            : L"Wrote " + std::to_wstring(Lines) + L" lines to:\n" + Path;
        MessageBoxW(Menu, Text.c_str(), L"HUD list", MB_OK | MB_TOPMOST);
    }
    inline std::atomic<bool> bInBuild{ false };      // building and not editing; written by the game thread
    inline std::atomic<bool> bOwnEdit{ false };      // the edit button is handled by us; written by the game thread
    inline std::atomic<ULONGLONG> TapUntil{ 0 };     // a short edit-button press is handed back to the game
    inline std::atomic<WORD> TapButton{ 0 };

    inline std::atomic<bool> bInCombat{ false };    // Builder Pro, weapons out, no menu; written by the game thread

    // Which device the player touched last. Any keyboard or mouse input switches the game out of
    // controller mode, so none may be sent while this is true.
    inline std::atomic<bool> bOnPad{ false };
    inline std::atomic<bool> bPadSprint{ false };          // hold L3 for the player
    inline std::atomic<bool> bPadRunning{ false };         // auto run is on: hold the left stick forward
    inline std::atomic<ULONGLONG> PadClickUntil{ 0 };      // pull the right trigger for the player

    // The game's XInputGetState, once hooked.
    using FGetPad = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    inline FGetPad GetPadOG = nullptr;

    // An Xbox pad or a DualSense, as the first player's controller. With both, the one in use wins.
    inline DWORD ReadAny(DWORD User, XINPUT_STATE* Pad)
    {
        const DWORD Result = GetPadOG ? GetPadOG(User, Pad) : XInputGetState(User, Pad);
        XINPUT_STATE Sony{};
        if (User != 0 || !Pad || !DualSense::Read(Sony))
            return Result;

        const auto& G = Sony.Gamepad;
        auto Pushed = [](SHORT Axis) { return Axis > 12000 || Axis < -12000; };
        const bool bUsed = G.wButtons || G.bLeftTrigger > 40 || G.bRightTrigger > 40 || Pushed(G.sThumbLX) ||
            Pushed(G.sThumbLY) || Pushed(G.sThumbRX) || Pushed(G.sThumbRY);
        static bool bSonyLast = false;
        if (bUsed)
            bSonyLast = true;
        else if (Result == ERROR_SUCCESS && (Pad->Gamepad.wButtons || Pad->Gamepad.bLeftTrigger > 40 || Pad->Gamepad.bRightTrigger > 40))
            bSonyLast = false;

        if (Result != ERROR_SUCCESS || bSonyLast)
        {
            *Pad = Sony;
            return ERROR_SUCCESS;
        }
        return Result;
    }

    // The real pad, without the Builder Pro filtering.
    inline bool ReadPad(XINPUT_STATE& Pad)
    {
        return ReadAny(0, &Pad) == ERROR_SUCCESS;
    }

    using FSetPad = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
    inline FSetPad SetPadOG = nullptr;

    inline DWORD WINAPI SetPadHook(DWORD User, XINPUT_VIBRATION* Motors)
    {
        const DWORD Result = SetPadOG(User, Motors);
        XINPUT_STATE Sony{};
        if (User != 0 || !Motors || !DualSense::Read(Sony))
            return Result;

        DualSense::Rumble = (WORD)((Motors->wLeftMotorSpeed & 0xFF00) | (Motors->wRightMotorSpeed >> 8));
        return ERROR_SUCCESS;
    }

    // Keeps a control away from the game while we own it, and until it is let go afterwards,
    // so a trigger still held when build mode ends does not fire the weapon.
    inline bool Hide(bool bOwn, bool bPressed, bool& bLatched)
    {
        const bool bHide = bOwn || (bLatched && bPressed);
        bLatched = bHide && bPressed;
        return bHide;
    }

    // Our controller layout: the game never sees the controls that we act on ourselves.
    inline DWORD WINAPI GetPadHook(DWORD User, XINPUT_STATE* Pad)
    {
        const DWORD Result = ReadAny(User, Pad);
        if (Result != ERROR_SUCCESS || !Pad || User != 0)
            return Result;

        auto& Game = Pad->Gamepad;
        static bool bLT = false, bRT = false, bLB = false, bRB = false, bEdit = false, bY = false, bR3 = false;
        const bool bBuild = bBuilderPro && bInBuild;
        const bool bCombat = bBuilderPro && bInCombat;
        const bool bCrouch = (Game.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;   // read before it is hidden

        if (Hide(bBuild, Game.bLeftTrigger > 0, bLT)) Game.bLeftTrigger = 0;
        if (Hide(bBuild, Game.bRightTrigger > 0, bRT)) Game.bRightTrigger = 0;
        if (Hide(bBuild || bCombat, (Game.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0, bLB)) Game.wButtons &= ~XINPUT_GAMEPAD_LEFT_SHOULDER;
        if (Hide(bBuild || bCombat, (Game.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0, bRB)) Game.wButtons &= ~XINPUT_GAMEPAD_RIGHT_SHOULDER;

        const WORD Edit = EditButtons[EditButton];
        // Builder Pro's Y goes to the pickaxe, so the game must not also cycle the build pieces with it.
        if (Hide((bBuild || bCombat) && Edit != XINPUT_GAMEPAD_Y, (Game.wButtons & XINPUT_GAMEPAD_Y) != 0, bY)) Game.wButtons &= ~XINPUT_GAMEPAD_Y;
        if (Hide(bOwnEdit, (Game.wButtons & Edit) != 0, bEdit)) Game.wButtons &= ~Edit;

        // Crouch is on R3, as in modern Builder Pro. The game's own crouch button is LB, so send it that.
        if (Hide(bCombat && Edit != XINPUT_GAMEPAD_RIGHT_THUMB, bCrouch, bR3))
        {
            Game.wButtons &= ~XINPUT_GAMEPAD_RIGHT_THUMB;
            if (bCrouch)
                Game.wButtons |= XINPUT_GAMEPAD_LEFT_SHOULDER;
        }

        if (GetTickCount64() < TapUntil)
            Game.wButtons |= TapButton;

        if (bPadRunning && bOnPad)
            Game.sThumbLY = 32767;   // left and right are still the player's, for steering

        if (bPadSprint && bOnPad)
            Game.wButtons |= XINPUT_GAMEPAD_LEFT_THUMB;

        if (GetTickCount64() < PadClickUntil)
            Game.bRightTrigger = 255;

        return Result;
    }

    inline void HookPad()
    {
        static bool bDone = false;
        if (bDone)
            return;

        HMODULE Module = GetModuleHandleW(L"XINPUT1_3.dll");
        if (!Module)
            Module = GetModuleHandleW(L"XINPUT1_4.dll");
        if (!Module)
            return;   // not loaded yet, try again later

        bDone = true;
        CrashLog::Write("step: hooking XInputGetState");
        if (auto Target = (void*)GetProcAddress(Module, "XInputGetState"))
            Hooking::Hook(Target, (void*)GetPadHook, GetPadOG);
        CrashLog::Write("step: hooking XInputSetState");
        if (auto Target = (void*)GetProcAddress(Module, "XInputSetState"))
            Hooking::Hook(Target, (void*)SetPadHook, SetPadOG);

        CrashLog::Write("step: starting DualSense support");
        DualSense::Start();
        CrashLog::Write("step: controller setup done");
    }

    inline constexpr int HoldChoices[] = { 0, 100, 200, 300, 500 };

    inline bool GameIsForeground()
    {
        HWND Window = GetForegroundWindow();
        DWORD Pid = 0;
        GetWindowThreadProcessId(Window, &Pid);
        char ClassName[64] = {};
        GetClassNameA(Window, ClassName, sizeof(ClassName));
        return Pid == GetCurrentProcessId() && strcmp(ClassName, "UnrealWindow") == 0;
    }

    inline std::wstring SettingsPath()
    {
        wchar_t Folder[MAX_PATH] = L".";
        GetEnvironmentVariableW(L"LOCALAPPDATA", Folder, MAX_PATH);
        return std::wstring(Folder) + L"\\FourEZeroH_options.ini";
    }

    inline void Load()
    {
        const std::wstring Path = SettingsPath();
        auto Read = [&](const wchar_t* Key) { return (int)GetPrivateProfileIntW(L"Options", Key, 0, Path.c_str()); };
        bBuildImmediately = Read(L"BuildImmediately") != 0;
        bAutoRun = Read(L"AutoRun") != 0;
        bSprintByDefault = Read(L"SprintByDefault") != 0;
        EditHoldMs = Read(L"EditHoldMs");
        bBuilderPro = Read(L"BuilderPro") != 0;
        bAutoMaterial = Read(L"AutoMaterial") != 0;
        bHud16 = GetPrivateProfileIntW(L"Options", L"Hud16", 1, Path.c_str()) != 0;
        bTurboBuild = Read(L"TurboBuild") != 0;
        const int PotatoPick = Read(L"Potato");
        Potato = (PotatoPick >= 0 && PotatoPick <= 15) ? PotatoPick : 0;
        const int Button = Read(L"EditButton");
        EditButton = (Button >= 0 && Button < EditButtonCount) ? Button : 0;
    }

    inline void Save()
    {
        const std::wstring Path = SettingsPath();
        auto Write = [&](const wchar_t* Key, int Value)
        {
            WritePrivateProfileStringW(L"Options", Key, std::to_wstring(Value).c_str(), Path.c_str());
        };
        Write(L"BuildImmediately", bBuildImmediately);
        Write(L"AutoRun", bAutoRun);
        Write(L"SprintByDefault", bSprintByDefault);
        Write(L"EditHoldMs", EditHoldMs);
        Write(L"BuilderPro", bBuilderPro);
        Write(L"EditButton", EditButton);
        Write(L"AutoMaterial", bAutoMaterial);
        Write(L"Hud16", bHud16);
        Write(L"TurboBuild", bTurboBuild);
        Write(L"Potato", Potato);
    }

    // Stick drift stays under these, so a resting controller does not count as being used.
    inline bool PadTouched(const XINPUT_GAMEPAD& Pad)
    {
        auto Pushed = [](SHORT Axis) { return Axis > 12000 || Axis < -12000; };
        return Pad.wButtons || Pad.bLeftTrigger > 40 || Pad.bRightTrigger > 40 || Pushed(Pad.sThumbLX) ||
            Pushed(Pad.sThumbLY) || Pushed(Pad.sThumbRX) || Pushed(Pad.sThumbRY);
    }

    inline bool KeyboardOrMouseTouched()
    {
        for (const int Key : std::initializer_list<int>{ 'W', 'A', 'S', 'D', 'Q', 'E', 'F', 'G', 'R', 'Z', 'X', 'C', 'V', '1', '2', '3', '4', '5',
                         VK_SPACE, VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_TAB, VK_CONTROL, 'B', 'I', 'M', 'T' })
            if (GetAsyncKeyState(Key) & 0x8000)
                return true;
        return false;
    }

    // Sprinting: a keyboard player gets Left Shift held, a controller player gets L3 held.
    inline void SprintTick()
    {
        static bool bHolding = false;
        bool bWantKey = false, bWantPad = false;

        if (GameIsForeground())
        {
            XINPUT_STATE Pad{};
            const bool bPad = ReadPad(Pad);

            if (bPad && PadTouched(Pad.Gamepad))
                bOnPad = true;
            else if (KeyboardOrMouseTouched())
                bOnPad = false;

            if (!bOnPad && bSprintByDefault && (GetAsyncKeyState('W') & 0x8000))
                bWantKey = true;

            // Auto run: click L3 with the stick forward and let go of the stick. It stops on another L3 click,
            // on pulling the stick back, or on Start or Back.
            static bool bWasL3 = false;
            const bool bL3 = bPad && (Pad.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) != 0;

            if (bL3 && !bWasL3)
            {
                if (bPadRunning)
                    bPadRunning = false;
                else if (bAutoRun && Pad.Gamepad.sThumbLY > 16000)
                    bPadRunning = true;
            }
            bWasL3 = bL3;

            if (!bAutoRun || !bOnPad || !bPad || Pad.Gamepad.sThumbLY < -16000 ||
                (Pad.Gamepad.wButtons & (XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_BACK)))
                bPadRunning = false;

            // Let go while aiming or firing, so that L3 is pressed again afterwards.
            if (bPadRunning && Pad.Gamepad.bLeftTrigger <= 40 && Pad.Gamepad.bRightTrigger <= 40)
                bWantPad = true;
        }
        else
            bPadRunning = false;   // tabbed out

        bPadSprint = bWantPad;

        if (bWantKey == bHolding)
            return;

        // Releasing Shift is a keyboard event, which flips the game out of controller mode. Wait until no pad
        // button is down, so that a press such as pick up is not swallowed by the switch.
        if (!bWantKey && bOnPad)
        {
            XINPUT_STATE Held{};
            if (ReadPad(Held) && Held.Gamepad.wButtons)
                return;
        }

        INPUT Input{};
        Input.type = INPUT_KEYBOARD;
        Input.ki.wScan = 0x2A; // Left Shift
        Input.ki.dwFlags = KEYEVENTF_SCANCODE | (bWantKey ? 0 : KEYEVENTF_KEYUP);
        SendInput(1, &Input, sizeof(Input));
        bHolding = bWantKey;
    }

    inline void ShowMenu(bool bShow)
    {
        static HWND Game = nullptr;

        if (bShow)
        {
            Game = GetForegroundWindow();
            CheckDlgButton(Menu, 10, bTurboBuild ? BST_CHECKED : BST_UNCHECKED);   // F7 may have changed it
            ShowWindow(Menu, SW_SHOW);
            SetForegroundWindow(Menu);
            ClipCursor(nullptr);
            while (ShowCursor(TRUE) < 0) {}
        }
        else
        {
            ShowWindow(Menu, SW_HIDE);
            if (Game)
                SetForegroundWindow(Game);
        }
    }

    inline int Tab = 0;
    inline std::vector<std::pair<HWND, int>> Pages;   // control, tab it belongs to

    inline void ShowTab(int Which)
    {
        Tab = Which;
        for (auto& P : Pages)
            ShowWindow(P.first, P.second == Which ? SW_SHOW : SW_HIDE);
        InvalidateRect(Menu, nullptr, TRUE);
    }

    inline LRESULT CALLBACK MenuProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
    {
        static HBRUSH Back = CreateSolidBrush(RGB(15, 15, 15)), Frame = CreateSolidBrush(RGB(74, 74, 74));

        if (Message == WM_ERASEBKGND)
        {
            RECT R;
            GetClientRect(Window, &R);
            FillRect((HDC)WParam, &R, Back);
            return 1;
        }
        if (Message == WM_CTLCOLORSTATIC || Message == WM_CTLCOLORBTN)
        {
            SetTextColor((HDC)WParam, RGB(217, 242, 230));
            SetBkColor((HDC)WParam, RGB(15, 15, 15));
            return (LRESULT)Back;
        }
        if (Message == WM_CTLCOLOREDIT || Message == WM_CTLCOLORLISTBOX)
        {
            SetTextColor((HDC)WParam, RGB(217, 242, 230));
            SetBkColor((HDC)WParam, RGB(74, 74, 74));
            return (LRESULT)Frame;
        }
        if (Message == WM_DRAWITEM)
        {
            const auto* D = (const DRAWITEMSTRUCT*)LParam;
            const int Id = (int)D->CtlID;
            const bool bActive = (Id >= 20 && Id <= 22 && Id - 20 == Tab) || (D->itemState & ODS_SELECTED);
            HBRUSH Fill = CreateSolidBrush(bActive ? RGB(117, 117, 117) : RGB(64, 64, 64));
            FillRect(D->hDC, &D->rcItem, Back);
            HGDIOBJ Old = SelectObject(D->hDC, Fill), OldPen = SelectObject(D->hDC, GetStockObject(NULL_PEN));
            RoundRect(D->hDC, D->rcItem.left, D->rcItem.top, D->rcItem.right, D->rcItem.bottom, 9, 9);
            SelectObject(D->hDC, Old);
            SelectObject(D->hDC, OldPen);
            DeleteObject(Fill);
            wchar_t Text[64] = {};
            GetWindowTextW(D->hwndItem, Text, 64);
            SetBkMode(D->hDC, TRANSPARENT);
            SetTextColor(D->hDC, RGB(217, 242, 230));
            RECT R = D->rcItem;
            DrawTextW(D->hDC, Text, -1, &R, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            return TRUE;
        }

        if (Message == WM_CLOSE)
        {
            ShowMenu(false);
            return 0;
        }

        if (Message == WM_COMMAND)
        {
            const int Id = LOWORD(WParam);
            auto Checked = [&] { return SendMessageW((HWND)LParam, BM_GETCHECK, 0, 0) == BST_CHECKED; };

            if (Id >= 20 && Id <= 22)
            {
                ShowTab(Id - 20);
                return 0;
            }
            if (Id == 33 || Id == 34)   // rate the spectated bot
            {
                static const wchar_t* What[] = { L"last", L"push", L"strafe", L"retreat", L"crouch" };
                const int Picked = (int)SendDlgItemMessageW(Window, 31, CB_GETCURSEL, 0, 0);
                wchar_t Why[200] = {};
                GetDlgItemTextW(Window, 32, Why, 200);
                {
                    std::lock_guard<std::mutex> Lock(RateLock);
                    RateText = std::wstring(L"rate ") + (Id == 33 ? L"good " : L"bad ") + What[Picked >= 0 && Picked < 5 ? Picked : 0] + L" " + Why;
                }
                SetDlgItemTextW(Window, 32, L"");
                ShowMenu(false);
                return 0;
            }
            if (Id == 15)
            {
                const int Picked = (int)SendMessageW((HWND)LParam, CB_GETCURSEL, 0, 0);
                if (Picked >= 0 && Picked <= 2)
                    TrainStyle = Picked;
                return 0;
            }
            if (Id == 16)
            {
                const bool bStop = bTraining;
                TrainRequest = bStop ? 2 : 1;
                if (!bStop)
                    ShowMenu(false);   // straight back to the game to build
                return 0;
            }
            if (Id == 17)
            {
                if (MessageBoxW(Menu, L"Forget every saved run of the selected style?", L"Train the AI",
                        MB_YESNO | MB_TOPMOST) == IDYES)
                    TrainRequest = 3;
                return 0;
            }

            if (Id == 1) bBuildImmediately = Checked();
            else if (Id == 2) bAutoRun = Checked();
            else if (Id == 3) bSprintByDefault = Checked();
            else if (Id == 5) bBuilderPro = Checked();
            else if (Id == 6) RunHudDump();
            else if (Id == 8) RunAimDump();
            else if (Id == 9) bAutoMaterial = Checked();
            else if (Id == 10) bTurboBuild = Checked();
            else if (Id == 14) bHud16 = Checked();
            else if (Id == 13 && HIWORD(WParam) == CBN_SELCHANGE)
            {
                const int Picked = (int)SendMessageW((HWND)LParam, CB_GETCURSEL, 0, 0);
                if (Picked >= 0 && Picked <= 15)
                    Potato = Picked;
            }
            else if (Id == 7 && HIWORD(WParam) == CBN_SELCHANGE)
            {
                const auto Picked = SendMessageW((HWND)LParam, CB_GETCURSEL, 0, 0);
                if (Picked >= 0 && Picked < EditButtonCount)
                    EditButton = (int)Picked;
            }
            else if (Id == 4 && HIWORD(WParam) == CBN_SELCHANGE)
            {
                const auto Picked = SendMessageW((HWND)LParam, CB_GETCURSEL, 0, 0);
                if (Picked >= 0 && Picked < 5)
                    EditHoldMs = HoldChoices[Picked];
            }
            else
                return 0;

            Save();
            return 0;
        }

        return DefWindowProcW(Window, Message, WParam, LParam);
    }

    inline DWORD WINAPI Run(LPVOID)
    {
        Load();

        WNDCLASSW Class{};
        Class.lpfnWndProc = MenuProc;
        Class.hInstance = GetModuleHandleW(nullptr);
        Class.lpszClassName = L"FourEZeroHOptions";
        Class.hbrBackground = nullptr;   // painted in WM_ERASEBKGND
        Class.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
        RegisterClassW(&Class);

        Menu = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, Class.lpszClassName, L"4e0h Game Options (F3)",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 200, 20, 360, 520, nullptr, nullptr, Class.hInstance, nullptr);
        if (!Menu)
            return 0;
        const BOOL bDark = TRUE;
        DwmSetWindowAttribute(Menu, 20, &bDark, sizeof(bDark));

        static HFONT Font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        int Page = 0;
        auto Add = [&](const wchar_t* Type, const wchar_t* Text, DWORD Style, int Y, int Height, int Id)
        {
            if (lstrcmpW(Type, L"BUTTON") == 0 && (Style & BS_TYPEMASK) == BS_PUSHBUTTON)
                Style |= BS_OWNERDRAW;
            HWND Child = CreateWindowExW(0, Type, Text, WS_CHILD | Style, 16, Y, 312, Height,
                Menu, (HMENU)(INT_PTR)Id, Class.hInstance, nullptr);
            SetWindowTheme(Child, L"", L"");   // classic drawing, so the dark colours apply
            SendMessageW(Child, WM_SETFONT, (WPARAM)Font, TRUE);
            Pages.push_back({ Child, Page });
            return Child;
        };

        auto Box = [&](const wchar_t* Text, int Y, int Id, bool bOn)
        {
            SendMessageW(Add(L"BUTTON", Text, BS_AUTOCHECKBOX, Y, 24, Id), BM_SETCHECK, bOn ? BST_CHECKED : BST_UNCHECKED, 0);
        };

        const wchar_t* Tabs[] = { L"Main", L"Misc", L"Bots" };
        for (int i = 0; i < 3; i++)
        {
            HWND Button = Add(L"BUTTON", Tabs[i], BS_PUSHBUTTON, 10, 28, 20 + i);
            MoveWindow(Button, 16 + i * 105, 10, 101, 28, FALSE);
            Pages.pop_back();   // the tabs are on every page
            ShowWindow(Button, SW_SHOW);
        }

        // Main
        Box(L"Build immediately (builder pro)", 50, 1, bBuildImmediately);
        Box(L"Controller auto run", 78, 2, bAutoRun);
        Box(L"Sprint by default", 106, 3, bSprintByDefault);
        Box(L"Builder Pro (controller)", 134, 5, bBuilderPro);
        Box(L"Auto material change", 162, 9, bAutoMaterial);
        Box(L"Turbo building (F7)", 190, 10, bTurboBuild);
        Add(L"STATIC", L"Edit hold time", 0, 226, 18, 0);
        HWND Combo = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 246, 160, 4);
        int Selected = 0;
        for (int i = 0; i < 5; i++)
        {
            const std::wstring Text = HoldChoices[i] ? std::to_wstring(HoldChoices[i]) + L" ms" : std::wstring(L"Off (instant)");
            SendMessageW(Combo, CB_ADDSTRING, 0, (LPARAM)Text.c_str());
            if (HoldChoices[i] == EditHoldMs)
                Selected = i;
        }
        SendMessageW(Combo, CB_SETCURSEL, Selected, 0);
        Add(L"STATIC", L"Controller edit button (with hold time)", 0, 282, 18, 0);
        HWND Buttons = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 302, 200, 7);
        for (int i = 0; i < EditButtonCount; i++)
            SendMessageW(Buttons, CB_ADDSTRING, 0, (LPARAM)EditButtonNames[i]);
        SendMessageW(Buttons, CB_SETCURSEL, EditButton, 0);

        // Misc
        Page = 1;
        Add(L"STATIC", L"Potato graphics (15 = worst, fastest)", 0, 50, 18, 0);
        HWND Levels = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 70, 300, 13);
        for (int i = 0; i <= 15; i++)
        {
            const std::wstring Item = i ? L"Level " + std::to_wstring(i) : std::wstring(L"Off");
            SendMessageW(Levels, CB_ADDSTRING, 0, (LPARAM)Item.c_str());
        }
        SendMessageW(Levels, CB_SETCURSEL, Potato, 0);
        Box(L"1.6 HUD", 106, 14, bHud16);
        Add(L"BUTTON", L"List all UI on screen", BS_PUSHBUTTON, 142, 28, 6);
        Add(L"BUTTON", L"List aim assist parts", BS_PUSHBUTTON, 176, 28, 8);

        // Bots
        Page = 2;
        Add(L"STATIC", L"Train the AI on your builds", 0, 50, 18, 0);
        HWND Styles = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 70, 120, 15);
        for (const wchar_t* Style : { L"Cranking 90's", L"Ramp Rush", L"Skybase" })
            SendMessageW(Styles, CB_ADDSTRING, 0, (LPARAM)Style);
        SendMessageW(Styles, CB_SETCURSEL, TrainStyle, 0);
        HWND TrainButton = Add(L"BUTTON", L"Start training", BS_PUSHBUTTON, 102, 30, 16);
        Add(L"BUTTON", L"Forget this style", BS_PUSHBUTTON, 138, 28, 17);
        HWND TrainStatus = Add(L"STATIC", L"", 0, 174, 36, 18);

        Add(L"STATIC", L"Rate the bot you are spectating", 0, 226, 18, 0);
        HWND What = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 246, 160, 31);
        for (const wchar_t* Item : { L"Its last move", L"Pushing", L"Strafing", L"Running away", L"Crouch shooting" })
            SendMessageW(What, CB_ADDSTRING, 0, (LPARAM)Item);
        SendMessageW(What, CB_SETCURSEL, 0, 0);
        Add(L"STATIC", L"Why? (sent to the bot)", 0, 278, 18, 0);
        Add(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 298, 24, 32);
        Add(L"BUTTON", L"Good move", BS_PUSHBUTTON, 332, 30, 33);
        Add(L"BUTTON", L"Bad move", BS_PUSHBUTTON, 368, 30, 34);
        ShowTab(0);

        static const wchar_t* Notes[] = { L"Not recording.", L"Recording. Build, then press F3 and Stop.",
            L"Stopped. Open the console to see what was learned.", L"Could not send it: join a match first.",
            L"Asked the server to forget. See the console." };
        int ShownNote = -1;
        bool bShownTraining = false;

        bool bWasDown = false;
        while (true)
        {
            MSG Message;
            while (PeekMessageW(&Message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&Message);
                DispatchMessageW(&Message);
            }

            const bool bDown = (GetAsyncKeyState(VK_F3) & 0x8000) != 0;
            if (bDown && !bWasDown)
            {
                if (IsWindowVisible(Menu))
                    ShowMenu(false);
                else if (GameIsForeground())
                    ShowMenu(true);
            }
            bWasDown = bDown;

            if (ShownNote != TrainNote || bShownTraining != bTraining)
            {
                ShownNote = TrainNote;
                bShownTraining = bTraining;
                SetWindowTextW(TrainStatus, Notes[ShownNote >= 0 && ShownNote <= 4 ? ShownNote : 0]);
                SetWindowTextW(TrainButton, bShownTraining ? L"Stop training" : L"Start training");
                EnableWindow(Styles, !bShownTraining);
            }

            HookPad();
            SprintTick();
            Sleep(16);
        }
    }
}
