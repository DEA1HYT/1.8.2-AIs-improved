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
#include "../../FortniteGame/Public/FortKismetLibrary.h"
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace
{
    // Slurp juice: 2 every 0.5 s instead of 1 every 1 s, for the same total.
    void TuneSlurpJuice()
    {
        static std::set<const UObject*> Done;
        static ULONGLONG NextLook = 0;

        const ULONGLONG Now = GetTickCount64();
        if (Now < NextLook)
            return;
        NextLook = Now + 15000;   // the effect loads with the item, so keep looking

        auto Scalable = FindStruct("ScalableFloat");
        auto Modifier = FindStruct("GameplayModifierInfo");
        auto Magnitude = FindStruct("GameplayEffectModifierMagnitude");
        if (!Scalable || !Modifier || !Magnitude)
            return;

        const uint32 ValueAt = Scalable->GetOffset("Value");
        const uint32 CurveAt = Scalable->GetOffset("Curve");
        const uint32 ModifierMagnitudeAt = Modifier->GetOffset("ModifierMagnitude");
        const uint32 ScalableAt = Magnitude->GetOffset("ScalableFloatMagnitude");
        const int32 ModifierSize = Modifier->GetPropertiesSize();
        if (ValueAt == (uint32)-1 || CurveAt == (uint32)-1 || ModifierMagnitudeAt == (uint32)-1 || ScalableAt == (uint32)-1)
            return;

        for (int i = 0; i < TUObjectArray::Num(); i++)
        {
            auto Object = TUObjectArray::GetObjectByIndex(i);
            if (!Object || !Object->Class || !(Object->ObjectFlags & 0x10) || Done.count(Object))
                continue;   // class defaults only

            const auto ClassName = Object->Class->Name.ToString();
            const std::string Name(ClassName.c_str());
            if (Name.rfind("GE_", 0) != 0 || (Name.find("PurpleStuff") == std::string::npos && Name.find("Slurp") == std::string::npos))
                continue;

            Done.insert(Object);

            const uint32 PeriodAt = Object->GetOffset("Period");
            const uint32 ModifiersAt = Object->GetOffset("Modifiers");
            const uint32 DurationAt = Object->GetOffset("DurationMagnitude");
            if (PeriodAt == (uint32)-1 || ModifiersAt == (uint32)-1)
                continue;

            uint8* Base = (uint8*)Object;
            float& Period = *(float*)(Base + PeriodAt + ValueAt);
            uint8* Modifiers = *(uint8**)(Base + ModifiersAt);
            const int32 Count = *(int32*)(Base + ModifiersAt + 8);
            if (Period <= 0.f || !Modifiers || Count <= 0 || Count > 16)
            {
                BotAI::Note(("[SLURP] " + Name + ": not a simple repeating heal, left alone.").c_str());
                continue;
            }

            // A value driven by a curve table is a multiplier on the curve, so scale it instead of replacing it.
            auto Set = [&](float& Value, const uint8* Struct, float Wanted, float Scale)
            {
                Value = *(void* const*)(Struct + CurveAt) ? Value * Scale : Wanted;
            };

            const float OldPeriod = Period;
            float OldAmount = 0.f;
            for (int m = 0; m < Count; m++)
            {
                uint8* Struct = Modifiers + m * ModifierSize + ModifierMagnitudeAt + ScalableAt;
                float& Amount = *(float*)(Struct + ValueAt);
                if (Amount <= 0.f)
                    continue;
                OldAmount = Amount;
                Set(Amount, Struct, 2.f, 2.f);
            }
            Set(Period, Base + PeriodAt, 0.5f, 0.5f);

            // Four times as fast, so a quarter as long keeps the total the same.
            if (DurationAt != (uint32)-1)
                *(float*)(Base + DurationAt + ScalableAt + ValueAt) *= 0.25f;

            BotAI::Note(("[SLURP] " + Name + ": was " + std::to_string(OldAmount) + " every " + std::to_string(OldPeriod) + " s, now sped up.").c_str());
        }
    }

    // 1.6 damage: undoes the 1.8 SMG buff and the 50% semi-auto sniper buff that came after 1.6.
    void Use16Damage()
    {
        static std::set<const float*> Done;
        static ULONGLONG NextLook = 0;

        const ULONGLONG Now = GetTickCount64();
        if (Now < NextLook)
            return;
        NextLook = Now + 10000;   // the tables load late

        static auto Struct = FindStruct("FortRangedWeaponStats");
        static auto TableClass = FindClass("DataTable");
        static auto CompositeClass = FindClass("CompositeDataTable");
        if (!Struct || !TableClass)
            return;
        const uint32 DamageAt = Struct->GetOffset("DmgPB");
        if (DamageAt == (uint32)-1 || DamageAt > 0x1000)
            return;

        int Changed = 0;
        for (int i = 0; i < TUObjectArray::Num(); i++)
        {
            auto Object = TUObjectArray::GetObjectByIndex(i);
            // Compare class pointers: turning every object's name into text stalled the server.
            if (!Object || !Object->Class || (Object->Class != TableClass && Object->Class != CompositeClass))
                continue;
            if (std::string(Object->Name.ToString().c_str()).find("RangedWeapons") == std::string::npos)
                continue;

            auto& Rows = *(TMap<FName, uint8*>*)(__int64(Object) + 0x30);
            Rows.Search([&](FName& Key, uint8* Row)
            {
                if (!Row)
                    return false;

                const std::string Name = Key.ToString().c_str();
                float* Damage = (float*)(Row + DamageAt);
                if (Done.count(Damage))
                    return false;

                if (Name.find("AutoHeavy") != std::string::npos && (*Damage == 12.f || *Damage == 13.f))
                    *Damage -= 1.f;
                else if (Name.find("Sniper_Standard") != std::string::npos && *Damage > 0.f)
                    *Damage /= 1.5f;
                else
                    return false;

                Done.insert(Damage);
                Changed++;
                return false;   // keep going through every row
            });
        }

        if (Changed)
            BotAI::Note(("[1.6] damage changed on " + std::to_string(Changed) + " weapon rows.").c_str());
    }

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

        TuneSlurpJuice();
        Use16Damage();

        static ULONGLONG NextRefresh = 0;
        const ULONGLONG Now = GetTickCount64();
        if (Now < NextRefresh)
            return;
        NextRefresh = Now + 500;

        auto World = UWorld::GetWorld();
        auto GameMode = GetGameMode();
        if (!World || !GameMode || !GameMode->HasAlivePlayers())
            return;

        // Supply drops are switched off. The storm code still spawns them normally, and they are removed here:
        // taking their class away could break the storm's phase change.
        if (auto DropClass = FindClass("FortAthenaSupplyDrop"))
        {
            TArray<AActor*> Drops;
            UGameplayStatics::GetAllActorsOfClass(World, DropClass, &Drops);
            for (int i = 0; i < Drops.Num(); i++)
                if (Drops[i])
                    Drops[i]->K2_DestroyActor();
            Drops.Free();
        }

        // The slider runs from 0 to 100, the game's clock from 0 to 24 hours.
        if (FConfiguration::bTimeOfDayChanged)
        {
            FConfiguration::bTimeOfDayChanged = false;
            UFortKismetLibrary::SetTimeOfDay(World, FConfiguration::TimeOfDay * 0.24f);
        }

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
