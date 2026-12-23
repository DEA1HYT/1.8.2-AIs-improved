#pragma once
#include "../../pch.h"
#include <functional>
#include <string>
#include <vector>

namespace Admin
{
    struct FPlayer
    {
        void* Controller = nullptr;
        std::string Name;
        int Team = 0;
        bool bAlive = false;
    };

    struct FSnapshot
    {
        std::vector<FPlayer> Players;
        int BotsAlive = 0;
        int Seconds = 0;
        std::string LastMessage;
    };

    // Safe to call from the GUI thread.
    void RunOnGameThread(std::function<void()> Work);
    FSnapshot GetSnapshot();
    void SpawnChest(void* Controller);
    void SpawnSupplyDrop(void* Controller, float Height);
    void Heal(void* Controller);

    // Must be called from the game thread.
    void GameThreadTick();
}
