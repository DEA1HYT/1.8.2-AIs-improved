#pragma once
// Included inside namespace BotAI (BotAI.cpp), just before SpawnPieceRaw.
// Human-like behaviour: learning from real players, shooting incoming builds, retreating, flinching.

// ---- what the bots have learned from real players ----
struct FPlayerHabits
{
    double JumpsPerSec = 0.35;     // while fighting
    double StrafeTicks = 24.0;     // ticks between A/D changes (30 ticks = 1 s)
    double FightRange = 1500.0;    // distance to the enemy with a gun out
    double BuildsPerSec = 0.5;     // while fighting
    double Samples = 0.0;          // ticks of fighting watched
};
static FPlayerHabits GHabits;
static int GHumanBuilds = 0;

// 0 = nothing learned yet, 1 = fully copied (about 2 minutes of fighting)
static double HabitWeight() { const double W = GHabits.Samples / 3600.0; return W > 1.0 ? 1.0 : W; }
static double Habit(double Default, double Learned) { return Default + (Learned - Default) * HabitWeight(); }

static std::string HabitsPath()
{
    char Dir[MAX_PATH] = {};
    const DWORD Len = GetEnvironmentVariableA("LOCALAPPDATA", Dir, MAX_PATH);
    return (Len && Len < MAX_PATH) ? std::string(Dir) + "\\FourEZeroH_habits.txt" : std::string("FourEZeroH_habits.txt");
}

static void LoadOrSaveHabits(bool bSave)
{
    FILE* F = nullptr;
    if (fopen_s(&F, HabitsPath().c_str(), bSave ? "w" : "r") || !F)
        return;
    if (bSave)
        fprintf(F, "%f %f %f %f %f", GHabits.JumpsPerSec, GHabits.StrafeTicks, GHabits.FightRange, GHabits.BuildsPerSec, GHabits.Samples);
    else
    {
        FPlayerHabits H;
        if (fscanf_s(F, "%lf %lf %lf %lf %lf", &H.JumpsPerSec, &H.StrafeTicks, &H.FightRange, &H.BuildsPerSec, &H.Samples) == 5)
            GHabits = H;
    }
    fclose(F);
}

// Call once per real player per tick, with the distance to the nearest enemy.
static void WatchHuman(AFortPlayerPawnAthena* Pawn, double Nearest, double Yaw)
{
    static bool bLoaded = false;
    if (!bLoaded) { bLoaded = true; LoadOrSaveHabits(false); }

    struct FSeen { uint8 Mode = 1; double Side = 0.0; int SideTick = 0; int Builds = 0; };
    static std::map<void*, FSeen> Seen;
    FSeen& S = Seen[(void*)Pawn];

    if (!Pawn->HasCharacterMovement() || !Pawn->CharacterMovement || !Pawn->CharacterMovement->HasVelocity())
        return;

    const uint8 Mode = Pawn->CharacterMovement->MovementMode;
    const FVector V = Pawn->CharacterMovement->Velocity;
    const bool bFighting = Nearest < 3500.0 && BotIsHoldingAWeapon(Pawn);
    const int NewBuilds = GHumanBuilds - S.Builds;
    S.Builds = GHumanBuilds;

    if (bFighting)
    {
        const double A = 1.0 / 900.0;   // rolling average over about 30 s of fighting
        const bool bJumped = S.Mode == 1 && Mode == 3 && V.Z > 200.0;
        GHabits.JumpsPerSec += ((bJumped ? 30.0 : 0.0) - GHabits.JumpsPerSec) * A;
        GHabits.BuildsPerSec += ((double)NewBuilds * 30.0 - GHabits.BuildsPerSec) * A;
        GHabits.FightRange += (Nearest - GHabits.FightRange) * A;
        GHabits.Samples += 1.0;

        const double R = 3.14159265358979323846 / 180.0;
        const double Lateral = V.X * -sin(Yaw * R) + V.Y * cos(Yaw * R);
        if (fabs(Lateral) > 150.0)
        {
            const double Side = Lateral > 0.0 ? 1.0 : -1.0;
            if (Side != S.Side)
            {
                const int Held = GStormTick - S.SideTick;
                if (S.Side != 0.0 && Held > 2 && Held < 90)
                    GHabits.StrafeTicks += (Held - GHabits.StrafeTicks) * 0.08;
                S.Side = Side;
                S.SideTick = GStormTick;
            }
        }

        if (((int)GHabits.Samples % 900) == 0)
            LoadOrSaveHabits(true);
    }
    S.Mode = Mode;
}

static void BotJump(AFortPlayerPawnAthena* Pawn)
{
    if (!Pawn->HasCharacterMovement() || !Pawn->CharacterMovement || Pawn->CharacterMovement->MovementMode != 1)
        return;
    FVector Up{};
    Up.Z = 520.0;
    Pawn->LaunchCharacterJump(Up, false, nullptr, true);
}

// ---- recently built pieces, so bots can shoot down ramps and floors coming at them ----
struct FSeenBuild { AActor* Actor; FVector Loc; int Team; int Tick; bool bRampOrFloor; };
static std::vector<FSeenBuild> GRecentBuilds;

// every piece still standing, for finding skybases
static std::vector<FSeenBuild> GStandingBuilds;

static void RememberBuild(AActor* Actor, UClass* Class, const FVector& Loc, int Team)
{
    if (!Actor || !Class)
        return;
    GStandingBuilds.push_back({ Actor, Loc, Team, GStormTick, false });
    if (GStandingBuilds.size() > 3000)
        GStandingBuilds.erase(GStandingBuilds.begin(), GStandingBuilds.begin() + 500);
    const std::string Name = BotObjectName((const UObject*)Class);
    const bool bRF = Name.find("Stair") != std::string::npos || Name.find("Floor") != std::string::npos;
    GRecentBuilds.push_back({ Actor, Loc, Team, GStormTick, bRF });
    if (GRecentBuilds.size() > 200)
        GRecentBuilds.erase(GRecentBuilds.begin(), GRecentBuilds.begin() + 50);
}

void NotePlayerBuild(AActor* Actor, UClass* Class, const FVector& Loc, int Team, bool bHuman)
{
    if (bHuman)
        GHumanBuilds++;
    RememberBuild(Actor, Class, Loc, Team);
}

// True while the bot is busy shooting a build; the normal fire logic then stays out of the way.
static bool TickBotShootBuilds(AFortPlayerControllerAthena* Controller, AFortPlayerStateAthena* PS,
    AFortPlayerPawnAthena* Pawn, const FVector& Loc)
{
    struct FShred { AActor* Actor = nullptr; int Start = 0; int Ready = 0; int NextCheck = 0; float Health = 0.f; double Yaw = 0.0, Pitch = 0.0; };
    static std::map<void*, FShred> Shreds;
    FShred& S = Shreds[(void*)Pawn];

    auto Stop = [&]() { if (S.Actor) { BotTrigger(Pawn, false); BotStopAiming((::AAIController*)Controller); S.Actor = nullptr; } return false; };

    if (FConfiguration::BotDifficulty < 2 || !PS->HasTeamIndex() || !BotHoldingGun(Pawn) || BotIsReloading(Pawn) || BotIsHealing(Pawn))
        return Stop();

    const FSeenBuild* Best = nullptr;
    int Coming = 0;
    for (auto It = GRecentBuilds.rbegin(); It != GRecentBuilds.rend() && GStormTick - It->Tick < 150; ++It)
    {
        if (!It->bRampOrFloor || It->Team == (int)PS->TeamIndex || !ActorIsLive((const UObject*)It->Actor))
            continue;
        const double Dx = It->Loc.X - Loc.X, Dy = It->Loc.Y - Loc.Y;
        const double D = sqrt(Dx * Dx + Dy * Dy);
        if (D > 1600.0 || fabs(It->Loc.Z - Loc.Z) > 1200.0)
            continue;
        Coming++;
        if (!Best || D < sqrt(pow(Best->Loc.X - Loc.X, 2) + pow(Best->Loc.Y - Loc.Y, 2)))
            Best = &*It;
    }

    // one piece far away is not a rush
    if (!Best || (Coming < 2 && sqrt(pow(Best->Loc.X - Loc.X, 2) + pow(Best->Loc.Y - Loc.Y, 2)) > 800.0))
        return Stop();

    const double Deg = 180.0 / 3.14159265358979323846;
    if (S.Actor != Best->Actor)
    {
        const FRotator Now = ((::AAIController*)Controller)->GetControlRotation();
        BotTrigger(Pawn, false);
        S.Actor = Best->Actor;
        S.Yaw = Now.Yaw;
        S.Pitch = Now.Pitch > 180.0 ? Now.Pitch - 360.0 : Now.Pitch;
        S.Start = GStormTick;
        S.Ready = GStormTick + 6 + rand() % 8;   // notice it first
        S.NextCheck = S.Ready + 8;
        S.Health = BuildingHealth(S.Actor);
    }
    if (GStormTick - S.Start > 90)
        return Stop();

    const double Dx = Best->Loc.X - Loc.X, Dy = Best->Loc.Y - Loc.Y;
    const double WantYaw = atan2(Dy, Dx) * Deg + sin(GStormTick * 0.41) * 2.5;
    const double WantPitch = atan2(Best->Loc.Z + 120.0 - (Loc.Z + 60.0), sqrt(Dx * Dx + Dy * Dy) + 1.0) * Deg + sin(GStormTick * 0.57) * 2.0;
    double Turn = WantYaw - S.Yaw;
    while (Turn > 180.0) Turn -= 360.0;
    while (Turn < -180.0) Turn += 360.0;
    S.Yaw += Turn * 0.3;
    S.Pitch += (WantPitch - S.Pitch) * 0.3;

    FRotator Aim{};
    Aim.Pitch = S.Pitch;
    Aim.Yaw = S.Yaw;
    ((::AAIController*)Controller)->SetControlRotation(Aim);
    if (IsPlayerControllerBot((AActor*)Controller))
        KeepBotCameraOnItsEyes(Controller, Pawn, Aim);
    FRotator Face{};
    Face.Yaw = S.Yaw;
    Pawn->K2_SetActorRotation(Face, false);
    BotAimAt((::AAIController*)Controller, nullptr, Loc, S.Yaw, S.Pitch, sqrt(Dx * Dx + Dy * Dy));
    BotShotAim.erase((void*)Pawn);

    const bool bFire = GStormTick >= S.Ready && fabs(Turn) < 15.0;
    BotTrigger(Pawn, bFire);

    if (bFire && GStormTick >= S.NextCheck)
    {
        S.NextCheck = GStormTick + 8;
        // only apply damage ourselves if the bullets did not
        if (BuildingHealth(S.Actor) >= S.Health)
        {
            const float Now = BuildingHealth(S.Actor);
            if (Now <= 35.f)
                BotBreakBuild(S.Actor, Controller, Pawn);
            else
            {
                BotDamageBuilding(S.Actor, 35.f, Controller, Pawn);
                BotForceWallHealth(S.Actor, Now, 35.f);
                BotPlayWallDamageEffects(S.Actor, 35.f, Controller, Pawn);
            }
        }
        if (ActorIsLive((const UObject*)S.Actor))
            S.Health = BuildingHealth(S.Actor);
    }
    return true;
}

// Spray and pray at a skybase: pick a high enemy piece in sight, hose it in loose bursts, move to the next.
static bool TickBotSprayPray(AFortPlayerControllerAthena* Controller, AFortPlayerStateAthena* PS,
    AFortPlayerPawnAthena* Pawn, const FVector& Loc, bool bAllowed)
{
    struct FSpray
    {
        AActor* Actor = nullptr;
        FVector At{};
        int NextLook = 0, Ready = 0, Until = 0, NextHit = 0, NextWobble = 0;
        float Health = 0.f;
        double Yaw = 0.0, Pitch = 0.0, OffYaw = 0.0, OffPitch = 0.0;
    };
    static std::map<void*, FSpray> Sprays;
    FSpray& S = Sprays[(void*)Pawn];

    auto Stop = [&]()
        {
            if (S.Actor)
            {
                BotTrigger(Pawn, false);
                BotStopAiming((::AAIController*)Controller);
                BotTriggerUpTick[(void*)Pawn] = GStormTick;
                S.Actor = nullptr;
            }
            return false;
        };

    if (!bAllowed || !PS || FConfiguration::BotDifficulty < 2 || !PS->HasTeamIndex() || !BotHoldingGun(Pawn) ||
        BotIsReloading(Pawn) || BotIsHealing(Pawn) || (Pawn->HasbIsInsideSafeZone() && !Pawn->bIsInsideSafeZone))
        return Stop();

    const double Deg = 180.0 / 3.14159265358979323846;
    auto AI = (::AAIController*)Controller;

    if (S.Actor && (GStormTick > S.Until || !ActorIsLive((const UObject*)S.Actor) || BuildingHealth(S.Actor) <= 0.f))
        Stop();

    if (!S.Actor)
    {
        if (GStormTick < S.NextLook)
            return false;
        S.NextLook = GStormTick + 30 + rand() % 15;

        std::vector<const FSeenBuild*> High;
        for (auto& B : GStandingBuilds)
        {
            const double Dx = B.Loc.X - Loc.X, Dy = B.Loc.Y - Loc.Y;
            if (B.Team != (int)PS->TeamIndex && B.Loc.Z - Loc.Z > 1100.0 && Dx * Dx + Dy * Dy < 15000.0 * 15000.0 &&
                ActorIsLive((const UObject*)B.Actor) && BuildingHealth(B.Actor) > 0.f)
                High.push_back(&B);
        }

        // a few random ones are looked at; line of sight is not cheap
        for (int Try = 0; Try < 4 && !High.empty() && !S.Actor; Try++)
        {
            const FSeenBuild* Pick = High[rand() % High.size()];
            if (!AI->LineOfSightTo(Pick->Actor, FVector{}, false))
                continue;

            const FRotator Now = AI->GetControlRotation();
            S.Actor = Pick->Actor;
            S.At = Pick->Loc;
            S.Yaw = Now.Yaw;
            S.Pitch = Now.Pitch > 180.0 ? Now.Pitch - 360.0 : Now.Pitch;
            S.Ready = GStormTick + 5 + rand() % 10;
            S.Until = GStormTick + 90 + rand() % 90;
            S.NextHit = S.Ready + 6;
            S.Health = BuildingHealth(S.Actor);
        }

        if (!S.Actor)
            return false;
    }

    if (GStormTick >= S.NextWobble)
    {
        S.NextWobble = GStormTick + 4;
        S.OffYaw = (rand() % 61 - 30) * 0.1;     // up to 3 degrees either way
        S.OffPitch = (rand() % 51 - 25) * 0.1;
    }

    const double Dx = S.At.X - Loc.X, Dy = S.At.Y - Loc.Y;
    const double Flat = sqrt(Dx * Dx + Dy * Dy) + 1.0;
    double Turn = atan2(Dy, Dx) * Deg - S.Yaw;
    while (Turn > 180.0) Turn -= 360.0;
    while (Turn < -180.0) Turn += 360.0;
    S.Yaw += Turn * 0.25;
    S.Pitch += (atan2(S.At.Z + 100.0 - (Loc.Z + 60.0), Flat) * Deg - S.Pitch) * 0.25;

    FRotator Aim{};
    Aim.Pitch = S.Pitch + S.OffPitch;
    Aim.Yaw = S.Yaw + S.OffYaw;
    AI->SetControlRotation(Aim);
    if (IsPlayerControllerBot((AActor*)Controller))
        KeepBotCameraOnItsEyes(Controller, Pawn, Aim);
    FRotator Face{};
    Face.Yaw = Aim.Yaw;
    Pawn->K2_SetActorRotation(Face, false);
    BotAimAt(AI, nullptr, Loc, Aim.Yaw, Aim.Pitch, Flat);
    BotShotAim.erase((void*)Pawn);

    // long bursts with a short let-go between them
    const bool bFire = GStormTick >= S.Ready && fabs(Turn) < 15.0 && ((GStormTick - S.Ready) % 30) < 22;
    BotTrigger(Pawn, bFire);
    BotTriggerUpTick[(void*)Pawn] = GStormTick;   // marks these shots as meant

    if (bFire && GStormTick >= S.NextHit)
    {
        S.NextHit = GStormTick + 6;

        const float Now = BuildingHealth(S.Actor);
        if (Now < S.Health)
        {
            // the bullets did the damage themselves: only the effects are added
            BotPlayWallDamageEffects(S.Actor, S.Health - Now, Controller, Pawn);
            S.Health = Now;
        }
        else if (rand() % 100 < 65)   // the rest miss
        {
            const float Damage = 30.f;
            PlaySoundNearby(FindImpactSound("Wood", ""), S.At, 9000.0);

            if (Now <= Damage)
            {
                BotBreakBuild(S.Actor, Controller, Pawn);
                Stop();
                S.NextLook = GStormTick + 8;
                return true;
            }

            BotDamageBuilding(S.Actor, Damage, Controller, Pawn);
            BotForceWallHealth(S.Actor, Now, Damage);
            BotPlayWallDamageEffects(S.Actor, Damage, Controller, Pawn);
            S.Health = BuildingHealth(S.Actor);
        }
    }

    return true;
}

// Hurt and being shot: get out of there. Sticks for a few seconds so the bot doesn't dither.
static bool BotWantsToFlee(AFortPlayerControllerAthena* Controller, AFortPlayerPawnAthena* Pawn)
{
    static std::map<void*, int> Until;
    auto Hurt = BotLastDamager.find((void*)Controller);
    const float Life = Pawn->GetHealth() + Pawn->GetShield();
    // each bot has its own nerve
    const float Nerve = 45.f + (float)(BotPersonalSeed((void*)Pawn) % 35);
    if (FConfiguration::BotDifficulty >= 2 && Life < Nerve && Hurt != BotLastDamager.end() && GStormTick - Hurt->second.second < 30)
        Until[(void*)Pawn] = GStormTick + 90;
    return GStormTick < Until[(void*)Pawn];
}
