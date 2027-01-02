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

    // One saved line: the item id followed by its rates.
    inline void ParseRateLine(std::istream& Stream, FRates& Into)
    {
        FItem Item;
        Stream >> Item.Id;
        for (int& Rate : Item.Rate)
            Stream >> Rate;
        if (!Stream)
            return;

        for (int& Rate : Item.Rate)
            Rate = Rate < 0 ? 0 : (Rate > 500 ? 500 : Rate);
        Into[Item.Id] = Item;
    }

    // Load saved rates.
    inline FRates ReadSaved()
    {
        FRates Saved;
        std::ifstream In(SavePath());
        std::string Line;
        while (std::getline(In, Line))
        {
            std::istringstream Stream(Line);
            ParseRateLine(Stream, Saved);
        }
        return Saved;
    }

    inline void Write(std::ostream& Out, const FRates& Rates, const char* Prefix = "")
    {
        for (auto& [Id, Item] : Rates)
        {
            Out << Prefix << Id;
            for (int Rate : Item.Rate)
                Out << ' ' << Rate;
            Out << '\n';
        }
    }

    // Everything saved, with the live list on top.
    inline FRates Current()
    {
        FRates All = ReadSaved();
        std::lock_guard<std::mutex> Guard(Lock);
        for (auto& [_, Item] : Items)
            All[Item.Id] = Item;
        return All;
    }

    inline void Save()
    {
        const FRates All = Current();
        std::ofstream Out(SavePath(), std::ios::trunc);
        Write(Out, All);
    }

    // Swaps in an imported loot pool. Items it does not mention go back to normal.
    inline void Replace(const FRates& Rates)
    {
        {
            std::lock_guard<std::mutex> Guard(Lock);
            for (auto& [_, Item] : Items)
            {
                auto Found = Rates.find(Item.Id);
                for (int i = 0; i < LocationCount; i++)
                    Item.Rate[i] = Found == Rates.end() ? 100 : Found->second.Rate[i];
            }
        }

        std::ofstream Out(SavePath(), std::ios::trunc);
        Write(Out, Rates);
    }

    // Game thread, once the loot tables are loaded and before any loot spawns.
    inline void BuildCatalog()
    {
        FRates Saved = ReadSaved();

        std::lock_guard<std::mutex> Guard(Lock);
        for (auto& [_, Rows] : LootPackageMap)
            for (auto const& Row : Rows)
            {
                if (!Row || Row->LootPackageCall.Num() > 1)
                    continue;

                auto Def = Row->ItemDefinition.Get();
                if (!Def || Items.count(Def))
                    continue;

                FItem Item;
                Item.Id = Def->Name.ToString().c_str();

                auto World = (UFortWorldItemDefinition*)Def;
                FString Name;
                if (World->IsA(UFortWorldItemDefinition::StaticClass()))
                    Name = UKismetTextLibrary::Conv_TextToString(World->HasDisplayName() ? World->DisplayName : World->ItemName);
                Item.Label = (Name.GetData() ? std::string(Name.ToString().c_str()) + "  " : std::string()) + "[" + Item.Id + "]";

                if (auto Found = Saved.find(Item.Id); Found != Saved.end())
                    for (int i = 0; i < LocationCount; i++)
                        Item.Rate[i] = Found->second.Rate[i];

                Items[Def] = Item;
            }
    }

    inline ELocation LocationOf(FName TierGroup)
    {
        const std::string Name = TierGroup.ToString().c_str();
        if (Name.find("SupplyDrop") != std::string::npos) return SupplyDrops;
        if (Name.find("FloorLoot") != std::string::npos) return FloorLoot;
        if (Name.find("Ammo") != std::string::npos) return AmmoBoxes;
        if (Name.find("Treasure") != std::string::npos) return Chests;
        return Other;
    }

    // How much of a row's normal weight it keeps. A row that calls another package keeps
    // the weighted average of what is inside, so each item scales by exactly its own rate.
    inline float Scale(FFortLootPackageData* Row, ELocation Where, int Depth = 0)
    {
        if (Row->LootPackageCall.Num() > 1)
        {
            if (Depth > 6)
                return 1.f;

            auto Found = LootPackageMap.find(UKismetStringLibrary::Conv_StringToName(Row->LootPackageCall).ComparisonIndex);
            if (Found == LootPackageMap.end())
                return 1.f;

            float Total = 0.f, Kept = 0.f;
            for (auto const& Child : Found->second)
            {
                if (!Child || Child->LootPackageCategory != 0 || Child->Weight <= 0.f)
                    continue;

                Total += Child->Weight;
                Kept += Child->Weight * Scale(Child, Where, Depth + 1);
            }
            return Total > 0.f ? Kept / Total : 1.f;
        }

        auto Def = Row->ItemDefinition.Get();

        // Added in 1.8, so never in 1.6 loot: Slurp Juice and the pumpkin launcher.
        if (Def)
        {
            const std::string Id = Def->Name.ToString().c_str();
            if (Id.find("PurpleStuff") != std::string::npos || Id.find("Pumpkin") != std::string::npos)
                return 0.f;
        }

        std::lock_guard<std::mutex> Guard(Lock);
        auto Found = Items.find(Def);
        return Found == Items.end() ? 1.f : Found->second.Rate[Where] / 100.f;
    }

    inline FFortLootPackageData* Pick(TArray<FFortLootPackageData*>& Rows, FName TierGroup)
    {
        const ELocation Where = LocationOf(TierGroup);
        std::vector<float> Weights;
        float Total = 0.f;

        for (auto const& Row : Rows)
        {
            const float Weight = Row->Weight > 0.f ? Row->Weight * Scale(Row, Where) : 0.f;
            Weights.push_back(Weight);
            Total += Weight;
        }

        float Roll = ((float)rand() / 32767.f) * Total;
        for (int i = 0; i < Rows.Num(); i++)
        {
            if (Weights[i] <= 0.f)
                continue;

            if (Roll <= Weights[i])
                return Rows[i];

            Roll -= Weights[i];
        }
        return nullptr;
    }
}
