#pragma once
#include <functional>
#include <string>
#include <vector>

// Bridge between the server window (its own thread) and the game thread.
// The window never touches game objects: it queues work here and reads a snapshot.
namespace Admin
{
    struct FPlayer
    {
        void* Controller = nullptr; // only used as an id, re-checked on the game thread
        std::string Name;
        int Team = 0;
        bool bAlive = false;
    };

    struct FSnapshot
    {
        std::vector<FPlayer> Players; // real players only
        int BotsAlive = 0;
        int Seconds = 0;
        std::string LastMessage;
    };

    void RunOnGameThread(std::function<void()> Work);
    void GameThreadTick();
    FSnapshot GetSnapshot();

    void SpawnChest(void* Controller);
    void SpawnSupplyDrop(void* Controller, float Height);
    void Heal(void* Controller);
}
