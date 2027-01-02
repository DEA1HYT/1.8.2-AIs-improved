#pragma once
// Writes what happened before the game closed to %LOCALAPPDATA%\FourEZeroH\client-crash.log
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>
#include <cstdarg>

#pragma comment(lib, "dbghelp.lib")

namespace CrashLog
{
    inline wchar_t LogPath[MAX_PATH] = {};
    inline wchar_t DumpPath[MAX_PATH] = {};
    inline volatile LONG Faults = 0;
    inline volatile LONG Dumped = 0;
    inline volatile LONG Exits = 0;

    // Opens and closes every time, so that nothing is lost when the game dies.
    inline void Write(const char* Format, ...)
    {
        if (!LogPath[0])
            return;

        SYSTEMTIME Now;
        GetLocalTime(&Now);
        char Line[700];
        int Length = snprintf(Line, sizeof(Line), "[%02d:%02d:%02d.%03d] [thread %lu] ",
            Now.wHour, Now.wMinute, Now.wSecond, Now.wMilliseconds, GetCurrentThreadId());

        va_list Args;
        va_start(Args, Format);
        Length += vsnprintf(Line + Length, sizeof(Line) - Length - 2, Format, Args);
        va_end(Args);
        if (Length > (int)sizeof(Line) - 3)
            Length = (int)sizeof(Line) - 3;
        Line[Length++] = '\r';
        Line[Length++] = '\n';

        HANDLE File = CreateFileW(LogPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (File == INVALID_HANDLE_VALUE)
            return;
        DWORD Written = 0;
        WriteFile(File, Line, (DWORD)Length, &Written, nullptr);
        CloseHandle(File);
    }

    // An address as "file.dll+0x1234", which stays meaningful between runs.
    inline void WriteAddress(const char* Label, DWORD64 Address)
    {
        HMODULE Module = nullptr;
        char Name[MAX_PATH] = "unknown";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCSTR)Address, &Module) && Module)
            GetModuleFileNameA(Module, Name, MAX_PATH);

        const char* Short = Name;
        for (const char* c = Name; *c; c++)
            if (*c == '\\')
                Short = c + 1;

        Write("    %s %s+0x%llX", Label, Short, (unsigned long long)(Module ? Address - (DWORD64)Module : Address));
    }

    inline void WriteStack(CONTEXT Context)
    {
        for (int i = 0; i < 40 && Context.Rip; i++)
        {
            WriteAddress("at", Context.Rip);

            DWORD64 Base = 0;
            auto Function = RtlLookupFunctionEntry(Context.Rip, &Base, nullptr);
            if (Function)
            {
                void* Handler = nullptr;
                DWORD64 Frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, Base, Context.Rip, Function, &Context, &Handler, &Frame, nullptr);
            }
            else
            {
                SIZE_T Read = 0;
                DWORD64 Return = 0;
                if (!ReadProcessMemory(GetCurrentProcess(), (void*)Context.Rsp, &Return, sizeof(Return), &Read))
                    break;
                Context.Rip = Return;
                Context.Rsp += 8;
            }
        }
    }

    inline void WriteDump(EXCEPTION_POINTERS* Info)
    {
        HANDLE File = CreateFileW(DumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (File == INVALID_HANDLE_VALUE)
            return;
        MINIDUMP_EXCEPTION_INFORMATION Exception{ GetCurrentThreadId(), Info, FALSE };
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), File, MiniDumpNormal, &Exception, nullptr, nullptr);
        CloseHandle(File);
    }

    // Sees every serious fault first, including ones the game or this DLL then recovers from.
    inline LONG CALLBACK OnException(EXCEPTION_POINTERS* Info)
    {
        const DWORD Code = Info->ExceptionRecord->ExceptionCode;
        if (Code != EXCEPTION_ACCESS_VIOLATION && Code != EXCEPTION_STACK_OVERFLOW &&
            Code != EXCEPTION_ILLEGAL_INSTRUCTION && Code != EXCEPTION_PRIV_INSTRUCTION &&
            Code != EXCEPTION_INT_DIVIDE_BY_ZERO && Code != EXCEPTION_IN_PAGE_ERROR &&
            Code != 0xC0000374 /* damaged heap */ && Code != 0xC0000409 /* fail fast */)
            return EXCEPTION_CONTINUE_SEARCH;

        static thread_local bool bInside = false;
        if (bInside || InterlockedIncrement(&Faults) > 30)
            return EXCEPTION_CONTINUE_SEARCH;
        bInside = true;

        Write("FAULT 0x%08lX (the last one before the log ends is the likely crash)", Code);
        if (Code == EXCEPTION_ACCESS_VIOLATION && Info->ExceptionRecord->NumberParameters >= 2)
            Write("    %s address 0x%llX", Info->ExceptionRecord->ExceptionInformation[0] == 1 ? "writing" :
                Info->ExceptionRecord->ExceptionInformation[0] == 8 ? "running" : "reading",
                (unsigned long long)Info->ExceptionRecord->ExceptionInformation[1]);
        WriteAddress("in", (DWORD64)Info->ExceptionRecord->ExceptionAddress);

        if (Code != EXCEPTION_STACK_OVERFLOW)
        {
            WriteStack(*Info->ContextRecord);
            if (InterlockedExchange(&Dumped, 1) == 0)
                WriteDump(Info);
        }

        bInside = false;
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // Every way of closing the process ends here, including ExitProcess, which raises no fault.
    using FTerminate = LONG(NTAPI*)(HANDLE, LONG);
    inline FTerminate TerminateOG = nullptr;

    inline LONG NTAPI TerminateHook(HANDLE Process, LONG Status)
    {
        if ((!Process || Process == GetCurrentProcess() || GetProcessId(Process) == GetCurrentProcessId()) &&
            InterlockedIncrement(&Exits) <= 2)
        {
            Write("THE GAME IS CLOSING ITSELF, exit code 0x%08lX. Called from:", (unsigned long)Status);
            CONTEXT Context{};
            RtlCaptureContext(&Context);
            WriteStack(Context);
        }
        return TerminateOG(Process, Status);
    }

    inline void Start()
    {
        wchar_t Folder[MAX_PATH] = {};
        const DWORD Length = GetEnvironmentVariableW(L"LOCALAPPDATA", Folder, MAX_PATH);
        if (!Length || Length >= MAX_PATH - 40)
            return;

        wcscat_s(Folder, L"\\FourEZeroH");
        CreateDirectoryW(Folder, nullptr);
        swprintf_s(DumpPath, L"%s\\client-crash.dmp", Folder);
        swprintf_s(LogPath, L"%s\\client-crash.log", Folder);

        // Keep one older log, so that it never grows without end.
        WIN32_FILE_ATTRIBUTE_DATA Data{};
        if (GetFileAttributesExW(LogPath, GetFileExInfoStandard, &Data) && Data.nFileSizeLow > 512 * 1024)
        {
            wchar_t Old[MAX_PATH];
            swprintf_s(Old, L"%s\\client-crash.old.log", Folder);
            MoveFileExW(LogPath, Old, MOVEFILE_REPLACE_EXISTING);
        }

        Write("======== game started, client DLL built " __DATE__ " " __TIME__ " ========");
        WriteAddress("client DLL code at", (DWORD64)&OnException);
        AddVectoredExceptionHandler(1, OnException);
    }
}
