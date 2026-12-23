#include "pch.h"
#include "../Public/Admin.h"
#include "../Public/BotAI.h"
#include "../Public/NPCs.h"
#include "../../FortniteGame/Public/FortGameMode.h"
#include "../../FortniteGame/Public/FortPlayerControllerAthena.h"
#include "../../FortniteGame/Public/FortPlayerPawnAthena.h"
#include "../../FortniteGame/Public/BuildingContainer.h"
#include <mutex>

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
}
