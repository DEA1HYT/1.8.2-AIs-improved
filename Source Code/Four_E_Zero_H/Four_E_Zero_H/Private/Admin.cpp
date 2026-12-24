#include "pch.h"
#include "../Public/Admin.h"
#include "../Public/BotAI.h"
#include "../Public/NPCs.h"
#include "../../FortniteGame/Public/FortGameMode.h"
#include "../../FortniteGame/Public/FortPlayerControllerAthena.h"
#include "../../FortniteGame/Public/FortPlayerPawnAthena.h"
#include "../../FortniteGame/Public/BuildingContainer.h"
#include "../../FortniteGame/Public/FortInventory.h"
#include "../Public/GUI.h"
#include <mutex>
#include <thread>
#include <tlhelp32.h>

namespace Admin
{
    static std::mutex Lock;
    static std::vector<std::function<void()>> Queue;
    static FSnapshot Snapshot;

    static void Report(const std::string& Message)
    {
        printf("[ADMIN] %s\n", Message.c_str());
        std::lock_guard<std::mutex> Guard(Lock);
        Snapshot.LastMessage = Message;
    }

    void RunOnGameThread(std::function<void()> Work)
    {
        std::lock_guard<std::mutex> Guard(Lock);
        Queue.push_back(std::move(Work));
    }

    FSnapshot GetSnapshot()
    {
        std::lock_guard<std::mutex> Guard(Lock);
        return Snapshot;
    }

    static AFortGameStateAthena* GetGameState()
    {
        auto World = UWorld::GetWorld();
        return World ? (AFortGameStateAthena*)World->GameState : nullptr;
    }

    static void PublishSnapshot()
    {
        auto GameState = GetGameState();
        if (!GameState || !GameState->HasPlayerArray())
            return;

        std::vector<FPlayer> Players;
        int Bots = 0;

        for (int i = 0; i < GameState->PlayerArray.Num(); i++)
        {
            auto PS = (AFortPlayerStateAthena*)GameState->PlayerArray[i];
            if (!PS || !PS->Owner || NPCs::IsNPC(PS))
                continue;

            auto Controller = (AFortPlayerControllerAthena*)PS->Owner;
            auto Pawn = (AFortPlayerPawnAthena*)Controller->Pawn;
            const bool bAlive = Pawn && Pawn->GetHealth() > 0.f;

            if (PS->HasbIsABot() && PS->bIsABot)
            {
                Bots += bAlive ? 1 : 0;
                continue;
            }

            FPlayer Player;
            Player.Controller = (void*)Controller;
            Player.Name = BotAI::DisplayName(PS);
            if (Player.Name.empty())
                Player.Name = "Player " + std::to_string(Players.size() + 1);
            Player.Team = PS->HasTeamIndex() ? (int)PS->TeamIndex : 0;
            Player.bAlive = bAlive;
            Players.push_back(Player);
        }

        const int Seconds = (int)UGameplayStatics::GetTimeSeconds(UWorld::GetWorld());

        std::lock_guard<std::mutex> Guard(Lock);
        Snapshot.Players = std::move(Players);
        Snapshot.BotsAlive = Bots;
        Snapshot.Seconds = Seconds;
    }

    // Restart once every real player has been gone from a started match for 10 seconds.
    static void CheckEveryoneLeft()
    {
        static bool bSawPlayers = false;
        static ULONGLONG EmptySince = 0;

        if (GUI::gsStatus != StartedMatch)
            return;

        size_t Count = 0;
        {
            std::lock_guard<std::mutex> Guard(Lock);
            Count = Snapshot.Players.size();
        }

        if (Count > 0)
        {
            bSawPlayers = true;
            EmptySince = 0;
        }
        else if (bSawPlayers && bAutoRestart)
        {
            if (!EmptySince)
                EmptySince = GetTickCount64();
            else if (GetTickCount64() - EmptySince > 10000)
            {
                bSawPlayers = false;
                Report("Every player has left. Restarting...");
                Restart();
            }
        }
    }

    void GameThreadTick()
    {
        std::vector<std::function<void()>> Work;
        {
            std::lock_guard<std::mutex> Guard(Lock);
            Work.swap(Queue);
        }

        for (auto& Item : Work)
            Item();

        static int Ticks = 0;
        if (++Ticks >= 15)
        {
            Ticks = 0;
            PublishSnapshot();
            CheckEveryoneLeft();
        }
    }

    // The chosen player may have left or died since the button was pressed.
    static AFortPlayerPawnAthena* FindPawn(void* Controller)
    {
        auto GameState = GetGameState();
        if (!GameState || !GameState->HasPlayerArray())
            return nullptr;

        for (int i = 0; i < GameState->PlayerArray.Num(); i++)
        {
            auto PS = (AFortPlayerStateAthena*)GameState->PlayerArray[i];
            if (!PS || (void*)PS->Owner != Controller)
                continue;

            auto Pawn = (AFortPlayerPawnAthena*)((AFortPlayerControllerAthena*)Controller)->Pawn;
            return (Pawn && Pawn->GetHealth() > 0.f) ? Pawn : nullptr;
        }

        return nullptr;
    }

    void SpawnChest(void* Controller)
    {
        RunOnGameThread([Controller]
        {
            auto Pawn = FindPawn(Controller);
            if (!Pawn)
                return Report("Chest not spawned: that player isn't alive in the match.");

            const UClass* ChestClass = FindObject<UClass>(L"/Game/Building/ActorBlueprints/Containers/Tiered_Chest_Athena.Tiered_Chest_Athena_C");
            if (!ChestClass)
                ChestClass = FindObject<UClass>(L"/Game/Building/ActorBlueprints/Containers/Tiered_Chest_6_Parent.Tiered_Chest_6_Parent_C");
            if (!ChestClass)
                return Report("Chest not spawned: no chest class found in this build.");

            // Just in front of the player, at their feet, so they don't get stuck inside it.
            const FVector Forward = Pawn->GetActorForwardVector();
            const FVector Location = Pawn->K2_GetActorLocation() + FVector((float)Forward.X * 180.f, (float)Forward.Y * 180.f, -90.f);

            auto Building = UWorld::SpawnActorUnfinished<ABuildingSMActor>(ChestClass, Location, FRotator{});
            if (!Building)
                return Report("Chest not spawned: the game refused the actor.");

            Building->InitializeKismetSpawnedBuildingActor(Building, (AFortPlayerControllerAthena*)Controller, true, nullptr, false);
            UWorld::FinishSpawnActor(Building, Location, FRotator{});

            if (auto Chest = Building->Cast<ABuildingContainer>())
            {
                Chest->SearchLootTierGroup = FName(L"Loot_AthenaTreasure");
                Chest->bAlreadySearched = false;
                Chest->OnRep_bAlreadySearched();
            }

            Report("Chest spawned.");
        });
    }

    void SpawnSupplyDrop(void* Controller, float Height)
    {
        RunOnGameThread([Controller, Height]
        {
            auto Pawn = FindPawn(Controller);
            if (!Pawn)
                return Report("Supply drop not spawned: that player isn't alive in the match.");

            auto GameState = GetGameState();
            const UClass* DropClass = nullptr;

            if (GameState->HasMapInfo() && GameState->MapInfo)
            {
                auto MapInfo = GameState->MapInfo;
                if (MapInfo->HasSupplyDropInfoList())
                {
                    if (MapInfo->SupplyDropInfoList.Num() > 0 && MapInfo->SupplyDropInfoList[0])
                        DropClass = MapInfo->SupplyDropInfoList[0]->SupplyDropClass.Get();
                }
                else if (MapInfo->HasSupplyDropClass())
                    DropClass = MapInfo->SupplyDropClass.Get();
            }

            if (!DropClass)
                DropClass = FindObject<UClass>(L"/Game/Athena/SupplyDrops/AthenaSupplyDrop.AthenaSupplyDrop_C");
            if (!DropClass)
                return Report("Supply drop not spawned: no supply drop class found in this build.");

            const FVector Location = Pawn->K2_GetActorLocation() + FVector(0.f, 0.f, Height);
            Report(UWorld::SpawnActor(DropClass, Location) ? "Supply drop spawned." : "Supply drop not spawned: the game refused the actor.");
        });
    }

    void Heal(void* Controller)
    {
        RunOnGameThread([Controller]
        {
            auto Pawn = FindPawn(Controller);
            if (!Pawn)
                return Report("Not healed: that player isn't alive in the match.");

            float Full = 100.f;
            Pawn->SetHealth(Full);
            Pawn->SetShield(Full);
            Report("Health and shield filled.");
        });
    }

    // Runs Action on the game thread if that player is still alive.
    static void WithPawn(void* Controller, std::function<void(AFortPlayerControllerAthena*, AFortPlayerPawnAthena*)> Action)
    {
        RunOnGameThread([Controller, Action]
        {
            auto Pawn = FindPawn(Controller);
            if (!Pawn)
                return Report("Nothing changed: that player isn't alive in the match.");

            Action((AFortPlayerControllerAthena*)Controller, Pawn);
        });
    }

    void God(void* Controller, bool bOn)
    {
        WithPawn(Controller, [bOn](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            if (!Pawn->HealthSet)
                return Report("God mode not changed: no health set.");

            auto& Health = Pawn->HealthSet->Health;
            Health.Minimum = bOn ? 100.f : 0.f;
            Pawn->HealthSet->OnRep_Health(Health);
            Report(bOn ? "God mode on." : "God mode off.");
        });
    }

    void SetVitals(void* Controller, float Health, float Shield)
    {
        WithPawn(Controller, [Health, Shield](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            float H = Health, S = Shield;
            Pawn->SetHealth(H);
            Pawn->SetShield(S);
            Report("Health and shield set.");
        });
    }

    void Give(void* Controller, std::string Item, int Count)
    {
        WithPawn(Controller, [Item, Count](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            auto Definition = TUObjectArray::FindObject<UFortItemDefinition>(Item.c_str());
            if (!Definition && Item.find('/') != std::string::npos)
                Definition = FindObject<UFortItemDefinition>(UEAllocatedWString(Item.begin(), Item.end()));
            if (!Definition)
                return Report("Item not found: " + Item);

            auto Pickup = AFortInventory::SpawnPickup(Pawn->K2_GetActorLocation(), Definition, Count, -1,
                EFortPickupSourceTypeFlag::GetOther(), EFortPickupSpawnSource::GetUnset(), Pawn);
            if (!Pickup)
                return Report("The game refused that item.");

            Pawn->ServerHandlePickup(Pickup, Pickup->PickupLocationData.FlyTime, FVector(), true);
            Report("Gave " + Item);
        });
    }

    void TeleportTo(void* Controller, void* Destination)
    {
        WithPawn(Controller, [Destination](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            auto Other = FindPawn(Destination);
            if (!Other)
                return Report("Not teleported: the other player isn't alive.");

            FVector Location = Other->K2_GetActorLocation();
            Location.Z += 200.f;
            Pawn->K2_TeleportTo(Location, FRotator{});
            Report("Teleported.");
        });
    }

    void Launch(void* Controller)
    {
        WithPawn(Controller, [](AFortPlayerControllerAthena*, AFortPlayerPawnAthena* Pawn)
        {
            FVector Location = Pawn->K2_GetActorLocation();
            Location.Z += 15000.f;
            Pawn->K2_TeleportTo(Location, FRotator{});
            Pawn->BeginSkydiving(false);   // so they can glide down
            Report("Sent into the sky.");
        });
    }

    void Rename(void* Controller, std::string Name)
    {
        WithPawn(Controller, [Name](AFortPlayerControllerAthena* PC, AFortPlayerPawnAthena*)
        {
            const std::wstring Wide(Name.begin(), Name.end());
            PC->ServerChangeName(FString(Wide.c_str()));
            Report("Renamed.");
        });
    }

    // ---- Restart: start the game again the way it was started, load the same DLLs into it, then close. ----

    static ULONGLONG ProcessAgeMs()
    {
        FILETIME Created, Exited, Kernel, User, Now;
        GetProcessTimes(GetCurrentProcess(), &Created, &Exited, &Kernel, &User);
        GetSystemTimeAsFileTime(&Now);
        const ULARGE_INTEGER A{ { Created.dwLowDateTime, Created.dwHighDateTime } };
        const ULARGE_INTEGER B{ { Now.dwLowDateTime, Now.dwHighDateTime } };
        return (B.QuadPart - A.QuadPart) / 10000;
    }

    // How old the game was when this DLL was loaded into it: the new game gets the same head start.
    static const ULONGLONG LoadedAtMs = ProcessAgeMs();

    static std::wstring Lower(std::wstring Text)
    {
        for (auto& C : Text)
            C = (wchar_t)towlower(C);
        return Text;
    }

    static bool Inject(HANDLE Process, const std::wstring& Path)
    {
        const size_t Bytes = (Path.size() + 1) * sizeof(wchar_t);
        void* Remote = VirtualAllocEx(Process, nullptr, Bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!Remote || !WriteProcessMemory(Process, Remote, Path.c_str(), Bytes, nullptr))
            return false;

        HANDLE Thread = CreateRemoteThread(Process, nullptr, 0,
            (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"), Remote, 0, nullptr);
        if (!Thread)
            return false;

        DWORD Result = 0;
        const bool bOk = WaitForSingleObject(Thread, 60000) == WAIT_OBJECT_0 && GetExitCodeThread(Thread, &Result) && Result != 0;
        CloseHandle(Thread);
        return bOk;
    }

    static void RestartWorker(std::atomic<bool>& Busy)
    {
        wchar_t Exe[MAX_PATH]{}, Windows[MAX_PATH]{}, Folder[MAX_PATH]{}, Own[MAX_PATH]{};
        GetModuleFileNameW(nullptr, Exe, MAX_PATH);
        GetWindowsDirectoryW(Windows, MAX_PATH);
        GetCurrentDirectoryW(MAX_PATH, Folder);

        HMODULE Self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCWSTR)&RestartWorker, &Self);
        GetModuleFileNameW(Self, Own, MAX_PATH);

        const std::wstring ExePath = Lower(Exe);
        const std::wstring WindowsRoot = Lower(Windows);
        const std::wstring GameRoot = ExePath.substr(0, ExePath.find(L"\\fortnitegame\\"));

        // DLLs that the launcher added: anything that is not part of Windows or of the game itself.
        std::vector<std::wstring> Extra;
        HANDLE Snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
        if (Snap != INVALID_HANDLE_VALUE)
        {
            MODULEENTRY32W Entry{};
            Entry.dwSize = sizeof(Entry);

            for (BOOL bMore = Module32FirstW(Snap, &Entry); bMore; bMore = Module32NextW(Snap, &Entry))
            {
                const std::wstring Path = Lower(Entry.szExePath);
                if (Entry.hModule != Self && Path != ExePath && Path.rfind(WindowsRoot, 0) != 0 && Path.rfind(GameRoot, 0) != 0)
                    Extra.push_back(Entry.szExePath);
            }

            CloseHandle(Snap);
        }

        std::wstring Command = GetCommandLineW();
        STARTUPINFOW Start{};
        Start.cb = sizeof(Start);
        PROCESS_INFORMATION Child{};

        if (!CreateProcessW(Exe, Command.data(), nullptr, nullptr, FALSE, 0, nullptr, Folder, &Start, &Child))
        {
            Busy = false;
            return Report("Restart failed: could not start the game again.");
        }

        Report("Restarting: a new game is loading. This window closes when it is ready.");

        Sleep(3000);
        for (auto& Dll : Extra)
            if (!Inject(Child.hProcess, Dll))
                printf("[ADMIN] Restart: could not load %ls\n", Dll.c_str());

        const ULONGLONG Wait = LoadedAtMs > 30000 ? LoadedAtMs : 30000;

        if (WaitForSingleObject(Child.hProcess, (DWORD)(Wait - 3000)) == WAIT_TIMEOUT)
        {
            // let go of stdout.log so the new server can write it
            FILE* Stream;
            freopen_s(&Stream, "NUL", "w", stdout);
            freopen_s(&Stream, "NUL", "w", stderr);

            if (Inject(Child.hProcess, Own))
                TerminateProcess(GetCurrentProcess(), 0);
        }

        TerminateProcess(Child.hProcess, 0);
        CloseHandle(Child.hThread);
        CloseHandle(Child.hProcess);
        Busy = false;
        Report("Restart failed: the new game closed or would not load the server. This server is still running.");
    }

    void Restart()
    {
        static std::atomic<bool> Busy = false;
        if (!Busy.exchange(true))
            std::thread(RestartWorker, std::ref(Busy)).detach();
    }
}
