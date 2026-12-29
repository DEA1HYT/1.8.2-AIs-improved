#pragma once
#include "FortLootPackage.h"
#include "../../Four_E_Zero_H/Public/ServerConsole.h"
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>

// Host control of the loot pool. A rate is a percentage of an item's normal weight:
// 100 = unchanged, 0 = never, 200 = twice the weight.
namespace LootControl
{
    // Restore the original v1.6 names for the four weapons whose labels changed.
    inline std::string LegacyWeaponName(const std::string& Name)
    {
        if (Name == "Pistol") return "Semi-Auto Handgun";
        if (Name == "Tactical Shotgun") return "Semi-Auto Shotgun";
        if (Name == "Burst Assault Rifle") return "Semi-Auto Rifle";
        if (Name == "Semi-Auto Sniper Rifle") return "Semi-Automatic Sniper Rifle";
        return Name;
    }

    enum ELocation { Chests, FloorLoot, AmmoBoxes, SupplyDrops, Other, LocationCount };
    inline const char* LocationNames[LocationCount] = { "Chests", "Floor loot", "Ammo boxes", "Supply drops", "Other (vending etc.)" };

    struct FItem
    {
        std::string Id, Label;
        int Rate[LocationCount] = { 100, 100, 100, 100, 100 };
    };

    inline std::map<const void*, FItem> Items;
    inline std::mutex Lock;

    inline std::string SavePath()
    {
        return std::string(ServerConsole::LogFolder()) + "\\LootPool.txt";
    }

    using FRates = std::map<std::string, FItem>;

    // Load saved rates. Parsing is kept local here to avoid exposing a helper
    // function in this header's namespace.
    inline FRates ReadSaved()
    {
        FRates Saved;
        std::ifstream In(SavePath());
        std::string Line;
        while (std::getline(In, Line))
        {
