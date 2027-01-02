#pragma once
// Included inside namespace BotAI (BotAI.cpp), after SetBotVelocity.
// Training: a real player presses Start in the F3 menu and builds. Every run is recorded (where they moved, where
// they looked, which pieces went down and when), and bots replay those runs, turned to face their enemy.

enum { Train_Nineties = 0, Train_Rush = 1, Train_Skybase = 2, Train_Styles = 3 };
enum { Piece_Wall = 0, Piece_Floor = 1, Piece_Stair = 2, Piece_Roof = 3 };

static constexpr size_t kClipsKept = 12;          // newest runs kept per style
static constexpr size_t kClipMaxFrames = 3600;    // 2 minutes per run
static constexpr size_t kClipMaxPieces = 600;

struct FClipFrame { double X, Y, Z, Yaw, Pitch; int Mode; };          // Z is the feet
struct FClipPiece { int Frame, Kind; double X, Y, Z, Yaw; int Mirrored; };
struct FClip
{
    double PhaseX = 256.0, PhaseY = 256.0, PhaseZ = 0.0;   // where tile centres and floor levels sit on the map
    std::vector<FClipFrame> Frames;   // X/Y/Z are relative to the starting tile and floor level
    std::vector<FClipPiece> Pieces;
};

static std::vector<std::shared_ptr<const FClip>> GClips[Train_Styles];

static const char* TrainName(int Style)
{
    static const char* Names[Train_Styles] = { "90s", "ramp rush", "skybase" };
    return Names[Style];
}

static std::string TrainingPath()
{
    char Dir[MAX_PATH] = {};
    const DWORD Len = GetEnvironmentVariableA("LOCALAPPDATA", Dir, MAX_PATH);
    return (Len && Len < MAX_PATH) ? std::string(Dir) + "\\FourEZeroH_training.txt" : std::string("FourEZeroH_training.txt");
}

static void SaveTraining()
{
    FILE* F = nullptr;
    if (fopen_s(&F, TrainingPath().c_str(), "w") || !F)
    {
        LogLine("[TRAIN] Could not write the training file.");
        return;
    }

    fprintf(F, "FourEZeroH-training 1\n");
    for (int s = 0; s < Train_Styles; s++)
        for (auto& C : GClips[s])
        {
            fprintf(F, "clip %d %f %f %f %d %d\n", s, C->PhaseX, C->PhaseY, C->PhaseZ, (int)C->Frames.size(), (int)C->Pieces.size());
            for (auto& P : C->Frames)
                fprintf(F, "%.1f %.1f %.1f %.1f %.1f %d\n", P.X, P.Y, P.Z, P.Yaw, P.Pitch, P.Mode);
            for (auto& P : C->Pieces)
                fprintf(F, "%d %d %.1f %.1f %.1f %.1f %d\n", P.Frame, P.Kind, P.X, P.Y, P.Z, P.Yaw, P.Mirrored);
        }
    fclose(F);
}

static void LoadTraining()
{
    static bool bLoaded = false;
    if (bLoaded)
        return;
    bLoaded = true;

    FILE* F = nullptr;
    if (fopen_s(&F, TrainingPath().c_str(), "r") || !F)
        return;

    int Version = 0;
    if (fscanf_s(F, " FourEZeroH-training %d", &Version) == 1 && Version == 1)
    {
        int Style = 0, Frames = 0, Pieces = 0;
        double Px = 0.0, Py = 0.0, Pz = 0.0;

        while (fscanf_s(F, " clip %d %lf %lf %lf %d %d", &Style, &Px, &Py, &Pz, &Frames, &Pieces) == 6)
        {
            if (Style < 0 || Style >= Train_Styles || Frames <= 0 || Frames > (int)kClipMaxFrames ||
                Pieces <= 0 || Pieces > (int)kClipMaxPieces)
                break;

            auto C = std::make_shared<FClip>();
            C->PhaseX = Px; C->PhaseY = Py; C->PhaseZ = Pz;
            C->Frames.resize(Frames);
            C->Pieces.resize(Pieces);

            bool bGood = true;
            for (auto& P : C->Frames)
                bGood = bGood && fscanf_s(F, "%lf %lf %lf %lf %lf %d", &P.X, &P.Y, &P.Z, &P.Yaw, &P.Pitch, &P.Mode) == 6;
            for (auto& P : C->Pieces)
                bGood = bGood && fscanf_s(F, "%d %d %lf %lf %lf %lf %d", &P.Frame, &P.Kind, &P.X, &P.Y, &P.Z, &P.Yaw, &P.Mirrored) == 7;

            if (!bGood)
                break;

            GClips[Style].push_back(C);
        }
    }
    fclose(F);
}

// ---------------- recording ----------------
struct FTrainSession
{
    bool bOn = false;        // Start was pressed
    bool bRun = false;       // a run is being recorded (from its first piece until the player pauses or falls)
    int Style = 0;
    int Kept = 0;            // runs kept since Start
    int LastPieceTick = 0;
    size_t LastPieceFrame = 0;
    double MaxFeet = 0.0;
    void* Pawn = nullptr;
    FClip Run;               // absolute positions until the run ends
};

static std::map<void*, FTrainSession> GTrainers;   // keyed by controller

static void TrainSay(AFortPlayerControllerAthena* Controller, const std::string& Text)
{
    if (!Controller)
        return;
    const std::wstring Wide = L"[Training] " + std::wstring(Text.begin(), Text.end());
    Controller->ClientMessage(FString(Wide.c_str()), FName(), 8.f);
    LogLine("[TRAIN] %s", Text.c_str());
}

static void EndRun(AFortPlayerControllerAthena* Controller, FTrainSession& S)
{
    if (!S.bRun)
        return;
    S.bRun = false;

    FClip C = std::move(S.Run);
    S.Run = FClip{};

    if (C.Frames.empty() || C.Pieces.empty())
        return;

    // keep one second after the last piece, but not a drop off the build
    const size_t Last = S.LastPieceFrame < C.Frames.size() ? S.LastPieceFrame : C.Frames.size() - 1;
    size_t End = Last + 1;
    while (End < C.Frames.size() && End <= Last + 30 && C.Frames[End].Z > C.Frames[Last].Z - 200.0)
        End++;
    C.Frames.resize(End);
    for (auto& P : C.Pieces)
        if (P.Frame >= (int)End)
            P.Frame = (int)End - 1;

    const FClipFrame Start = C.Frames.front();
    double Top = Start.Z, Reach = 0.0;
    for (auto& P : C.Frames)
    {
        if (P.Z > Top) Top = P.Z;
        const double D = sqrt((P.X - Start.X) * (P.X - Start.X) + (P.Y - Start.Y) * (P.Y - Start.Y));
        if (D > Reach) Reach = D;
    }

    int Stairs = 0;
    for (auto& P : C.Pieces)
        Stairs += P.Kind == Piece_Stair ? 1 : 0;

    const double Rise = Top - Start.Z;
    const char* Why = nullptr;
    if (S.Style == Train_Nineties && (C.Pieces.size() < 6 || Rise < 300.0 || Stairs < 1))
        Why = "90s need at least 6 pieces, a stair, and one level of height";
    else if (S.Style == Train_Rush && (C.Pieces.size() < 4 || Stairs < 2 || Reach < 700.0))
        Why = "a ramp rush needs at least 2 stairs and some distance covered";
    else if (S.Style == Train_Skybase && (C.Pieces.size() < 8 || Rise < 700.0))
        Why = "a skybase needs at least 8 pieces and two levels of height";

    if (Why)
    {
        TrainSay(Controller, std::string("that run was not kept: ") + Why + ".");
        return;
    }

    C.PhaseZ = GGridZ;
    const double PivotX = OnGrid(Start.X, 512.0, C.PhaseX);
    const double PivotY = OnGrid(Start.Y, 512.0, C.PhaseY);
    const double BaseZ = floor((Start.Z + 96.0 - C.PhaseZ) / kFloor) * kFloor + C.PhaseZ;

    for (auto& P : C.Frames) { P.X -= PivotX; P.Y -= PivotY; P.Z -= BaseZ; }
    for (auto& P : C.Pieces) { P.X -= PivotX; P.Y -= PivotY; P.Z -= BaseZ; }

    char Text[200];
    snprintf(Text, sizeof(Text), "learned a %s run: %d pieces, %d level(s) up, %.1f seconds.",
        TrainName(S.Style), (int)C.Pieces.size(), (int)((Rise + 50.0) / kFloor), (double)C.Frames.size() / 30.0);

    auto& List = GClips[S.Style];
    List.push_back(std::make_shared<FClip>(std::move(C)));
    if (List.size() > kClipsKept)
        List.erase(List.begin());

    S.Kept++;
    SaveTraining();
    TrainSay(Controller, Text);
}

// Called for every piece a real player places.
void TrainPiece(AFortPlayerControllerAthena* Controller, AActor* Actor, UClass* Class, const FVector& Loc, double Yaw, bool bMirrored)
{
    auto It = GTrainers.find((void*)Controller);
    if (It == GTrainers.end() || !It->second.bOn || !Actor || !Class)
        return;

    FTrainSession& S = It->second;
    auto Pawn = (AFortPlayerPawnAthena*)Controller->Pawn;
    if (!Pawn)
        return;

    const std::string Name = BotObjectName((const UObject*)Class);
    const int Kind = Name.find("Stair") != std::string::npos ? Piece_Stair : Name.find("Floor") != std::string::npos ? Piece_Floor
        : Name.find("Roof") != std::string::npos ? Piece_Roof : Piece_Wall;

    if (!S.bRun)
    {
        S.bRun = true;
        S.Run = FClip{};
        S.Run.PhaseX = GGridX;
        S.Run.PhaseY = GGridY;
        S.Pawn = (void*)Pawn;
        const FVector At = Pawn->K2_GetActorLocation();
        const FRotator Look = ((::AAIController*)Controller)->GetControlRotation();
        const double Feet = At.Z - BotHalfHeight(Pawn);
        S.Run.Frames.push_back({ At.X, At.Y, Feet, Look.Yaw, Look.Pitch > 180.0 ? Look.Pitch - 360.0 : Look.Pitch, 1 });
        S.MaxFeet = Feet;
    }

    if (S.Run.Pieces.size() >= kClipMaxPieces)
        return;

    // The middle of a floor, stair or roof is the middle of its tile: measured, as not all turn about their centre.
    if (Kind != Piece_Wall)
    {
        auto Fn = ((UObject*)Actor)->GetFunction("GetActorBounds");
        struct { bool bOnlyColliding; float Origin[3]; float Extent[3]; } Bounds{};
        if (Fn)
        {
            ((UObject*)Actor)->ProcessEvent((UFunction*)Fn, &Bounds);
            if (Bounds.Extent[0] > 0.f && Bounds.Extent[1] > 0.f)
            {
                auto Phase = [](double V) { return fmod(fmod(V, 512.0) + 512.0, 512.0); };
                S.Run.PhaseX = Phase(Bounds.Origin[0]);
                S.Run.PhaseY = Phase(Bounds.Origin[1]);
            }
        }
    }

    S.Run.Pieces.push_back({ (int)S.Run.Frames.size(), Kind, Loc.X, Loc.Y, Loc.Z, Yaw, bMirrored ? 1 : 0 });
    S.LastPieceFrame = S.Run.Frames.size();
    S.LastPieceTick = GStormTick;
}

// Once per game tick.
static void TrainTick(AFortGameStateAthena* GameState)
{
    if (GTrainers.empty() || !GameState || !GameState->HasPlayerArray())
        return;

    for (int i = 0; i < GameState->PlayerArray.Num(); i++)
    {
        auto PS = (AFortPlayerStateAthena*)GameState->PlayerArray[i];
        if (!PS || !PS->Owner)
            continue;

        auto Controller = (AFortPlayerControllerAthena*)PS->Owner;
        auto It = GTrainers.find((void*)Controller);
        if (It == GTrainers.end() || !It->second.bRun)
            continue;

        FTrainSession& S = It->second;
        auto Pawn = (AFortPlayerPawnAthena*)Controller->Pawn;
        if (!Pawn || (void*)Pawn != S.Pawn || Pawn->GetHealth() <= 0.f)
        {
            EndRun(Controller, S);
            continue;
        }

        const FVector At = Pawn->K2_GetActorLocation();
        const double Feet = At.Z - BotHalfHeight(Pawn);
        const FRotator Look = ((::AAIController*)Controller)->GetControlRotation();
        int Mode = 1;
        if (Pawn->HasCharacterMovement() && Pawn->CharacterMovement && Pawn->CharacterMovement->HasMovementMode())
            Mode = Pawn->CharacterMovement->MovementMode;

        S.Run.Frames.push_back({ At.X, At.Y, Feet, Look.Yaw, Look.Pitch > 180.0 ? Look.Pitch - 360.0 : Look.Pitch, Mode });
        if (Feet > S.MaxFeet)
            S.MaxFeet = Feet;

        // a pause (longer for skybases) or a fall ends the run; the next piece starts a new one
        const int Pause = S.Style == Train_Skybase ? 180 : 90;
        if (GStormTick - S.LastPieceTick > Pause || Feet < S.MaxFeet - 700.0 || S.Run.Frames.size() >= kClipMaxFrames)
            EndRun(Controller, S);
    }
}

// "cheat train <90s|rush|skybase>", "cheat train stop", "cheat train clear <style>", "cheat train status"
void TrainCommand(AFortPlayerControllerAthena* Controller, const char* Args)
{
    if (!Controller)
        return;
    LoadTraining();

    std::string A = Args ? Args : "";
    for (auto& c : A)
        c = (char)tolower((unsigned char)c);

    const bool bClear = A.rfind("clear ", 0) == 0;
    if (bClear)
        A = A.substr(6);

    const int Style = A == "90s" ? Train_Nineties : A == "rush" ? Train_Rush : A == "skybase" ? Train_Skybase : -1;

    auto Stored = [](int s) { return std::to_string(GClips[s].size()) + " " + TrainName(s); };
    const std::string Totals = "stored runs: " + Stored(0) + ", " + Stored(1) + ", " + Stored(2) + ".";

    if (bClear && Style >= 0)
    {
        if (!IsServerOwner(Controller))
        {
            TrainSay(Controller, "only the server owner can forget training.");
            return;
        }
        GClips[Style].clear();
        SaveTraining();
        TrainSay(Controller, std::string("forgot every ") + TrainName(Style) + " run.");
        return;
    }

    auto It = GTrainers.find((void*)Controller);

    if (A == "stop")
    {
        if (It == GTrainers.end() || !It->second.bOn)
        {
            TrainSay(Controller, "was not recording. " + Totals);
            return;
        }
        FTrainSession& S = It->second;
        EndRun(Controller, S);
        S.bOn = false;
        const std::string Done = "stopped. " + std::to_string(S.Kept) + " new " + TrainName(S.Style) + " run(s). ";
        TrainSay(Controller, Done + "stored runs: " + Stored(0) + ", " + Stored(1) + ", " + Stored(2) + ".");
        return;
    }

    if (Style >= 0)
    {
        FTrainSession& S = GTrainers[(void*)Controller];
        EndRun(Controller, S);
        S = FTrainSession{};
        S.bOn = true;
        S.Style = Style;
        TrainSay(Controller, std::string("recording ") + TrainName(Style) + ". Build, and pause between runs. Flat ground works best.");
        return;
    }

    TrainSay(Controller, Totals);
}

// ---------------- replaying ----------------
struct FReplay
{
    std::shared_ptr<const FClip> Clip;
    size_t Frame = 0, Next = 0;
    int Turn = 0;                 // quarter turns from the way it was recorded
    double PivotX = 0.0, PivotY = 0.0, BaseZ = 0.0;
    double OffX = 0.0, OffY = 0.0;   // where the bot stood, eased out over the first moments
    int NoGround = 0, Placed = 0;
};

static void TurnXY(int Turn, double X, double Y, double& OutX, double& OutY)
{
    switch (Turn & 3)
    {
    case 1: OutX = -Y; OutY = X; break;
    case 2: OutX = -X; OutY = -Y; break;
    case 3: OutX = Y; OutY = -X; break;
    default: OutX = X; OutY = Y; break;
    }
}

// Picks a learned run and turns it towards WantYaw. False if nothing is learned or there is no room for it here.
static bool StartReplay(FReplay& R, int Style, AFortPlayerPawnAthena* Pawn, const FVector& Loc, double WantYaw)
{
    LoadTraining();
    if (GClips[Style].empty())
        return false;

    R = FReplay{};
    R.Clip = GClips[Style][rand() % GClips[Style].size()];
    const FClip& C = *R.Clip;

    const double Feet = Loc.Z - BotHalfHeight(Pawn);
    const double Dx = C.Frames.back().X - C.Frames.front().X, Dy = C.Frames.back().Y - C.Frames.front().Y;
    const double Forward = sqrt(Dx * Dx + Dy * Dy) > 700.0 ? atan2(Dy, Dx) * 180.0 / 3.14159265358979323846 : C.Frames.front().Yaw;
    const int Best = (int)lround((WantYaw - Forward) / 90.0);

    R.PivotX = OnGrid(Loc.X, 512.0, C.PhaseX);
    R.PivotY = OnGrid(Loc.Y, 512.0, C.PhaseY);
    R.BaseZ = floor((Feet + 96.0 - C.PhaseZ) / kFloor) * kFloor + C.PhaseZ;

    // a hill, tree or house in the way? Try the other directions.
    static const int Tries[4] = { 0, 1, -1, 2 };
    for (int t = 0; t < 4; t++)
    {
        R.Turn = (Best + Tries[t] + 8) & 3;
        bool bRoom = true;

        for (size_t i = 0; bRoom && BotTraceAvailable() && i < C.Frames.size(); i += 15)
        {
            double X, Y, Hit = 0.0;
            TurnXY(R.Turn, C.Frames[i].X, C.Frames[i].Y, X, Y);
            const double Z = R.BaseZ + C.Frames[i].Z;
            bRoom = !BotGroundBelow(Pawn, R.PivotX + X, R.PivotY + Y, Z + 500.0, Z + 120.0, Hit);
        }

        if (bRoom)
        {
            double X, Y;
            TurnXY(R.Turn, C.Frames.front().X, C.Frames.front().Y, X, Y);
            R.OffX = Loc.X - (R.PivotX + X);
            R.OffY = Loc.Y - (R.PivotY + Y);
            return true;
        }
    }
    return false;
}

// One tick of a replay: 0 = still going, 1 = finished, -1 = it cannot go on.
static int TickReplay(FReplay& R, AFortPlayerControllerAthena* Controller, AFortPlayerStateAthena* PS, AFortPlayerPawnAthena* Pawn,
    const FBuildSet& Set, const FVector& Loc, std::vector<std::pair<AActor*, float>>* Pieces = nullptr)
{
    const FClip& C = *R.Clip;
    if (R.Frame >= C.Frames.size())
        return 1;

    const FClipFrame& Now = C.Frames[R.Frame];
    const double Half = BotHalfHeight(Pawn);

    while (R.Next < C.Pieces.size() && C.Pieces[R.Next].Frame <= (int)R.Frame)
    {
        const FClipPiece& P = C.Pieces[R.Next++];
        UClass* Class = P.Kind == Piece_Wall ? Set.Wall : P.Kind == Piece_Floor ? Set.Floor : P.Kind == Piece_Stair ? Set.Stair : Set.Roof;
        if (!Class)
            continue;

        double X, Y;
        TurnXY(R.Turn, P.X, P.Y, X, Y);
        const FVector At(R.PivotX + X, R.PivotY + Y, R.BaseZ + P.Z);
        const double Yaw = P.Yaw + (double)R.Turn * 90.0;

        auto Piece = SpawnPieceRaw(Class, At, Yaw, Controller, PS);
        // the first piece has to pass the game's rules; after that a refusal is usually its own box getting in the way
        if (!Piece && R.Placed > 0)
            Piece = SpawnPieceRaw(Class, At, Yaw, Controller, PS, false);

        if (Piece)
        {
            if (P.Mirrored)
                Piece->SetMirrored(true);
            R.Placed++;
            if (Pieces && (P.Kind == Piece_Floor || P.Kind == Piece_Stair))
                Pieces->push_back({ (AActor*)Piece, 0.f });
        }
        else if (R.Placed == 0 && R.Next >= 3)
            return -1;
    }

    double X, Y;
    TurnXY(R.Turn, Now.X, Now.Y, X, Y);
    const double Ease = R.Frame < 10 ? 1.0 - (double)R.Frame / 10.0 : 0.0;
    const double NX = R.PivotX + X + R.OffX * Ease;
    const double NY = R.PivotY + Y + R.OffY * Ease;
    const double NZ = R.BaseZ + Now.Z + Half + 4.0;

    // if the piece under its feet has been shot out, stop instead of walking on air
    if (Now.Mode == 1 && R.Frame > 10 && BotTraceAvailable())
    {
        double Ground = 0.0;
        R.NoGround = BotGroundBelow(Pawn, NX, NY, NZ, NZ - Half - 160.0, Ground) ? 0 : R.NoGround + 1;
        if (R.NoGround > 10)
        {
            SetBotMoveMode(Pawn, 3);
            return -1;
        }
    }

    const FVector To(NX, NY, NZ);
    Pawn->K2_SetActorLocation(To, false, (void*)nullptr, true);
    SetBotMoveMode(Pawn, Now.Mode == 3 ? 3 : 1);
    SetBotVelocity(Pawn, (NX - Loc.X) * 30.0, (NY - Loc.Y) * 30.0, Now.Mode == 3 ? (NZ - Loc.Z) * 30.0 : 0.0);

    // look where the player looked
    FRotator Aim{};
    Aim.Pitch = Now.Pitch;
    Aim.Yaw = Now.Yaw + (double)R.Turn * 90.0;
    Aim.Roll = 0.0;
    ((::AAIController*)Controller)->SetControlRotation(Aim);
    if (IsPlayerControllerBot((AActor*)Controller))
        KeepBotCameraOnItsEyes(Controller, Pawn, Aim);
    FRotator Face{};
    Face.Yaw = Aim.Yaw;
    Pawn->K2_SetActorRotation(Face, false);

    BotTrigger(Pawn, false);
    auto Shot = BotShotAim.find((void*)Pawn);
    if (Shot != BotShotAim.end())
    {
        Shot->second.bOnTarget = false;
        Shot->second.bCanShoot = false;
    }

    R.Frame++;
    return 0;
}

static std::map<void*, FReplay> BotFightReplays;   // keyed by pawn
static std::map<void*, FReplay> BotSkyReplays;     // keyed by pawn
