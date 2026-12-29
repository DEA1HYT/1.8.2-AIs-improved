#pragma once
// F8 options window. Everything here runs on its own thread and never touches game objects;
// the two options that need the game (build immediately, edit hold) are applied in Client.cpp.
#include <atomic>
#include <string>
#include <Xinput.h>
#include <shlobj.h>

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
    inline HWND Menu = nullptr;

    // Set by Client.cpp. Writes the list to the file and returns how many lines, or -1 if it failed.
    inline int (*DumpHud)(const wchar_t* Path) = nullptr;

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
    inline std::atomic<bool> bInBuild{ false };      // written by the game thread

    // The game's XInputGetState, once hooked.
    using FGetPad = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    inline FGetPad GetPadOG = nullptr;

    // The real pad, without the Builder Pro filtering.
    inline bool ReadPad(XINPUT_STATE& Pad)
    {
        return (GetPadOG ? GetPadOG(0, &Pad) : XInputGetState(0, &Pad)) == ERROR_SUCCESS;
    }

    // While building, hide the four build buttons from the game so it doesn't also act on them.
    inline DWORD WINAPI GetPadHook(DWORD User, XINPUT_STATE* Pad)
    {
        const DWORD Result = GetPadOG(User, Pad);
        if (Result == ERROR_SUCCESS && Pad && User == 0 && bBuilderPro && bInBuild)
        {
            Pad->Gamepad.bLeftTrigger = 0;
            Pad->Gamepad.bRightTrigger = 0;
            Pad->Gamepad.wButtons &= ~(XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER);
        }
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
    }

    // Sprinting is done by holding Left Shift for the player.
    inline void SprintTick()
    {
        static bool bHolding = false;
        bool bWant = false;

        if (GameIsForeground())
        {
            if (bSprintByDefault && (GetAsyncKeyState('W') & 0x8000))
                bWant = true;

            XINPUT_STATE Pad{};
            if (bAutoRun && ReadPad(Pad) && Pad.Gamepad.sThumbLY > 24000)
                bWant = true;
        }

        if (bWant == bHolding)
            return;

        INPUT Input{};
        Input.type = INPUT_KEYBOARD;
        Input.ki.wScan = 0x2A; // Left Shift
        Input.ki.dwFlags = KEYEVENTF_SCANCODE | (bWant ? 0 : KEYEVENTF_KEYUP);
        SendInput(1, &Input, sizeof(Input));
        bHolding = bWant;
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

        if (Message == WM_COMMAND)
        {
            const int Id = LOWORD(WParam);
            auto Checked = [&] { return SendMessageW((HWND)LParam, BM_GETCHECK, 0, 0) == BST_CHECKED; };

            if (Id == 1) bBuildImmediately = Checked();
            else if (Id == 2) bAutoRun = Checked();
            else if (Id == 3) bSprintByDefault = Checked();
            else if (Id == 5) bBuilderPro = Checked();
            else if (Id == 6) RunHudDump();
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

        Menu = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, Class.lpszClassName, L"Game Options (F8)",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 200, 200, 300, 300, nullptr, nullptr, Class.hInstance, nullptr);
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
        Add(L"STATIC", L"Edit hold time", 0, 132, 18, 0);

        Add(L"BUTTON", L"List health/shield HUD parts", BS_PUSHBUTTON, 190, 28, 6);

        HWND Combo = Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 152, 160, 4);
        int Selected = 0;
        for (int i = 0; i < 5; i++)
        {
            const std::wstring Text = HoldChoices[i] ? std::to_wstring(HoldChoices[i]) + L" ms" : std::wstring(L"Off (instant)");
            SendMessageW(Combo, CB_ADDSTRING, 0, (LPARAM)Text.c_str());
            if (HoldChoices[i] == EditHoldMs)
                Selected = i;
        }
        SendMessageW(Combo, CB_SETCURSEL, Selected, 0);

        bool bWasDown = false;
        while (true)
        {
            MSG Message;
            while (PeekMessageW(&Message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&Message);
                DispatchMessageW(&Message);
            }

            const bool bDown = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
            if (bDown && !bWasDown)
            {
                if (IsWindowVisible(Menu))
                    ShowMenu(false);
                else if (GameIsForeground())
                    ShowMenu(true);
            }
            bWasDown = bDown;

            HookPad();
            SprintTick();
            Sleep(16);
        }
    }
}
