#pragma once
// F3 options window. Everything here runs on its own thread and never touches game objects;
// the two options that need the game (build immediately, edit hold) are applied in Client.cpp.
#include <atomic>
#include <string>
#include <Xinput.h>
#include <commctrl.h>
#include <shlobj.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "comctl32.lib")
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
    inline std::atomic<int> EditButton{ 0 };         // index into EditButtons
    inline HWND Menu = nullptr;
    inline std::atomic<bool> bEditOnRelease{ true };   // edit and reset on release
    inline std::atomic<bool> bPotato{ false };
    inline std::atomic<int> PotatoPercent{ 50 };       // 3D resolution while potato graphics is on
    inline HWND PotatoLabel = nullptr;

    inline void ShowPotatoPercent()
    {
        const std::wstring Text = L"Potato resolution: " + std::to_wstring(PotatoPercent.load()) + L"%";
        SetWindowTextW(PotatoLabel, Text.c_str());
    }

    // Buttons that can be the controller edit button when there is a hold time.
    inline constexpr WORD EditButtons[] = { XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_A,
        XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB, XINPUT_GAMEPAD_DPAD_DOWN };
    inline constexpr const wchar_t* EditButtonNames[] = { L"B", L"X", L"Y", L"A", L"L3 (left stick)", L"R3 (right stick)", L"D-pad down" };
    inline constexpr int EditButtonCount = 7;

    // Set by Client.cpp. Writes the list to the file and returns how many lines, or -1 if it failed.
    inline int (*DumpHud)(const wchar_t* Path) = nullptr;

    inline int (*DumpAim)(const wchar_t* Path) = nullptr;

    inline int (*DumpLayout)(const wchar_t* Path) = nullptr;

    inline void RunLayoutDump()
    {
        wchar_t Desktop[MAX_PATH] = L".";
        SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, Desktop);
        const std::wstring Path = std::wstring(Desktop) + L"\\FourEZeroH_layout.txt";

        const int Lines = DumpLayout ? DumpLayout(Path.c_str()) : -1;
        const std::wstring Text = Lines < 0 ? L"The list could not be written to:\n" + Path
            : L"Wrote " + std::to_wstring(Lines) + L" lines to:\n" + Path;
        MessageBoxW(Menu, Text.c_str(), L"Controller layout list", MB_OK | MB_TOPMOST);
    }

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

    // Which device the player touched last. No keyboard or mouse input is faked while it is the controller,
    // because that makes the game switch over to keyboard and mouse.
    inline std::atomic<bool> bPadActive{ false };
    inline std::atomic<ULONGLONG> LastPadInput{ 0 };
    inline std::atomic<int> Sprinting{ -1 };          // 1 yes, 0 no, -1 unknown; written by the game thread
    inline std::atomic<ULONGLONG> FireUntil{ 0 };     // build immediately on controller: a short RT press

    // The game's XInputGetState, once hooked.
    using FGetPad = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    inline FGetPad GetPadOG = nullptr;

    // The real pad, without the Builder Pro filtering.
    inline bool ReadPad(XINPUT_STATE& Pad)
    {
        return (GetPadOG ? GetPadOG(0, &Pad) : XInputGetState(0, &Pad)) == ERROR_SUCCESS;
    }

    // Keeps a control away from the game while we own it, and until it is let go afterwards,
    // so a trigger still held when build mode ends does not fire the weapon.
    inline bool Hide(bool bOwn, bool bPressed, bool& bLatched)
    {
        const bool bHide = bOwn || (bLatched && bPressed);
        bLatched = bHide && bPressed;
        return bHide;
    }

    inline bool GameIsForegroundNow()
    {
        DWORD Pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &Pid);
        return Pid == GetCurrentProcessId();
    }

    // Our controller layout: the game never sees the controls that we act on ourselves.
    inline DWORD WINAPI GetPadHook(DWORD User, XINPUT_STATE* Pad)
    {
        const DWORD Result = GetPadOG(User, Pad);
        if (Result != ERROR_SUCCESS || !Pad || User != 0)
            return Result;

        auto& Game = Pad->Gamepad;

        // Controller auto run: hold L3, and press it again if the sprint has dropped.
        const bool bRun = (bAutoRun || bSprintByDefault) && bPadActive && Game.sThumbLY > 24000 &&
                          Game.bLeftTrigger < 30 && Game.bRightTrigger < 30 && GameIsForegroundNow();
        static bool bLT = false, bRT = false, bLB = false, bRB = false, bEdit = false, bDL = false;
        const bool bBuild = bBuilderPro && bInBuild;

        // While building, LT never switches material.
        if (Hide(bInBuild, Game.bLeftTrigger > 0, bLT)) Game.bLeftTrigger = 0;
        if (Hide(bBuild, Game.bRightTrigger > 0, bRT)) Game.bRightTrigger = 0;
        if (Hide(bBuild, (Game.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0, bLB)) Game.wButtons &= ~XINPUT_GAMEPAD_LEFT_SHOULDER;
        if (Hide(bBuild, (Game.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0, bRB)) Game.wButtons &= ~XINPUT_GAMEPAD_RIGHT_SHOULDER;

        // D-pad left switches material instead: the game is told LT was pressed.
        // Builder Pro does its own switching in BuildExtrasTick.
        const bool bLeft = (Game.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0;
        if (!bBuilderPro && Hide(bInBuild, bLeft, bDL))
        {
            Game.wButtons &= ~XINPUT_GAMEPAD_DPAD_LEFT;
            if (bInBuild && bLeft)
                Game.bLeftTrigger = 255;
        }

        const WORD Edit = EditButtons[EditButton];
        if (Hide(bOwnEdit, (Game.wButtons & Edit) != 0, bEdit)) Game.wButtons &= ~Edit;

        if (GetTickCount64() < TapUntil)
            Game.wButtons |= TapButton;

        if (bRun && !(Sprinting == 0 && GetTickCount64() % 600 < 100))
            Game.wButtons |= XINPUT_GAMEPAD_LEFT_THUMB;
        if (GetTickCount64() < FireUntil)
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
        if (auto Target = (void*)GetProcAddress(Module, "XInputGetState"))
            Hooking::Hook(Target, (void*)GetPadHook, GetPadOG);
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
        const int Button = Read(L"EditButton");
        EditButton = (Button >= 0 && Button < EditButtonCount) ? Button : 0;
        bEditOnRelease = GetPrivateProfileIntW(L"Options", L"EditOnRelease", 1, Path.c_str()) != 0;
        bPotato = Read(L"Potato") != 0;
        const int Percent = (int)GetPrivateProfileIntW(L"Options", L"PotatoPercent", 50, Path.c_str());
        PotatoPercent = (Percent >= 25 && Percent <= 100) ? Percent : 50;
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
        Write(L"EditOnRelease", bEditOnRelease);
        Write(L"Potato", bPotato);
        Write(L"PotatoPercent", PotatoPercent);
    }

    inline void DeviceTick()
    {
        if (!GameIsForeground())
            return;

        XINPUT_STATE Pad{};
        if (ReadPad(Pad))
        {
            auto& P = Pad.Gamepad;
            auto Moved = [](SHORT Value) { return Value > 12000 || Value < -12000; };
            if (P.wButtons || P.bLeftTrigger > 30 || P.bRightTrigger > 30 ||
                Moved(P.sThumbLX) || Moved(P.sThumbLY) || Moved(P.sThumbRX) || Moved(P.sThumbRY))
            {
                bPadActive = true;
                LastPadInput = GetTickCount64();
                return;
            }
        }

        // Keep controller mode through brief neutral frames. This prevents incidental
        // keyboard state or a short pause between stick movements from stealing focus.
        if (bPadActive && GetTickCount64() - LastPadInput.load() < 1000)
            return;

        // Only real, currently-held keyboard/mouse input can select that device.
        for (int Key = 1; Key < 0xC3; Key++)
            if (GetAsyncKeyState(Key) & 0x8000)
            {
                bPadActive = false;
                return;
            }
    }

    inline void ShowMenu(bool bShow)
    {
        static HWND Game = nullptr;

        if (bShow)
        {
            Game = GetForegroundWindow();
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

    inline LRESULT CALLBACK MenuProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
    {
        if (Message == WM_CLOSE)
        {
            ShowMenu(false);
            return 0;
        }

        if (Message == WM_HSCROLL && LParam)
        {
            PotatoPercent = (int)SendMessageW((HWND)LParam, TBM_GETPOS, 0, 0);
            ShowPotatoPercent();
            Save();
            return 0;
        }

        if (Message == WM_COMMAND)
        {
            const int Id = LOWORD(WParam);
            auto Checked = [&] { return SendMessageW((HWND)LParam, BM_GETCHECK, 0, 0) == BST_CHECKED; };

            if (Id == 1) bBuildImmediately = Checked();
            else if (Id == 2) bAutoRun = Checked();
            else if (Id == 3) bSprintByDefault = Checked();
            else if (Id == 5) bBuilderPro = Checked();
            else if (Id == 6) RunHudDump();
            else if (Id == 8) RunAimDump();
            else if (Id == 10) RunLayoutDump();
            else if (Id == 9) bAutoMaterial = Checked();
            else if (Id == 11) bEditOnRelease = Checked();
            else if (Id == 12) bPotato = Checked();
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
        Class.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        Class.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
        RegisterClassW(&Class);

        Menu = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, Class.lpszClassName, L"Game Options (F3)",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 200, 200, 300, 540, nullptr, nullptr, Class.hInstance, nullptr);
        if (!Menu)
            return 0;

        auto Add = [&](const wchar_t* Type, const wchar_t* Text, DWORD Style, int Y, int Height, int Id)
        {
            HWND Child = CreateWindowExW(0, Type, Text, WS_CHILD | WS_VISIBLE | Style, 16, Y, 250, Height,
                Menu, (HMENU)(INT_PTR)Id, Class.hInstance, nullptr);
            SendMessageW(Child, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
            return Child;
        };

        auto Box = [&](const wchar_t* Text, int Y, int Id, bool bOn)
        {
            SendMessageW(Add(L"BUTTON", Text, BS_AUTOCHECKBOX, Y, 24, Id), BM_SETCHECK, bOn ? BST_CHECKED : BST_UNCHECKED, 0);
        };

        Box(L"Build immediately (builder pro)", 12, 1, bBuildImmediately);
        Box(L"Controller auto run", 40, 2, bAutoRun);
        Box(L"Sprint by default", 68, 3, bSprintByDefault);
        Box(L"Builder Pro (controller)", 96, 5, bBuilderPro);
        Box(L"Auto material change", 124, 9, bAutoMaterial);
        Add(L"STATIC", L"Edit hold time", 0, 160, 18, 0);

        Add(L"STATIC", L"Controller edit button (with hold time)", 0, 212, 18, 0);
        HWND Buttons = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 232, 200, 7);
        for (int i = 0; i < EditButtonCount; i++)
            SendMessageW(Buttons, CB_ADDSTRING, 0, (LPARAM)EditButtonNames[i]);
        SendMessageW(Buttons, CB_SETCURSEL, EditButton, 0);

        Add(L"BUTTON", L"List health/shield HUD parts", BS_PUSHBUTTON, 270, 28, 6);
        Add(L"BUTTON", L"List aim assist parts", BS_PUSHBUTTON, 306, 28, 8);
        Add(L"BUTTON", L"List controller layout parts", BS_PUSHBUTTON, 342, 28, 10);

        HWND Combo = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 180, 160, 4);
        int Selected = 0;
        for (int i = 0; i < 5; i++)
        {
            const std::wstring Text = HoldChoices[i] ? std::to_wstring(HoldChoices[i]) + L" ms" : std::wstring(L"Off (instant)");
            SendMessageW(Combo, CB_ADDSTRING, 0, (LPARAM)Text.c_str());
            if (HoldChoices[i] == EditHoldMs)
                Selected = i;
        }
        SendMessageW(Combo, CB_SETCURSEL, Selected, 0);

        Box(L"Edit and reset on release", 378, 11, bEditOnRelease);
        Box(L"Potato graphics", 406, 12, bPotato);
        PotatoLabel = Add(L"STATIC", L"", 0, 436, 18, 0);
        ShowPotatoPercent();

        INITCOMMONCONTROLSEX Controls{ sizeof(Controls), ICC_BAR_CLASSES };
        InitCommonControlsEx(&Controls);
        HWND Slider = Add(TRACKBAR_CLASSW, L"", TBS_HORZ, 456, 30, 13);
        SendMessageW(Slider, TBM_SETRANGE, TRUE, MAKELPARAM(25, 100));
        SendMessageW(Slider, TBM_SETPOS, TRUE, PotatoPercent.load());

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

            HookPad();
            DeviceTick();

            Sleep(16);
        }
    }
}
