#pragma once
// DualSense (PS5) support. The game only understands XInput, so this reads the controller itself
// and hands it to the game as an Xbox controller. Works over USB and Bluetooth, with rumble.
#include <windows.h>
#include <Xinput.h>
#include <setupapi.h>
extern "C"
{
#include <hidsdi.h>
}
#include <dbt.h>
#include <atomic>
#include <thread>
#include <vector>
#include <cstring>
#include "CrashLog.h"

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

namespace DualSense
{
    struct FGuard
    {
        SRWLOCK& Held;
        FGuard(SRWLOCK& L) : Held(L) { AcquireSRWLockExclusive(&Held); }
        ~FGuard() { ReleaseSRWLockExclusive(&Held); }
    };

    inline SRWLOCK Lock = SRWLOCK_INIT;   // not std::mutex: it crashes with an older MSVCP140.dll
    inline XINPUT_STATE State{};             // guarded by Lock
    inline bool bConnected = false;          // guarded by Lock
    inline std::atomic<WORD> Rumble{ 0 };    // big motor in the high byte, small in the low

    inline bool Read(XINPUT_STATE& Out)
    {
        FGuard Guard(Lock);
        if (bConnected)
            Out = State;
        return bConnected;
    }

    // Turns one input report into Xbox controls. Length tells USB (64) from Bluetooth (78).
    inline bool Parse(const BYTE* Report, DWORD Length, XINPUT_GAMEPAD& Pad)
    {
        const bool bBluetooth = Length >= 78;
        const BYTE *Sticks, *Buttons, *Triggers;

        if (!bBluetooth && Report[0] == 0x01)       // USB
        {
            Sticks = Report + 1;
            Triggers = Report + 5;
            Buttons = Report + 8;
        }
        else if (bBluetooth && Report[0] == 0x31)   // Bluetooth, full report
        {
            Sticks = Report + 2;
            Triggers = Report + 6;
            Buttons = Report + 9;
        }
        else if (bBluetooth && Report[0] == 0x01)   // Bluetooth, short report
        {
            Sticks = Report + 1;
            Buttons = Report + 5;
            Triggers = Report + 8;
        }
        else
            return false;

        auto Axis = [](int Value) { return (SHORT)(Value > 32767 ? 32767 : Value < -32768 ? -32768 : Value); };
        Pad = {};
        Pad.sThumbLX = Axis((Sticks[0] - 128) * 258);
        Pad.sThumbLY = Axis((128 - Sticks[1]) * 258);   // up is positive on Xbox
        Pad.sThumbRX = Axis((Sticks[2] - 128) * 258);
        Pad.sThumbRY = Axis((128 - Sticks[3]) * 258);
        Pad.bLeftTrigger = Triggers[0];
        Pad.bRightTrigger = Triggers[1];

        static const WORD Hat[8] = {
            XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_RIGHT,
            XINPUT_GAMEPAD_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_DPAD_DOWN,
            XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT,
            XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_UP };
        if ((Buttons[0] & 0x0F) < 8)
            Pad.wButtons |= Hat[Buttons[0] & 0x0F];

        auto Map = [&](BYTE Byte, BYTE Bit, WORD To) { if (Byte & Bit) Pad.wButtons |= To; };
        Map(Buttons[0], 0x10, XINPUT_GAMEPAD_X);               // Square
        Map(Buttons[0], 0x20, XINPUT_GAMEPAD_A);               // Cross
        Map(Buttons[0], 0x40, XINPUT_GAMEPAD_B);               // Circle
        Map(Buttons[0], 0x80, XINPUT_GAMEPAD_Y);               // Triangle
        Map(Buttons[1], 0x01, XINPUT_GAMEPAD_LEFT_SHOULDER);   // L1
        Map(Buttons[1], 0x02, XINPUT_GAMEPAD_RIGHT_SHOULDER);  // R1
        Map(Buttons[1], 0x10, XINPUT_GAMEPAD_BACK);            // Create
        Map(Buttons[1], 0x20, XINPUT_GAMEPAD_START);           // Options
        Map(Buttons[1], 0x40, XINPUT_GAMEPAD_LEFT_THUMB);      // L3
        Map(Buttons[1], 0x80, XINPUT_GAMEPAD_RIGHT_THUMB);     // R3
        Map(Buttons[2], 0x02, XINPUT_GAMEPAD_BACK);            // touchpad click
        return true;
    }

    // Opens the first DualSense or DualSense Edge found.
    inline HANDLE Open(std::vector<wchar_t>& Path, DWORD& InputLength, DWORD& OutputLength)
    {
        GUID Hid;
        HidD_GetHidGuid(&Hid);
        HDEVINFO Devices = SetupDiGetClassDevsW(&Hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (Devices == INVALID_HANDLE_VALUE)
            return INVALID_HANDLE_VALUE;

        HANDLE Found = INVALID_HANDLE_VALUE;
        SP_DEVICE_INTERFACE_DATA Interface{};
        Interface.cbSize = sizeof(Interface);

        for (DWORD i = 0; Found == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(Devices, nullptr, &Hid, i, &Interface); i++)
        {
            DWORD Needed = 0;
            SetupDiGetDeviceInterfaceDetailW(Devices, &Interface, nullptr, 0, &Needed, nullptr);
            if (!Needed)
                continue;

            std::vector<BYTE> Buffer(Needed);
            auto Detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)Buffer.data();
            Detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(Devices, &Interface, Detail, Needed, nullptr, nullptr))
                continue;

            HANDLE Device = CreateFileW(Detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (Device == INVALID_HANDLE_VALUE)
                continue;

            HIDD_ATTRIBUTES Info{};
            Info.Size = sizeof(Info);
            PHIDP_PREPARSED_DATA Parsed = nullptr;
            if (HidD_GetAttributes(Device, &Info) && Info.VendorID == 0x054C &&
                (Info.ProductID == 0x0CE6 || Info.ProductID == 0x0DF2) && HidD_GetPreparsedData(Device, &Parsed))
            {
                HIDP_CAPS Caps{};
                if (HidP_GetCaps(Parsed, &Caps) == HIDP_STATUS_SUCCESS && Caps.InputReportByteLength >= 64)
                {
                    InputLength = Caps.InputReportByteLength;
                    OutputLength = Caps.OutputReportByteLength;
                    Path.assign(Detail->DevicePath, Detail->DevicePath + wcslen(Detail->DevicePath) + 1);
                    Found = Device;
                }
                HidD_FreePreparsedData(Parsed);
            }
            if (Found != Device)
                CloseHandle(Device);
        }

        SetupDiDestroyDeviceInfoList(Devices);
        return Found;
    }

    inline void SendRumble(HANDLE Device, DWORD OutputLength, bool bBluetooth, WORD Motors, BYTE Sequence)
    {
        const DWORD Size = bBluetooth ? 78 : 48;
        std::vector<BYTE> Out(OutputLength > Size ? OutputLength : Size, 0);
        BYTE* Common;

        if (bBluetooth)
        {
            Out[0] = 0x31;
            Out[1] = (BYTE)(Sequence << 4);
            Out[2] = 0x10;
            Common = &Out[3];
        }
        else
        {
            Out[0] = 0x02;
            Common = &Out[1];
        }

        Common[0] = 0x03;                   // use the two rumble motors
        Common[2] = (BYTE)(Motors & 0xFF);  // right, small
        Common[3] = (BYTE)(Motors >> 8);    // left, big

        if (bBluetooth)
        {
            // Bluetooth reports are ignored without this checksum.
            DWORD Crc = 0xFFFFFFFF;
            auto Feed = [&](BYTE Byte)
            {
                Crc ^= Byte;
                for (int n = 0; n < 8; n++)
                    Crc = (Crc >> 1) ^ (0xEDB88320 & (0u - (Crc & 1)));
            };
            Feed(0xA2);
            for (int i = 0; i < 74; i++)
                Feed(Out[i]);
            Crc = ~Crc;
            memcpy(&Out[74], &Crc, 4);
        }

        DWORD Written = 0;
        WriteFile(Device, Out.data(), (DWORD)Out.size(), &Written, nullptr);
    }

    // The game only looks for new controllers when Windows says the devices changed, so say so.
    inline void TellGame()
    {
        EnumWindows([](HWND Window, LPARAM) -> BOOL
        {
            DWORD Pid = 0;
            GetWindowThreadProcessId(Window, &Pid);
            char Class[64] = {};
            GetClassNameA(Window, Class, sizeof(Class));
            if (Pid == GetCurrentProcessId() && strcmp(Class, "UnrealWindow") == 0)
                PostMessageW(Window, WM_DEVICECHANGE, DBT_DEVNODES_CHANGED, 0);
            return TRUE;
        }, 0);
    }

    inline void Run()
    {
        for (;; Sleep(1000))
        {
            std::vector<wchar_t> Path;
            DWORD InputLength = 0, OutputLength = 0;
            HANDLE Input = Open(Path, InputLength, OutputLength);
            if (Input == INVALID_HANDLE_VALUE)
                continue;

            // A second handle, so that sending rumble never waits behind a read.
            HANDLE Output = CreateFileW(Path.data(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr, OPEN_EXISTING, 0, nullptr);

            std::vector<BYTE> Report(InputLength);
            DWORD Got = 0;
            WORD Sent = 0;
            BYTE Sequence = 0;
            bool bTold = false;

            while (ReadFile(Input, Report.data(), InputLength, &Got, nullptr) && Got)
            {
                XINPUT_GAMEPAD Pad{};
                if (!Parse(Report.data(), InputLength, Pad))
                    continue;

                {
                    FGuard Guard(Lock);
                    if (memcmp(&State.Gamepad, &Pad, sizeof(Pad)) != 0)
                        State.dwPacketNumber++;
                    State.Gamepad = Pad;
                    bConnected = true;
                }
                if (!bTold)
                {
                    bTold = true;
                    CrashLog::Write("step: DualSense connected");
                    TellGame();
                }

                const WORD Wanted = Rumble.load();
                if (Wanted != Sent && Output != INVALID_HANDLE_VALUE)
                {
                    Sent = Wanted;
                    SendRumble(Output, OutputLength, InputLength >= 78, Wanted, Sequence++ & 0x0F);
                }
            }

            // Unplugged or switched off: let go of everything and look again.
            {
                FGuard Guard(Lock);
                bConnected = false;
                State.Gamepad = {};
            }
            Rumble = 0;
            if (Output != INVALID_HANDLE_VALUE)
                CloseHandle(Output);
            CloseHandle(Input);
            TellGame();
        }
    }

    inline void Start()
    {
        static bool bStarted = false;
        if (bStarted)
            return;
        bStarted = true;
        std::thread(Run).detach();
    }
}
