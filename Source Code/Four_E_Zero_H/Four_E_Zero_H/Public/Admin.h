#pragma once
#include "../../pch.h"
#include <atomic>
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

    void God(void* Controller, bool bOn);
    void SetVitals(void* Controller, float Health, float Shield);
    void Give(void* Controller, std::string Item, int Count);
    void TeleportTo(void* Controller, void* Destination);
    void Launch(void* Controller);
    void Rename(void* Controller, std::string Name);

    // Starts a fresh server with the same settings and closes this one.
    void Restart();
    inline std::atomic<bool> bAutoRestart = true;

    // Must be called from the game thread.
    void GameThreadTick();
}
