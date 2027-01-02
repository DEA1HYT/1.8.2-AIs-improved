#pragma once
// Included inside namespace BotAI (BotAI.cpp), after BotTraining.h.
// A small neural network (12 inputs, 16 hidden, 4 moves) shared by every bot. It learns from its own rewards
// (Q-learning), and from the ratings a spectator sends. It never learns by copying players.

enum { Brain_Push = 0, Brain_Strafe = 1, Brain_Retreat = 2, Brain_Crouch = 3, Brain_Moves = 4 };
static constexpr int kIn = 12, kHid = 16;

struct FBrainNet { float W1[kHid][kIn + 1] = {}; float W2[Brain_Moves][kHid + 1] = {}; };
static FBrainNet GNet;

struct FBrainBot
{
    float State[kIn] = {};
    int Move = Brain_Strafe;
    bool bHave = false;
    float Reward = 0.f;
    int NextTick = 0, LastFight = -100000, Hits = 0, MagMax = 0, Mag = -1;
    void* Pawn = nullptr;
    void* Weapon = nullptr;
    float Health = 0.f, Shield = 0.f, Dist = -1.f;
    int Mats = -1;
    double X = 0.0, Y = 0.0;
};
static std::map<void*, FBrainBot> GBrains;   // keyed by player state

static std::string BrainPath()
{
    char Dir[MAX_PATH] = {};
    const DWORD Len = GetEnvironmentVariableA("LOCALAPPDATA", Dir, MAX_PATH);
    return (Len && Len < MAX_PATH) ? std::string(Dir) + "\\FourEZeroH_brain.txt" : std::string("FourEZeroH_brain.txt");
}

static void BrainFile(bool bSave)
{
    FILE* F = nullptr;
    if (fopen_s(&F, BrainPath().c_str(), bSave ? "w" : "r") || !F)
        return;
    float* P = &GNet.W1[0][0];
    const size_t Count = sizeof(FBrainNet) / sizeof(float);
    FBrainNet Read;
    float* Q = &Read.W1[0][0];
    size_t Got = 0;
    for (size_t i = 0; i < Count; i++)
        if (bSave) fprintf(F, "%.7g\n", P[i]);
        else if (fscanf_s(F, "%f", &Q[i]) == 1) Got++;
    fclose(F);
    if (!bSave && Got == Count)
        GNet = Read;
}

static void BrainInit()
{
    static bool bDone = false;
    if (bDone) return;
    bDone = true;
    auto R = [] { return ((rand() % 2001) - 1000) / 4000.f; };
    for (auto& Row : GNet.W1) for (auto& W : Row) W = R();
    for (auto& Row : GNet.W2) for (auto& W : Row) W = R() * 0.2f;
    BrainFile(false);
}

static void BrainForward(const float* S, float* H, float* Q)
{
    for (int h = 0; h < kHid; h++)
    {
        float V = GNet.W1[h][kIn];
        for (int i = 0; i < kIn; i++) V += GNet.W1[h][i] * S[i];
        H[h] = tanhf(V);
    }
    for (int a = 0; a < Brain_Moves; a++)
    {
        float V = GNet.W2[a][kHid];
        for (int h = 0; h < kHid; h++) V += GNet.W2[a][h] * H[h];
        Q[a] = V;
    }
}

// one gradient step pulling Q(S, Move) towards Target
static void BrainLearn(const float* S, int Move, float Target, float Rate)
{
    float H[kHid], Q[Brain_Moves];
    BrainForward(S, H, Q);
    float Err = Target - Q[Move];
    Err = Err > 1.f ? 1.f : Err < -1.f ? -1.f : Err;
    for (int h = 0; h < kHid; h++)
    {
        const float Back = Err * GNet.W2[Move][h] * (1.f - H[h] * H[h]);
        GNet.W2[Move][h] += Rate * Err * H[h];
        for (int i = 0; i < kIn; i++) GNet.W1[h][i] += Rate * Back * S[i];
        GNet.W1[h][kIn] += Rate * Back;
    }
    GNet.W2[Move][kHid] += Rate * Err;
}

static void BrainEvent(void* State, float Reward)
{
    auto It = GBrains.find(State);
    if (It != GBrains.end()) It->second.Reward += Reward;
}

static void BrainHit(void* State)
{
    auto It = GBrains.find(State);
    if (It == GBrains.end()) return;
    It->second.Hits++;
    It->second.Reward += 2.5f;
}

static void BrainStuck(void* Pawn)
{
    for (auto& B : GBrains)
        if (B.second.Pawn == Pawn) { B.second.Reward -= 1.f; return; }
}

static void BrainPiece(void* State, AActor* Pawn, double PieceZ)
{
    BrainEvent(State, Pawn && PieceZ > Pawn->K2_GetActorLocation().Z + 50.0 ? 1.1f : 1.f);
}

// Reloading early in a fight is bad; reloading once the fight is over is good.
static void BrainReload(AActor* Pawn, AActor* Weapon)
{
    for (auto& It : GBrains)
    {
        FBrainBot& B = It.second;
        if (B.Pawn != (void*)Pawn) continue;
        static std::map<void*, int> Last;
        int& When = Last[It.first];
        if (GStormTick >= When && GStormTick - When < 90) return;
        When = GStormTick;
        const int32* Ammo = WeaponAmmoCount(Weapon);
        const int Since = GStormTick - B.LastFight;
        if (Ammo && *Ammo > 0 && Since <= 60) B.Reward -= 0.5f;
        else if (Since > 60 && Since < 300) B.Reward += 5.f;
        return;
    }
}

// -1 while the network has nothing to say about this bot
static int BrainMove(void* Pawn)
{
    for (auto& B : GBrains)
        if (B.second.Pawn == Pawn && B.second.bHave) return B.second.Move;
    return -1;
}

// Sensible starting instincts, so that an untrained network does not make silly choices. Learning shifts them.
static int BrainChoose(const float* S)
{
    const float Life = (S[0] + S[1]) * 0.5f, Dist = S[4];
    const bool bDry = S[2] < 0.05f;
    float H[kHid], Q[Brain_Moves];
    BrainForward(S, H, Q);
    const bool bCanRun = Life < 0.5f || bDry;
    const float Prior[Brain_Moves] = {
        (Life > 0.55f && !bDry ? 0.6f : 0.f) + (Dist > 0.3f ? 0.3f : 0.f),
        0.5f,
        bCanRun ? (Life < 0.25f ? 1.2f : 0.5f) : -100.f,
        (Dist > 0.2f && !bDry) ? 0.35f : -0.3f };
    int Best = Brain_Strafe;
    float BestV = -1000.f;
    for (int a = 0; a < Brain_Moves; a++)
    {
        const float Learned = Q[a] > 1.f ? 1.f : Q[a] < -1.f ? -1.f : Q[a];
        if (Prior[a] + Learned > BestV) { BestV = Prior[a] + Learned; Best = a; }
    }
    if ((rand() % 100) < 6)
    {
        const int Try = rand() % Brain_Moves;
        if (Try != Brain_Retreat || bCanRun) Best = Try;
    }
    return Best;
}

static int BrainMats(AFortInventory* Inventory)
{
    int Total = 0;
    auto& Entries = Inventory->Inventory.ReplicatedEntries;
    for (int e = 0; e < Entries.Num(); e++)
    {
        auto& Entry = Entries.Get(e, FFortItemEntry::Size());
        if (!Entry.ItemDefinition) continue;
        const std::string Name = BotObjectName((const UObject*)Entry.ItemDefinition);
        if (Name == "WoodItemData" || Name == "StoneItemData" || Name == "MetalItemData")
            Total += Entry.HasCount() ? (int)Entry.Count : 0;
    }
    return Total;
}

// Once per game tick; every bot is looked at about once a second.
static void BrainTick(AFortGameStateAthena* GameState)
{
    if (!GameState || !GameState->HasPlayerArray()) return;
    BrainInit();

    std::vector<std::pair<void*, AFortPlayerControllerAthena*>> Alive;
    for (int i = 0; i < GameState->PlayerArray.Num(); i++)
    {
        auto PS = (AFortPlayerStateAthena*)GameState->PlayerArray[i];
        auto C = PS ? (AFortPlayerControllerAthena*)PS->Owner : nullptr;
        auto P = C ? (AFortPlayerPawnAthena*)C->Pawn : nullptr;
        if (P && P->GetHealth() > 0.f) Alive.push_back({ (void*)PS, C });
    }

    for (auto& Me : Alive)
    {
        auto Controller = Me.second;
        if (!IsPlayerControllerBot((AActor*)Controller) || !Controller->WorldInventory) continue;
        auto Pawn = (AFortPlayerPawnAthena*)Controller->Pawn;
        FBrainBot& B = GBrains[Me.first];
        if (B.Pawn != (void*)Pawn) { B = FBrainBot{}; B.Pawn = (void*)Pawn; }
        if (GStormTick < B.NextTick) continue;
        B.NextTick = GStormTick + 30;

        const FVector At = Pawn->K2_GetActorLocation();
        const float Health = Pawn->GetHealth(), Shield = Pawn->GetShield();

        AFortPlayerPawnAthena* Enemy = nullptr;
        double Near = 1e18;
        for (auto& Other : Alive)
        {
            if (Other.first == Me.first) continue;
            auto P = (AFortPlayerPawnAthena*)Other.second->Pawn;
            const FVector L = P->K2_GetActorLocation();
            const double D = sqrt((L.X - At.X) * (L.X - At.X) + (L.Y - At.Y) * (L.Y - At.Y) + (L.Z - At.Z) * (L.Z - At.Z));
            if (D < Near) { Near = D; Enemy = P; }
        }
        const bool bFight = Enemy && Near < 6000.0;
        if (bFight) B.LastFight = GStormTick;

        auto Facing = [](AFortPlayerControllerAthena* C, const FVector& From, const FVector& To)
        {
            const FRotator R = ((::AAIController*)C)->GetControlRotation();
            const double Want = atan2(To.Y - From.Y, To.X - From.X) * 57.29577951;
            return fabs(fmod(Want - R.Yaw + 900.0, 360.0) - 180.0) < 12.0;
        };
        bool bAiming = false, bAimedAt = false;
        if (bFight)
        {
            const FVector L = Enemy->K2_GetActorLocation();
            bAiming = Facing(Controller, At, L);
            for (auto& Other : Alive)
                if (Other.second->Pawn == (void*)Enemy) bAimedAt = Facing(Other.second, L, At);
        }

        auto Weapon = (Pawn->HasCurrentWeapon() && Pawn->CurrentWeapon) ? (AActor*)Pawn->CurrentWeapon : nullptr;
        int32* Ammo = WeaponAmmoCount(Weapon);
        const int Mag = Ammo ? *Ammo : -1;
        if ((void*)Weapon != B.Weapon) { B.Weapon = (void*)Weapon; B.MagMax = 0; B.Mag = -1; }
        if (Mag > B.MagMax) B.MagMax = Mag;
        const int Fired = (B.Mag >= 0 && Mag >= 0 && Mag < B.Mag) ? B.Mag - Mag : 0;
        const int Mats = BrainMats(Controller->WorldInventory);
        const double Moved = B.bHave ? sqrt((At.X - B.X) * (At.X - B.X) + (At.Y - B.Y) * (At.Y - B.Y)) : 0.0;

        float R = B.Reward;
        if (B.bHave)
        {
            if (Moved < 60.0) R -= 0.2f;
            if (B.Mats >= 0 && Mats > B.Mats)
                R += Mats < 300 ? 3.f : Mats < 400 ? 1.f : Mats > 500 ? -0.5f : 0.f;
            if (Mag >= 0 && B.MagMax > 0) R += Mag >= B.MagMax ? 1.f : (Mag * 4 <= B.MagMax ? -0.1f : 0.f);
            if (bFight && B.Dist >= 0.f)
            {
                if (Near < B.Dist - 100.0) R += 1.f;
                else if (Near > B.Dist + 100.0) R -= 1.f;
            }
            if (bAiming) R += 1.f;
            if (bFight && Fired > 0)
            {
                R += 0.8f;
                if (B.Hits == 0) R -= 1.f;
            }
            if (bAimedAt) R += Moved > 150.0 ? 0.5f - 0.1f : -0.1f;
            if (Health < B.Health - 0.5f) R -= 0.5f;
            if (Health > B.Health + 0.5f || Shield > B.Shield + 0.5f) R += 5.f;
            if (BotIsHealing(Pawn)) R += 0.6f;   // bots crouch while using consumables
            if (B.Move == Brain_Retreat)
                R += (B.Health + B.Shield) < 75.f ? 0.1f : (B.Health >= 75.f ? -5.f : 0.f);
        }

        float S[kIn] = {
            Health / 100.f, Shield / 100.f,
            (B.MagMax > 0 && Mag >= 0) ? (float)Mag / B.MagMax : 0.f,
            Mats > 1000 ? 1.f : Mats / 1000.f,
            bFight ? (float)(Near / 6000.0) : 1.f,
            bFight ? 1.f : 0.f, bAiming ? 1.f : 0.f, bAimedAt ? 1.f : 0.f,
            Moved > 150.0 ? 1.f : 0.f, BotIsHealing(Pawn) ? 1.f : 0.f,
            (Pawn->HasbIsInsideSafeZone() && !Pawn->bIsInsideSafeZone) ? 1.f : 0.f,
            B.Hits > 0 ? 1.f : 0.f };

        if (B.bHave && (bFight || R != 0.f))
        {
            float H[kHid], Q[Brain_Moves];
            BrainForward(S, H, Q);
            float Max = Q[0];
            for (float V : Q) if (V > Max) Max = V;
            if (Max > 1.f) Max = 1.f;
            BrainLearn(B.State, B.Move, R / 15.f + 0.85f * Max, 0.01f);
        }

        memcpy(B.State, S, sizeof(S));
        B.Move = BrainChoose(S);
        B.bHave = true;
        B.Reward = 0.f;
        B.Hits = 0;
        B.Health = Health; B.Shield = Shield; B.Mats = Mats; B.Mag = Mag;
        B.Dist = bFight ? (float)Near : -1.f;
        B.X = At.X; B.Y = At.Y;
    }

    static int SaveAt = 0;
    if (!Alive.empty() && (GStormTick >= SaveAt || SaveAt - GStormTick > 1800))
    {
        SaveAt = GStormTick + 1800;
        BrainFile(true);
    }
}

// "cheat rate <good|bad> <last|push|strafe|retreat|crouch> <why>", from a player spectating a bot
void RateCommand(AFortPlayerControllerAthena* Controller, const char* Args)
{
    if (!Controller) return;
    auto Say = [&](const std::string& T)
    {
        const std::wstring W(T.begin(), T.end());
        Controller->ClientMessage(FString(W.c_str()), FName(), 8.f);
        LogLine("[BRAIN] %s", T.c_str());
    };

    std::string A = Args ? Args : "";
    auto Take = [&]
    {
        const size_t Sp = A.find(' ');
        std::string Word = A.substr(0, Sp);
        A = Sp == std::string::npos ? std::string() : A.substr(Sp + 1);
        return Word;
    };
    const std::string Verdict = Take(), What = Take(), Why = A;
    if (Verdict != "good" && Verdict != "bad")
        return Say("Usage: rate <good|bad> <last|push|strafe|retreat|crouch> <why>");

    auto View = (void*)Controller->GetViewTarget();
    for (auto& It : GBrains)
    {
        FBrainBot& B = It.second;
        if (!View || B.Pawn != View || !B.bHave) continue;

        const int Move = What == "push" ? Brain_Push : What == "strafe" ? Brain_Strafe : What == "retreat" ? Brain_Retreat
            : What == "crouch" ? Brain_Crouch : B.Move;
        for (int i = 0; i < 8; i++)
            BrainLearn(B.State, Move, Verdict == "good" ? 1.f : -1.f, 0.02f);
        BrainFile(true);
        B.Move = BrainChoose(B.State);

        static const char* Names[] = { "pushing", "strafing", "running away", "crouch shooting" };
        return Say(SafeNameOf((AFortPlayerStateAthena*)It.first) + ": " + (Verdict == "good" ? "Thanks, more " : "Got it, less ")
            + Names[Move] + " like that." + (Why.empty() ? "" : " (You said: " + Why + ")"));
    }
    Say("Spectate a living bot first, then rate it.");
}
