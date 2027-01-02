#pragma once
// The Nocturno: Save the World's founder rifle, turned into a stronger, faster legendary assault rifle
// that takes medium bullets. Used by the server (damage, loot) and the client (fire rate), so build both.
#include <cstring>
#include <string>

namespace Nocturno
{
    constexpr float kDamage = 40.f;        // per shot (the legendary rifle does about 36)
    constexpr float kFiringRate = 7.f;     // shots a second (the legendary rifle does 5.3 here)
    constexpr int kChestPercent = 5;

    constexpr const char* kName = "WID_Assault_Auto_Founders_SR_Ore_T05";
    constexpr const char* kBaseName = "WID_Assault_AutoHigh_Athena_SR_Ore_T03";

    inline uint8* StatsRow(const SDK::UObject* Weapon)
    {
        const uint32 Offset = Weapon->GetOffset("WeaponStatHandle");
        if (Offset == (uint32)-1)
            return nullptr;

        struct FHandle
        {
            SDK::UObject* Table;
            SDK::FName Row;
        };
        const FHandle& Handle = *(const FHandle*)((const uint8*)Weapon + Offset);
        if (!Handle.Table)
            return nullptr;

        uint8* Found = nullptr;
        auto& Rows = *(UC::TMap<SDK::FName, uint8*>*)((uint8*)Handle.Table + 0x30);
        Rows.Search([&](SDK::FName& Key, uint8* Row)
        {
            if (Key.ComparisonIndex != Handle.Row.ComparisonIndex || Key.Number != Handle.Row.Number)
                return false;
            Found = Row;
            return true;
        });
        return Found;
    }

    // Copies what makes it an Athena rifle from the legendary one, then sets its own damage and speed.
    // Safe to run again and again.
    inline bool Apply(const SDK::UObject* Gun, const SDK::UObject* Base)
    {
        if (!Gun || !Base)
            return false;

        uint8* To = StatsRow(Gun);
        const uint8* From = StatsRow(Base);
        auto Stats = SDK::FindStruct("FortRangedWeaponStats");
        if (!To || !From || To == From || !Stats)
            return false;

        // Medium bullets, and the Battle Royale firing and reload abilities.
        for (const char* Name : { "AmmoData", "PrimaryFireAbility", "ReloadAbility" })
        {
            auto Property = Gun->GetProperty(Name);
            const uint32 Offset = Gun->GetOffset(Name);
            if (!Property || Offset == (uint32)-1)
                continue;
            const uint32 Size = SDK::GetFromOffset<uint32>(Property, SDK::Offsets::ElementSize);
            if (Size > 0 && Size <= 0x40)
                memcpy((uint8*)Gun + Offset, (const uint8*)Base + Offset, Size);
        }

        auto At = [&](const char* Name) { return Stats->GetOffset(Name); };

        // Magazine, reload and range, all four bytes each.
        for (const char* Name : { "ClipSize", "InitialClips", "ReloadTime", "RngPB", "RngMid", "RngLong", "RngMax" })
        {
            const uint32 Offset = At(Name);
            if (Offset != (uint32)-1 && Offset <= 0x1000)
                memcpy(To + Offset, From + Offset, 4);
        }

        // Damage keeps the legendary rifle's fall-off over distance.
        const uint32 Near = At("DmgPB");
        const float BaseDamage = Near != (uint32)-1 ? *(const float*)(From + Near) : 0.f;
        if (BaseDamage > 0.f)
            for (const char* Name : { "DmgPB", "DmgMid", "DmgLong", "DmgMaxRange",
                    "EnvDmgPB", "EnvDmgMid", "EnvDmgLong", "EnvDmgMaxRange" })
            {
                const uint32 Offset = At(Name);
                if (Offset != (uint32)-1 && Offset <= 0x1000)
                    *(float*)(To + Offset) = *(const float*)(From + Offset) * (kDamage / BaseDamage);
            }

        // Structures take the same damage as players, at each distance.
        const char* Pairs[][2] = { { "EnvDmgPB", "DmgPB" }, { "EnvDmgMid", "DmgMid" }, { "EnvDmgLong", "DmgLong" }, { "EnvDmgMaxRange", "DmgMaxRange" } };
        for (auto& Pair : Pairs)
        {
            const uint32 Env = At(Pair[0]), Normal = At(Pair[1]);
            if (Env != (uint32)-1 && Env <= 0x1000 && Normal != (uint32)-1 && Normal <= 0x1000)
                memcpy(To + Env, To + Normal, 4);
        }

        const uint32 Rate = At("FiringRate");
        if (Rate != (uint32)-1 && Rate <= 0x1000)
            *(float*)(To + Rate) = kFiringRate;
        return true;
    }
}
