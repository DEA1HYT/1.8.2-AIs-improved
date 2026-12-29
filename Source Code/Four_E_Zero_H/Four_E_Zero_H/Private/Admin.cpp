#include "pch.h"
#include "../Public/Admin.h"
#include "../Public/BotAI.h"
#include "../Public/Configuration.h"
#include "../../Engine/Public/NetDriver.h"
#include "../../FortniteGame/Public/FortGameMode.h"
#include "../../FortniteGame/Public/FortGameStateAthena.h"
#include "../../FortniteGame/Public/FortPlayerStateAthena.h"
#include "../../FortniteGame/Public/FortPlayerControllerAthena.h"
#include "../../FortniteGame/Public/FortPlayerPawnAthena.h"
#include "../../FortniteGame/Public/FortInventory.h"
#include <mutex>
#include <thread>

namespace
{
    std::mutex Lock;
    std::vector<std::function<void()>> Queue;
    Admin::FSnapshot Latest;
    std::atomic<bool> bRestarting = false;

    void Say(const std::string& Message)
    {
        std::lock_guard<std::mutex> Guard(Lock);
        Latest.LastMessage = Message;
    }

    AFortGameMode* GetGameMode()
    {
        auto World = UWorld::GetWorld();
        return World ? (AFortGameMode*)World->AuthorityGameMode : nullptr;
    }

    // A GUI click can be stale, so only act on a controller that is still in the match.
    AFortPlayerControllerAthena* Find(void* Controller)
    {
        auto GameMode = GetGameMode();
        if (!GameMode || !GameMode->HasAlivePlayers())
            return nullptr;

        for (int i = 0; i < GameMode->AlivePlayers.Num(); i++)
            if ((void*)GameMode->AlivePlayers[i] == Controller)
                return (AFortPlayerControllerAthena*)Controller;

        return nullptr;
    }

    // Runs Work on the game thread, only if the player is still there and has a pawn.
    template <typename F>
    void WithPlayer(void* Controller, F Work)
    {
        Admin::RunOnGameThread([Controller, Work]()
        {
            auto PC = Find(Controller);
            if (PC && PC->MyFortPawn)
                Work(PC, PC->MyFortPawn);
        });
    }

    FVector InFrontOf(AFortPlayerPawnAthena* Pawn, float Distance, float Up)
    {
        auto Forward = Pawn->GetActorForwardVector();
        Forward.Z = 0.f;
        Forward.Normalize();

        auto Location = Pawn->K2_GetActorLocation() + Forward * Distance;
        Location.Z += Up;
        return Location;
    }

    // Starts another copy of the game, loads this DLL into it, and reports whether that worked.
    bool LaunchCopy()
    {
        HMODULE Self = nullptr;
        wchar_t DllPath[MAX_PATH]{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCWSTR)&Say, &Self)
            || !GetModuleFileNameW(Self, DllPath, MAX_PATH))
            return false;

        std::wstring CommandLine = GetCommandLineW();
        STARTUPINFOW Startup{};
        Startup.cb = sizeof(Startup);
        PROCESS_INFORMATION Process{};
        if (!CreateProcessW(nullptr, CommandLine.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &Startup, &Process))
            return false;

        Sleep(30000); // let the new game load before injecting

        bool bLoaded = false;
        const SIZE_T Bytes = (wcslen(DllPath) + 1) * sizeof(wchar_t);
        void* Remote = VirtualAllocEx(Process.hProcess, nullptr, Bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (Remote && WriteProcessMemory(Process.hProcess, Remote, DllPath, Bytes, nullptr))
        {
            auto LoadFn = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
            if (HANDLE Thread = CreateRemoteThread(Process.hProcess, nullptr, 0, LoadFn, Remote, 0, nullptr))
            {
                bLoaded = true;
                CloseHandle(Thread);
            }
        }

        if (!bLoaded)
            TerminateProcess(Process.hProcess, 0);

        CloseHandle(Process.hThread);
        CloseHandle(Process.hProcess);
        return bLoaded;
    }
}

namespace Admin
{
    void RunOnGameThread(std::function<void()> Work)
    {
        std::lock_guard<std::mutex> Guard(Lock);
        Queue.push_back(std::move(Work));
    }

    FSnapshot GetSnapshot()
    {
        std::lock_guard<std::mutex> Guard(Lock);
        return Latest;
    }

    void SpawnChest(void* Controller)
    {
        WithPlayer(Controller, [](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            auto Class = FindObject<UClass>(L"/Game/Building/ActorBlueprints/Containers/Tiered_Chest_6_Parent.Tiered_Chest_6_Parent_C");
            if (!Class)
                return Say("Chest class not found");

            UWorld::SpawnActor(Class, InFrontOf(Pawn, 300.f, 0.f));
            Say("Spawned a chest");
        });
    }

    void SpawnSupplyDrop(void* Controller, float Height)
    {
        WithPlayer(Controller, [Height](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            auto GameState = (AFortGameStateAthena*)UWorld::GetWorld()->GameState;
            if (!GameState || !GameState->HasMapInfo() || !GameState->MapInfo)
                return Say("No map info yet");

            auto MapInfo = GameState->MapInfo;
            const UClass* Class = nullptr;
            if (MapInfo->HasSupplyDropInfoList())
            {
                if (MapInfo->SupplyDropInfoList.Num() > 0)
                    Class = MapInfo->SupplyDropInfoList[0]->SupplyDropClass.Get();
            }
            else if (MapInfo->HasSupplyDropClass())
                Class = MapInfo->SupplyDropClass.Get();

            if (!Class)
                return Say("Supply drop class not found");

            UWorld::SpawnActor(Class, InFrontOf(Pawn, 400.f, Height));
            Say("Sent a supply drop");
        });
    }

    void Heal(void* Controller)
    {
        SetVitals(Controller, 100.f, 100.f);
    }

    void God(void* Controller, bool bOn)
    {
        WithPlayer(Controller, [bOn](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            if (!Pawn->HealthSet)
                return;

            auto& Health = Pawn->HealthSet->Health;
            Health.Minimum = bOn ? 100.f : 0.f;
            Pawn->HealthSet->OnRep_Health(Health);
            Say(bOn ? "God mode on" : "God mode off");
        });
    }

    void SetVitals(void* Controller, float Health, float Shield)
    {
        WithPlayer(Controller, [Health, Shield](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            // Game calls need writable values, and lambda captures are const.
            float NewHealth = Health;
            float NewShield = Shield;
            Pawn->SetHealth(NewHealth);
            Pawn->SetShield(NewShield);
            Say("Set health and shield");
        });
    }

    void Give(void* Controller, std::string Item, int Count)
    {
        WithPlayer(Controller, [Item, Count](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            auto Definition = FindObject<UFortItemDefinition>(UEAllocatedWString(Item.begin(), Item.end()));
            if (!Definition)
                Definition = TUObjectArray::FindObject<UFortItemDefinition>(Item.c_str());
            if (!Definition)
                return Say("Item not found: " + Item);

            auto Location = InFrontOf(Pawn, 100.f, 50.f);
            auto Pickup = AFortInventory::SpawnPickup(Location, Definition, Count, -1, EFortPickupSourceTypeFlag::GetOther(), EFortPickupSpawnSource::GetUnset(), Pawn);
            if (!Pickup)
                return Say("Could not spawn " + Item);

            Pawn->ServerHandlePickup(Pickup, Pickup->PickupLocationData.FlyTime, FVector(), true);
            Say("Gave " + Item);
        });
    }

    void TeleportTo(void* Controller, void* Destination)
    {
        WithPlayer(Controller, [Destination](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            auto Target = Find(Destination);
            if (!Target || !Target->MyFortPawn)
                return;

            auto Location = InFrontOf(Target->MyFortPawn, 200.f, 50.f);
            Pawn->K2_TeleportTo(Location, Pawn->K2_GetActorRotation(), false, true);
            Say("Teleported");
        });
    }

    void Launch(void* Controller)
    {
        WithPlayer(Controller, [](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            Pawn->LaunchCharacterJump(FVector(0.f, 0.f, 6000.f), false, nullptr, true);
            Say("Launched");
        });
    }

    void Rename(void* Controller, std::string Name)
    {
        WithPlayer(Controller, [Name](AFortPlayerControllerAthena* PC, AFortPlayerPawnAthena*)
        {
            std::wstring Wide(Name.begin(), Name.end());
            PC->ServerChangeName(FString(Wide.c_str()));
            Say("Renamed to " + Name);
        });
    }

    void Restart()
    {
        if (bRestarting.exchange(true))
            return;

        Say("Restarting, this takes about 30 seconds...");
        std::thread([]()
        {
            if (LaunchCopy())
                TerminateProcess(GetCurrentProcess(), 0);

            bRestarting = false;
            Say("Restart failed, so this server is still running");
        }).detach();
    }

    void GameThreadTick()
    {
        std::vector<std::function<void()>> Work;
        {
            std::lock_guard<std::mutex> Guard(Lock);
            Work.swap(Queue);
        }
        for (auto& Job : Work)
            Job();

        static ULONGLONG NextRefresh = 0;
        const ULONGLONG Now = GetTickCount64();
        if (Now < NextRefresh)
            return;
        NextRefresh = Now + 500;

        auto World = UWorld::GetWorld();
        auto GameMode = GetGameMode();
        if (!World || !GameMode || !GameMode->HasAlivePlayers())
            return;

        // Bullet spread is worked out on each player's own game, so tell their client DLL the setting.
        static ULONGLONG NextSpreadNote = 0;
        const bool bSendSpread = Now >= NextSpreadNote;
        if (bSendSpread)
            NextSpreadNote = Now + 3000;

        std::vector<FPlayer> Players;
        for (int i = 0; i < GameMode->AlivePlayers.Num(); i++)
        {
            auto PC = (AFortPlayerControllerAthena*)GameMode->AlivePlayers[i];
            if (!PC || !PC->PlayerState || (PC->PlayerState->HasbIsABot() && PC->PlayerState->bIsABot))
                continue;

            if (bSendSpread)
            {
                float LifeTime = 1.f;
                PC->ClientMessage(FString(FConfiguration::bSniperNoSpread ? L"E0H_NOSPREAD 1" : L"E0H_NOSPREAD 0"), FName(), LifeTime);
                PC->ClientMessage(FString(FConfiguration::bGunsLessAccurate ? L"E0H_WIDESPREAD 1" : L"E0H_WIDESPREAD 0"), FName(), LifeTime);
            }

            Players.push_back({ PC, BotAI::DisplayName(PC->PlayerState), (int)PC->PlayerState->TeamIndex, PC->MyFortPawn != nullptr });
        }

        {
            std::lock_guard<std::mutex> Guard(Lock);
            Latest.Players = std::move(Players);
        }

        // Auto restart: someone joined, and everyone has now been gone for 10 seconds.
        static bool bHadPlayers = false;
        static ULONGLONG EmptySince = 0;
        auto Driver = (UNetDriver*)World->NetDriver;
        if (!Driver)
            return;

        if (Driver->ClientConnections.Num() > 0)
        {
            bHadPlayers = true;
            EmptySince = 0;
        }
        else if (bHadPlayers && bAutoRestart)
        {
            if (!EmptySince)
                EmptySince = Now;
            else if (Now - EmptySince > 10000)
            {
                bHadPlayers = false;
                Restart();
            }
        }
    }
}
