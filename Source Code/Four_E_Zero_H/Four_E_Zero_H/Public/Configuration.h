#pragma once

struct FConfiguration
{
    static inline auto Playlist = L"/Game/Athena/Playlists/Playlist_DefaultSolo.Playlist_DefaultSolo";
    static inline auto MaxTickRate = 30;

    // 1 = Solo, 2 = Duo, 4 = Squad
    static inline auto TeamSize = 1;
    static inline auto bBotsFillMyTeam = true;

    static inline auto bDisableStorm = false;

    // true: the game runs its own storm. false: this server's timings, rescue schedule and backup storm.
    static inline auto bUseGameStorm = true;

    static inline auto bUseMapStormTimes = true;

    static inline auto StormPhaseTimeScale = 1.f;

    static inline auto StormStartPhase = 1;

    static inline auto bStormLog = true;

    static inline auto StormLogIntervalSeconds = 5.f;

    static inline auto bBotLog = true;

    static inline auto bManageStormDamage = false;

    static inline auto StormDamageScale = 1.f;

    static inline auto bBotsFleeTheStorm = true;

    static inline auto BotZoneEntryFraction = 0.5f;

    static inline auto bRecordPlaceDump = false;

    static inline auto PlaceDumpHotkey = 0x73;

    static inline auto bUsePlaceDump = true;

    static inline auto PlaceDumpFolder = "C:\\4e0h\\Locations";

    static inline auto PlaceDumpIntervalSeconds = 0.1f;

    static inline auto PlaceDumpMinSpacing = 120.f;

    static inline auto bRecordBots = false;

    static inline auto PlaceDumpBotIntervalSeconds = 1.0f;

    static inline auto PlaceDumpBotMinSpacing = 300.f;

    static inline auto PlaceDumpHeightCeiling = 12000.f;

    static inline auto PlaceDumpMaxStep = 1200.f;

    static inline auto bBotCombatEnabled = true;

    static inline auto BotSprintSpeed = 510.f;

    static inline auto bBotsFaceTheirDirection = true;

    static inline auto BotFacingMinimumSpeed = 40.f;

    static inline auto bBotsNeverRunOutOfAmmo = true;

    static inline auto bDisableStormSurge = true;

    static inline auto bLockServerSpeed = true;

    static inline auto bAllBotsFight = true;

    static inline auto BotEngageRange = 12000.f;

    static inline auto BotFieldOfView = 110.f;

    static inline auto BotHearingRange = 800.f;

    static inline auto BotMemoryTicks = 60;

    static inline auto BotHuntPlayerRange = 24000.f;

    static inline auto BotPlayerPreference = 0.85f;   // 1 = real players are no likelier a target than bots

    static inline auto bBotsFightEachOther = true;

    static inline auto bBotsFightRealPlayers = true;

    static inline auto BotShootRealPlayerRange = 5000.f;

    static inline auto BotLongRangeAimErrorDegrees = 9.6f;

    static inline auto BotShotAggroTicks = 180;

    // Share of on-target bot rounds that actually hit a real player (100 = old behaviour)
    static inline auto BotAccuracyPercent = 90;

    static inline auto BotAimErrorDegrees = 3.2f;

    static inline auto BotAimErrorPitchScale = 0.5f;

    static inline auto BotAimMissChance = 0.30f;

    static inline auto BotAimHitChance = 0.65f;        // 0.3 = sloppy, 0.65 = decent, 0.9 = sweaty

    static inline auto BotAimTurnSpeed = 6.0f;         // max degrees the aim turns per tick (30 ticks/s = 180 deg/s)
    static inline auto BotAimReactionTicks = 14;       // ticks after spotting someone before the aim even starts to move (~0.5 s)
    static inline auto BotAimTrackingLag = 0.30f;      // 1.0 = sees the target's exact position, lower = lags behind moving targets
    static inline auto BotAimOvershoot = 0.20f;        // how far past the target the first turn swings (fraction of the turn)
    static inline auto BotAimJitterDegrees = 0.35f;    // constant small hand shake
    static inline auto BotAimMovingPenalty = 1.2f;     // extra spread while the bot itself is running

    // 0 Stupid, 1 Bad, 2 Normal, 3 Ok, 4 Pro, 5 Extreme (slider on the server window's "Bots" tab)
    static inline int BotDifficulty = 2;

    static void ApplyBotDifficulty()
    {
        if (BotDifficulty < 0) BotDifficulty = 0;
        if (BotDifficulty > 5) BotDifficulty = 5;
        const int D = BotDifficulty;

        static const float Hit[6]     = { 0.15f, 0.40f, 0.65f, 0.75f, 0.88f, 0.98f };
        static const float Turn[6]    = { 2.0f,  3.5f,  6.0f,  8.0f,  13.0f, 25.0f };
        static const int   React[6]   = { 45,    28,    14,    10,    5,     0 };
        static const float Lag[6]     = { 0.10f, 0.18f, 0.30f, 0.40f, 0.60f, 0.90f };
        static const float Over[6]    = { 0.45f, 0.32f, 0.20f, 0.15f, 0.07f, 0.0f };
        static const float Jitter[6]  = { 1.2f,  0.7f,  0.35f, 0.25f, 0.12f, 0.02f };
        static const float Moving[6]  = { 2.5f,  1.8f,  1.2f,  1.0f,  0.6f,  0.2f };

        BotAimHitChance = Hit[D];
        BotAimTurnSpeed = Turn[D];
        BotAimReactionTicks = React[D];
        BotAimTrackingLag = Lag[D];
        BotAimOvershoot = Over[D];
        BotAimJitterDegrees = Jitter[D];
        BotAimMovingPenalty = Moving[D];
    }

    static inline auto BotWallDistance = 1024.f;

    static inline auto ElimCreditRange = 25000.f;

    static inline auto BotShieldMinimum = 25.f;

    static inline auto BotShieldMaximum = 100.f;

    static inline auto GrapplerClipSize = 999;

    static inline auto bGodModeForRealPlayer = false;
    static inline auto bFallDamage = true;

    static inline auto bLateGame = false;
    static inline auto LateGameZone = 3;
    static inline auto bLateGameLongZone = false;
    static inline auto bEnableCheats = true;
    static inline auto SiphonAmount = 0;
    static inline auto bInfiniteMats = false;
    static inline auto bInfiniteAmmo = false;
    static inline auto bForceRespawns = false;
    static inline auto bJoinInProgress = false;
    static inline auto bAutoRestart = false;

    static inline auto bKeepInventory = false;
    static inline auto AutoFillTargetPlayerCount = 50;
    static inline auto BotCount = 49;
    static inline bool bSquadFill = true;
    static inline bool bBotTeammates = true;
    static inline bool bSniperNoSpread = false;
    static inline float TimeOfDay = 50.f;          // 0 = midnight, 50 = noon, 100 = midnight again
    static inline bool bTimeOfDayChanged = false;  // set by the server window, applied on the game thread
    static inline bool bGunsLessAccurate = true;   // 65% less accurate, snipers not included

    static inline auto HotDropPoi = "";

    static inline auto HotDropBots = 0;

    static inline auto HotDropRadius = 9000.f;
    static inline auto AutoFillBatchSize = 2;
    static inline auto AutoFillIntervalSeconds = 1;
    static inline auto Port = 7777;
    static inline auto bEnableIris = true;

    static inline auto bSpawnBossesAndHenchmen = false;

    static inline auto HenchmenPerPOI = 6;

    static inline auto bForceBossAtEveryPOI = false;

    static inline auto MaxNPCs = 40;

    static inline auto bNPCLog = true;
    static inline constexpr auto bGUI = true;
    static inline constexpr auto bCustomCrashReporter = true;
    static inline constexpr auto bUseStdoutLog = false;
    static inline constexpr auto WebhookURL = "";
};
