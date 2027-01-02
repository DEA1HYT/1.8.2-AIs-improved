#include "pch.h"
#include "../Public/Client.h"
#include "../../../Four_E_Zero_H/Four_E_Zero_H/Public/Configuration.h"
#include "../Public/FortPlayerControllerAthena.h"
#include "../Public/FortPlaylistAthena.h"
#include "../../../Four_E_Zero_H/Four_E_Zero_H/Public/NoKillerMessages.h"
#include <string>
#include <atomic>
#include <vector>
#include <cwctype>
#include <map>
#include <functional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include "../Public/MapServer.h"
#include "../../../Four_E_Zero_H/Four_E_Zero_H/Public/Matchmaking.h"
#include <fstream>
#include <random>
#include <cmath>
#include <algorithm>
#include "../Public/GameOptions.h"
#include "../Public/BurbankFont.h"
#include "../Public/CrashLog.h"
#include "../../../Four_E_Zero_H/FortniteGame/Public/Nocturno.h"

bool bEOREnabled = true;
bool bDisablePreEdits = false;
inline void* (*SelectResetOG)(void*) = nullptr;
inline void* (*SelectEditOG)(void*) = nullptr;
inline void (*PerformBuildingEditInteractionOG)(void*) = nullptr;
inline void (*CompleteBuildingEditInteraction)(void*) = nullptr;

void* SelectEdit(void* a1)
{
    void* result = SelectEditOG(a1);

    if (bEOREnabled && CompleteBuildingEditInteraction)
        CompleteBuildingEditInteraction(a1);

    return result;
}

void* SelectReset(void* a1)
{
    void* result = SelectResetOG(a1);

    if (bEOREnabled && CompleteBuildingEditInteraction)
        CompleteBuildingEditInteraction(a1);

    return result;
}
// An edit press waiting out the hold time. Game thread only.
static AFortPlayerControllerAthena* GPendingEdit = nullptr;
static ULONGLONG GPendingEditAt = 0;

static int32 ReflectedOffset(const UObject* Object, const char* Name);
static const std::wstring& WideObjectName(const UObject* Object);
static float ImageWidth(const UObject* Widget);
static bool TakeScanTurn(ULONGLONG Now);
static std::vector<const UObject*> FloatsOf(const UClass* Class);

static bool IsEditing(AFortPlayerControllerAthena* Controller)
{
    const int32 Offset = ReflectedOffset(Controller, "EditBuildingActor");
    return Offset >= 0 && GetFromOffset<UObject*>(Controller, (uint32)Offset);
}

// Builder Pro always has "hold to edit", so "Off" means a short hold there.
static int PadEditHoldMs()
{
    const int Chosen = GameOptions::EditHoldMs;
    return Chosen > 0 ? Chosen : (GameOptions::bBuilderPro ? 200 : 0);
}

static void EditNow(AFortPlayerControllerAthena* Controller)
{
    if (bDisablePreEdits && Controller->TargetedBuilding && Controller->TargetedBuilding->IsA<ABuildingPlayerPrimitivePreview>())
        return;

    PerformBuildingEditInteractionOG(Controller);
}

// The game's own edit input. With a hold time, the controller goes through EditHoldTick instead.
void PerformBuildingEditInteraction(AFortPlayerControllerAthena* _this)
{
    // Confirming or leaving an edit stays instant.
    if (PadEditHoldMs() > 0 && !IsEditing(_this))
    {
        if (GameOptions::EditHoldMs > 0 && (GetAsyncKeyState('G') & 0x8000))
        {
            GPendingEdit = _this;
            GPendingEditAt = GetTickCount64() + GameOptions::EditHoldMs;
            return;
        }

        XINPUT_STATE Pad{};
        if (GameOptions::GetPadOG && GameOptions::ReadPad(Pad) && Pad.Gamepad.wButtons)
            return;
    }

    EditNow(_this);
}

static void JoinServer(const std::string& Address, int Port)
{
    auto World = UWorld::GetWorld();

    if (!World)
        return;

    const std::wstring Command = L"open " + std::wstring(Address.begin(), Address.end()) + L":" + std::to_wstring(Port);
    CrashLog::Write("matchmaking: joining %s:%d", Address.c_str(), Port);

    UKismetSystemLibrary::ExecuteConsoleCommand(World, FString(Command.c_str()), nullptr);
}

static std::atomic<int> GTurboToggles{ 0 };      
static std::atomic<DWORD> GGameThreadId{ 0 };    

static void (*ProcessEventOG)(UObject*, UFunction*, void*) = nullptr;
static int GInOurCode = 0;                       

static bool GTurboBroken = false;
static bool GKillFeedBroken = false;
static bool GReportsBroken = false;
static bool GStormReportBroken = false;
static int GFaults = 0;                          
static bool GFaultToReport = false;              

static FName GNameOnRepDeathInfo;
static FName GNameUpdateKillFeed;
static FName GNameClientReportKill;
static FName GNameServerCreateBuildingActor;

struct FGameWindow
{
    HWND Window = nullptr;
    DWORD Thread = 0;
};

static BOOL CALLBACK FindGameWindow(HWND Window, LPARAM Out)
{
    DWORD Pid = 0;
    const DWORD Thread = GetWindowThreadProcessId(Window, &Pid);

    if (Pid != GetCurrentProcessId())
        return TRUE;

    char ClassName[64] = {};
    GetClassNameA(Window, ClassName, sizeof(ClassName));

    if (strcmp(ClassName, "UnrealWindow") != 0)
        return TRUE;

    ((FGameWindow*)Out)->Window = Window;
    ((FGameWindow*)Out)->Thread = Thread;
    return FALSE;
}

static bool GameHasFocus()
{
    DWORD Pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &Pid);
    return Pid == GetCurrentProcessId();
}

static AFortPlayerControllerAthena* LocalController()
{
    auto World = UWorld::GetWorld();

    if (!World || !World->OwningGameInstance)
        return nullptr;

    auto& LocalPlayers = World->OwningGameInstance->LocalPlayers;

    if (LocalPlayers.Num() <= 0 || !LocalPlayers[0])
        return nullptr;

    return (AFortPlayerControllerAthena*)LocalPlayers[0]->PlayerController;
}

static std::wstring OneDecimal(double Value)
{
    wchar_t Out[48];
    swprintf(Out, 48, L"%.1f", Value);
    return std::wstring(Out);
}

// Runs a "cheat" command on the server. False if it could not be sent.
static bool SendCheat(const std::wstring& Command)
{
    static UFunction* Fn = nullptr;
    static uint32 Offset = 0;
    static uint32 Size = 0;
    static bool bLooked = false;

    auto World = UWorld::GetWorld();
    if (!World || !World->NetDriver)
        return false;

    auto Controller = LocalController();
    if (!Controller)
        return false;

    // Only a successful lookup is remembered: while joining, the first controller may not be the game's own.
    if (!bLooked)
    {
        Fn = Controller->GetFunction("ServerCheat");
        bLooked = Fn != nullptr;

        if (Fn)
        {
            auto Params = Fn->GetParamsNamed();
            Size = Params.Size;

            if (!Params.NameOffsetMap.empty())
                Offset = Params.NameOffsetMap[0].Offset;
        }
    }

    if (!Fn || Size == 0 || Size > 0x100 || Offset + 0x10 > Size)
        return false;

    FString Param(Command.c_str());

    alignas(16) uint8 Buffer[0x110] = {};
    memcpy(Buffer + Offset, (const void*)&Param, 0x10);

    Controller->ProcessEvent(Fn, Buffer);

    if (Param.Data)
        FMemory::Free(Param.Data);
    return true;
}

static void TellServer(const std::wstring& Text)
{
    static double Tokens = 12.0;
    static ULONGLONG LastRefill = 0;

    if (GReportsBroken)
        return;

    const ULONGLONG Now = GetTickCount64();

    if (LastRefill == 0)
        LastRefill = Now;

    Tokens += (double)(Now - LastRefill) / 1000.0 * 6.0;
    LastRefill = Now;

    if (Tokens > 12.0)
        Tokens = 12.0;

    if (Tokens < 1.0)
        return;

    Tokens -= 1.0;

    std::wstring Line = L"clientlog " + Text;

    if (Line.size() > 400)
        Line.resize(400);

    SendCheat(Line);
}

// Passes the F3 menu's training buttons on to the server.
static void TrainingTick(ULONGLONG)
{
    static void* RecordingFor = nullptr;

    // a new match gives a new controller, and the server is no longer recording for it
    if (GameOptions::bTraining && RecordingFor != (void*)LocalController())
    {
        GameOptions::bTraining = false;
        GameOptions::TrainNote = 0;
    }

    std::wstring Rating;
    {
        std::lock_guard<std::mutex> Lock(GameOptions::RateLock);
        Rating.swap(GameOptions::RateText);
    }
    if (!Rating.empty())
        SendCheat(Rating);

    const int Request = GameOptions::TrainRequest.exchange(0);
    if (!Request)
        return;

    static const wchar_t* Styles[] = { L"90s", L"rush", L"skybase" };
    const int Style = GameOptions::TrainStyle;
    if (Style < 0 || Style > 2)
        return;

    const std::wstring Command = Request == 1 ? std::wstring(L"train ") + Styles[Style]
        : Request == 2 ? std::wstring(L"train stop") : std::wstring(L"train clear ") + Styles[Style];

    if (!SendCheat(Command))
    {
        GameOptions::bTraining = false;
        GameOptions::TrainNote = 3;
        return;
    }

    if (Request == 1)
    {
        RecordingFor = (void*)LocalController();
        GameOptions::bTraining = true;
        GameOptions::TrainNote = 1;
    }
    else if (Request == 2)
    {
        GameOptions::bTraining = false;
        GameOptions::TrainNote = 2;
    }
    else
        GameOptions::TrainNote = 4;
}

static void SayInConsole(const std::wstring& Text)
{
    static UFunction* Fn = nullptr;
    static uint32 Offset = 0;
    static uint32 Size = 0;
    static bool bLooked = false;

    auto Controller = LocalController();
    if (!Controller)
        return;

    if (!bLooked)
    {
        bLooked = true;
        Fn = Controller->GetFunction("ClientMessage");

        if (Fn)
        {
            auto Params = Fn->GetParamsNamed();
            Size = Params.Size;

            if (!Params.NameOffsetMap.empty())
                Offset = Params.NameOffsetMap[0].Offset;
        }
    }

    if (!Fn || Size == 0 || Size > 0x100 || Offset + 0x10 > Size)
        return;

    FString Param(Text.c_str());

    alignas(16) uint8 Buffer[0x110] = {};
    memcpy(Buffer + Offset, (const void*)&Param, 0x10);

    Controller->ProcessEvent(Fn, Buffer);

    if (Param.Data)
        FMemory::Free(Param.Data);
}

static int32 ReflectedOffset(const UObject* Object, const char* Name)
{
    if (!Object)
        return -1;

    const uint32 Offset = Object->GetOffset(Name);
    return Offset == (uint32)-1 ? -1 : (int32)Offset;
}

static std::wstring PlayerNameOf(const UObject* PlayerState)
{
    static int32 Offset = -2;

    if (!PlayerState)
        return std::wstring();

    if (Offset == -2)
    {
        Offset = ReflectedOffset(PlayerState, "PlayerNamePrivate");

        if (Offset < 0)
            Offset = ReflectedOffset(PlayerState, "PlayerName");
    }

    if (Offset < 0)
        return std::wstring();

    auto& Name = GetFromOffset<FString>(PlayerState, (uint32)Offset);

    if (!Name.CStr() || Name.Num() <= 1)
        return std::wstring();

    return std::wstring(Name.CStr());
}

struct FTurboBuild
{
    ULONGLONG HoldStart = 0;      
    ULONGLONG LastSend = 0;
    const void* LastClass = nullptr;
    float LastLoc[3] = {};
    float LastRot[3] = {};
    bool bLastMirrored = false;
    int SentThisHold = 0;
    int SpotsThisHold = 0;
    int SentTotal = 0;
    int32 PreviousLevel = 0;      
    int32 UpgradeLevel = 0;
};

static FTurboBuild GTurbo;

static UFunction* GCreateBuildingFn = nullptr;
static int32 GCreateDataOffset = -1, GCreateLocOffset = -1, GCreateRotOffset = -1, GCreateMirrorOffset = -1;
static uint32 GCreateParamsSize = 0;
static bool GCreateLooked = false, GCreateUsable = false;

static void FindCreateBuildingParams(AFortPlayerControllerAthena* Controller)
{
    if (GCreateLooked || !Controller)
        return;

    GCreateLooked = true;
    GCreateBuildingFn = Controller->GetFunction("ServerCreateBuildingActor");

    if (GCreateBuildingFn)
    {
        auto Params = GCreateBuildingFn->GetParamsNamed();
        GCreateParamsSize = Params.Size;

        for (auto& Param : Params.NameOffsetMap)
        {
            if (Param.Name == "BuildingClassData")
                GCreateDataOffset = (int32)Param.Offset;
            else if (Param.Name == "BuildLoc")
                GCreateLocOffset = (int32)Param.Offset;
            else if (Param.Name == "BuildRot")
                GCreateRotOffset = (int32)Param.Offset;
            else if (Param.Name == "bMirrored")
                GCreateMirrorOffset = (int32)Param.Offset;
        }
    }

    GCreateUsable = GCreateBuildingFn && GCreateDataOffset >= 0 && GCreateLocOffset >= 0 && GCreateRotOffset >= 0 &&
                    GCreateMirrorOffset >= 0 && GCreateParamsSize > 0 && GCreateParamsSize <= 0x100;

    if (!GCreateUsable)
        TellServer(L"F7 turbo building: this build's ServerCreateBuildingActor does not take (BuildingClassData, BuildLoc, BuildRot, "
                   L"bMirrored) -- turbo building cannot work on it.");
}

static bool InBuildMode(AFortPlayerControllerAthena* Controller)
{
    static UFunction* Fn = nullptr;
    static bool bLooked = false;

    if (!bLooked)
    {
        bLooked = true;
        Fn = Controller->GetFunction("IsInBuildMode");
    }

    return Fn && Controller->Call<bool>(Fn);
}

struct FInventoryItem
{
    const uint8* Guid = nullptr;
    int32 Count = 0;
};

static bool FindInInventory(AFortPlayerControllerAthena* Controller, const wchar_t* ItemName, FInventoryItem& Out)
{
    const int32 InventoryOffset = ReflectedOffset(Controller, "WorldInventory");
    auto Inventory = InventoryOffset >= 0 ? GetFromOffset<UObject*>(Controller, (uint32)InventoryOffset) : nullptr;
    const int32 ListOffset = ReflectedOffset(Inventory, "Inventory");
    auto List = FindStruct("FortItemList");
    auto Entry = FindStruct("FortItemEntry");
    if (ListOffset < 0 || !List || !Entry)
        return false;

    const uint32 EntriesOffset = List->GetOffset("ReplicatedEntries");
    const uint32 DefinitionOffset = Entry->GetOffset("ItemDefinition");
    const uint32 GuidOffset = Entry->GetOffset("ItemGuid");
    const uint32 CountOffset = Entry->GetOffset("Count");
    const int32 EntrySize = Entry->GetPropertiesSize();
    if (EntriesOffset == (uint32)-1 || DefinitionOffset == (uint32)-1 || GuidOffset == (uint32)-1 || CountOffset == (uint32)-1)
        return false;

    const uint8* Array = (const uint8*)Inventory + ListOffset + EntriesOffset;
    const uint8* Data = *(const uint8* const*)Array;
    const int32 Num = *(const int32*)(Array + 8);

    bool bFound = false;
    for (int i = 0; Data && i < Num; i++)
    {
        const uint8* Item = Data + i * EntrySize;
        auto Definition = *(const UObject* const*)(Item + DefinitionOffset);
        if (!Definition || WideObjectName(Definition) != ItemName)
            continue;

        bFound = true;
        Out.Guid = Item + GuidOffset;
        Out.Count += *(const int32*)(Item + CountOffset);   // add up every stack
    }
    return bFound;
}

// ---- auto material change ----
static const wchar_t* const MaterialTags[3] = { L"_W1_", L"_S1_", L"_M1_" };
static const wchar_t* const MaterialItems[3] = { L"WoodItemData", L"StoneItemData", L"MetalItemData" };

static int MaterialOf(const std::wstring& ClassName)
{
    for (int i = 0; i < 3; i++)
        if (ClassName.find(MaterialTags[i]) != std::wstring::npos)
            return i;
    return -1;
}

static bool CanAfford(AFortPlayerControllerAthena* Controller, int Material)
{
    FInventoryItem Item;
    return FindInInventory(Controller, MaterialItems[Material], Item) && Item.Count >= 10;
}

static int GMaterialPick = -1;   // chosen with D-pad left when the game did not switch by itself

// The same piece in the chosen material, or in the next one that can be paid for.
static UClass* MaterialFor(AFortPlayerControllerAthena* Controller, UClass* Class)
{
    const std::wstring& Name = WideObjectName((const UObject*)Class);
    const int Current = MaterialOf(Name);
    if (Current < 0)
        return Class;

    int Wanted = (GameOptions::bBuilderPro && GMaterialPick >= 0) ? GMaterialPick : Current;

    if (GameOptions::bAutoMaterial && !Controller->bBuildFree)
    {
        for (int Step = 0; Step < 3; Step++)
        {
            if (CanAfford(Controller, (Wanted + Step) % 3))
            {
                Wanted = (Wanted + Step) % 3;
                break;
            }
        }
    }

    if (Wanted == Current)
        return Class;

    std::wstring Other = Name;
    Other.replace(Other.find(MaterialTags[Current]), 4, MaterialTags[Wanted]);
    const std::string Narrow(Other.begin(), Other.end());
    // Turbo building asks for this on every piece, so search for each class only once.
    static std::map<std::string, UClass*> Classes;
    UClass*& Found = Classes[Narrow];
    if (!Found)
        Found = (UClass*)FindClass(Narrow.c_str());
    return Found ? Found : Class;
}

static void SendPlacement(AFortPlayerControllerAthena* Controller, UClass* Class, const float (&Loc)[3], const float (&Rot)[3], bool bMirrored)
{
    alignas(16) uint8 Buffer[0x110] = {};

    *(UClass**)(Buffer + GCreateDataOffset) = MaterialFor(Controller, Class);
    *(int32*)(Buffer + GCreateDataOffset + 8) = GTurbo.PreviousLevel;
    *(int32*)(Buffer + GCreateDataOffset + 12) = GTurbo.UpgradeLevel;
    memcpy(Buffer + GCreateLocOffset, Loc, sizeof(Loc));
    memcpy(Buffer + GCreateRotOffset, Rot, sizeof(Rot));
    Buffer[GCreateMirrorOffset] = bMirrored ? 1 : 0;

    Controller->ProcessEvent(GCreateBuildingFn, Buffer);
}

static void TurboBuildTick(ULONGLONG Now)
{
    const bool bOn = GameOptions::bTurboBuild.load() && !GTurboBroken;

    // Left mouse, or the right trigger. Builder Pro already keeps building while its buttons are held.
    XINPUT_STATE Pad{};
    const bool bTrigger = bOn && !GameOptions::bBuilderPro && GameOptions::ReadPad(Pad) && Pad.Gamepad.bRightTrigger > 80;
    const bool bHeld = bOn && (bTrigger || (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) && GameHasFocus();

    if (!bHeld)
    {
        if (GTurbo.HoldStart && GTurbo.SentThisHold > 0)
            TellServer(L"F7 turbo building: held the button " + OneDecimal((double)(Now - GTurbo.HoldStart) / 1000.0) +
                       L"s -- sent " + std::to_wstring(GTurbo.SentThisHold) + L" placement(s) to " + std::to_wstring(GTurbo.SpotsThisHold) +
                       L" different spot(s) (" + std::to_wstring(GTurbo.SentTotal) + L" this session); the server's [BUILD-LOG] lines say "
                       L"which it built.");

        GTurbo.HoldStart = 0;
        GTurbo.SentThisHold = 0;
        GTurbo.SpotsThisHold = 0;
        GTurbo.LastClass = nullptr;
        return;
    }

    if (!GTurbo.HoldStart)
        GTurbo.HoldStart = Now;

    if (Now - GTurbo.HoldStart < 30 || Now - GTurbo.LastSend < 15)
        return;

    auto Controller = LocalController();
    if (!Controller)
        return;

    FindCreateBuildingParams(Controller);

    if (!GCreateUsable || !InBuildMode(Controller))
        return;

    static int32 EditOffset = -2;

    if (EditOffset == -2)
        EditOffset = ReflectedOffset(Controller, "EditBuildingActor");

    if (EditOffset >= 0 && GetFromOffset<UObject*>(Controller, (uint32)EditOffset))
        return;

    auto Preview = (AActor*)Controller->BuildPreviewMarker;
    if (!Preview || ((ABuildingPlayerPrimitivePreview*)Preview)->bHidden)
        return;

    static int32 ClassOffset = -2;

    if (ClassOffset == -2)
        ClassOffset = ReflectedOffset(Controller, "CurrentBuildableClass");

    if (ClassOffset < 0)
        return;

    UClass* Class = GetFromOffset<UClass*>(Controller, (uint32)ClassOffset);
    if (!Class)
        return;

    const FVector Location = Preview->K2_GetActorLocation();
    const FRotator Rotation = Preview->K2_GetActorRotation();
    const bool bMirrored = Controller->bBuildPreviewMirrored;

    float Loc[3] = { (float)Location.X, (float)Location.Y, (float)Location.Z };
    float Rot[3] = { (float)Rotation.Pitch, (float)Rotation.Yaw, (float)Rotation.Roll };

    const bool bSameSpot = GTurbo.LastClass == (const void*)Class && GTurbo.bLastMirrored == bMirrored &&
                           memcmp(GTurbo.LastLoc, Loc, sizeof(Loc)) == 0 && memcmp(GTurbo.LastRot, Rot, sizeof(Rot)) == 0;

    if (bSameSpot && Now - GTurbo.LastSend < 100)
        return;

    SendPlacement(Controller, Class, Loc, Rot, bMirrored);

    if (!bSameSpot)
        GTurbo.SpotsThisHold++;

    GTurbo.LastSend = Now;
    GTurbo.LastClass = (const void*)Class;
    GTurbo.bLastMirrored = bMirrored;
    memcpy(GTurbo.LastLoc, Loc, sizeof(Loc));
    memcpy(GTurbo.LastRot, Rot, sizeof(Rot));
    GTurbo.SentThisHold++;
    GTurbo.SentTotal++;
}

struct FNoKillerDeath
{
    std::wstring Name;
    ULONGLONG At = 0;
};

static std::vector<FNoKillerDeath> GNoKillerDeaths;
static std::vector<const void*> GKillFeedSeen;   
static UObject* GKillFeedWidget = nullptr;
static int32 GKillFeedWidgetIndex = -1;

static int32 GDeathInfoOffset = -2, GFinisherOffset = -2, GDeathCauseOffset = -2, GKillFeedOffset = -2;

static void OnDeathInfoArrived(UObject* PlayerState)
{
    if (GDeathInfoOffset == -2)
    {
        GDeathInfoOffset = ReflectedOffset(PlayerState, "DeathInfo");

        auto Struct = FindStruct("DeathInfo");
        const uint32 Finisher = Struct ? Struct->GetOffset("FinisherOrDowner") : (uint32)-1;
        const uint32 Cause = Struct ? Struct->GetOffset("DeathCause") : (uint32)-1;

        GFinisherOffset = Finisher == (uint32)-1 ? -1 : (int32)Finisher;
        GDeathCauseOffset = Cause == (uint32)-1 ? -1 : (int32)Cause;
    }

    if (GDeathInfoOffset < 0 || GFinisherOffset < 0)
        return;

    auto Finisher = GetFromOffset<UObject*>(PlayerState, (uint32)(GDeathInfoOffset + GFinisherOffset));

    if (Finisher && Finisher != PlayerState)
        return;   

    const std::wstring Name = PlayerNameOf(PlayerState);
    if (Name.empty())
        return;

    GNoKillerDeaths.push_back({ Name, GetTickCount64() });
}

static FText MakeText(const std::wstring& Text)
{
    return UKismetTextLibrary::Conv_StringToText(FString(Text.c_str()));
}

static std::wstring TextToWide(FText& Text)
{
    FString String = UKismetTextLibrary::Conv_TextToString(Text);

    std::wstring Wide = (String.CStr() && String.Num() > 0) ? std::wstring(String.CStr()) : std::wstring();

    if (String.Data)
        FMemory::Free(String.Data);

    return Wide;
}

static bool LineNames(const std::wstring& Line, const std::wstring& Name)
{
    auto IsWordChar = [](wchar_t Ch) { return iswalnum(Ch) || Ch == L'_'; };

    for (size_t At = Line.find(Name); At != std::wstring::npos; At = Line.find(Name, At + 1))
    {
        const bool bStartOk = At == 0 || !IsWordChar(Line[At - 1]);
        const bool bEndOk = At + Name.size() >= Line.size() || !IsWordChar(Line[At + Name.size()]);

        if (bStartOk && bEndOk)
            return true;
    }

    return false;
}

static bool LookAtTheKillFeed()
{
    auto World = UWorld::GetWorld();
    if (!World || !World->GameState)
        return false;

    auto GameState = (UObject*)World->GameState;

    static const void* KillFeedClass = nullptr;

    if (GKillFeedOffset == -2 || (const void*)GameState->Class != KillFeedClass)
    {
        KillFeedClass = (const void*)GameState->Class;
        GKillFeedOffset = ReflectedOffset(GameState, "KillFeedEntry");
        GKillFeedSeen.clear();

        if (GKillFeedOffset < 0 && GameState->Class && GameState->Class->Name.ToString().find("Athena") != UEAllocatedString::npos)
            TellServer(L"killfeed: this build's game state has no KillFeedEntry -- the \"no killer\" lines cannot go in the killfeed.");
    }

    if (GKillFeedOffset < 0)
        return false;

    auto& Lines = GetFromOffset<TArray<FText>>(GameState, (uint32)GKillFeedOffset);

    if (Lines.Num() <= 0 || Lines.Num() > 64 || !Lines.Data)
    {
        GKillFeedSeen.clear();
        return false;
    }

    const ULONGLONG Now = GetTickCount64();
    bool bSwapped = false;
    std::vector<const void*> StillThere;

    for (int i = 0; i < Lines.Num(); i++)
    {
        FText& Line = Lines.Data[i];
        const void* Key = *(const void* const*)&Line;

        if (!Key)
            continue;

        if (std::find(GKillFeedSeen.begin(), GKillFeedSeen.end(), Key) != GKillFeedSeen.end())
        {
            StillThere.push_back(Key);
            continue;
        }

        const std::wstring Native = TextToWide(Line);
        std::wstring Shown = Native;
        std::wstring Note;

        for (size_t d = 0; d < GNoKillerDeaths.size(); d++)
        {
            const auto& Death = GNoKillerDeaths[d];

            if (!LineNames(Native, Death.Name))
                continue;

            Shown = NoKillerMessages::LineForKillFeed(NoKillerMessages::PickFor(Death.Name.c_str()), Death.Name);

            FText NewText = MakeText(Shown);
            memcpy((void*)&Line, (const void*)&NewText, sizeof(FText));

            Key = *(const void* const*)&Line;
            Note = L" (the game's own line was \"" + Native + L"\" -- swapped: nobody got this elim)";

            GNoKillerDeaths.erase(GNoKillerDeaths.begin() + (ptrdiff_t)d);
            bSwapped = true;
            break;
        }

        StillThere.push_back(Key);
        TellServer(L"killfeed line on this screen: \"" + Shown + L"\"" + Note);
    }

    GKillFeedSeen.swap(StillThere);

    for (size_t d = 0; d < GNoKillerDeaths.size();)
    {
        if (Now - GNoKillerDeaths[d].At > 4000)
        {
            TellServer(L"killfeed: no line naming '" + GNoKillerDeaths[d].Name + L"' turned up in 4s, so no \"no killer\" line could go in.");
            GNoKillerDeaths.erase(GNoKillerDeaths.begin() + (ptrdiff_t)d);
        }
        else
        {
            d++;
        }
    }

    return bSwapped;
}

static void RefreshKillFeedWidget()
{
    if (GKillFeedWidget && GKillFeedWidgetIndex >= 0)
    {
        auto Item = TUObjectArray::GetItemByIndex(GKillFeedWidgetIndex);

        if (!Item || Item->Object != GKillFeedWidget)
            GKillFeedWidget = nullptr;
    }

    if (!GKillFeedWidget)
    {
        GKillFeedWidget = (UObject*)TUObjectArray::FindFirstObject("AthenaKillFeedWidget_C");
        GKillFeedWidgetIndex = GKillFeedWidget ? GKillFeedWidget->Index : -1;
    }

    if (!GKillFeedWidget)
        return;

    if (auto Fn = GKillFeedWidget->GetFunction("UpdateKillFeed"))
        GKillFeedWidget->ProcessEvent(Fn, nullptr);
}

static void OnClientReportKill(UFunction* Function, void* Params)
{
    static int Kind = -1;   
    static uint32 Offset = 0;

    if (Kind == -1)
    {
        Kind = 2;
        auto Named = Function->GetParamsNamed();

        if (!Named.NameOffsetMap.empty())
        {
            Offset = Named.NameOffsetMap[0].Offset;
            Kind = Named.NameOffsetMap[0].ElementSize == 0x10 ? 0 : (Named.NameOffsetMap[0].ElementSize == 8 ? 1 : 2);
        }
    }

    if (!Params || Kind == 2)
        return;

    std::wstring Name;

    if (Kind == 0)
    {
        auto& Given = *(FString*)((uint8*)Params + Offset);

        if (Given.CStr() && Given.Num() > 1)
            Name = std::wstring(Given.CStr());
    }
    else
    {
        Name = PlayerNameOf(*(UObject**)((uint8*)Params + Offset));
    }

    TellServer(Name.empty() ? std::wstring(L"popup on this screen: \"Eliminated\" with NO name")
                            : (L"popup on this screen: \"Eliminated " + Name + L"\""));
}

static void ReportStorm()
{
    struct FSeen
    {
        const void* Indicator = (const void*)1;
        int Phase = -999;
        float StartsAt = -12345.f, Start = -12345.f, Finish = -12345.f, LastR = -12345.f, NextR = -12345.f;
    };

    static FSeen Seen{};
    static UFunction* ServerTimeFn = nullptr;
    static bool bLooked = false;
    static int32 PhaseOffset = -2, StartsAtOffset = -2, IndicatorOffset = -2;
    static int32 StartOffset = -2, FinishOffset = -2, RadiusOffset = -2, LastROffset = -2, NextROffset = -2;

    auto World = UWorld::GetWorld();
    if (!World || !World->GameState)
        return;

    auto GameState = (UObject*)World->GameState;

    static const void* LookedClass = nullptr;

    if (!bLooked || (const void*)GameState->Class != LookedClass)
    {
        bLooked = true;
        LookedClass = (const void*)GameState->Class;
        ServerTimeFn = GameState->GetFunction("GetServerWorldTimeSeconds");
        PhaseOffset = ReflectedOffset(GameState, "SafeZonePhase");
        StartsAtOffset = ReflectedOffset(GameState, "SafeZonesStartTime");
        IndicatorOffset = ReflectedOffset(GameState, "SafeZoneIndicator");
        Seen = FSeen{};
    }

    if (IndicatorOffset < 0)
        return;

    FSeen Now{};
    auto Indicator = GetFromOffset<UObject*>(GameState, (uint32)IndicatorOffset);

    Now.Indicator = (const void*)Indicator;
    Now.Phase = PhaseOffset >= 0 ? (int)GetFromOffset<uint8>(GameState, (uint32)PhaseOffset) : -1;
    Now.StartsAt = StartsAtOffset >= 0 ? GetFromOffset<float>(GameState, (uint32)StartsAtOffset) : -1.f;

    float Radius = -1.f;

    if (Indicator)
    {
        if (StartOffset == -2)
        {
            StartOffset = ReflectedOffset(Indicator, "SafeZoneStartShrinkTime");
            FinishOffset = ReflectedOffset(Indicator, "SafeZoneFinishShrinkTime");
            RadiusOffset = ReflectedOffset(Indicator, "Radius");
            LastROffset = ReflectedOffset(Indicator, "LastRadius");
            NextROffset = ReflectedOffset(Indicator, "NextRadius");
        }

        Now.Start = StartOffset >= 0 ? GetFromOffset<float>(Indicator, (uint32)StartOffset) : -1.f;
        Now.Finish = FinishOffset >= 0 ? GetFromOffset<float>(Indicator, (uint32)FinishOffset) : -1.f;
        Now.LastR = LastROffset >= 0 ? GetFromOffset<float>(Indicator, (uint32)LastROffset) : -1.f;
        Now.NextR = NextROffset >= 0 ? GetFromOffset<float>(Indicator, (uint32)NextROffset) : -1.f;
        Radius = RadiusOffset >= 0 ? GetFromOffset<float>(Indicator, (uint32)RadiusOffset) : -1.f;
    }

    auto Moved = [](float A, float B, float Tolerance) { return fabsf(A - B) > Tolerance; };

    if (Now.Indicator == Seen.Indicator && Now.Phase == Seen.Phase && !Moved(Now.StartsAt, Seen.StartsAt, 0.25f) &&
        !Moved(Now.Start, Seen.Start, 0.25f) && !Moved(Now.Finish, Seen.Finish, 0.25f) && !Moved(Now.LastR, Seen.LastR, 1.f) &&
        !Moved(Now.NextR, Seen.NextR, 1.f))
        return;

    Seen = Now;

    const float ServerNow = ServerTimeFn ? GameState->Call<float>(ServerTimeFn) : -1.f;

    auto Secs = [](float Value) { return OneDecimal((double)Value); };

    if (!Indicator)
    {
        TellServer(L"storm timer on this screen: no storm yet | phase " + std::to_wstring(Now.Phase) + L" | storm start time " +
                   Secs(Now.StartsAt) + L" (server time now " + Secs(ServerNow) + L", " +
                   (Now.StartsAt >= ServerNow ? L"in " + Secs(Now.StartsAt - ServerNow) : Secs(ServerNow - Now.StartsAt) + L" ago") + L"s)");
        return;
    }

    const wchar_t* What = ServerNow < Now.Start ? L"holding" : (ServerNow < Now.Finish ? L"CLOSING" : L"done, due to move on");

    TellServer(L"storm timer on this screen: phase " + std::to_wstring(Now.Phase) + L", " + What + L" | starts closing in " +
               Secs(Now.Start - ServerNow) + L"s, closed in " + Secs(Now.Finish - ServerNow) + L"s | radius " + Secs(Radius) +
               L", " + Secs(Now.LastR) + L" -> " + Secs(Now.NextR) + L" | server time " + Secs(ServerNow));
}

static bool GGliderReportBroken = false;

static int ReadBoolByName(const UObject* Object, const char* Name)
{
    if (!Object)
        return -1;

    auto Prop = Object->GetProperty(Name, 0x20000);   
    if (!Prop)
        return -1;

    const uint32 Offset = GetFromOffset<uint32>(Prop, Offsets::Offset_Internal);
    const uint8 Mask = Prop->GetFieldMask();

    return (GetFromOffset<uint8>(Object, Offset) & (Mask ? Mask : (uint8)0xFF)) ? 1 : 0;
}

// Several features look through every object in the game by name. Turning a name into text is slow and
// allocates, and doing it for every object every couple of seconds froze the game, so each name is only
// turned into text once and remembered. One cache per thread, because the F3 window thread uses this too.
static const std::wstring& WideObjectName(const UObject* Object)
{
    static const std::wstring None = L"NONE";
    if (!Object)
        return None;

    thread_local std::unordered_map<uint64, std::wstring> Names;
    const uint64 Key = ((uint64)(uint32)Object->Name.ComparisonIndex << 32) | (uint32)Object->Name.Number;

    auto Found = Names.find(Key);
    if (Found == Names.end())
    {
        const auto Narrow = Object->Name.ToString();
        Found = Names.emplace(Key, std::wstring(Narrow.begin(), Narrow.end())).first;
    }
    return Found->second;
}

// Only one look through every object at a time, so several never land on the same frame.
static bool TakeScanTurn(ULONGLONG Now)
{
    static ULONGLONG Last = 0;
    if (Now - Last < 150)
        return false;
    Last = Now;
    return true;
}

// Lobby widgets are refreshed on the client tick instead of waiting behind the
// slower background scans used by other features. One lobby scan per ~16 ms.
static bool TakeLobbyScanTurn(ULONGLONG Now)
{
    static ULONGLONG Last = 0;
    if (Now - Last < 16)
        return false;
    Last = Now;
    return true;
}

// ---- an index of live objects by class ----
// Walking every object in the game in one go, many times over, made every player hitch every few seconds.
// Instead a few thousand are filed by class each tick, and the regular jobs only visit the classes they need.
using FObjectPtr = decltype(TUObjectArray::GetObjectByIndex(0));
static std::vector<std::pair<FObjectPtr, const UClass*>> GSlots;              // what was last seen at each index
static std::unordered_map<const UClass*, std::unordered_set<int>> GByClass;

static void IndexObjectsStep()
{
    static int Next = 0;
    const int Total = TUObjectArray::Num();
    if (Total <= 0)
        return;
    if ((int)GSlots.size() < Total)
        GSlots.resize(Total, { nullptr, nullptr });

    for (int n = 0; n < 6000 && n < Total; n++, Next++)
    {
        if (Next >= Total)
            Next = 0;

        FObjectPtr Object = TUObjectArray::GetObjectByIndex(Next);
        const UClass* Class = Object ? (const UClass*)Object->Class : nullptr;
        auto& Slot = GSlots[Next];
        if (Slot.first == Object && Slot.second == Class)
            continue;

        if (Slot.second)
            GByClass[Slot.second].erase(Next);
        Slot = { Object, Class };
        if (Class)
            GByClass[Class].insert(Next);
    }
}

// True if the class, or a class it comes from, has this in its name.
static bool ClassHas(const UClass* Class, const wchar_t* Part)
{
    for (const UStruct* At = Class; At; At = At->GetSuper())
        if (WideObjectName((const UObject*)At).find(Part) != std::wstring::npos)
            return true;
    return false;
}

static std::vector<FObjectPtr> ObjectsWhere(bool (*Wanted)(const UClass*))
{
    std::vector<FObjectPtr> Found;
    for (auto& Bucket : GByClass)
    {
        // Ask about the class only through a live object, as an unloaded class can't be read.
        bool bAsked = false;
        for (int Index : Bucket.second)
        {
            FObjectPtr Object = TUObjectArray::GetObjectByIndex(Index);
            if (!Object || Object != GSlots[Index].first || (const UClass*)Object->Class != Bucket.first)
                continue;   // gone since it was filed
            if (!bAsked && !Wanted(Bucket.first))
                break;
            bAsked = true;
            Found.push_back(Object);
        }
    }
    return Found;
}

static std::wstring GliderMeshOnScreen(const UObject* Pawn, const char* ComponentName, const char* MeshName, bool* bShowing)
{
    const int32 Offset = ReflectedOffset(Pawn, ComponentName);
    if (Offset < 0)
        return std::wstring(L"-");

    auto Component = GetFromOffset<UObject*>(Pawn, (uint32)Offset);
    if (!Component)
        return std::wstring(L"no component");

    const int32 MeshOffset = ReflectedOffset(Component, MeshName);
    auto Mesh = MeshOffset >= 0 ? GetFromOffset<UObject*>(Component, (uint32)MeshOffset) : nullptr;

    const int Visible = ReadBoolByName(Component, "bVisible");
    const int Hidden = ReadBoolByName(Component, "bHiddenInGame");

    if (Mesh && Visible == 1 && Hidden != 1)
        *bShowing = true;

    return WideObjectName(Mesh) + (Visible == 1 ? (Hidden == 1 ? L" (hidden in game)" : L" (showing)") : L" (not showing)");
}

static void ReportGliders(ULONGLONG Now)
{
    struct FSeen
    {
        float FirstZ = 0.f;
        ULONGLONG FirstAt = 0;
        bool bChecked = false;
    };

    static const UClass* PawnClass = nullptr;
    static bool bDone = false;
    static ULONGLONG FirstScan = 0, LastOpenAt = 0;
    static std::vector<std::pair<const void*, FSeen>> Seen;
    static int Players = 0, Checked = 0, WithGlider = 0, WithMesh = 0, Lines = 0;
    static bool bYouChecked = false;
    static int32 LoadoutOffset = -2, GliderOffset = -2;

    if (bDone)
        return;

    if (FirstScan == 0)
        FirstScan = Now;

    if (!PawnClass)
    {
        PawnClass = FindClass("FortPlayerPawnAthena");

        if (!PawnClass)
        {
            bDone = true;
            TellServer(L"gliders on this screen: this build has no FortPlayerPawnAthena -- not watched.");
            return;
        }
    }

    if (Players == 0 && Now - FirstScan > 600000)
    {
        bDone = true;
        TellServer(L"gliders on this screen: nobody seen under an open glider in 10 minutes -- stopped looking.");
        return;
    }

    auto Local = LocalController();
    const int32 LocalStateOffset = ReflectedOffset(Local, "PlayerState");
    const UObject* LocalState = LocalStateOffset >= 0 ? GetFromOffset<UObject*>(Local, (uint32)LocalStateOffset) : nullptr;

    bool bAnyOpen = false;

    for (FObjectPtr Filed : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"Pawn"); }))
    {
        auto Item = TUObjectArray::GetItemByIndex(Filed->Index);
        if (!Item || !Item->Object || (Item->Flags & (0x20000000 | 0x10000000)))
            continue;

        const UObject* Pawn = Item->Object;
        if (Pawn->IsDefaultObject() || !Pawn->IsA(PawnClass))
            continue;

        if (ReadBoolByName(Pawn, "bIsParachuteOpen") != 1)
            continue;

        bAnyOpen = true;
        LastOpenAt = Now;

        const float Z = (float)((AActor*)Pawn)->K2_GetActorLocation().Z;

        FSeen* Mine = nullptr;
        for (auto& Entry : Seen)
            if (Entry.first == (const void*)Pawn)
                Mine = &Entry.second;

        if (!Mine)
        {
            FSeen First{};
            First.FirstZ = Z;
            First.FirstAt = Now;
            Seen.push_back({ (const void*)Pawn, First });
            Players++;
            continue;
        }

        if (Mine->bChecked || Now - Mine->FirstAt < 3000)
            continue;

        Mine->bChecked = true;
        Checked++;

        if (LoadoutOffset == -2)
        {
            LoadoutOffset = ReflectedOffset(Pawn, "CustomizationLoadout");
            auto Struct = FindStruct("FortAthenaLoadout");
            const uint32 Off = Struct ? Struct->GetOffset("Glider") : (uint32)-1;
            GliderOffset = (Off == (uint32)-1 || Off > 0x200) ? -1 : (int32)Off;
        }

        const UObject* Glider = (LoadoutOffset >= 0 && GliderOffset >= 0) ? GetFromOffset<UObject*>(Pawn, (uint32)(LoadoutOffset + GliderOffset))
                                                                           : nullptr;
        bool bShowing = false;
        const std::wstring Skeletal = GliderMeshOnScreen(Pawn, "MeshParachuteOpen", "SkeletalMesh", &bShowing);
        const std::wstring Static = GliderMeshOnScreen(Pawn, "ParachuteMeshOpen", "StaticMesh", &bShowing);

        if (Glider)
            WithGlider++;
        if (bShowing)
            WithMesh++;

        const int32 StateOffset = ReflectedOffset(Pawn, "PlayerState");
        const UObject* State = StateOffset >= 0 ? GetFromOffset<UObject*>(Pawn, (uint32)StateOffset) : nullptr;
        const bool bYou = State && State == LocalState;

        if (bYou)
            bYouChecked = true;

        if (!bYou && ++Lines > 8)
            continue;

        const std::wstring Name = PlayerNameOf(State);
        const double Seconds = (double)(Now - Mine->FirstAt) / 1000.0;

        TellServer(L"glider on this screen: '" + (Name.empty() ? std::wstring(L"?") : Name) + L"'" +
                   std::wstring(bYou ? L" (you)" : L"") + L" -- glider in their loadout: " + WideObjectName(Glider) +
                   L" | glider mesh: " + Skeletal + L", umbrella/static mesh: " + Static + L" | still marked skydiving: " +
                   (ReadBoolByName(Pawn, "bIsSkydiving") == 1 ? L"yes" : L"no") + L" | came down " +
                   OneDecimal((double)(Mine->FirstZ - Z) / (Seconds > 0.0 ? Seconds : 1.0)) + L" a second in the " + OneDecimal(Seconds) +
                   L"s after it opened");
    }

    if (!bAnyOpen && Players > 0 && ((bYouChecked && Now - LastOpenAt >= 20000) || Now - LastOpenAt >= 120000))
    {
        bDone = true;
        TellServer(L"gliders on this screen, the drop is over: " + std::to_wstring(Players) + L" player(s) seen under an open glider | " +
                   std::to_wstring(Checked) + L" checked 3s after it opened: " + std::to_wstring(WithGlider) + L" with a glider in their loadout, " +
                   std::to_wstring(WithMesh) + L" with a glider mesh showing.");
    }
}

static int ReportGlidersGuarded(ULONGLONG Now)
{
    __try
    {
        ReportGliders(Now);
        return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 1;
    }
}

// ---- 100% sniper accuracy, switched by the server's Misc tab ----
static FName GNameClientMessage;

static void ApplySniperSpread(bool bNoSpread)
{
    static std::map<float*, float> Original;   // every value we may change, with what it was
    static bool bFound = false;
    static int Applied = -1;

    if (Applied == (int)bNoSpread || (!bFound && !bNoSpread))
        return;

    if (!bFound)
    {
        auto Struct = FindStruct("FortRangedWeaponStats");
        if (!Struct)
            return;

        const uint32 Offsets[2] = { Struct->GetOffset("Spread"), Struct->GetOffset("SpreadDownsights") };

        for (int i = 0; i < TUObjectArray::Num(); i++)
        {
            auto Object = TUObjectArray::GetObjectByIndex(i);
            if (!Object || !Object->Class)
                continue;

            const std::wstring& Class = WideObjectName((const UObject*)Object->Class);
            if (Class != L"DataTable" && Class != L"CompositeDataTable")
                continue;

            if (WideObjectName(Object).find(L"RangedWeapons") == std::wstring::npos)
                continue;

            auto& Rows = *(TMap<FName, uint8*>*)(__int64(Object) + 0x30);
            Rows.Search([&](FName& Key, uint8* Row)
            {
                const auto Name = Key.ToString();
                if (Row && std::string(Name.c_str()).find("Sniper") != std::string::npos)
                {
                    for (uint32 Offset : Offsets)
                    {
                        if (Offset == (uint32)-1 || Offset > 0x1000)
                            continue;

                        float* Value = (float*)(Row + Offset);
                        Original.emplace(Value, *Value);
                    }
                }
                return false;   // keep going through every row
            });
        }

        bFound = !Original.empty();
        if (!bFound)
            return;   // weapons not loaded yet, try again on the next message
    }

    for (auto& Entry : Original)
        *Entry.first = bNoSpread ? 0.f : Entry.second;

    Applied = (int)bNoSpread;
    TellServer(std::wstring(L"sniper accuracy ") + (bNoSpread ? L"set to 100%" : L"back to normal") + L" (" +
        std::to_wstring(Original.size()) + L" values).");
}

static int ApplySniperSpreadGuarded(bool bNoSpread)
{
    __try
    {
        ApplySniperSpread(bNoSpread);
        return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 1;
    }
}

// True when a ClientMessage was the server's setting rather than something to show.
static bool HandleSpreadMessage(void* Params)
{
    const wchar_t* Text = *(const wchar_t**)Params;
    const int32 Length = *(const int32*)((uint8*)Params + 8);

    if (!Text || Length < 15 || wcsncmp(Text, L"E0H_NOSPREAD ", 13) != 0)
        return false;

    ApplySniperSpreadGuarded(Text[13] == L'1');
    return true;
}

static void BeforeEvent(UObject* Object, UFunction* Function, void* Params)
{
    const int32 Name = Function->Name.ComparisonIndex;

    if (Name == GNameOnRepDeathInfo.ComparisonIndex)
    {
        if (!GKillFeedBroken)
            OnDeathInfoArrived(Object);
    }
    else if (Name == GNameUpdateKillFeed.ComparisonIndex)
    {
        
        GKillFeedWidget = Object;
        GKillFeedWidgetIndex = Object ? Object->Index : -1;

        if (!GKillFeedBroken)
            LookAtTheKillFeed();
    }
    else if (Name == GNameClientReportKill.ComparisonIndex)
    {
        OnClientReportKill(Function, Params);
    }
    else if (Name == GNameServerCreateBuildingActor.ComparisonIndex && Params)
    {
        
        if (GCreateUsable && GCreateDataOffset >= 0)
        {
            GTurbo.PreviousLevel = *(int32*)((uint8*)Params + GCreateDataOffset + 8);
            GTurbo.UpgradeLevel = *(int32*)((uint8*)Params + GCreateDataOffset + 12);
        }
    }
}

static void EditHoldTick(ULONGLONG Now)
{
    auto Controller = LocalController();

    // Keyboard: G held for the whole hold time.
    if (GPendingEdit)
    {
        if (!(GetAsyncKeyState('G') & 0x8000) || GPendingEdit != Controller)
            GPendingEdit = nullptr;
        else if (Now >= GPendingEditAt)
        {
            GPendingEdit = nullptr;
            EditNow(Controller);
        }
    }

    // Controller: hold the chosen button to edit, press it once to confirm, tap it for its normal job.
    static bool bWasDown = false, bUsed = false;
    static ULONGLONG DownAt = 0;

    const bool bOwn = PadEditHoldMs() > 0 && GameOptions::GetPadOG && PerformBuildingEditInteractionOG &&
                      Controller && GameOptions::GameIsForeground();
    GameOptions::bOwnEdit = bOwn;

    const WORD Button = GameOptions::EditButtons[GameOptions::EditButton];
    XINPUT_STATE Pad{};
    const bool bDown = GameOptions::ReadPad(Pad) && (Pad.Gamepad.wButtons & Button) != 0;

    if (!bOwn)
    {
        bUsed = true;   // a press that began elsewhere does nothing here
    }
    else if (bDown && !bWasDown)
    {
        DownAt = Now;
        bUsed = IsEditing(Controller);
        if (bUsed)
            EditNow(Controller);
    }
    else if (bDown && !bUsed && Now - DownAt >= (ULONGLONG)PadEditHoldMs())
    {
        bUsed = true;
        EditNow(Controller);
    }
    else if (!bDown && bWasDown && !bUsed)
    {
        GameOptions::TapButton = Button;
        GameOptions::TapUntil = Now + 80;
    }

    bWasDown = bDown;
}

// ---- edit mode aim assist: switched off ----
struct FAimProperty
{
    const UObject* Property;
    const UClass* Owner;
    bool bBool;
};

static std::wstring Lowered(std::wstring Text)
{
    for (auto& Ch : Text)
        Ch = (wchar_t)towlower(Ch);
    return Text;
}

static bool LooksLikeAimAssist(const std::wstring& Lower)
{
    for (const wchar_t* Part : { L"assist", L"magnet", L"sticky", L"adhesion", L"friction" })
        if (Lower.find(Part) != std::wstring::npos)
            return true;
    return false;
}

// Zeroes every number and switch whose name, or owner's name, marks it as edit mode aim help.
static void RemoveEditAimAssist()
{
    static std::vector<FAimProperty> Found;
    static bool bScanned = false;

    if (!bScanned)
    {
        bScanned = true;

        for (int i = 0; i < TUObjectArray::Num(); i++)
        {
            auto Object = TUObjectArray::GetObjectByIndex(i);
            if (!Object || !Object->Class || !Object->Outer)
                continue;

            const std::wstring Name = Lowered(WideObjectName(Object));
            if (!LooksLikeAimAssist(Name))
                continue;

            const std::wstring& Kind = WideObjectName((const UObject*)Object->Class);
            if (Kind != L"FloatProperty" && Kind != L"BoolProperty")
                continue;

            if ((Lowered(WideObjectName(Object->Outer)) + Name).find(L"edit") == std::wstring::npos)
                continue;

            Found.push_back({ (const UObject*)Object, (const UClass*)Object->Outer, Kind == L"BoolProperty" });
        }

        TellServer(L"edit aim assist: " + std::to_wstring(Found.size()) + L" setting(s) found to switch off.");
    }

    if (Found.empty())
        return;

    // This runs on every edit, so only visit objects of the classes that own one of these settings.
    auto Owns = [](const UClass* Class)
    {
        for (const UStruct* At = Class; At; At = At->GetSuper())
            for (const auto& Entry : Found)
                if (At == Entry.Owner)
                    return true;
        return false;
    };

    for (FObjectPtr Object : ObjectsWhere(Owns))
    {
        for (const auto& Entry : Found)
        {
            if (!((const UObject*)Object)->IsA(Entry.Owner))
                continue;

            const uint32 Offset = GetFromOffset<uint32>(Entry.Property, Offsets::Offset_Internal);
            if (Entry.bBool)
                GetFromOffset<uint8>(Object, Offset) &= (uint8)~((const UField*)Entry.Property)->GetFieldMask();
            else
                GetFromOffset<float>(Object, Offset) = 0.f;
        }
    }
}

static void EditAimAssistTick()
{
    static bool bWasEditing = false;
    auto Controller = LocalController();
    const bool bEditing = Controller && IsEditing(Controller);

    if (bEditing && !bWasEditing)
        RemoveEditAimAssist();

    bWasEditing = bEditing;
}

// Everything that sounds like aim help, so a missed setting can be found by name.
static int DumpAimList(const wchar_t* File)
{
    std::wofstream Out(File, std::ios::trunc);
    if (!Out)
        return -1;

    int Written = 0;
    for (int i = 0; i < TUObjectArray::Num() && Written < 3000; i++)
    {
        auto Object = TUObjectArray::GetObjectByIndex(i);
        if (!Object || !Object->Class || !LooksLikeAimAssist(Lowered(WideObjectName(Object))))
            continue;

        std::wstring Path = WideObjectName(Object);
        for (auto Outer = Object->Outer; Outer; Outer = Outer->Outer)
            Path = WideObjectName((const UObject*)Outer) + L"." + Path;

        Out << WideObjectName((const UObject*)Object->Class) << L"  " << Path << L"\n";
        Written++;
    }
    return Written;
}

static int DumpAimGuarded(const wchar_t* File)
{
    __try
    {
        return DumpAimList(File);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -1;
    }
}

// Clicks once when a build piece is pulled out or switched.
static void BuildImmediatelyTick()
{
    static UClass* LastClass = nullptr;
    static bool bReleaseNext = false;

    INPUT Input{};
    Input.type = INPUT_MOUSE;

    if (bReleaseNext)
    {
        Input.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(1, &Input, sizeof(Input));
        bReleaseNext = false;
        return;
    }

    auto Controller = LocalController();
    if (GameOptions::bBuilderPro || !GameOptions::bBuildImmediately || !Controller || !InBuildMode(Controller))
    {
        LastClass = nullptr;
        return;
    }

    const int32 ClassOffset = ReflectedOffset(Controller, "CurrentBuildableClass");
    auto Preview = (ABuildingPlayerPrimitivePreview*)Controller->BuildPreviewMarker;
    if (ClassOffset < 0 || !Preview || Preview->bHidden)
        return;

    UClass* Class = GetFromOffset<UClass*>(Controller, (uint32)ClassOffset);
    if (!Class || Class == LastClass)
        return;

    LastClass = Class;

    if (!GameOptions::GameIsForeground() || (GetAsyncKeyState(VK_LBUTTON) & 0x8000))
        return;

    // A controller player gets a trigger pull: a mouse click would switch the game to keyboard.
    if (GameOptions::bOnPad)
    {
        XINPUT_STATE Pad{};
        if (GameOptions::GetPadOG && GameOptions::ReadPad(Pad) && Pad.Gamepad.bRightTrigger <= 40)
            GameOptions::PadClickUntil = GetTickCount64() + 50;
        return;
    }

    Input.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    SendInput(1, &Input, sizeof(Input));
    bReleaseNext = true;
}

struct FBuildPiece
{
    const wchar_t* Item;    // the inventory item that selects the piece
    const wchar_t* Class;   // part of the name of the class it then previews
};

// RT wall, RB floor, LT stairs, LB cone.
static const FBuildPiece BuildPieces[4] = {
    { L"BuildingItemData_Wall", L"Solid" },
    { L"BuildingItemData_Floor", L"Floor" },
    { L"BuildingItemData_Stair_W", L"Stair" },
    { L"BuildingItemData_RoofS", L"Roof" },
};

// Equips a build piece straight from the inventory, with no key or mouse input.
static bool SelectPiece(AFortPlayerControllerAthena* Controller, const wchar_t* ItemName)
{
    FInventoryItem Item;
    if (!FindInInventory(Controller, ItemName, Item))
        return false;

    for (const char* Name : { "ServerExecuteInventoryItem", "ClientEquipItem" })
    {
        auto Function = Controller->GetFunction(Name);
        if (!Function)
            continue;

        alignas(16) uint8 Params[0x40] = {};
        memcpy(Params, Item.Guid, 0x10);
        Params[0x10] = 1;   // ClientEquipItem's bForceExecute
        Controller->ProcessEvent(Function, Params);
    }
    return true;
}

// Our own controller layout. A press selects the piece and places it; holding keeps building.
static void BuilderProTick(ULONGLONG Now)
{
    static bool bWasDown[4] = {};
    static int Wanted = -1;
    static bool bPlaced = false;
    static ULONGLONG PressedAt = 0, ReadyAt = 0, LastSend = 0;
    static float LastLoc[3] = {}, LastRot[3] = {};

    auto Controller = LocalController();
    const bool bBuilding = Controller && InBuildMode(Controller) && !IsEditing(Controller);
    GameOptions::bInBuild = bBuilding;

    XINPUT_STATE Pad{};
    const bool bPad = GameOptions::ReadPad(Pad);
    const bool Down[4] = {
        bPad && Pad.Gamepad.bRightTrigger > 80,
        bPad && (Pad.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0,
        bPad && Pad.Gamepad.bLeftTrigger > 80,
        bPad && (Pad.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0
    };

    // Only act when the hook is in, or the game would also act on the same buttons.
    const bool bActive = GameOptions::bBuilderPro && GameOptions::GetPadOG && bBuilding && GameOptions::GameIsForeground();

    for (int i = 0; i < 4; i++)
    {
        if (bActive && Down[i] && !bWasDown[i])
        {
            Wanted = i;
            bPlaced = false;
            PressedAt = Now;
            ReadyAt = LastSend = 0;
            if (!SelectPiece(Controller, BuildPieces[i].Item))
            {
                TellServer(std::wstring(L"builder pro: not in your inventory: ") + BuildPieces[i].Item);
                Wanted = -1;
            }
        }
        bWasDown[i] = Down[i];
    }

    // A quick tap still places once, as long as the piece comes up within half a second.
    if (!bActive || (Wanted >= 0 && !Down[Wanted] && (bPlaced || Now - PressedAt > 500)))
        Wanted = -1;

    if (Wanted < 0)
        return;

    FindCreateBuildingParams(Controller);

    const int32 ClassOffset = ReflectedOffset(Controller, "CurrentBuildableClass");
    auto Preview = (ABuildingPlayerPrimitivePreview*)Controller->BuildPreviewMarker;
    if (!GCreateUsable || ClassOffset < 0 || !Preview || Preview->bHidden)
        return;

    UClass* Class = GetFromOffset<UClass*>(Controller, (uint32)ClassOffset);
    if (!Class || WideObjectName((const UObject*)Class).find(BuildPieces[Wanted].Class) == std::wstring::npos)
    {
        static bool bReported = false;
        if (!bReported && Now - PressedAt > 500)
        {
            bReported = true;
            TellServer(std::wstring(L"builder pro: wanted a ") + BuildPieces[Wanted].Class + L" preview, the game has " +
                       WideObjectName((const UObject*)Class));
        }
        ReadyAt = 0;
        return;
    }

    // Give the preview a moment to move to where the new piece goes.
    if (!ReadyAt)
        ReadyAt = Now + 30;
    if (Now < ReadyAt || (LastSend && Now - LastSend < 60))
        return;

    const FVector Location = ((AActor*)Preview)->K2_GetActorLocation();
    const FRotator Rotation = ((AActor*)Preview)->K2_GetActorRotation();
    const float Loc[3] = { (float)Location.X, (float)Location.Y, (float)Location.Z };
    const float Rot[3] = { (float)Rotation.Pitch, (float)Rotation.Yaw, (float)Rotation.Roll };

    const bool bSameSpot = LastSend && memcmp(LastLoc, Loc, sizeof(Loc)) == 0 && memcmp(LastRot, Rot, sizeof(Rot)) == 0;
    if (bSameSpot && Now - LastSend < 400)
        return;

    SendPlacement(Controller, Class, Loc, Rot, Controller->bBuildPreviewMirrored);
    bPlaced = true;
    LastSend = Now;
    memcpy(LastLoc, Loc, sizeof(Loc));
    memcpy(LastRot, Rot, sizeof(Rot));
}

static void AutoMaterialTick(ULONGLONG Now)
{
    static ULONGLONG LastSend = 0;
    static float LastLoc[3] = {}, LastRot[3] = {};

    auto Controller = LocalController();
    if (!GameOptions::bAutoMaterial || !Controller || !GameOptions::GameIsForeground() || Now - LastSend < 60 ||
        !InBuildMode(Controller) || IsEditing(Controller))
        return;

    XINPUT_STATE Pad{};
    const bool bTrigger = !GameOptions::bTurboBuild.load() && !GameOptions::bBuilderPro && GameOptions::ReadPad(Pad) && Pad.Gamepad.bRightTrigger > 80;
    const bool bMouse = !GameOptions::bTurboBuild.load() && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    if (!bTrigger && !bMouse)
        return;

    FindCreateBuildingParams(Controller);

    const int32 ClassOffset = ReflectedOffset(Controller, "CurrentBuildableClass");
    auto Preview = (ABuildingPlayerPrimitivePreview*)Controller->BuildPreviewMarker;
    if (!GCreateUsable || ClassOffset < 0 || !Preview || Preview->bHidden)
        return;

    UClass* Class = GetFromOffset<UClass*>(Controller, (uint32)ClassOffset);
    if (!Class || MaterialFor(Controller, Class) == Class)
        return;   // the selected material still works, so the game places it

    const FVector Location = ((AActor*)Preview)->K2_GetActorLocation();
    const FRotator Rotation = ((AActor*)Preview)->K2_GetActorRotation();
    const float Loc[3] = { (float)Location.X, (float)Location.Y, (float)Location.Z };
    const float Rot[3] = { (float)Rotation.Pitch, (float)Rotation.Yaw, (float)Rotation.Roll };

    if (Now - LastSend < 400 && memcmp(LastLoc, Loc, sizeof(Loc)) == 0 && memcmp(LastRot, Rot, sizeof(Rot)) == 0)
        return;

    SendPlacement(Controller, Class, Loc, Rot, Controller->bBuildPreviewMirrored);
    LastSend = Now;
    memcpy(LastLoc, Loc, sizeof(Loc));
    memcpy(LastRot, Rot, sizeof(Rot));
}

// Build mode extras from the Builder Pro layout: D-pad left changes material, R3 repairs.
static void BuildExtrasTick(ULONGLONG Now)
{
    static bool bLeftWas = false, bStickWas = false;
    static ULONGLONG CheckAt = 0;
    static int Before = -1;

    XINPUT_STATE Pad{};
    const bool bPad = GameOptions::ReadPad(Pad);
    const bool bLeft = bPad && (Pad.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0;
    const bool bStick = bPad && (Pad.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;
    const bool bLeftPressed = bLeft && !bLeftWas, bStickPressed = bStick && !bStickWas;
    bLeftWas = bLeft;
    bStickWas = bStick;

    if (!GameOptions::bBuilderPro)
        GMaterialPick = -1;

    auto Controller = LocalController();
    if (!GameOptions::bBuilderPro || !Controller || !GameOptions::GameIsForeground() || !InBuildMode(Controller) ||
        IsEditing(Controller))
    {
        CheckAt = 0;
        return;
    }

    const int32 ClassOffset = ReflectedOffset(Controller, "CurrentBuildableClass");
    UClass* Class = ClassOffset >= 0 ? GetFromOffset<UClass*>(Controller, (uint32)ClassOffset) : nullptr;
    const int Current = Class ? MaterialOf(WideObjectName((const UObject*)Class)) : -1;

    if (bLeftPressed && Current >= 0)
    {
        Before = Current;
        CheckAt = Now + 200;
    }
    else if (CheckAt && Now >= CheckAt)
    {
        CheckAt = 0;
        // If the game switched material itself, follow it. If it did not, we do.
        if (Current != Before)
            GMaterialPick = -1;
        else
            GMaterialPick = ((GMaterialPick >= 0 ? GMaterialPick : Current) + 1) % 3;
    }

    if (bStickPressed && Controller->TargetedBuilding &&
        !Controller->TargetedBuilding->IsA<ABuildingPlayerPrimitivePreview>())
    {
        if (auto Repair = Controller->GetFunction("ServerRepairBuildingActor"))
        {
            alignas(16) uint8 Params[0x10] = {};
            *(AActor**)Params = Controller->TargetedBuilding;
            Controller->ProcessEvent(Repair, Params);
        }
    }
}

// ---- hip fire is 50% less accurate; aiming down sights is the game's own ----
static constexpr float kHipAccuracyKept = 0.5f;    // every gun, snipers too, only when NOT aiming down sights
static std::map<float*, float> GSpreadValues;   // every gun's spread values, with what to put back after a steady aim
static bool GWideSpread = true;                 // the server's setting
static bool GPerfectAim = false;                // spread is zeroed for a steady aim right now

// What happened, shown on the first line of the F3 HUD list.
static int GSpreadGuns = 0, GSpreadWritten = 0, GSpreadBad = 0;
static int GStepFaults[23] = {};
static int GMapFunction = 0, GMapLoaded = 0, GMapMaterials = 0;   // for the F3 list

// A gun's link to its row in a stats table.
struct FGunStatsLink
{
    const UObject* DataTable;
    FName RowName;
};

// A gun's one Spread value, and what it should be from the hip and while aiming.
struct FGunSpread { float* Value; float Hip; float Aim; };
static std::map<const UObject*, FGunSpread> GGunSpread;

// Widens one gun's spread, in the stats row that the gun itself points to.
static void WidenGun(const UObject* Gun, int32 HandleOffset, uint32 SpreadOffset, uint32 AimOffset,
                     std::map<float*, std::pair<float, float>>& Values, int& Changed)
{
    const auto& Handle = *(const FGunStatsLink*)((const uint8*)Gun + HandleOffset);
    if (!Handle.DataTable)
        return;

    uint8* Row = nullptr;
    auto& Rows = *(TMap<FName, uint8*>*)(__int64(Handle.DataTable) + 0x30);
    Rows.Search([&](FName& Key, uint8* Value)
    {
        if (Key.ComparisonIndex != Handle.RowName.ComparisonIndex || Key.Number != Handle.RowName.Number)
            return false;
        Row = Value;
        return true;
    });
    if (!Row)
        return;

    GSpreadGuns++;
    for (uint32 Offset : { SpreadOffset, AimOffset })
        if (Offset != (uint32)-1 && Offset <= 0x1000)
            GSpreadValues.emplace((float*)(Row + Offset), 0.f);

    const auto RowName = Handle.RowName.ToString();

    // The submachine gun fires 10 shots a second instead of 15. Only a rate of 15 is changed.
    static auto Stats = FindStruct("FortRangedWeaponStats");
    static const uint32 RateOffset = Stats ? Stats->GetOffset("FiringRate") : (uint32)-1;
    if (RateOffset != (uint32)-1 && RateOffset <= 0x1000 && std::string(RowName.c_str()).find("AutoHeavy") != std::string::npos)
    {
        float& Rate = *(float*)(Row + RateOffset);
        if (Rate > 14.5f && Rate < 15.5f)
            Rate = 10.f;
    }

    // The game multiplies Spread by SpreadDownsights while aiming. SpreadDownsights is left at the game's own
    // value, and Spread itself is swapped between a hip and an aim number (see AimAccuracyTick). Shrinking
    // SpreadDownsights to cancel a wider Spread made aiming far too accurate whenever Spread was not widened.
    float* Value = (float*)(Row + SpreadOffset);
    if (*Value <= 0.f)
        return;   // zeroed by "100% sniper accuracy": leave it

    // The stock number is remembered once, so it can never be multiplied twice.
    static std::map<float*, float> Stock;
    const float Normal = Stock.emplace(Value, *Value).first->second;

    // Aiming is widened by kExtraSpread. From the hip every gun is less accurate again.
    constexpr float kExtraSpread = 2.0f;   // 1 = the game's own; higher = wider crosshair and bullets
    const float Aim = kExtraSpread;
    const float Hip = GWideSpread ? Aim / kHipAccuracyKept : Aim;   // the "1.6 gun accuracy" switch

    const FGunSpread Spread{ Value, Normal * Hip, Normal * Aim };
    GGunSpread[Gun] = Spread;

    // AimAccuracyTick puts the held gun back on its aim number straight after, if you are aiming.
    if (*Value != Spread.Hip)
    {
        *Value = Spread.Hip;
        Changed++;
        GSpreadWritten++;
    }
    Values[Value] = { Normal, Spread.Hip };
}

// One broken weapon must not stop all the others.
static void WidenGunGuarded(const UObject* Gun, int32 HandleOffset, uint32 SpreadOffset, uint32 AimOffset,
                            std::map<float*, std::pair<float, float>>& Values, int& Changed)
{
    __try
    {
        WidenGun(Gun, HandleOffset, SpreadOffset, AimOffset, Values, Changed);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        GSpreadBad++;
    }
}

static void ApplyWeaponSpread()
{
    static std::map<float*, std::pair<float, float>> Values;   // value -> { normal, what we wrote }
    static std::map<const UClass*, int32> HandleOffsets;       // class -> where its stats link is, -1 if not a gun
    static int LastState = -1;

    if (GPerfectAim)
        return;   // the values are zeroed just now, try again shortly

    static auto Struct = FindStruct("FortRangedWeaponStats");
    static auto RangedClass = FindClass("FortWeaponRangedItemDefinition");
    if (!Struct || !RangedClass)
        return;

    const uint32 SpreadOffset = Struct->GetOffset("Spread");
    const uint32 AimOffset = Struct->GetOffset("SpreadDownsights");
    if (SpreadOffset == (uint32)-1 || SpreadOffset > 0x1000)
        return;

    int Changed = 0;
    GSpreadGuns = 0;

    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"ItemDefinition"); }))
    {
        auto Object = (const UObject*)Item;
        if (!Object || !Object->Class)
            continue;

        auto Known = HandleOffsets.find(Object->Class);
        if (Known == HandleOffsets.end())
            Known = HandleOffsets.emplace(Object->Class,
                Object->IsA(RangedClass) ? ReflectedOffset(Object, "WeaponStatHandle") : -1).first;

        if (Known->second >= 0 && !Object->IsDefaultObject())
            WidenGunGuarded(Object, Known->second, SpreadOffset, AimOffset, Values, Changed);
    }

    if (Changed || (LastState != (int)GWideSpread && !Values.empty()))
    {
        LastState = (int)GWideSpread;
        TellServer(std::wstring(GWideSpread ? L"hip-fire accuracy halved" : L"hip-fire accuracy normal") + L", aiming normal (" +
            std::to_wstring(Changed) + L" values changed).");
    }
}

static void ApplyWeaponSpreadGuarded()
{
    __try
    {
        ApplyWeaponSpread();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

static bool HandleWideSpreadMessage(void* Params)
{
    const wchar_t* Text = *(const wchar_t**)Params;
    const int32 Length = *(const int32*)((uint8*)Params + 8);

    if (!Text || Length < 17 || wcsncmp(Text, L"E0H_WIDESPREAD ", 15) != 0)
        return false;

    const bool bWide = Text[15] == L'1';
    if (bWide != GWideSpread)
    {
        GWideSpread = bWide;
        ApplyWeaponSpreadGuarded();
    }
    return true;
}

// ---- new weapon names ----
static void RenameWeaponsTick(ULONGLONG Now)
{
    static ULONGLONG LastScan = 0;
    static std::map<const void*, bool> WeaponClass;   // class -> is it a ranged weapon item

    // Weapons load as they appear, so keep looking.
    if ((LastScan && Now - LastScan < 3000) || !TakeScanTurn(Now))
        return;
    LastScan = Now;

    static const std::pair<const wchar_t*, const wchar_t*> Names[] = {
        { L"Burst Assault Rifle",    L"Semi-Auto Rifle" },
        { L"Tactical Shotgun",       L"Semi-Auto Shotgun" },
        { L"Semi-Auto Sniper Rifle", L"Semi-Automatic Sniper Rifle" },
        { L"Pistol",                 L"Semi-Auto Handgun" },
    };

    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"ItemDefinition"); }))
    {
        auto Object = Item;
        if (!Object || !Object->Class)
            continue;

        const std::wstring& Asset = WideObjectName((const UObject*)Object);
        const wchar_t* Jolly = Asset == L"Athena_Bandage" ? L"Candy Cane Wraps"
            : Asset == L"Athena_Medkit" ? L"Christmas Present"
            : Asset == L"Athena_Shields" ? L"Snow Globe" : nullptr;
        if (Jolly)
        {
            int32 At = ReflectedOffset((const UObject*)Object, "DisplayName");
            if (At < 0)
                At = ReflectedOffset((const UObject*)Object, "ItemName");
            if (At >= 0 && TextToWide(GetFromOffset<FText>((const UObject*)Object, (uint32)At)) != Jolly)
            {
                FText NewText = MakeText(Jolly);
                memcpy((void*)&GetFromOffset<FText>((const UObject*)Object, (uint32)At), (const void*)&NewText, sizeof(FText));
            }
            continue;
        }

        auto Known = WeaponClass.find(Object->Class);
        if (Known == WeaponClass.end())
            Known = WeaponClass.emplace(Object->Class,
                WideObjectName((const UObject*)Object->Class) == L"FortWeaponRangedItemDefinition").first;
        if (!Known->second)
            continue;

        int32 Offset = ReflectedOffset((const UObject*)Object, "DisplayName");
        if (Offset < 0)
            Offset = ReflectedOffset((const UObject*)Object, "ItemName");
        if (Offset < 0)
            continue;

        FText& Current = GetFromOffset<FText>((const UObject*)Object, (uint32)Offset);
        const std::wstring Shown = TextToWide(Current);

        // The burst rifle is found by its asset name too, whatever the game calls it on screen.
        if (WideObjectName((const UObject*)Object).find(L"Assault_SemiAuto") != std::wstring::npos)
        {
            if (Shown != L"Semi-Auto Rifle")
            {
                FText NewText = MakeText(L"Semi-Auto Rifle");
                memcpy((void*)&Current, (const void*)&NewText, sizeof(FText));
            }
            continue;
        }

        for (const auto& [Old, New] : Names)
        {
            if (Shown == Old)
            {
                FText NewText = MakeText(New);
                memcpy((void*)&Current, (const void*)&NewText, sizeof(FText));
                break;
            }
        }
    }
}

// ---- epic and legendary assault rifle fire rate ----
static constexpr float kScarFireRate = 5.3f;   // shots a second

static void SlowScarFireRate()
{
    static std::map<float*, float> Slowed;   // every value we changed

    static auto Struct = FindStruct("FortRangedWeaponStats");
    if (!Struct)
        return;

    const uint32 Offset = Struct->GetOffset("FiringRate");
    if (Offset == (uint32)-1 || Offset > 0x1000)
        return;

    int Changed = 0;

    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"DataTable"); }))
    {
        auto Object = Item;
        if (!Object || !Object->Class)
            continue;

        const std::wstring& Class = WideObjectName((const UObject*)Object->Class);
        if (Class != L"DataTable" && Class != L"CompositeDataTable")
            continue;

        if (WideObjectName(Object).find(L"RangedWeapons") == std::wstring::npos)
            continue;

        auto& Rows = *(TMap<FName, uint8*>*)(__int64(Object) + 0x30);
        Rows.Search([&](FName& Key, uint8* Row)
        {
            const auto Name = Key.ToString();
            if (Row && std::string(Name.c_str()).find("Assault_AutoHigh_Athena") != std::string::npos)
            {
                float* Value = (float*)(Row + Offset);
                if (*Value > 0.f && *Value != kScarFireRate)
                {
                    *Value = kScarFireRate;
                    Slowed[Value] = *Value;
                    Changed++;
                }
            }
            return false;   // keep going through every row
        });
    }

    if (Changed)
        TellServer(L"epic/legendary AR fire rate set to 5.3 (" + std::to_wstring(Changed) + L" values).");
}

// Re-applied all match, so guns whose tables load late get it too.
static void WeaponSpreadTick(ULONGLONG Now)
{
    static ULONGLONG LastApply = 0;

    if (Now - LastApply < 3000 || !LocalController() || !TakeScanTurn(Now))
        return;
    LastApply = Now;

    ApplyWeaponSpread();
}

static void ScarFireRateTick(ULONGLONG Now)
{
    static ULONGLONG LastApply = 0;

    if (Now - LastApply < 3000 || !LocalController() || !TakeScanTurn(Now))
        return;
    LastApply = Now;

    SlowScarFireRate();
}

// ---- rarity colours taken from 1.7.2 ----
static float LinearFromByte(int Byte)
{
    const float C = Byte / 255.f;
    return C <= 0.04045f ? C / 12.92f : powf((C + 0.055f) / 1.055f, 2.4f);
}

// The epic semi-auto shotgun's own icon doesn't load, so it is given the rare one's (the same gun).
static void FixShotgunIcon()
{
    std::vector<const UObject*> Epic;
    const UObject* Rare = nullptr;
    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"ItemDefinition"); }))
    {
        auto Object = (const UObject*)Item;
        if (!Object || !Object->Class || Object->IsDefaultObject())
            continue;
        const std::wstring& Name = WideObjectName(Object);
        if (Name.find(L"Shotgun_SemiAuto") == std::wstring::npos)
            continue;
        if (Name.find(L"_VR_") != std::wstring::npos)
            Epic.push_back(Object);
        else if (Name.find(L"_R_") != std::wstring::npos)
            Rare = Object;
    }
    if (!Rare)
        return;

    for (const char* Property : { "SmallPreviewImage", "LargePreviewImage" })
    {
        const int32 From = ReflectedOffset(Rare, Property);
        if (From < 0)
            continue;
        // A soft object pointer: 0x28 bytes, ending in a sub-path string. Only copied while that string is
        // empty, so the two items never share memory.
        const uint8* Source = (const uint8*)Rare + From;
        if (*(const int32*)(Source + 0x20) != 0)
            continue;
        for (const UObject* Gun : Epic)
        {
            const int32 To = ReflectedOffset(Gun, Property);
            if (To >= 0 && *(const int32*)((const uint8*)Gun + To + 0x20) == 0)
                memcpy((uint8*)Gun + To, Source, 0x28);
        }
    }
}

static void RarityColorsTick(ULONGLONG Now)
{
    static ULONGLONG LastScan = 0;
    if ((LastScan && Now - LastScan < 2000) || !TakeScanTurn(Now))
        return;
    LastScan = Now;

    FixShotgunIcon();

    static auto Struct = FindStruct("FortRarityItemData");
    if (!Struct)
        return;

    const uint32 Offsets[3] = { Struct->GetOffset("Color1"), Struct->GetOffset("Color2"), Struct->GetOffset("Color3") };
    for (uint32 Offset : Offsets)
        if (Offset == (uint32)-1 || Offset > 0x70)
            return;

    // Light (right side), middle, dark (left side), sampled from the reference picture.
    static const int Palette[5][3] = {
        { 0xa6b3cb, 0x8c97aa, 0x747d8f },   // common
        { 0x09ea7a, 0x08c566, 0x06a355 },   // uncommon
        { 0x1bc2fe, 0x17a5e0, 0x1288c3 },   // rare
        { 0xc742ff, 0xae39f8, 0x9531f1 },   // epic
        { 0xffa24a, 0xeb8c40, 0xd77736 },   // legendary
    };

    constexpr int kEntries = 10, kEntrySize = 0x80;

    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"FortRarityData"); }))
    {
        auto Object = Item;
        if (!Object || !Object->Class || WideObjectName((const UObject*)Object->Class) != L"FortRarityData")
            continue;

        const int32 Collection = ReflectedOffset((const UObject*)Object, "RarityCollection");
        if (Collection < 0)
            continue;

        for (int Entry = 0; Entry < kEntries; Entry++)
        {
            uint8* Data = (uint8*)(__int64(Object) + Collection + Entry * kEntrySize);

            // Which colour this entry is now decides what it becomes, so the enum's order doesn't matter.
            const float* Old = (const float*)(Data + Offsets[0]);
            const float High = (std::max)(Old[0], (std::max)(Old[1], Old[2]));
            const float Low = (std::min)(Old[0], (std::min)(Old[1], Old[2]));
            if (High <= 0.f)
                continue;

            int Which = -1;
            if ((High - Low) / High < 0.4f)
                Which = 0;
            else
            {
                float Hue = High == Old[0] ? (Old[1] - Old[2]) / (High - Low)
                    : High == Old[1] ? 2.f + (Old[2] - Old[0]) / (High - Low)
                    : 4.f + (Old[0] - Old[1]) / (High - Low);
                Hue *= 60.f;
                if (Hue < 0.f)
                    Hue += 360.f;

                if (Hue >= 5.f && Hue < 60.f) Which = 4;
                else if (Hue >= 70.f && Hue < 170.f) Which = 1;
                else if (Hue >= 180.f && Hue < 250.f) Which = 2;
                else if (Hue >= 250.f && Hue < 320.f) Which = 3;
            }
            if (Which < 0)
                continue;

            for (int Stop = 0; Stop < 3; Stop++)
            {
                float* Color = (float*)(Data + Offsets[Stop]);
                const int Hex = Palette[Which][Stop];
                Color[0] = LinearFromByte((Hex >> 16) & 0xff);
                Color[1] = LinearFromByte((Hex >> 8) & 0xff);
                Color[2] = LinearFromByte(Hex & 0xff);
                Color[3] = 1.f;
            }
        }
    }
}

// ---- 1.6 feel: grey Med Kit and Shield Potion, slower SMG reload ----
static void Gameplay16Tick(ULONGLONG Now)
{
    static ULONGLONG LastScan = 0;
    if ((LastScan && Now - LastScan < 15000) || !TakeScanTurn(Now))
        return;
    LastScan = Now;

    static std::set<const float*> Slowed;
    static auto Struct = FindStruct("FortRangedWeaponStats");
    const uint32 DamageAt = Struct ? Struct->GetOffset("DmgPB") : (uint32)-1;
    const uint32 ReloadAt = Struct ? Struct->GetOffset("ReloadTime") : (uint32)-1;

    const UObject* Bandage = nullptr;
    std::vector<const UObject*> Recolour;

    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"DataTable") || ClassHas(C, L"ItemDefinition"); }))
    {
        auto Object = Item;
        if (!Object || !Object->Class)
            continue;

        const std::wstring& Name = WideObjectName((const UObject*)Object);
        if (Name == L"Athena_Bandage")
            Bandage = (const UObject*)Object;
        else if (Name == L"Athena_Medkit" || Name == L"Athena_Shields")
            Recolour.push_back((const UObject*)Object);
        else if (Name.find(L"RangedWeapons") != std::wstring::npos && DamageAt <= 0x1000 && ReloadAt <= 0x1000)
        {
            const std::wstring& Class = WideObjectName((const UObject*)Object->Class);
            if (Class != L"DataTable" && Class != L"CompositeDataTable")
                continue;

            auto& Rows = *(TMap<FName, uint8*>*)(__int64(Object) + 0x30);
            Rows.Search([&](FName& Key, uint8* Row)
            {
                if (!Row || std::string(Key.ToString().c_str()).find("AutoHeavy") == std::string::npos)
                    return false;

                // Only the plain SMG does 12 or 13 damage; the tactical one is left alone.
                const float Damage = *(float*)(Row + DamageAt);
                float* Reload = (float*)(Row + ReloadAt);
                if ((Damage == 12.f || Damage == 13.f) && Slowed.insert(Reload).second)
                    *Reload /= 0.85f;
                return false;
            });
        }
    }

    // Before 1.8 these had the same grey rarity as bandages.
    const int32 From = Bandage ? ReflectedOffset(Bandage, "Rarity") : -1;
    if (From < 0)
        return;
    for (const UObject* Item : Recolour)
    {
        const int32 To = ReflectedOffset(Item, "Rarity");
        if (To >= 0)
            GetFromOffset<uint8>(Item, (uint32)To) = GetFromOffset<uint8>(Bandage, (uint32)From);
    }
}

// ---- aim down sights and stand still for a second: the next shot is 100% accurate ----
static void SetPerfectAim(bool bPerfect)
{
    static bool bApplied = false;
    if (bPerfect == bApplied)
        return;
    bApplied = bPerfect;
    GPerfectAim = bPerfect;

    for (auto& Entry : GSpreadValues)
    {
        if (bPerfect)
        {
            Entry.second = *Entry.first;
            *Entry.first = 0.f;
        }
        else
            *Entry.first = Entry.second;
    }
}

static UObject* ObjectProperty(const UObject* From, const char* Name)
{
    const int32 Offset = From ? ReflectedOffset(From, Name) : -1;
    return Offset >= 0 ? GetFromOffset<UObject*>(From, (uint32)Offset) : nullptr;
}

static void AimAccuracyTick(ULONGLONG Now)
{
    static const UObject* LastWeapon = nullptr;
    static int32 LastAmmo = 0;
    static ULONGLONG SteadySince = 0;
    static bool bPerfect = false;

    auto Controller = LocalController();
    UObject* Pawn = ObjectProperty(Controller, "Pawn");
    UObject* Weapon = ObjectProperty(Pawn, "CurrentWeapon");
    UObject* Movement = ObjectProperty(Pawn, "CharacterMovement");

    const int32 AmmoOffset = Weapon ? ReflectedOffset(Weapon, "AmmoCount") : -1;
    const int32 Ammo = AmmoOffset >= 0 ? GetFromOffset<int32>(Weapon, (uint32)AmmoOffset) : 0;
    const int32 VelocityOffset = Movement ? ReflectedOffset(Movement, "Velocity") : -1;

    XINPUT_STATE Pad{};
    const bool bPad = GameOptions::ReadPad(Pad);
    const bool bAiming = (bPad && Pad.Gamepad.bLeftTrigger > 80) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    const bool bFiring = (bPad && Pad.Gamepad.bRightTrigger > 80) || (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;

    bool bStill = false;
    if (VelocityOffset >= 0)
    {
        const float* V = &GetFromOffset<float>(Movement, (uint32)VelocityOffset);
        bStill = V[0] * V[0] + V[1] * V[1] + V[2] * V[2] < 100.f;   // under 10 units a second
    }

    const bool bShot = Weapon == LastWeapon && Ammo < LastAmmo;
    const bool bHolding = Weapon && Weapon == LastWeapon && !bShot && bAiming && bStill &&
                          GameOptions::GameIsForeground() && !InBuildMode(Controller);
    LastWeapon = Weapon;
    LastAmmo = Ammo;

    if (!bHolding)
    {
        SteadySince = 0;
        bPerfect = false;
    }
    else if (!bPerfect)
    {
        if (bFiring)
            SteadySince = 0;   // the second only counts while not shooting
        else if (!SteadySince)
            SteadySince = Now;
        else if (Now - SteadySince >= 1000)
            bPerfect = true;
    }

    SetPerfectAim(bPerfect);

    // Put the held gun's Spread on the hip or aim number, every tick. The game only picks up a changed
    // Spread when the gun is fired, so the resting crosshair is raised here for the hip too.
    const auto Held = GGunSpread.find(ObjectProperty(Weapon, "WeaponData"));
    if (!bPerfect && Held != GGunSpread.end() && *Held->second.Value > 0.f)
    {
        *Held->second.Value = bAiming ? Held->second.Aim : Held->second.Hip;

        const int32 LiveOffset = ReflectedOffset(Weapon, "CurrentReticleSpread");
        if (!bAiming && LiveOffset >= 0 && GetFromOffset<float>(Weapon, (uint32)LiveOffset) < Held->second.Hip)
            GetFromOffset<float>(Weapon, (uint32)LiveOffset) = Held->second.Hip;
    }
}

// Writes the names of the health and shield HUD objects, so the right widgets can be resized.
// What the game-thread code has managed to do, reported at the top of the HUD list.
static unsigned long long GTickCount = 0;
static int GTickStage = 0, GFaultStage = 0, GTickFaults = 0;
static int GBarsFound = 0;
static float GBarBefore = -1.f, GBarAfter = -1.f;

// Runs on the F3 window's thread, so it works even if the game-thread tick has stopped.
// The item card materials and their parameter names, needed to turn the rarity gradient sideways.
static void DumpCardMaterials(std::wofstream& Out)
{
    static const struct { const char* Array; int Size; int Kind; } Lists[] = {
        { "ScalarParameterValues", 0x20, 0 },
        { "VectorParameterValues", 0x28, 1 },
        { "TextureParameterValues", 0x20, 2 },
    };

    for (int i = 0; i < TUObjectArray::Num(); i++)
    {
        auto Object = TUObjectArray::GetObjectByIndex(i);
        if (!Object || !Object->Class)
            continue;

        const std::wstring& Class = WideObjectName((const UObject*)Object->Class);
        if (Class == L"Font")
            Out << L"FONT " << WideObjectName(Object) << L"\n";

        // The storm: which textures its material uses, and which storm textures are loaded.
        const std::wstring& Own = WideObjectName((const UObject*)Object);
        if (Class == L"Texture2D" && (Own.find(L"Shield") != std::wstring::npos ||
            Own.find(L"Storm") != std::wstring::npos || Own.find(L"SafeZone") != std::wstring::npos))
            Out << L"STORMTEXTURE " << Own << L"\n";
        if (Class == L"Material" && (Own.find(L"SafeZone") != std::wstring::npos || Own.find(L"Storm") != std::wstring::npos))
        {
            Out << L"STORMMATERIAL " << Own << L"\n";
            for (const char* Array : { "ExpressionTextureReferences", "ReferencedTextures" })
            {
                const int32 Offset = ReflectedOffset((const UObject*)Object, Array);
                if (Offset < 0)
                    continue;
                const UObject* const* Data = *(const UObject* const**)(__int64(Object) + Offset);
                const int32 Num = *(int32*)(__int64(Object) + Offset + 8);
                for (int n = 0; Data && n < Num && n < 64; n++)
                    if (Data[n])
                        Out << L"    uses " << WideObjectName(Data[n]) << L"\n";
            }
            Out.flush();
        }
        if (Class != L"MaterialInstanceDynamic" && Class != L"MaterialInstanceConstant")
            continue;

        const int32 ParentOffset = ReflectedOffset((const UObject*)Object, "Parent");
        const UObject* Parent = ParentOffset < 0 ? nullptr : GetFromOffset<UObject*>((const UObject*)Object, (uint32)ParentOffset);

        const std::wstring& Name = WideObjectName((const UObject*)Object);
        const std::wstring ParentName = Parent ? WideObjectName(Parent) : L"";
        // Every material made while the game runs, as any of them may be the rarity background.
        if (Class != L"MaterialInstanceDynamic" && (Name + ParentName).find(L"Card") == std::wstring::npos)
            continue;

        std::wstring Path = Name;
        for (auto Outer = Object->Outer; Outer; Outer = Outer->Outer)
            Path = WideObjectName((const UObject*)Outer) + L"." + Path;

        Out << L"MATERIAL " << Path << L" parent=" << ParentName << L"\n";

        for (const auto& List : Lists)
        {
            const int32 Offset = ReflectedOffset((const UObject*)Object, List.Array);
            if (Offset < 0)
                continue;

            uint8* Data = *(uint8**)(__int64(Object) + Offset);
            const int32 Num = *(int32*)(__int64(Object) + Offset + 8);

            for (int n = 0; Data && n < Num && n < 64; n++)
            {
                uint8* Entry = Data + n * List.Size;
                auto Parameter = ((FName*)Entry)->ToString();
                Out << L"    " << Parameter.c_str();

                if (List.Kind == 0)
                    Out << L"=" << *(float*)(Entry + 8);
                else if (List.Kind == 1)
                {
                    const float* C = (const float*)(Entry + 8);
                    Out << L"=(" << C[0] << L"," << C[1] << L"," << C[2] << L"," << C[3] << L")";
                }
                else if (const UObject* Texture = *(UObject**)(Entry + 8))
                    Out << L"=" << WideObjectName(Texture);

                Out << L"\n";
            }
        }
        Out.flush();
    }
}

// Which on-screen pictures are drawn by a material, listed first so that the line limit cannot cut them off.
static void DumpMaterialPictures(std::wofstream& Out)
{
    static auto Brush = FindStruct("SlateBrush");
    const uint32 Resource = Brush ? Brush->GetOffset("ResourceObject") : (uint32)-1;
    if (Resource == (uint32)-1)
        return;

    for (int i = 0; i < TUObjectArray::Num(); i++)
    {
        auto Object = TUObjectArray::GetObjectByIndex(i);
        if (!Object || !Object->Class)
            continue;

        const std::wstring& Class = WideObjectName((const UObject*)Object->Class);
        const bool bBorder = Class == L"Border" || Class == L"CommonBorder";
        if (!bBorder && Class != L"Image" && Class != L"CommonImage")
            continue;

        const int32 BrushOffset = ReflectedOffset((const UObject*)Object, bBorder ? "Background" : "Brush");
        if (BrushOffset < 0)
            continue;

        const UObject* Drawn = GetFromOffset<UObject*>((const UObject*)Object, (uint32)BrushOffset + Resource);
        if (!Drawn || !Drawn->Class || WideObjectName((const UObject*)Drawn->Class).find(L"Material") == std::wstring::npos)
            continue;

        std::wstring Path = WideObjectName((const UObject*)Object);
        for (auto Outer = Object->Outer; Outer; Outer = Outer->Outer)
            Path = WideObjectName((const UObject*)Outer) + L"." + Path;

        // Live widgets only, not the templates they are copied from.
        if (Path.find(L"Transient") == std::wstring::npos)
            continue;

        Out << L"PICTURE " << Path << L" draws=" << WideObjectName(Drawn) << L"\n";
    }
    Out.flush();
}

// Finds whatever holds an item card's background material: the widget that needs the sideways gradient.
static void DumpCardUsers(std::wofstream& Out)
{
    static auto Brush = FindStruct("SlateBrush");
    const uint32 Resource = Brush ? Brush->GetOffset("ResourceObject") : (uint32)-1;

    std::map<const UObject*, std::wstring> Cards;
    std::map<const UObject*, std::vector<const UObject*>> References;   // class -> its object properties

    for (int i = 0; i < TUObjectArray::Num(); i++)
    {
        auto Object = TUObjectArray::GetObjectByIndex(i);
        if (!Object || !Object->Class)
            continue;

        const std::wstring& Name = WideObjectName((const UObject*)Object);
        if (Name.rfind(L"ItemCardBackgroundMID", 0) == 0)
            Cards[(const UObject*)Object] = Name;
        else if (Object->Outer && WideObjectName((const UObject*)Object->Class) == L"ObjectProperty")
            References[(const UObject*)Object->Outer].push_back((const UObject*)Object);
    }

    Out << L"CARDS " << Cards.size() << L"\n";

    auto PathOf = [](const UObject* Object)
    {
        std::wstring Path = WideObjectName(Object);
        for (auto Outer = (const UObject*)Object->Outer; Outer; Outer = (const UObject*)Outer->Outer)
            Path = WideObjectName(Outer) + L"." + Path;
        return Path;
    };

    int Written = 0;
    auto Report = [&](const UObject* Holder, const std::wstring& Through, const UObject* Value)
    {
        auto Found = Cards.find(Value);
        if (Found == Cards.end())
            return;

        Out << L"CARD " << WideObjectName((const UObject*)Holder->Class) << L"  " << PathOf(Holder) << L"  through=" << Through
            << L"  material=" << Found->second << L"\n";
        Written++;
    };

    for (int i = 0; i < TUObjectArray::Num() && Written < 300 && !Cards.empty(); i++)
    {
        auto Object = (const UObject*)TUObjectArray::GetObjectByIndex(i);
        if (!Object || !Object->Class)
            continue;

        for (const UStruct* Struct = Object->Class; Struct; Struct = Struct->GetSuper())
        {
            auto Found = References.find((const UObject*)Struct);
            if (Found == References.end())
                continue;

            for (auto Property : Found->second)
                Report(Object, WideObjectName(Property),
                    GetFromOffset<UObject*>(Object, GetFromOffset<uint32>(Property, Offsets::Offset_Internal)));
        }

        const std::wstring& Class = WideObjectName((const UObject*)Object->Class);
        const bool bBorder = Class.find(L"Border") != std::wstring::npos;
        if (Resource == (uint32)-1 || (!bBorder && Class.find(L"Image") == std::wstring::npos))
            continue;

        const int32 Offset = ReflectedOffset(Object, bBorder ? "Background" : "Brush");
        if (Offset >= 0)
            Report(Object, L"brush", GetFromOffset<UObject*>(Object, (uint32)Offset + Resource));
    }
    Out.flush();
}

static int DumpHudList(const wchar_t* File)
{
    std::wofstream Out(File, std::ios::trunc);
    if (!Out)
        return -1;

    Out << L"STATUS build=hud3 hook=" << (ProcessEventOG != nullptr) << L" gameThread=" << GGameThreadId.load()
        << L" ticks=" << GTickCount << L" faults=" << GTickFaults << L" faultStage=" << GFaultStage
        << L" barsFound=" << GBarsFound << L" widthBefore=" << GBarBefore << L" widthAfter=" << GBarAfter << L"\n";
    Out << L"MAP loadFunction=" << GMapFunction << L" loaded=" << GMapLoaded << L" materials=" << GMapMaterials << L"\n";
    Out << L"SPREAD on=" << GWideSpread << L" guns=" << GSpreadGuns << L" written=" << GSpreadWritten << L" bad=" << GSpreadBad
        << L" stepFaults=";
    for (int Faults : GStepFaults)
        Out << Faults << L",";
    Out << L"\n";


    // The spread values of the gun in your hands, as they are in memory right now.
    {
        const UObject* Pawn = ObjectProperty(LocalController(), "Pawn");
        const UObject* Gun = ObjectProperty(ObjectProperty(Pawn, "CurrentWeapon"), "WeaponData");
        const int32 HandleOffset = Gun ? ReflectedOffset(Gun, "WeaponStatHandle") : -1;
        auto Struct = FindStruct("FortRangedWeaponStats");
        uint8* Row = nullptr;
        FGunStatsLink Handle{};
        if (HandleOffset >= 0)
            Handle = *(const FGunStatsLink*)((const uint8*)Gun + HandleOffset);
        if (Handle.DataTable)
        {
            auto& Rows = *(TMap<FName, uint8*>*)(__int64(Handle.DataTable) + 0x30);
            Rows.Search([&](FName& Key, uint8* Value)
            {
                if (Key.ComparisonIndex != Handle.RowName.ComparisonIndex || Key.Number != Handle.RowName.Number)
                    return false;
                Row = Value;
                return true;
            });
        }

        // What the game has actually worked out for the gun.
        if (const UObject* Weapon = ObjectProperty(Pawn, "CurrentWeapon"))
        {
            Out << L"LIVE";
            for (const char* Name : { "CurrentReticleSpread", "CurrentReticleSpreadMultiplier",
                    "CurrentStandingStillSpreadMultiplier" })
            {
                const int32 Offset = ReflectedOffset(Weapon, Name);
                if (Offset >= 0)
                    Out << L" " << Name << L"=" << GetFromOffset<float>(Weapon, (uint32)Offset);
            }
            Out << L"\n";
        }

        Out << L"HELD";
        if (!Row || !Struct)
            Out << L" no gun stats found";
        else
        {
            Out << L" " << WideObjectName(Gun);
            for (const char* Name : { "Spread", "SpreadDownsights", "StandingStillSpreadMultiplier",
                    "AthenaCrouchingSpreadMultiplier", "AthenaSprintingSpreadMultiplier",
                    "AthenaJumpingFallingSpreadMultiplier" })
            {
                const uint32 Offset = Struct->GetOffset(Name);
                if (Offset != (uint32)-1 && Offset <= 0x1000)
                    Out << L" " << Name << L"=" << *(const float*)(Row + Offset);
            }
        }
        Out << L"\n";
    }

    for (int i = 0; i < TUObjectArray::Num(); i++)
    {
        auto Object = (const UObject*)TUObjectArray::GetObjectByIndex(i);
        if (!Object || !Object->Class || WideObjectName((const UObject*)Object->Class) != L"MaterialInstanceDynamic")
            continue;

        const int32 ParentOffset = ReflectedOffset(Object, "Parent");
        const UObject* Parent = ParentOffset >= 0 ? GetFromOffset<UObject*>(Object, (uint32)ParentOffset) : nullptr;
        const std::wstring ParentName = Parent ? WideObjectName(Parent) : L"";
        if (ParentName.find(L"Map") == std::wstring::npos)
            continue;

        Out << L"MAPMATERIAL " << WideObjectName(Object) << L" parent=" << ParentName;

        const int32 Offset = ReflectedOffset(Object, "TextureParameterValues");
        if (Offset >= 0)
        {
            uint8* Data = *(uint8**)(__int64(Object) + Offset);
            const int32 Num = *(int32*)(__int64(Object) + Offset + 8);

            for (int n = 0; Data && n < Num && n < 64; n++)
            {
                const auto Parameter = ((FName*)(Data + n * 0x20))->ToString();
                const UObject* Value = *(const UObject**)(Data + n * 0x20 + 8);
                Out << L" " << Parameter.c_str() << L"=" << (Value ? WideObjectName(Value) : L"none");
            }
        }
        Out << L"\n";
    }
    Out.flush();

    // Every UI element of this game that is not hidden, itself or through something it sits in.
    static auto WidgetClass = FindClass("Widget");
    if (!WidgetClass)
        return -1;

    auto ObjectAt = [](const UObject* Object, const char* Property) -> const UObject*
    {
        const int32 Offset = ReflectedOffset(Object, Property);
        return Offset >= 0 ? GetFromOffset<UObject*>(Object, (uint32)Offset) : nullptr;
    };

    int Written = 0;
    for (int i = 0; i < TUObjectArray::Num() && Written < 20000; i++)
    {
        auto Object = (const UObject*)TUObjectArray::GetObjectByIndex(i);
        if (!Object || !Object->Class || !Object->IsA(WidgetClass) || Object->IsDefaultObject())
            continue;

        std::wstring Path = WideObjectName(Object);
        bool bLive = false;
        for (auto Outer = (const UObject*)Object->Outer; Outer; Outer = (const UObject*)Outer->Outer)
        {
            const std::wstring& OuterName = WideObjectName(Outer);
            bLive |= OuterName.find(L"FortGameInstance") != std::wstring::npos;
            Path = OuterName + L"." + Path;
        }
        if (!bLive)
            continue;

        bool bHidden = false;
        const UObject* Current = Object;
        for (int Depth = 0; Current && Depth < 64 && !bHidden; Depth++)
        {
            const int32 Visibility = ReflectedOffset(Current, "Visibility");
            if (Visibility >= 0)
            {
                const uint8 State = GetFromOffset<uint8>(Current, (uint32)Visibility);
                bHidden = State == 1 || State == 2;   // collapsed or hidden
            }

            // Up to the panel holding it, or from the top of a widget to the widget itself.
            const UObject* Slot = ObjectAt(Current, "Slot");
            const UObject* Tree = (const UObject*)Current->Outer;
            if (Slot)
                Current = ObjectAt(Slot, "Parent");
            else if (Tree && Tree->Class && WideObjectName((const UObject*)Tree->Class) == L"WidgetTree")
                Current = (const UObject*)Tree->Outer;
            else
                Current = nullptr;
        }
        if (bHidden)
            continue;

        const std::wstring& Class = WideObjectName((const UObject*)Object->Class);
        Out << Class << L"  " << Path;

        if (Class.find(L"TextBlock") != std::wstring::npos)
        {
            const int32 Text = ReflectedOffset(Object, "Text");
            if (Text >= 0)
            {
                // One line each, plain letters only: the file cannot hold the others.
                std::wstring Shown = TextToWide(GetFromOffset<FText>((UObject*)Object, (uint32)Text));
                for (auto& Ch : Shown)
                    Ch = Ch == L'\n' ? L'/' : (Ch < 32 || Ch > 126) ? L'?' : Ch;
                Out << L"  text=\"" << Shown << L"\"";
            }
        }
        Out << L"\n";

        Written++;
        Out.flush();
    }

    // For the map's player icon: the pictures held by map and player objects, and whether
    // this build can load a picture from a file.
    Out << L"IMPORT AsyncTaskDownloadImage=" << (TUObjectArray::FindObject("AsyncTaskDownloadImage", 0x20) != nullptr) << L"\n";

    static auto Brush = FindStruct("SlateBrush");
    const uint32 Resource = Brush ? Brush->GetOffset("ResourceObject") : (uint32)-1;

    std::unordered_set<const void*> Real;
    for (int i = 0; i < TUObjectArray::Num(); i++)
        Real.insert(TUObjectArray::GetObjectByIndex(i));

    for (int i = 0; i < TUObjectArray::Num() && Written < 30000; i++)
    {
        auto Object = (const UObject*)TUObjectArray::GetObjectByIndex(i);
        if (!Object || !Object->Class)
            continue;

        const std::wstring& Class = WideObjectName((const UObject*)Object->Class);
        if (Class.find(L"Map") == std::wstring::npos && Class.find(L"PlayerState") == std::wstring::npos &&
            Class.find(L"PlayerPawn") == std::wstring::npos && Class.find(L"GameState") == std::wstring::npos)
            continue;

        for (const UStruct* Struct = Object->Class; Struct; Struct = Struct->GetSuper())
            for (const UField* Property = Struct->GetChildren(); Property; Property = Property->GetNext())
            {
                const std::wstring& Kind = WideObjectName((const UObject*)Property->Class);
                const std::wstring& Name = WideObjectName((const UObject*)Property);
                const uint32 Offset = GetFromOffset<uint32>(Property, Offsets::Offset_Internal);
                const UObject* Held = nullptr;

                if (Kind == L"ObjectProperty")
                    Held = GetFromOffset<UObject*>((UObject*)Object, Offset);
                else if (Kind == L"StructProperty" && Resource != (uint32)-1 &&
                         (Name.find(L"Brush") != std::wstring::npos || Name.find(L"Icon") != std::wstring::npos))
                    Held = GetFromOffset<UObject*>((UObject*)Object, Offset + Resource);
                else
                    continue;

                // A struct merely named like a picture may hold anything here, so check it is a real object.
                if (!Held || !Real.count(Held) || !Held->Class)
                    continue;

                const std::wstring& HeldClass = WideObjectName((const UObject*)Held->Class);
                if (HeldClass.find(L"Texture") == std::wstring::npos && HeldClass.find(L"Material") == std::wstring::npos)
                    continue;

                Out << L"MAPPICTURE " << Class << L" " << WideObjectName(Object) << L" . " << Name << L" = " << HeldClass
                    << L" " << WideObjectName(Held) << L"\n";
                Written++;
                Out.flush();
            }
    }

    // What draws the item cards, for turning the rarity gradient sideways. Last, so a crash here loses nothing above.
    Out.flush();
    DumpCardUsers(Out);
    DumpMaterialPictures(Out);
    DumpCardMaterials(Out);
    return Written;
}

static int DumpHudGuarded(const wchar_t* File)
{
    __try
    {
        return DumpHudList(File);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -1;
    }
}

// Every number (float property) that a class and its parents declare.
static std::vector<const UObject*> FloatsOf(const UClass* Class)
{
    // Built once; both the game thread and the F3 window thread use it.
    static const std::map<const UObject*, std::vector<const UObject*>> ByOwner = []
    {
        std::map<const UObject*, std::vector<const UObject*>> Result;
        for (int i = 0; i < TUObjectArray::Num(); i++)
        {
            auto Object = TUObjectArray::GetObjectByIndex(i);
            if (Object && Object->Class && Object->Outer && WideObjectName((const UObject*)Object->Class) == L"FloatProperty")
                Result[(const UObject*)Object->Outer].push_back((const UObject*)Object);
        }
        return Result;
    }();

    std::vector<const UObject*> All;
    for (const UStruct* Struct = Class; Struct; Struct = Struct->GetSuper())
    {
        auto Found = ByOwner.find((const UObject*)Struct);
        if (Found != ByOwner.end())
            All.insert(All.end(), Found->second.begin(), Found->second.end());
    }
    return All;
}

// Width of an Image widget's picture, or 0 for anything else.
static float ImageWidth(const UObject* Widget)
{
    static auto Brush = FindStruct("SlateBrush");
    const int32 Offset = ReflectedOffset(Widget, "Brush");
    const uint32 Size = Brush ? Brush->GetOffset("ImageSize") : (uint32)-1;
    return Offset >= 0 && Size != (uint32)-1 ? GetFromOffset<float>(Widget, (uint32)Offset + Size) : 0.f;
}

// ---- undo list for the 1.6 HUD, so it can be switched off mid match ----
static bool StillThere(const UObject* Object, int32 Index);
static void SetShown(UObject* Widget, bool bShown);
static UObject* ObjectAt(const UObject* Object, const char* Property);
static std::vector<UObject*> ChildrenOf(UObject* Panel);

struct FUndo { UObject* Object; int32 Index; std::string Key; std::function<void(UObject*)> Back; };
static std::vector<FUndo> GUndo;
static std::map<std::pair<const UObject*, std::string>, size_t> GUndoAt;
static const UObject* GNamePlaced = nullptr;

// Only the first value seen is the game's own. bNewest is for values the game itself changes.
static void Remember(UObject* Object, const std::string& Key, std::function<void(UObject*)> Back, bool bNewest = false)
{
    if (!Object)
        return;
    const auto At = std::make_pair((const UObject*)Object, Key);
    auto Found = GUndoAt.find(At);
    if (Found != GUndoAt.end() && GUndo[Found->second].Index == Object->Index)
    {
        if (bNewest)
            GUndo[Found->second].Back = Back;
        return;
    }
    GUndoAt[At] = GUndo.size();
    GUndo.push_back({ Object, Object->Index, Key, Back });
}

// Saves a property's bytes, to be handed back to its setter.
static void KeepProperty(UObject* Object, const char* Property, const char* Setter, int32 Size)
{
    const int32 Offset = ReflectedOffset(Object, Property);
    if (Offset < 0 || Size <= 0 || Size > 0x100)
        return;
    std::vector<uint8> Old((uint8*)Object + Offset, (uint8*)Object + Offset + Size);
    const std::string Name = Setter;
    Remember(Object, Name, [Old, Name](UObject* O)
        {
            if (auto F = O->GetFunction(Name.c_str()))
            {
                alignas(16) uint8 Params[0x200] = {};
                memcpy(Params, Old.data(), Old.size());
                O->ProcessEvent((UFunction*)F, Params);
            }
        });
}

static void KeepVisibility(UObject* W) { KeepProperty(W, "Visibility", "SetVisibility", 1); }
static void KeepOpacity(UObject* W) { KeepProperty(W, "RenderOpacity", "SetRenderOpacity", 4); }
static void KeepTranslation(UObject* W) { KeepProperty(W, "RenderTransform", "SetRenderTranslation", 8); }

static void KeepFontAndShadow(UObject* W)
{
    static auto Info = FindStruct("SlateFontInfo");
    if (Info)
        KeepProperty(W, "Font", "SetFont", Info->GetPropertiesSize());
    KeepProperty(W, "ShadowColorAndOpacity", "SetShadowColorAndOpacity", 16);
}

static void KeepWords(UObject* W)
{
    const int32 Offset = ReflectedOffset(W, "Text");
    if (Offset < 0)
        return;
    const std::wstring Old = TextToWide(GetFromOffset<FText>((const UObject*)W, (uint32)Offset));
    Remember(W, "Text", [Old](UObject* O)
        {
            FText Text = MakeText(Old.c_str());
            if (auto F = O->GetFunction("SetText"))
                O->ProcessEvent((UFunction*)F, &Text);
        });
}

// A row's children in order, with each one's slot settings.
static void KeepRow(UObject* Row)
{
    static const char* const Property[4] = { "Padding", "Size", "HorizontalAlignment", "VerticalAlignment" };
    static const char* const Setter[4] = { "SetPadding", "SetSize", "SetHorizontalAlignment", "SetVerticalAlignment" };
    static const int Bytes[4] = { 16, 8, 1, 1 };
    struct FChild { UObject* Widget; int32 Index; uint8 Value[4][16]; };
    std::vector<FChild> Old;
    for (UObject* Child : ChildrenOf(Row))
    {
        FChild C{ Child, Child->Index, {} };
        UObject* Slot = ObjectAt(Child, "Slot");
        for (int i = 0; Slot && i < 4; i++)
        {
            const int32 At = ReflectedOffset(Slot, Property[i]);
            if (At >= 0)
                memcpy(C.Value[i], (uint8*)Slot + At, Bytes[i]);
        }
        Old.push_back(C);
    }
    Remember(Row, "Row", [Old](UObject* O)
        {
            auto Add = O->GetFunction("AddChildToHorizontalBox");
            if (!Add)
                return;
            for (const FChild& C : Old)
                if (StillThere(C.Widget, C.Index))
                    if (auto F = C.Widget->GetFunction("RemoveFromParent"))
                    {
                        uint8 None[0x10] = {};
                        C.Widget->ProcessEvent((UFunction*)F, None);
                    }
            for (const FChild& C : Old)
            {
                if (!StillThere(C.Widget, C.Index))
                    continue;
                struct { UObject* Content; UObject* Slot; } Put{ C.Widget, nullptr };
                O->ProcessEvent((UFunction*)Add, &Put);
                for (int i = 0; Put.Slot && i < 4; i++)
                    if (auto F = Put.Slot->GetFunction(Setter[i]))
                    {
                        alignas(16) uint8 Params[0x40] = {};
                        memcpy(Params, C.Value[i], Bytes[i]);
                        Put.Slot->ProcessEvent((UFunction*)F, Params);
                    }
            }
        });
}

// Runs on the game thread while the switch is off.
static void HudRestoreTick(ULONGLONG)
{
    while (!GUndo.empty())
    {
        FUndo Last = GUndo.back();
        GUndo.pop_back();   // first, so one bad entry cannot be retried for ever
        if (StillThere(Last.Object, Last.Index))
            Last.Back(Last.Object);
    }
    GUndoAt.clear();
    GNamePlaced = nullptr;
}

// Hides the white tip at the end of your health and shield fill. In the HUD it is the size box named
// SizeBoxHighlight inside each bar; hiding the box hides whatever it draws.
static void RemoveBarTips()
{
    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"SizeBox"); }))
    {
        auto Object = Item;
        if (!Object || !Object->Class || WideObjectName(Object) != L"SizeBoxHighlight")
            continue;

        bool bBar = false, bLocal = false;
        for (auto Outer = Object->Outer; Outer; Outer = Outer->Outer)
        {
            const std::wstring& Name = WideObjectName((const UObject*)Outer);
            bBar |= Name == L"HitPointBarHealth" || Name == L"HitPointBarShield";
            bLocal |= Name == L"LocalPlayerHitPointInfo";
        }
        if (!bBar || !bLocal)
            continue;

        KeepOpacity((UObject*)Object);
        KeepVisibility((UObject*)Object);
        // Applied every time, because the HUD may show the part again.
        if (auto Function = ((UObject*)Object)->GetFunction("SetRenderOpacity"))
        {
            float Opacity = 0.f;
            ((UObject*)Object)->ProcessEvent((UFunction*)Function, &Opacity);
        }
        if (auto Function = ((UObject*)Object)->GetFunction("SetVisibility"))
        {
            uint8 Collapsed = 1;
            ((UObject*)Object)->ProcessEvent((UFunction*)Function, &Collapsed);
        }
    }
}

// The 1.6 HUD: longer health and shield bars. Only the bar's width box changes, so text and icons keep their shape.
static void LongHealthBarsTick()
{
    constexpr float kScale = 503.f / 377.f;     // measured from the two 1080p screenshots
    static std::map<const UObject*, float> Applied;
    static const UClass* SizeBoxClass = nullptr;

    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"SizeBox"); }))
    {
        auto Object = Item;
        if (!Object || !Object->Class)
            continue;

        if (!SizeBoxClass)
        {
            if (WideObjectName((const UObject*)Object->Class) != L"SizeBox")
                continue;
            SizeBoxClass = Object->Class;
        }

        if (Object->Class != SizeBoxClass || WideObjectName(Object) != L"[Size Box] Bar")
            continue;

        bool bBar = false, bLocal = false;
        for (auto Outer = Object->Outer; Outer; Outer = Outer->Outer)
        {
            const std::wstring& Name = WideObjectName((const UObject*)Outer);
            if (Name == L"HitPointBarHealth" || Name == L"HitPointBarShield")
                bBar = true;
            bLocal |= Name == L"LocalPlayerHitPointInfo";
        }
        if (!bBar || !bLocal)
            continue;

        const int32 Offset = ReflectedOffset((const UObject*)Object, "WidthOverride");
        auto Function = ((UObject*)Object)->GetFunction("SetWidthOverride");
        if (Offset < 0 || !Function)
            continue;

        const float Width = GetFromOffset<float>(Object, (uint32)Offset);
        auto Found = Applied.find((const UObject*)Object);
        if (Found != Applied.end() && Found->second == Width)
            continue;

        const float Original = Width;
        Remember((UObject*)Object, "Width", [Original](UObject* O)
            {
                float Back = Original;
                if (auto F = O->GetFunction(Original > 0.f ? "SetWidthOverride" : "ClearWidthOverride"))
                    O->ProcessEvent((UFunction*)F, &Back);
            });
        // 503 covers a box that had no width of its own yet.
        float Wanted = Width > 0.f ? Width * kScale : 503.f;
        ((UObject*)Object)->ProcessEvent((UFunction*)Function, &Wanted);
        GBarsFound++;
        GBarBefore = Width;
        GBarAfter = GetFromOffset<float>(Object, (uint32)Offset);
        Applied[(const UObject*)Object] = GetFromOffset<float>(Object, (uint32)Offset);
    }
}

// The top-left panel: your name in Burbank Big, with your teammates' names underneath, instead of
// the dots and the health and shield bars.
struct FPanelPart
{
    UObject* Object = nullptr;
    int Index = -1;

    bool Alive() const { return Object && TUObjectArray::GetObjectByIndex(Index) == Object; }
};

static std::vector<FPanelPart> GPanelHidden;
static FPanelPart GPanelName;
static std::vector<FPanelPart> GPanelSmallName;   // the small gray copy of your name, which shows the ID instead

// Your player ID: made up the first time, then read back from a file on this PC.
static const std::wstring& PlayerId()
{
    static std::wstring Id;
    if (!Id.empty())
        return Id;

    std::wstring Path;
    wchar_t Folder[MAX_PATH] = {};
    const DWORD Length = GetEnvironmentVariableW(L"LOCALAPPDATA", Folder, MAX_PATH);
    if (Length && Length < MAX_PATH)
        Path = std::wstring(Folder) + L"\\FourEZeroH_player_id.txt";

    if (!Path.empty())
    {
        std::ifstream File(Path);
        std::string Saved;
        if (File >> Saved && Saved.size() == 32 && Saved.find_first_not_of("0123456789abcdef") == std::string::npos)
        {
            Id.assign(Saved.begin(), Saved.end());
            return Id;
        }
    }

    std::random_device Random;
    std::string Made;
    for (int n = 0; n < 32; n++)
        Made += "0123456789abcdef"[Random() % 16];
    Id.assign(Made.begin(), Made.end());

    if (!Path.empty())
    {
        std::ofstream File(Path, std::ios::trunc);
        File << Made;
    }
    return Id;
}

// Puts the name where real 1.6 has it: the text box's top-left corner at (18, 35) on a 1920x1080 screen.
// Where the HUD lays the box out isn't known, so this measures where it is and moves it by the difference.
static void PlaceName(UObject* TextBlock)
{
    static float By[2] = { -36.f, -20.f };

    auto Move = TextBlock->GetFunction("SetRenderTranslation");
    if (!Move)
        return;

    KeepTranslation(TextBlock);
    if (TextBlock != GNamePlaced)
    {
        GNamePlaced = TextBlock;
        By[0] = -36.f;
        By[1] = -20.f;
        TextBlock->ProcessEvent((UFunction*)Move, By);
        return;   // measure it next time, once it has been drawn there
    }

    static auto Class = (UClass*)TUObjectArray::FindObject("SlateBlueprintLibrary", 0x20);
    UObject* Library = Class ? (UObject*)Class->GetDefaultObj() : nullptr;
    auto ToScreen = Library ? Library->GetFunction("LocalToViewport") : nullptr;
    auto Geometry = TextBlock->GetFunction("GetCachedGeometry");
    if (!ToScreen || !Geometry)
        return;

    const uint32 Result = Geometry->GetOffset("ReturnValue");
    const uint32 Context = ToScreen->GetOffset("WorldContextObject");
    const uint32 Input = ToScreen->GetOffset("Geometry");
    const uint32 Pixel = ToScreen->GetOffset("PixelPosition");
    const uint32 View = ToScreen->GetOffset("ViewportPosition");
    const int32 Size = Geometry->GetPropertiesSize() - (int32)Result;
    if (Result > 0x100 || Context > 0x100 || Input > 0x100 || Pixel > 0x100 || View > 0x100 || Size <= 0 || Size > 0x80)
        return;

    alignas(16) uint8 Found[0x200] = {};
    alignas(16) uint8 Ask[0x200] = {};
    TextBlock->ProcessEvent((UFunction*)Geometry, Found);
    *(UObject**)(Ask + Context) = TextBlock;
    memcpy(Ask + Input, Found + Result, Size);   // LocalCoordinate stays (0, 0): the top-left corner
    Library->ProcessEvent((UFunction*)ToScreen, Ask);

    const float* At = (const float*)(Ask + Pixel);
    const float* InView = (const float*)(Ask + View);
    if (At[0] == 0.f && At[1] == 0.f)
        return;   // not drawn yet

    // Screen pixels per HUD unit: 1 at 1920x1080.
    float Scale = InView[1] > 1.f ? At[1] / InView[1] : 1.f;
    if (!(Scale > 0.25f && Scale < 4.f))
        Scale = 1.f;

    const float Off[2] = { 18.f - At[0] / Scale, 35.f - At[1] / Scale };
    if (fabsf(Off[0]) < 1.f && fabsf(Off[1]) < 1.f)
        return;

    for (int i = 0; i < 2; i++)
        By[i] = (std::max)(-2000.f, (std::min)(2000.f, By[i] + Off[i] * 0.5f));
    TextBlock->ProcessEvent((UFunction*)Move, By);
}

static void SetBurbankFont(UObject* TextBlock)
{
    static UObject* Burbank = nullptr;
    static ULONGLONG LastSearch = 0;
    const ULONGLONG Now = GetTickCount64();

    if (!Burbank && (!LastSearch || Now - LastSearch >= 2000) && TakeScanTurn(Now))
    {
        LastSearch = Now;
        for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"Font"); }))
        {
            auto Object = Item;
            if (!Object || !Object->Class || WideObjectName((const UObject*)Object->Class) != L"Font")
                continue;

            const std::wstring Name = Lowered(WideObjectName(Object));
            if (Name.find(L"burbank") == std::wstring::npos)
                continue;

            // Burbank Big if there is one, any other Burbank only until then.
            if (!Burbank || Name.find(L"burbankbig") != std::wstring::npos)
                Burbank = (UObject*)Object;
            if (Name.find(L"burbankbig") != std::wstring::npos)
                break;
        }
    }

    static auto Info = FindStruct("SlateFontInfo");
    static auto Outline = FindStruct("FontOutlineSettings");
    const int32 Offset = ReflectedOffset(TextBlock, "Font");
    auto Function = TextBlock->GetFunction("SetFont");
    if (!Burbank || !Info || !Outline || Offset < 0 || !Function)
        return;

    const uint32 FontObject = Info->GetOffset("FontObject");
    const uint32 FontMaterial = Info->GetOffset("FontMaterial");
    const uint32 Typeface = Info->GetOffset("TypefaceFontName");
    const uint32 OutlineSettings = Info->GetOffset("OutlineSettings");
    const uint32 OutlineSize = Outline->GetOffset("OutlineSize");
    if (FontObject == (uint32)-1 || OutlineSettings == (uint32)-1 || OutlineSize == (uint32)-1)
        return;

    const int32 Size = Info->GetPropertiesSize();
    uint8 Params[0x200] = {};
    if (Size <= 0 || Size > (int32)sizeof(Params))
        return;

    // No drop shadow either, which can pass for an outline.
    const int32 Shadow = ReflectedOffset(TextBlock, "ShadowColorAndOpacity");
    if (Shadow >= 0 && *(float*)((uint8*)TextBlock + Shadow + 12) != 0.f)
        if (auto SetShadow = TextBlock->GetFunction("SetShadowColorAndOpacity"))
        {
            float Clear[4] = {};
            TextBlock->ProcessEvent((UFunction*)SetShadow, Clear);
        }

    PlaceName(TextBlock);

    // Called every tick, so leave it alone while it is still right.
    memcpy(Params, (uint8*)TextBlock + Offset, Size);

    // The size that matches "Player" in the 1920x1080 screenshots.
    constexpr int32 kNameSize = 20;
    const uint32 SizeOffset = Info->GetOffset("Size");
    bool bSizeRight = true;
    if (SizeOffset != (uint32)-1)
    {
        int32& FontSize = *(int32*)(Params + SizeOffset);
        bSizeRight = FontSize == kNameSize;
        FontSize = kNameSize;
    }

    if (bSizeRight && *(UObject**)(Params + FontObject) == Burbank && *(int32*)(Params + OutlineSettings + OutlineSize) == 0)
        return;

    *(UObject**)(Params + FontObject) = Burbank;
    *(int32*)(Params + OutlineSettings + OutlineSize) = 0;
    if (FontMaterial != (uint32)-1)
        *(UObject**)(Params + FontMaterial) = nullptr;
    if (Typeface != (uint32)-1)
        memset(Params + Typeface, 0, 8);

    TextBlock->ProcessEvent((UFunction*)Function, Params);
}

// Writes the built-in font next to the player ID file, as the game loads fonts from disk.
static std::wstring IdFontFile()
{
    wchar_t Folder[MAX_PATH] = {};
    const DWORD Length = GetEnvironmentVariableW(L"LOCALAPPDATA", Folder, MAX_PATH);
    if (!Length || Length >= MAX_PATH)
        return std::wstring();

    const std::wstring Path = std::wstring(Folder) + L"\\FourEZeroH_BurbankSmallMedium.otf";

    std::ifstream Old(Path, std::ios::binary | std::ios::ate);
    if (Old && (size_t)Old.tellg() == sizeof(kBurbankSmallMedium))
        return Path;
    Old.close();

    std::ofstream File(Path, std::ios::binary | std::ios::trunc);
    File.write((const char*)kBurbankSmallMedium, sizeof(kBurbankSmallMedium));
    File.close();
    return File ? Path : std::wstring();
}

// Makes a Font object holding just that file. Made once and kept for as long as the game runs.
static UObject* MakeIdFont()
{
    static auto Class = (UClass*)TUObjectArray::FindObject("Font", 0x20);
    static auto Composite = FindStruct("CompositeFont");
    static auto Typeface = FindStruct("Typeface");
    static auto Entry = FindStruct("TypefaceEntry");
    static auto Data = FindStruct("FontData");
    if (!Class || !Composite || !Typeface || !Entry || !Data)
        return nullptr;

    const uint32 DefaultAt = Composite->GetOffset("DefaultTypeface");
    const uint32 ListAt = Typeface->GetOffset("Fonts");
    const uint32 NameAt = Entry->GetOffset("Name");
    const uint32 DataAt = Entry->GetOffset("Font");
    const uint32 FileAt = Data->GetOffset("FontFilename");
    const int32 Step = Entry->GetPropertiesSize();
    if (DefaultAt == (uint32)-1 || ListAt == (uint32)-1 || NameAt == (uint32)-1 || DataAt == (uint32)-1 ||
        FileAt == (uint32)-1 || Step <= 0 || Step > 0x100)
        return nullptr;

    const std::wstring Path = IdFontFile();
    if (Path.empty())
        return nullptr;

    UObject* Font = (UObject*)UGameplayStatics::SpawnObject(Class, (UObject*)UEngine::GetEngine());
    if (!Font)
        return nullptr;

    const int32 FontAt = ReflectedOffset(Font, "CompositeFont");
    const int32 CacheAt = ReflectedOffset(Font, "FontCacheType");
    if (FontAt < 0 || CacheAt < 0)
        return nullptr;
    Font->AddToRoot();   // or the game would throw it away

    // One typeface called "Default", which reads from the file.
    uint8* One = (uint8*)FMemory::Malloc(Step);
    memset(One, 0, Step);
    const FName Default(L"Default");
    memcpy(One + NameAt, &Default, sizeof(FName));
    new (One + DataAt + FileAt) FString(Path.c_str());

    uint8* List = (uint8*)Font + FontAt + DefaultAt + ListAt;
    *(uint8**)List = One;
    *(int32*)(List + 8) = 1;    // count
    *(int32*)(List + 12) = 1;   // room

    *((uint8*)Font + CacheAt) = 1;   // EFontCacheType::Runtime
    return Font;
}

// The player ID: Burbank Small Medium.
static void SetIdFont(UObject* TextBlock)
{
    static UObject* Font = nullptr;
    static bool bTried = false;

    if (!bTried)
    {
        bTried = true;   // one go only, so a failure can't pile up objects
        CrashLog::Write("step: loading the player id font");
        Font = MakeIdFont();
        CrashLog::Write("step: font %s", Font ? "loaded" : "not loaded");
        TellServer(Font ? L"player id font: loaded Burbank Small Medium" : L"player id font: could not load it");
    }

    static auto Info = FindStruct("SlateFontInfo");
    if (!Font || !Info)
        return;

    const int32 Offset = ReflectedOffset(TextBlock, "Font");
    auto Function = TextBlock->GetFunction("SetFont");
    const uint32 FontObject = Info->GetOffset("FontObject");
    const uint32 FontMaterial = Info->GetOffset("FontMaterial");
    const uint32 Face = Info->GetOffset("TypefaceFontName");
    const int32 Size = Info->GetPropertiesSize();
    uint8 Params[0x200] = {};
    if (Offset < 0 || !Function || FontObject == (uint32)-1 || Face == (uint32)-1 ||
        Size <= 0 || Size > (int32)sizeof(Params))
        return;

    // Called often, so leave it alone while it is still right.
    const FName Default(L"Default");
    memcpy(Params, (uint8*)TextBlock + Offset, Size);
    if (*(UObject**)(Params + FontObject) == Font && !memcmp(Params + Face, &Default, sizeof(FName)))
        return;

    *(UObject**)(Params + FontObject) = Font;
    memcpy(Params + Face, &Default, sizeof(FName));
    if (FontMaterial != (uint32)-1)
        *(UObject**)(Params + FontMaterial) = nullptr;
    static bool bLogged = false;
    const bool bFirst = !bLogged;
    bLogged = true;
    if (bFirst)
        CrashLog::Write("step: putting the font on the player id");
    TextBlock->ProcessEvent((UFunction*)Function, Params);
    if (bFirst)
        CrashLog::Write("step: font applied");
}

// The names of everyone else whose team number is yours, one per line.
static std::wstring TeammateNames(const UObject* PlayerState)
{
    auto World = UWorld::GetWorld();
    const int32 StateOffset = ReflectedOffset((const UObject*)World, "GameState");
    auto GameState = StateOffset >= 0 ? GetFromOffset<UObject*>(World, (uint32)StateOffset) : nullptr;
    const int32 ArrayOffset = ReflectedOffset(GameState, "PlayerArray");
    const int32 TeamOffset = ReflectedOffset(PlayerState, "TeamIndex");
    if (ArrayOffset < 0 || TeamOffset < 0)
        return std::wstring();

    const uint8 Team = GetFromOffset<uint8>(PlayerState, (uint32)TeamOffset);
    if (!Team)
        return std::wstring();   // not given a team yet

    auto& Players = GetFromOffset<TArray<UObject*>>(GameState, (uint32)ArrayOffset);
    std::wstring Names;
    int Count = 0;

    for (int i = 0; i < Players.Num() && Count < 3; i++)
    {
        const UObject* Other = Players[i];
        if (!Other || Other == PlayerState || GetFromOffset<uint8>(Other, (uint32)TeamOffset) != Team)
            continue;

        const std::wstring Name = PlayerNameOf(Other);
        if (Name.empty())
            continue;

        Names += L"\n" + Name;
        Count++;
    }
    return Names;
}

// Finds your own entry in the team list: the one whose text is your name.
static void FindNamePanel(const std::wstring& Name)
{
    // Every part of every entry, with whether it is a picture.
    std::vector<std::pair<const UObject*, std::pair<bool, FPanelPart>>> Parts;
    std::vector<std::pair<const UObject*, FPanelPart>> Copies;   // texts showing your name or the ID
    std::vector<FPanelPart> PlayerInfoNames;
    bool bKept = false;   // the big name found last time is still there
    const UObject* Panel = nullptr;
    FPanelPart Text;

    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"Image") || ClassHas(C, L"ProgressBar") || ClassHas(C, L"TextBlock"); }))
    {
        auto Object = (UObject*)Item;
        if (!Object || !Object->Class)
            continue;

        const std::wstring& Class = WideObjectName((const UObject*)Object->Class);
        const bool bPicture = Class == L"Image" || Class == L"ProgressBar";
        const bool bText = Class.find(L"TextBlock") != std::wstring::npos;
        if (!bPicture && !bText)
            continue;

        const UObject* Entry = nullptr;
        bool bLive = false;
        bool bPlayerInfo = false;   // inside the top-left player info, where the small gray name is
        for (auto Outer = (const UObject*)Object->Outer; Outer; Outer = (const UObject*)Outer->Outer)
        {
            const std::wstring& OuterName = WideObjectName(Outer);
            if (!Entry && OuterName.rfind(L"AthenaTeamMemberInfo_C_", 0) == 0)
                Entry = Outer;
            bPlayerInfo |= OuterName.rfind(L"AthenaPlayerInfo_C_", 0) == 0;
            bLive |= OuterName.find(L"FortGameInstance") != std::wstring::npos;
        }
        if (bPlayerInfo && bLive && bText && WideObjectName((const UObject*)Object) == L"TextPlayerName")
        {
            PlayerInfoNames.push_back({ Object, Object->Index });
            continue;
        }
        if (!Entry || !bLive)
            continue;

        Parts.push_back({ Entry, { bPicture, { Object, Object->Index } } });
        if (bPicture)
            continue;

        const int32 Offset = ReflectedOffset(Object, "Text");
        if (Offset < 0)
            continue;

        const std::wstring Shown = TextToWide(GetFromOffset<FText>(Object, (uint32)Offset));
        if (Shown == Name || Shown == PlayerId())
            Copies.push_back({ Entry, { Object, Object->Index } });
        const bool bSame = Object == GPanelName.Object && Shown.find(Name) != std::wstring::npos;
        if (!bKept && (bSame || Shown == Name))
        {
            bKept = bSame;
            Panel = Entry;
            Text = { Object, Object->Index };
        }
    }

    GPanelName = Text;
    GPanelSmallName = PlayerInfoNames;
    for (auto& [Entry, Part] : Copies)
        if (Entry == Panel && Part.Object != Text.Object)
            GPanelSmallName.push_back(Part);
    // Your own pictures go, and the whole of every other entry: those names are listed under yours.
    GPanelHidden.clear();
    if (Panel)
        for (auto& [Entry, Part] : Parts)
            if (Part.first || Entry != Panel)
                GPanelHidden.push_back(Part.second);
}

static void NamePanelTick(ULONGLONG Now)
{
    static ULONGLONG LastFind = 0, LastApply = 0;
    static std::wstring Wanted;
    static FText WantedText;

    if (Now - LastApply < 100)
        return;
    LastApply = Now;

    auto Controller = LocalController();
    const int32 StateOffset = Controller ? ReflectedOffset((const UObject*)Controller, "PlayerState") : -1;
    const UObject* PlayerState = StateOffset >= 0 ? GetFromOffset<UObject*>(Controller, (uint32)StateOffset) : nullptr;
    const std::wstring Name = PlayerState ? PlayerNameOf(PlayerState) : std::wstring();
    if (Name.empty())
        return;

    if (Now - LastFind >= 2000 && TakeScanTurn(Now))
    {
        LastFind = Now;
        FindNamePanel(Name);
    }

    if (!GPanelName.Alive())
        return;

    const std::wstring Lines = Name + TeammateNames(PlayerState);
    if (Lines != Wanted)
    {
        Wanted = Lines;
        WantedText = MakeText(Wanted);
    }

    // Applied again and again, because the HUD writes the plain name and shows the bars again.
    {
        const std::wstring Plain = Name;
        Remember(GPanelName.Object, "Text", [Plain](UObject* O)
            {
                FText Text = MakeText(Plain.c_str());
                if (auto F = O->GetFunction("SetText"))
                    O->ProcessEvent((UFunction*)F, &Text);
            });
    }
    if (auto Function = GPanelName.Object->GetFunction("SetText"))
        GPanelName.Object->ProcessEvent((UFunction*)Function, &WantedText);

    // Checked every time too, because the HUD can put its own text style back.
    KeepFontAndShadow(GPanelName.Object);
    SetBurbankFont(GPanelName.Object);

    static FText IdText = MakeText(PlayerId());
    for (auto& Part : GPanelSmallName)
        if (Part.Alive())
            if (KeepWords(Part.Object), KeepFontAndShadow(Part.Object); auto Function = Part.Object->GetFunction("SetText"))
                Part.Object->ProcessEvent((UFunction*)Function, &IdText);
    for (auto& Part : GPanelSmallName)
        if (Part.Alive())
            SetIdFont((UObject*)Part.Object);

    for (auto& Part : GPanelHidden)
    {
        if (!Part.Alive())
            continue;

        KeepVisibility(Part.Object);
        if (auto Function = Part.Object->GetFunction("SetVisibility"))
        {
            uint8 Hidden = 2;
            Part.Object->ProcessEvent((UFunction*)Function, &Hidden);
        }
    }
}

// Kept apart, so that a fault here does not switch off turbo building and the killfeed.
static void NamePanelGuarded(ULONGLONG Now)
{
    static bool bBroken = false;
    if (bBroken)
        return;

    __try
    {
        NamePanelTick(Now);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        bBroken = true;
    }
}

// Each step has its own crash guard, so one bad step cannot switch the others off.
static bool StepFaulted(void (*Step)(ULONGLONG), ULONGLONG Now)
{
    __try
    {
        Step(Now);
        return false;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return true;
    }
}

static void RunStep(int Index, const wchar_t* Name, void (*Step)(ULONGLONG), ULONGLONG Now)
{
    auto& Faults = GStepFaults;

    // A step that keeps crashing rests for 30 seconds and is then tried again, so that a few crashes
    // (while a map is loading, say) do not switch an option off until the game is restarted.
    static ULONGLONG RestUntil[23] = {};
    if (Now < RestUntil[Index] || !StepFaulted(Step, Now))
        return;
    if (Faults[Index] >= 2)
        RestUntil[Index] = Now + 30000;

    GTickFaults++;
    GFaultStage = 100 + Index;
    if (++Faults[Index] == 1 || Faults[Index] == 3)
        TellServer(std::wstring(L"client step crashed: ") + Name + (Faults[Index] == 3 ? L" (now only retried every 30 seconds)" : L""));
}

// ---- potato graphics ----
// Level 0 leaves the game alone; 15 gives up every bit of looks for frame rate.
static void ApplyPotato(UObject* World, int Level)
{
    const float T = Level / 15.f;
    auto Set = [&](const wchar_t* Name, float Value)
    {
        const std::wstring Command = std::wstring(Name) + L" " + std::to_wstring(Value);
        UKismetSystemLibrary::ExecuteConsoleCommand((UWorld*)World, FString(Command.c_str()), nullptr);
    };
    auto SetInt = [&](const wchar_t* Name, int Value)
    {
        const std::wstring Command = std::wstring(Name) + L" " + std::to_wstring(Value);
        UKismetSystemLibrary::ExecuteConsoleCommand((UWorld*)World, FString(Command.c_str()), nullptr);
    };
    // Falls from the normal value (level 0) to the worst one (level 15).
    auto Slide = [&](float Normal, float Worst) { return Normal + (Worst - Normal) * T; };
    // Normal below the given level, cheap from it upwards.
    auto Step = [&](const wchar_t* Name, int From, int Cheap, int Normal) { SetInt(Name, Level >= From ? Cheap : Normal); };

    // Resolution: the biggest gain on a weak graphics card. The HUD stays sharp.
    Set(L"r.ScreenPercentage", Slide(100.f, 25.f));

    // Textures: the engine cannot run with none, so only the tiniest versions are kept.
    SetInt(L"r.Streaming.MipBias", Level);
    SetInt(L"r.MipMapLODBias", Level);
    SetInt(L"r.Streaming.PoolSize", Level >= 15 ? 1 : (int)Slide(1000.f, 100.f));
    Step(L"r.Streaming.LimitPoolSizeToVRAM", 1, 1, 0);
    Step(L"r.MaxAnisotropy", 3, 0, 8);

    // Meshes.
    Set(L"r.StaticMeshLODDistanceScale", Slide(1.f, 20.f));
    SetInt(L"r.SkeletalMeshLODBias", Level / 3);
    SetInt(L"r.ForceLOD", Level >= 15 ? 7 : Level >= 12 ? 2 : -1);   // a mesh with fewer uses its worst
    Set(L"r.ViewDistanceScale", Slide(1.f, 0.4f));
    Set(L"foliage.DensityScale", Slide(1.f, 0.f));
    Set(L"grass.DensityScale", Slide(1.f, 0.f));
    Set(L"foliage.LODDistanceScale", Slide(1.f, 0.1f));

    // Lighting and effects.
    Step(L"r.ShadowQuality", 4, 0, 5);
    Step(L"r.AmbientOcclusionLevels", 3, 0, -1);
    Step(L"r.SSR.Quality", 2, 0, 3);
    Step(L"r.BloomQuality", 2, 0, 5);
    Step(L"r.MotionBlurQuality", 1, 0, 4);
    Step(L"r.DepthOfFieldQuality", 1, 0, 2);
    Step(L"r.LensFlareQuality", 1, 0, 2);
    Step(L"r.LightShaftQuality", 3, 0, 1);
    Step(L"r.RefractionQuality", 5, 0, 2);
    Step(L"r.Fog", 8, 0, 1);
    Step(L"r.VolumetricFog", 2, 0, 1);
    Step(L"r.PostProcessAAQuality", 8, 0, 4);
    Step(L"r.Tonemapper.Quality", 6, 0, 5);
    Step(L"r.DetailMode", 7, 0, 2);
    Step(L"r.MaterialQualityLevel", 9, 0, 1);
    Set(L"r.EmitterSpawnRateScale", Slide(1.f, 0.1f));
}

// Stops drawing things too small or far away to matter. Players and buildings are not affected.
static void ApplyCulling(UObject* World)
{
    for (const wchar_t* Command : {
            L"r.AllowOcclusionQueries 1",           // don't draw what is hidden behind something else
            L"r.Shadow.RadiusThreshold 0.08",       // no shadows for things this small on screen
            L"r.MinScreenRadiusForCSMDepth 0.05",   // the same for sun shadows
            L"r.Shadow.DistanceScale 0.6",          // shadows end sooner
            L"r.MinScreenRadiusForLights 0.08",     // small, distant lights are skipped
            L"r.LightMaxDrawDistanceScale 0.5",
            L"foliage.MinimumScreenSize 0.0001" })  // tiny distant foliage is skipped
        UKismetSystemLibrary::ExecuteConsoleCommand((UWorld*)World, FString(Command), nullptr);
}

// Applied when the level is changed, and again in each new map.
static void PotatoTick(ULONGLONG)
{
    static int Applied = 0;
    static const void* AppliedWorld = nullptr;

    const int Level = GameOptions::Potato;
    auto World = UWorld::GetWorld();
    if (!World || !LocalController())
        return;

    static const void* CulledWorld = nullptr;
    if (World != CulledWorld)
    {
        CulledWorld = World;
        ApplyCulling((UObject*)World);
    }

    if (Level == Applied && (World == AppliedWorld || !Level))
        return;

    Applied = Level;
    AppliedWorld = World;
    ApplyPotato((UObject*)World, Level);
}

// ---- your own map picture ----
// This game build cannot load a picture from a file, but it can download one. The picture built into
// the DLL is served to it from this PC (MapServer.cpp) and put where the map material takes its picture
// from, so the game's own files are left alone.
static std::unordered_set<const UObject*> DownloadedPictures()
{
    std::unordered_set<const UObject*> Found;
    for (int i = 0; i < TUObjectArray::Num(); i++)
    {
        auto Object = TUObjectArray::GetObjectByIndex(i);
        if (Object && Object->Class && !Object->IsDefaultObject() &&
            WideObjectName((const UObject*)Object->Class) == L"Texture2DDynamic")
            Found.insert((const UObject*)Object);
    }
    return Found;
}

// The map's own picture, as named by the game state.
static const UObject* OriginalMapPicture()
{
    auto World = UWorld::GetWorld();
    auto State = World ? (const UObject*)World->GameState : nullptr;
    if (!State)
        return nullptr;

    const int32 Offset = ReflectedOffset(State, "MinimapBackgroundImage");
    return Offset >= 0 ? GetFromOffset<UObject*>(State, (uint32)Offset) : nullptr;
}

static bool IsMapMaterial(const UObject* Object)
{
    if (!Object || !Object->Class || WideObjectName((const UObject*)Object->Class) != L"MaterialInstanceDynamic")
        return false;

    auto World = UWorld::GetWorld();
    auto State = World ? (const UObject*)World->GameState : nullptr;
    const int32 MidOffset = State ? ReflectedOffset(State, "MinimapBackgroundMID") : -1;
    if (MidOffset >= 0 && GetFromOffset<UObject*>(State, (uint32)MidOffset) == Object)
        return true;

    const int32 ParentOffset = ReflectedOffset(Object, "Parent");
    const UObject* Parent = ParentOffset >= 0 ? GetFromOffset<UObject*>(Object, (uint32)ParentOffset) : nullptr;
    return Parent && WideObjectName(Parent).find(L"MiniMapBackground") != std::wstring::npos;
}

static void SetTextureParameter(UObject* Material, FName Name, UObject* Value)
{
    struct
    {
        FName Name;
        UObject* Value;
    } Set{ Name, Value };

    if (auto Function = Material->GetFunction("SetTextureParameterValue"))
        Material->ProcessEvent((UFunction*)Function, &Set);
}

// When each picture was asked for, or 0 if no download is on its way.
static ULONGLONG GMapAskedAt = 0;
static bool IconOnItsWay();

static void MapTextureTick(ULONGLONG Now)
{
    static ULONGLONG LastRun = 0;
    ULONGLONG& AskedAt = GMapAskedAt;
    static UObject* Picture = nullptr;
    static std::unordered_set<const UObject*> Before;
    static int Attempts = 0, HitsBefore = 0;

    // While a download is on its way, look often: nothing holds the new picture yet.
    if (Now - LastRun < (AskedAt ? 100u : 2000u) || !LocalController() || !TakeScanTurn(Now))
        return;
    LastRun = Now;

    if (!Picture && !AskedAt)
    {
        if (Attempts >= 3 || IconOnItsWay())
            return;

        const int Port = MapServer::Start();
        auto Class = (UClass*)TUObjectArray::FindObject("AsyncTaskDownloadImage", 0x20);
        UObject* Library = Class ? (UObject*)Class->GetDefaultObj() : nullptr;
        auto Download = Library ? Library->GetFunction("DownloadImage") : nullptr;
        GMapFunction = Download != nullptr;

        if (!Port || !Download)
        {
            Attempts = 3;
            TellServer(!Port ? L"map picture: could not open a local port for it."
                             : L"map picture: this build cannot download pictures.");
            return;
        }

        Attempts++;
        Before = DownloadedPictures();
        HitsBefore = MapServer::Hits();

        const std::wstring Url = L"http://127.0.0.1:" + std::to_wstring(Port) + L"/FourEZeroH_map.jpg";
        struct
        {
            FString Url;
            UObject* Result;
        } Params{ FString(Url.c_str()), nullptr };

        Library->ProcessEvent((UFunction*)Download, &Params);
        AskedAt = Now;
        return;
    }

    if (!Picture)
    {
        const bool bServed = MapServer::Hits() > HitsBefore;

        if (bServed)
        {
            std::vector<const UObject*> New;
            for (auto Found : DownloadedPictures())
                if (!Before.count(Found))
                    New.push_back(Found);

            if (New.size() == 1)
                Picture = (UObject*)New[0];
        }

        if (!Picture)
        {
            if (Now - AskedAt > 15000)
            {
                AskedAt = 0;
                if (Attempts >= 3)
                    TellServer(bServed ? L"map picture: it was downloaded but the game made no picture from it."
                                       : L"map picture: the game's request never reached the DLL (is a redirect catching 127.0.0.1?).");
            }
            return;
        }

        // Kept for the whole game, or it is thrown away between matches.
        TUObjectArray::GetItemByIndex(Picture->Index)->Flags |= 0x40000000;
        GMapLoaded = 1;
        AskedAt = 0;
    }

    const UObject* Original = OriginalMapPicture();
    const FName Usual(L"MapTexture");

    GMapMaterials = 0;
    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"Material"); }))
    {
        auto Object = (UObject*)Item;
        if (!IsMapMaterial((const UObject*)Object))
            continue;

        SetTextureParameter(Object, Usual, Picture);

        // Also whichever setting holds the map's own picture, in case it goes by another name.
        const int32 Offset = ReflectedOffset((const UObject*)Object, "TextureParameterValues");
        if (Offset >= 0 && Original)
        {
            uint8* Data = *(uint8**)(__int64(Object) + Offset);
            const int32 Num = *(int32*)(__int64(Object) + Offset + 8);

            for (int n = 0; Data && n < Num && n < 64; n++)
                if (*(const UObject**)(Data + n * 0x20 + 8) == Original)
                    SetTextureParameter(Object, *(FName*)(Data + n * 0x20), Picture);
        }

        GMapMaterials++;
    }
}

// ---- your own icons ----
// Downloaded the same way as the map picture, one at a time so the new pictures can be told apart.
struct FIconDownload
{
    const wchar_t* File;
    int (*Hits)();
    UObject* Picture = nullptr;
    ULONGLONG AskedAt = 0;
    std::unordered_set<const UObject*> Before;
    int Attempts = 0, HitsBefore = 0;
};

static FIconDownload GPlayersIcon{ L"FourEZeroH_players.png", MapServer::IconHits };
static FIconDownload GArrowIcon{ L"FourEZeroH_arrow.png", MapServer::ArrowHits };

static FIconDownload GRarityPictures[5] = {
    { L"FourEZeroH_rarity0.png", [] { return MapServer::RarityHits(0); } },
    { L"FourEZeroH_rarity1.png", [] { return MapServer::RarityHits(1); } },
    { L"FourEZeroH_rarity2.png", [] { return MapServer::RarityHits(2); } },
    { L"FourEZeroH_rarity3.png", [] { return MapServer::RarityHits(3); } },
    { L"FourEZeroH_rarity4.png", [] { return MapServer::RarityHits(4); } },
};

static FIconDownload GCompassPicture{ L"FourEZeroH_compass.png", MapServer::CompassHits };
static FIconDownload GExtraPicture{ L"FourEZeroH_extra.png", MapServer::ExtraHits };

static bool IconOnItsWay()
{
    for (const auto& Picture : GRarityPictures)
        if (Picture.AskedAt)
            return true;
    return GPlayersIcon.AskedAt || GArrowIcon.AskedAt || GCompassPicture.AskedAt || GExtraPicture.AskedAt;
}

static bool IconOnItsWay();

// Moves a download along. True once the picture is there.
static bool FetchIcon(FIconDownload& Icon, ULONGLONG Now)
{
    if (Icon.Picture)
        return true;

    if (!Icon.AskedAt)
    {
        if (Icon.Attempts >= 3 || GMapAskedAt || IconOnItsWay())
            return false;

        const int Port = MapServer::Start();
        auto Class = (UClass*)TUObjectArray::FindObject("AsyncTaskDownloadImage", 0x20);
        UObject* Library = Class ? (UObject*)Class->GetDefaultObj() : nullptr;
        auto Download = Library ? Library->GetFunction("DownloadImage") : nullptr;

        if (!Port || !Download)
        {
            Icon.Attempts = 3;
            TellServer(std::wstring(L"icon: could not start the download of ") + Icon.File);
            return false;
        }

        Icon.Attempts++;
        Icon.Before = DownloadedPictures();
        Icon.HitsBefore = Icon.Hits();

        const std::wstring Url = L"http://127.0.0.1:" + std::to_wstring(Port) + L"/" + Icon.File;
        struct
        {
            FString Url;
            UObject* Result;
        } Params{ FString(Url.c_str()), nullptr };

        Library->ProcessEvent((UFunction*)Download, &Params);
        Icon.AskedAt = Now;
        return false;
    }

    if (Icon.Hits() > Icon.HitsBefore)
    {
        std::vector<const UObject*> New;
        for (auto Found : DownloadedPictures())
            if (!Icon.Before.count(Found))
                New.push_back(Found);

        if (New.size() == 1)
            Icon.Picture = (UObject*)New[0];
    }

    if (Icon.Picture)
    {
        // Kept for the whole game, or it is thrown away between matches.
        TUObjectArray::GetItemByIndex(Icon.Picture->Index)->Flags |= 0x40000000;
        Icon.AskedAt = 0;
        return true;
    }

    if (Now - Icon.AskedAt > 15000)
    {
        Icon.AskedAt = 0;
        if (Icon.Attempts >= 3)
            TellServer(std::wstring(L"icon: the game made no picture from ") + Icon.File);
    }
    return false;
}

static uint32 BrushResourceOffset()
{
    static auto Brush = FindStruct("SlateBrush");
    return Brush ? Brush->GetOffset("ResourceObject") : (uint32)-1;
}

// The icon next to the players-left number.
static void PlayerIconTick(ULONGLONG Now)
{
    static ULONGLONG LastRun = 0;

    if (Now - LastRun < (GPlayersIcon.AskedAt ? 100u : 2000u) || !LocalController() || !TakeScanTurn(Now))
        return;
    LastRun = Now;

    const uint32 Resource = BrushResourceOffset();
    if (!FetchIcon(GPlayersIcon, Now) || Resource == (uint32)-1)
        return;
    UObject* Icon = GPlayersIcon.Picture;

    static ULONGLONG Until = 0;
    if (FetchIcon(GExtraPicture, Now))
    {
        if (Now >= Until && rand() % 150 == 0)
            Until = Now + 12000;
        if (Now < Until)
            Icon = GExtraPicture.Picture;
    }

    // Checked every time, as the HUD is rebuilt between matches and may put its own icon back.
    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"Image"); }))
    {
        auto Object = (UObject*)Item;
        if (!Object || !Object->Class || WideObjectName((const UObject*)Object) != L"PlayersOrTeamsLeftImage")
            continue;

        const int32 Offset = ReflectedOffset((const UObject*)Object, "Brush");
        if (Offset < 0 || GetFromOffset<UObject*>((const UObject*)Object, (uint32)Offset + Resource) == Icon)
            continue;

        // The live HUD only, not the template it is copied from.
        bool bLive = false;
        for (auto Outer = Object->Outer; Outer; Outer = Outer->Outer)
        {
            const UObject* Holder = (const UObject*)Outer;
            bLive |= Holder->Class && WideObjectName((const UObject*)Holder->Class) == L"AthenaPlayersLeftWidget_C";
        }
        if (!bLive)
            continue;

        static auto BrushInfo = FindStruct("SlateBrush");
        const int32 BrushSize = BrushInfo ? BrushInfo->GetPropertiesSize() : 0;
        if (BrushSize > 16 && BrushSize <= 0x100)
        {
            std::vector<uint8> Old((uint8*)Object + Offset, (uint8*)Object + Offset + BrushSize);
            memset(Old.data() + BrushSize - 16, 0, 16);   // the cached draw handle
            Remember(Object, "Brush", [Old](UObject* O)
                {
                    if (auto F = O->GetFunction("SetBrush"))
                    {
                        alignas(16) uint8 Params[0x200] = {};
                        memcpy(Params, Old.data(), Old.size());
                        O->ProcessEvent((UFunction*)F, Params);
                    }
                });
        }
        if (auto Function = Object->GetFunction("SetBrushFromTextureDynamic"))
        {
            struct
            {
                UObject* Texture;
                bool bMatchSize;   // false keeps the size of the original icon
            } Set{ Icon, false };
            Object->ProcessEvent((UFunction*)Function, &Set);
        }
    }
}

// Your own arrow on the map. Only your pawn's brush is changed, so other players keep theirs.
static void MapArrowTick(ULONGLONG Now)
{
    static ULONGLONG LastRun = 0;

    // Often, so a new pawn (new match or respawn) gets the icon quickly. No object scan is needed once loaded.
    if (Now - LastRun < (GArrowIcon.AskedAt ? 100u : 250u))
        return;
    LastRun = Now;

    auto Controller = LocalController();
    if (!Controller || (!GArrowIcon.Picture && !TakeScanTurn(Now)) || !FetchIcon(GArrowIcon, Now))
        return;

    const int32 PawnOffset = ReflectedOffset((const UObject*)Controller, "Pawn");
    UObject* Pawn = PawnOffset >= 0 ? GetFromOffset<UObject*>((const UObject*)Controller, (uint32)PawnOffset) : nullptr;
    const uint32 Resource = BrushResourceOffset();
    if (!Pawn || Resource == (uint32)-1)
        return;

    const int32 Offset = ReflectedOffset((const UObject*)Pawn, "MiniMapIconBrush");
    if (Offset < 0)
        return;

    uint8* Brush = (uint8*)Pawn + Offset;
    UObject*& Shown = *(UObject**)(Brush + Resource);
    if (Shown == GArrowIcon.Picture)
        return;
    Shown = GArrowIcon.Picture;

    // The brush remembers what it last drew, so the white arrow stays on the map until that is cleared too.
    // It is the last 16 bytes of the brush (not a listed property), so only touch the size we know.
    static auto Info = FindStruct("SlateBrush");
    const int32 Size = Info ? Info->GetPropertiesSize() : 0;
    if (Size == 0x88)
        memset(Brush + Size - 16, 0, 16);

    static bool bTold = false;
    if (!bTold)
    {
        bTold = true;
        TellServer(L"map arrow: your icon was set (brush size " + std::to_wstring(Size) + L").");
    }
}

// ---- left-to-right rarity backgrounds on the hotbar ----
static bool StillThere(const UObject* Object, int32 Index)
{
    auto Item = Object ? TUObjectArray::GetItemByIndex(Index) : nullptr;
    return Item && Item->Object == Object;
}

static int RarityOfColor(const float* C)
{
    const float High = (std::max)(C[0], (std::max)(C[1], C[2]));
    const float Low = (std::min)(C[0], (std::min)(C[1], C[2]));
    if (High <= 0.f || (High - Low) / High < 0.4f)
        return 0;
    float Hue = High == C[0] ? (C[1] - C[2]) / (High - Low)
        : High == C[1] ? 2.f + (C[2] - C[0]) / (High - Low)
        : 4.f + (C[0] - C[1]) / (High - Low);
    Hue *= 60.f;
    if (Hue < 0.f)
        Hue += 360.f;
    return (Hue < 65.f || Hue > 330.f) ? 4 : Hue < 170.f ? 1 : Hue < 250.f ? 2 : 3;
}

static void SetShown(UObject* Widget, bool bShown)
{
    if (auto Function = Widget->GetFunction("SetVisibility"))
    {
        uint8 State = bShown ? 3 : 1;   // shown but not clickable, or collapsed
        Widget->ProcessEvent((UFunction*)Function, &State);
    }
}

// A new picture widget on top of everything already in the overlay.
static UObject* AddLayer(UObject* Overlay, float Inset)
{
    static auto ImageClass = (UClass*)FindClass("Image");
    auto Add = Overlay->GetFunction("AddChildToOverlay");
    if (!ImageClass || !Add)
        return nullptr;

    UObject* Image = (UObject*)UGameplayStatics::SpawnObject(ImageClass, (UObject*)Overlay->Outer);
    if (!Image)
        return nullptr;

    struct
    {
        UObject* Content;
        UObject* Slot;
    } Params{ Image, nullptr };
    Overlay->ProcessEvent((UFunction*)Add, &Params);
    if (!Params.Slot)
        return nullptr;

    uint8 Fill = 0;
    if (auto Function = Params.Slot->GetFunction("SetHorizontalAlignment"))
        Params.Slot->ProcessEvent((UFunction*)Function, &Fill);
    if (auto Function = Params.Slot->GetFunction("SetVerticalAlignment"))
        Params.Slot->ProcessEvent((UFunction*)Function, &Fill);
    if (auto Function = Params.Slot->GetFunction("SetPadding"))
    {
        float Margin[4] = { Inset, Inset, Inset, Inset };
        Params.Slot->ProcessEvent((UFunction*)Function, Margin);
    }
    SetShown(Image, false);
    return Image;
}

static void SetPicture(UObject* Image, const char* FunctionName, UObject* Texture)
{
    static auto Brush = FindStruct("SlateBrush");
    const uint32 Resource = Brush ? Brush->GetOffset("ResourceObject") : (uint32)-1;
    const int32 Offset = ReflectedOffset(Image, "Brush");
    if (Resource != (uint32)-1 && Offset >= 0 && GetFromOffset<UObject*>(Image, (uint32)Offset + Resource) == Texture)
        return;

    if (auto Function = Image->GetFunction(FunctionName))
    {
        struct
        {
            UObject* Texture;
            bool bMatchSize;
        } Set{ Texture, false };
        Image->ProcessEvent((UFunction*)Function, &Set);
    }
}

// A text block in the bottom right of an overlay, in the health bar's font.
static UObject* AddAmmoText(UObject* Overlay, const UObject* HealthText)
{
    static auto TextClass = (UClass*)FindClass("TextBlock");
    static auto Info = FindStruct("SlateFontInfo");
    auto Add = Overlay->GetFunction("AddChildToOverlay");
    const int32 FontOffset = ReflectedOffset(HealthText, "Font");
    if (!TextClass || !Info || !Add || FontOffset < 0)
        return nullptr;

    UObject* Text = (UObject*)UGameplayStatics::SpawnObject(TextClass, (UObject*)Overlay->Outer);
    if (!Text)
        return nullptr;

    struct { UObject* Content; UObject* Slot; } Put{ Text, nullptr };
    Overlay->ProcessEvent((UFunction*)Add, &Put);
    if (!Put.Slot)
        return nullptr;

    uint8 End = 3;   // right, bottom
    if (auto Function = Put.Slot->GetFunction("SetHorizontalAlignment"))
        Put.Slot->ProcessEvent((UFunction*)Function, &End);
    if (auto Function = Put.Slot->GetFunction("SetVerticalAlignment"))
        Put.Slot->ProcessEvent((UFunction*)Function, &End);
    if (auto Function = Put.Slot->GetFunction("SetPadding"))
    {
        float Margin[4] = { 0.f, 0.f, 8.f, 4.f };
        Put.Slot->ProcessEvent((UFunction*)Function, Margin);
    }

    const int32 Size = Info->GetPropertiesSize();
    const uint32 SizeOffset = Info->GetOffset("Size");
    uint8 Font[0x200] = {};
    if (Size > 0 && Size <= (int32)sizeof(Font) && SizeOffset != (uint32)-1)
    {
        memcpy(Font, (const uint8*)HealthText + FontOffset, Size);
        *(int32*)(Font + SizeOffset) = 18;
        if (auto Function = Text->GetFunction("SetFont"))
            Text->ProcessEvent((UFunction*)Function, Font);
    }
    SetShown(Text, false);
    return Text;
}

// The game draws each item card's background and weapon with one material, then its ammo count and icon
// on top. So the gradient and the weapon are painted into one picture and given to the material as its
// icon: the old background is covered, and the game's own ammo display stays.
static bool PutParam(uint8* Params, UFunction* Function, const char* Name, const void* Value, size_t Size)
{
    const uint32 Offset = Function->GetOffset(Name);
    if (Offset == (uint32)-1 || Offset + Size > 0x200)
        return false;
    memcpy(Params + Offset, Value, Size);
    return true;
}

// Two numbers that can be tried without rebuilding: how big the card draws its picture, then how big the
// weapon is inside it. Read once, from card_scale.txt on the desktop.
static float GCardScale = 1.10f, GWeaponSize = 1.08f;
static void ReadCardScale()
{
    static bool bRead = false;
    if (bRead)
        return;
    bRead = true;
    wchar_t Home[MAX_PATH] = {};
    const DWORD Length = GetEnvironmentVariableW(L"USERPROFILE", Home, MAX_PATH);
    if (!Length || Length >= MAX_PATH)
        return;
    std::ifstream File(std::wstring(Home) + L"\\Desktop\\card_scale.txt");
    float Card = 0.f, Weapon = 0.f;
    if (File >> Card && Card >= 0.5f && Card <= 1.6f)
        GCardScale = Card;
    if (File >> Weapon && Weapon >= 0.5f && Weapon <= 1.6f)
        GWeaponSize = Weapon;
}

static UObject* PaintCard(UObject* World, UObject* Gradient, UObject* Icon)
{
    static auto Class = (UClass*)TUObjectArray::FindObject("KismetRenderingLibrary", 0x20);
    UObject* Library = Class ? (UObject*)Class->GetDefaultObj() : nullptr;
    auto Create = Library ? (UFunction*)Library->GetFunction("CreateRenderTarget2D") : nullptr;
    auto Begin = Library ? (UFunction*)Library->GetFunction("BeginDrawCanvasToRenderTarget") : nullptr;
    auto End = Library ? (UFunction*)Library->GetFunction("EndDrawCanvasToRenderTarget") : nullptr;
    auto Context = FindStruct("DrawToRenderTargetContext");
    if (!Create || !Begin || !End || !Context)
        return nullptr;

    constexpr int32 Side = 256;
    alignas(16) uint8 Make[0x200] = {};
    if (!PutParam(Make, Create, "WorldContextObject", &World, 8) || !PutParam(Make, Create, "Width", &Side, 4) ||
        !PutParam(Make, Create, "Height", &Side, 4))
        return nullptr;
    const uint8 Format = 5;   // 16 bit colour with alpha, where the game lets it be chosen
    PutParam(Make, Create, "Format", &Format, 1);
    Library->ProcessEvent(Create, Make);
    const uint32 MadeAt = Create->GetOffset("ReturnValue");
    UObject* Target = MadeAt < 0x100 ? *(UObject**)(Make + MadeAt) : nullptr;
    if (!Target)
        return nullptr;

    alignas(16) uint8 Open[0x200] = {};
    if (!PutParam(Open, Begin, "WorldContextObject", &World, 8) || !PutParam(Open, Begin, "TextureRenderTarget", &Target, 8))
        return nullptr;
    Library->ProcessEvent(Begin, Open);

    const uint32 CanvasAt = Begin->GetOffset("Canvas"), ContextAt = Begin->GetOffset("Context");
    const size_t ContextSize = (size_t)Context->GetPropertiesSize();
    UObject* Canvas = CanvasAt < 0x100 ? *(UObject**)(Open + CanvasAt) : nullptr;
    auto Draw = Canvas ? (UFunction*)Canvas->GetFunction("K2_DrawTexture") : nullptr;

    bool bPainted = Draw != nullptr;
    for (int Layer = 0; bPainted && Layer < 2; Layer++)
    {
        UObject* Texture = Layer == 0 ? Gradient : Icon;
        const float Zero[2] = { 0.f, 0.f }, One[2] = { 1.f, 1.f };
        // The gradient fills the picture; the weapon is grown (or shrunk) about its middle.
        const float Drawn = (float)Side * (Layer == 0 ? 1.f : GWeaponSize);
        const float Corner = ((float)Side - Drawn) / 2.f;
        const float At[2] = { Corner, Corner }, Full[2] = { Drawn, Drawn };
        const float White[4] = { 1.f, 1.f, 1.f, 1.f };
        const uint8 Blend = Layer == 0 ? 0 : 2;   // gradient solid, weapon see-through around it
        alignas(16) uint8 Params[0x200] = {};
        bPainted = PutParam(Params, Draw, "RenderTexture", &Texture, 8) && PutParam(Params, Draw, "ScreenPosition", At, 8) &&
            PutParam(Params, Draw, "ScreenSize", Full, 8) && PutParam(Params, Draw, "CoordinatePosition", Zero, 8) &&
            PutParam(Params, Draw, "CoordinateSize", One, 8) && PutParam(Params, Draw, "RenderColor", White, 16) &&
            PutParam(Params, Draw, "BlendMode", &Blend, 1);
        if (bPainted)
            Canvas->ProcessEvent(Draw, Params);
    }

    // Always closed once opened.
    alignas(16) uint8 Close[0x200] = {};
    if (ContextAt < 0x100 && ContextSize <= 0x80 && PutParam(Close, End, "WorldContextObject", &World, 8) &&
        PutParam(Close, End, "Context", Open + ContextAt, ContextSize))
        Library->ProcessEvent(End, Close);
    else
        bPainted = false;

    return bPainted ? Target : nullptr;
}

// ---- plain 1.6 style ammo on the hotbar: count on the left, ammo icon on the right ----
static bool IsA(const UObject* Object, const wchar_t* ClassName)
{
    for (const UStruct* Struct = Object ? Object->Class : nullptr; Struct; Struct = Struct->GetSuper())
        if (WideObjectName((const UObject*)Struct) == ClassName)
            return true;
    return false;
}

static UObject* ObjectAt(const UObject* Object, const char* Property)
{
    const int32 Offset = Object ? ReflectedOffset(Object, Property) : -1;
    return Offset >= 0 ? GetFromOffset<UObject*>(Object, (uint32)Offset) : nullptr;
}

static std::vector<UObject*> ChildrenOf(UObject* Panel)
{
    std::vector<UObject*> Children;
    const int32 Offset = ReflectedOffset(Panel, "Slots");
    if (Offset < 0)
        return Children;
    UObject** Slots = *(UObject***)((uint8*)Panel + Offset);
    const int32 Num = *(const int32*)((uint8*)Panel + Offset + 8);
    for (int i = 0; Slots && i < Num && i < 32; i++)
        if (UObject* Child = ObjectAt(Slots[i], "Content"))
            Children.push_back(Child);
    return Children;
}

// The first widget of this class at or inside the widget (the icon or count may sit in a size box).
static UObject* FindInside(UObject* Widget, const wchar_t* ClassName, int Depth = 0)
{
    if (!Widget || Depth > 4)
        return nullptr;
    if (IsA(Widget, ClassName))
        return Widget;
    if (IsA(Widget, L"PanelWidget"))
        for (UObject* Child : ChildrenOf(Widget))
            if (UObject* Found = FindInside(Child, ClassName, Depth + 1))
                return Found;
    return nullptr;
}

// No drop shadow and no outline.
static void PlainText(UObject* Text)
{
    KeepFontAndShadow(Text);
    const int32 Shadow = ReflectedOffset(Text, "ShadowColorAndOpacity");
    if (Shadow >= 0 && *(float*)((uint8*)Text + Shadow + 12) != 0.f)
        if (auto Function = Text->GetFunction("SetShadowColorAndOpacity"))
        {
            float Clear[4] = {};
            Text->ProcessEvent((UFunction*)Function, Clear);
        }

    static auto Info = FindStruct("SlateFontInfo");
    static auto Outline = FindStruct("FontOutlineSettings");
    const int32 Offset = ReflectedOffset(Text, "Font");
    auto SetFont = Text->GetFunction("SetFont");
    if (!Info || !Outline || Offset < 0 || !SetFont)
        return;
    const uint32 Settings = Info->GetOffset("OutlineSettings");
    const uint32 SizeAt = Outline->GetOffset("OutlineSize");
    const int32 Size = Info->GetPropertiesSize();
    alignas(16) uint8 Font[0x200] = {};
    if (Settings == (uint32)-1 || SizeAt == (uint32)-1 || Size <= 0 || Size > (int32)sizeof(Font))
        return;
    memcpy(Font, (uint8*)Text + Offset, Size);
    if (*(int32*)(Font + Settings + SizeAt) == 0)
        return;
    *(int32*)(Font + Settings + SizeAt) = 0;
    Text->ProcessEvent((UFunction*)SetFont, Font);
}

// Takes the icon out of its row and puts it back at the end, after the count.
static void MoveToRight(UObject* Row, UObject* Icon)
{
    auto Remove = Icon->GetFunction("RemoveFromParent");
    auto Add = Row->GetFunction("AddChildToHorizontalBox");
    if (!Remove || !Add)
        return;
    uint8 None[0x10] = {};
    Icon->ProcessEvent((UFunction*)Remove, None);

    struct { UObject* Content; UObject* Slot; } Put{ Icon, nullptr };
    Row->ProcessEvent((UFunction*)Add, &Put);
    if (!Put.Slot)
        return;
    uint8 Centre = 2;
    if (auto Function = Put.Slot->GetFunction("SetVerticalAlignment"))
        Put.Slot->ProcessEvent((UFunction*)Function, &Centre);
    if (auto Function = Put.Slot->GetFunction("SetPadding"))
    {
        float Margin[4] = { 2.f, 0.f, 0.f, 0.f };   // left, top, right, bottom
        Put.Slot->ProcessEvent((UFunction*)Function, Margin);
    }
}

static void HotbarAmmoLayout(const std::vector<UObject*>& Materials)
{
    static auto Brush = FindStruct("SlateBrush");
    const uint32 Resource = Brush ? Brush->GetOffset("ResourceObject") : (uint32)-1;
    if (Resource == (uint32)-1 || Materials.empty())
        return;

    // This goes through every picture and text on screen, so only once a second.
    static ULONGLONG LastLayout = 0;
    if (GetTickCount64() - LastLayout < 1000)
        return;
    LastLayout = GetTickCount64();

    // The item cards are the widgets that draw one of the card materials.
    std::unordered_set<const UObject*> Cards, Wanted(Materials.begin(), Materials.end());
    std::vector<UObject*> Rows, Texts;
    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"HorizontalBox") || ClassHas(C, L"TextBlock") || ClassHas(C, L"Image"); }))
    {
        auto Object = (UObject*)Item;
        if (!Object || !Object->Class || Object->IsDefaultObject())
            continue;
        if (IsA(Object, L"HorizontalBox"))
            Rows.push_back(Object);
        else if (IsA(Object, L"TextBlock"))
            Texts.push_back(Object);
        else if (IsA(Object, L"Image"))
        {
            const int32 Offset = ReflectedOffset(Object, "Brush");
            const UObject* Outer = (const UObject*)Object->Outer;
            if (Offset >= 0 && Outer && Wanted.count(GetFromOffset<UObject*>(Object, (uint32)Offset + Resource)))
                Cards.insert((const UObject*)Outer->Outer);
        }
    }
    if (Cards.empty())
        return;

    auto InCard = [&](const UObject* Widget)
    {
        for (auto At = (const UObject*)Widget->Outer; At; At = (const UObject*)At->Outer)
            if (Cards.count(At))
                return true;
        return false;
    };

    // Every number on a card loses its shadow, however the card is laid out.
    for (UObject* Text : Texts)
        if (InCard(Text))
            PlainText(Text);

    bool bFound = false;
    for (UObject* Row : Rows)
    {
        if (!InCard(Row))
            continue;

        UObject* Count = nullptr;
        UObject* Icon = nullptr;
        int CountAt = -1, IconAt = -1;
        const std::vector<UObject*> Children = ChildrenOf(Row);
        for (int c = 0; c < (int)Children.size(); c++)
        {
            if (UObject* Text = FindInside(Children[c], L"TextBlock"))
                Count = Text, CountAt = c;
            else if (FindInside(Children[c], L"Image"))
                Icon = Children[c], IconAt = c;
        }
        if (!Count || !Icon)
            continue;

        bFound = true;
        if (IconAt < CountAt)
        {
            KeepRow(Row);
            MoveToRight(Row, Icon);
        }
    }

    // The card is laid out differently from what is expected: write down what is in it, once.
    static int Misses = 0;
    if (bFound || Misses < 0 || ++Misses < 40)
        return;
    Misses = -1;
    wchar_t Home[MAX_PATH] = {};
    const DWORD Length = GetEnvironmentVariableW(L"USERPROFILE", Home, MAX_PATH);
    if (!Length || Length >= MAX_PATH)
        return;
    std::wofstream Out(std::wstring(Home) + L"\\Desktop\\hotbar_layout.txt");
    for (int i = 0; i < TUObjectArray::Num(); i++)
    {
        auto Object = (const UObject*)TUObjectArray::GetObjectByIndex(i);
        if (!Object || !Object->Class)
            continue;
        std::wstring Path = WideObjectName(Object);
        bool bInCard = false;
        for (auto At = (const UObject*)Object->Outer; At; At = (const UObject*)At->Outer)
        {
            Path = WideObjectName(At) + L"." + Path;
            bInCard |= Cards.count(At) != 0;
        }
        if (bInCard)
            Out << WideObjectName((const UObject*)Object->Class) << L"  " << Path << L"\n";
    }
    TellServer(L"hotbar ammo: no ammo row found, wrote hotbar_layout.txt to the desktop.");
}

static void HotbarGradientTick(ULONGLONG Now)
{
    static ULONGLONG LastRun = 0;
    static UObject* World = nullptr;   // the game instance: it outlives matches, so the pictures can too
    static std::map<std::pair<const UObject*, int>, UObject*> Painted;
    static std::unordered_set<const UObject*> Ours;
    static bool bFailed = false;

    if (bFailed || Now - LastRun < 400 || !LocalController())
        return;
    LastRun = Now;
    ReadCardScale();

    bool bReady = true;
    for (auto& Picture : GRarityPictures)
        if (!FetchIcon(Picture, Now))
        {
            bReady = false;
            break;
        }
    static const UObject* MaterialClass = (const UObject*)TUObjectArray::FindObject("MaterialInstanceDynamic", 0x20);
    if (!bReady || !MaterialClass)
        return;

    std::vector<UObject*> Materials;
    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"Material") || ClassHas(C, L"GameInstance"); }))
    {
        auto Object = (UObject*)Item;
        if (!Object || !Object->Class)
            continue;
        if ((const UObject*)Object->Class == MaterialClass)
        {
            if (WideObjectName((const UObject*)Object).rfind(L"ItemCardBackgroundMID_", 0) == 0)
                Materials.push_back(Object);
        }
        else if (!World && !Object->IsDefaultObject() &&
            WideObjectName((const UObject*)Object).rfind(L"FortGameInstance_", 0) == 0)
            World = Object;
    }
    if (!World)
        return;

    HotbarAmmoLayout(Materials);

    for (UObject* Material : Materials)
    {
        const int32 Textures = ReflectedOffset(Material, "TextureParameterValues");
        const int32 Vectors = ReflectedOffset(Material, "VectorParameterValues");
        if (Textures < 0 || Vectors < 0)
            continue;

        uint8* Data = *(uint8**)((const uint8*)Material + Textures);
        int32 Num = *(const int32*)((const uint8*)Material + Textures + 8);
        uint8* IconEntry = nullptr;
        for (int p = 0; Data && p < Num && p < 64; p++)
            if (std::string(((FName*)(Data + p * 0x20))->ToString().c_str()) == "Icon")
                IconEntry = Data + p * 0x20;
        UObject* Icon = IconEntry ? *(UObject**)(IconEntry + 8) : nullptr;
        if (!Icon || Ours.count(Icon))   // nothing to show, or already done
            continue;

        int Rarity = -1;
        Data = *(uint8**)((const uint8*)Material + Vectors);
        Num = *(const int32*)((const uint8*)Material + Vectors + 8);
        for (int p = 0; Data && p < Num && p < 64; p++)
            if (std::string(((FName*)(Data + p * 0x28))->ToString().c_str()) == "Rarity 1")
                Rarity = RarityOfColor((const float*)(Data + p * 0x28 + 8));
        if (Rarity < 0)
            continue;

        UObject*& Picture = Painted[{ Icon, Rarity }];
        if (!Picture)
        {
            Picture = PaintCard(World, GRarityPictures[Rarity].Picture, Icon);
            if (!Picture)
            {
                bFailed = true;
                TellServer(L"hotbar gradient: the card picture could not be painted.");
                return;
            }
            TUObjectArray::GetItemByIndex(Picture->Index)->Flags |= 0x40000000;
            Ours.insert(Picture);
        }

        auto Set = (UFunction*)Material->GetFunction("SetTextureParameterValue");
        if (!Set)
            continue;
        {
            const FName Parameter = *(const FName*)IconEntry;
            UObject* Original = Icon;
            Remember(Material, "Icon", [Parameter, Original](UObject* O)
                {
                    auto F = (UFunction*)O->GetFunction("SetTextureParameterValue");
                    alignas(16) uint8 P[0x200] = {};
                    if (F && PutParam(P, F, "ParameterName", &Parameter, sizeof(FName)) && PutParam(P, F, "Value", &Original, 8))
                        O->ProcessEvent(F, P);
                }, true);

            const FName ScaleName = FName(L"Icon-Scale");
            float Before = 1.f;
            if (auto Get = (UFunction*)Material->GetFunction("K2_GetScalarParameterValue"))
            {
                alignas(16) uint8 P[0x200] = {};
                if (PutParam(P, Get, "ParameterName", &ScaleName, sizeof(FName)))
                {
                    Material->ProcessEvent(Get, P);
                    const uint32 At = Get->GetOffset("ReturnValue");
                    if (At < 0x100)
                        Before = *(const float*)(P + At);
                }
            }
            Remember(Material, "Scale", [ScaleName, Before](UObject* O)
                {
                    auto F = (UFunction*)O->GetFunction("SetScalarParameterValue");
                    alignas(16) uint8 P[0x200] = {};
                    if (F && PutParam(P, F, "ParameterName", &ScaleName, sizeof(FName)) && PutParam(P, F, "Value", &Before, 4))
                        O->ProcessEvent(F, P);
                });
        }
        alignas(16) uint8 Params[0x200] = {};
        if (PutParam(Params, Set, "ParameterName", IconEntry, sizeof(FName)) && PutParam(Params, Set, "Value", &Picture, 8))
            Material->ProcessEvent(Set, Params);

        // The card draws its picture a little narrow, leaving strips of the old background at the sides.
        if (auto Scale = (UFunction*)Material->GetFunction("SetScalarParameterValue"))
        {
            const FName Parameter = FName(L"Icon-Scale");
            alignas(16) uint8 Values[0x200] = {};
            if (PutParam(Values, Scale, "ParameterName", &Parameter, sizeof(FName)) &&
                PutParam(Values, Scale, "Value", &GCardScale, 4))
                Material->ProcessEvent(Scale, Values);
        }
    }
}

// ---- compass tabs around the mini map ----
// Sizes are fractions of the mini map's width, measured from the reference screenshot.
static constexpr float CompassTabDepth = 0.088f;
static constexpr float CompassFontSize = 0.056f;

static std::wstring PathWithin(const UObject* Object, const wchar_t* Part, bool& bLive, int& Depth)
{
    std::wstring Found;
    bLive = false;
    Depth = 0;
    for (auto At = Object; At; At = (const UObject*)At->Outer, Depth++)
    {
        const std::wstring& Name = WideObjectName(At);
        if (Name.find(Part) != std::wstring::npos)
            Found = Name;
        bLive |= Name.find(L"FortGameInstance") != std::wstring::npos;
    }
    return Found;
}

static UObject* HeldObject(const UObject* Object, const char* Property)
{
    const int32 Offset = Object ? ReflectedOffset(Object, Property) : -1;
    return Offset >= 0 ? GetFromOffset<UObject*>(Object, (uint32)Offset) : nullptr;
}

static bool IsOverlay(const UObject* Object)
{
    return Object && WideObjectName((const UObject*)Object->Class) == L"Overlay";
}

// Width of a widget in HUD units, or 0 if it has not been drawn yet.
static float WidthOf(UObject* Widget)
{
    static auto Class = (UClass*)TUObjectArray::FindObject("SlateBlueprintLibrary", 0x20);
    UObject* Library = Class ? (UObject*)Class->GetDefaultObj() : nullptr;
    auto Measure = Library ? Library->GetFunction("GetLocalSize") : nullptr;
    auto Geometry = Widget->GetFunction("GetCachedGeometry");
    if (!Measure || !Geometry)
        return 0.f;

    const uint32 Result = Geometry->GetOffset("ReturnValue");
    const uint32 Input = Measure->GetOffset("Geometry");
    const uint32 Output = Measure->GetOffset("ReturnValue");
    const int32 Size = Geometry->GetPropertiesSize() - (int32)Result;
    if (Result > 0x100 || Input > 0x100 || Output > 0x100 || Size <= 0 || Size > 0x80)
        return 0.f;

    alignas(16) uint8 Found[0x200] = {};
    alignas(16) uint8 Ask[0x200] = {};
    Widget->ProcessEvent((UFunction*)Geometry, Found);
    memcpy(Ask + Input, Found + Result, Size);
    Library->ProcessEvent((UFunction*)Measure, Ask);
    return *(const float*)(Ask + Output);
}

// A letter in the middle of the overlay, in the health bar's font.
static UObject* AddLetter(UObject* Overlay, const UObject* HealthText, const wchar_t* Letter, float Width)
{
    static auto Info = FindStruct("SlateFontInfo");
    UObject* Text = AddAmmoText(Overlay, HealthText);
    if (!Text)
        return nullptr;

    const int32 SlotOffset = ReflectedOffset(Text, "Slot");
    UObject* Slot = SlotOffset >= 0 ? GetFromOffset<UObject*>(Text, (uint32)SlotOffset) : nullptr;
    if (!Slot)
        return nullptr;
    uint8 Centre = 2;
    if (auto Function = Slot->GetFunction("SetHorizontalAlignment"))
        Slot->ProcessEvent((UFunction*)Function, &Centre);
    if (auto Function = Slot->GetFunction("SetVerticalAlignment"))
        Slot->ProcessEvent((UFunction*)Function, &Centre);
    if (auto Function = Slot->GetFunction("SetPadding"))
    {
        float None[4] = {};
        Slot->ProcessEvent((UFunction*)Function, None);
    }

    FText Shown = MakeText(Letter);
    if (auto Function = Text->GetFunction("SetText"))
        Text->ProcessEvent((UFunction*)Function, &Shown);

    const int32 FontOffset = ReflectedOffset(HealthText, "Font");
    const int32 Size = Info ? Info->GetPropertiesSize() : 0;
    const uint32 SizeOffset = Info ? Info->GetOffset("Size") : (uint32)-1;
    uint8 Font[0x200] = {};
    if (FontOffset >= 0 && Size > 0 && Size <= (int32)sizeof(Font) && SizeOffset != (uint32)-1)
    {
        memcpy(Font, (const uint8*)HealthText + FontOffset, Size);
        *(int32*)(Font + SizeOffset) = (int32)(Width * CompassFontSize + 0.5f);
        if (auto Function = Text->GetFunction("SetFont"))
            Text->ProcessEvent((UFunction*)Function, Font);
    }
    SetShown(Text, true);
    return Text;
}

// Where a widget is on screen (top left) and how big, in HUD units. False until it has been drawn.
static bool Measure(UObject* Widget, float* At, float* Size)
{
    static auto Class = (UClass*)TUObjectArray::FindObject("SlateBlueprintLibrary", 0x20);
    UObject* Library = Class ? (UObject*)Class->GetDefaultObj() : nullptr;
    auto ToScreen = Library ? Library->GetFunction("LocalToViewport") : nullptr;
    auto Geometry = Widget->GetFunction("GetCachedGeometry");
    if (!ToScreen || !Geometry)
        return false;

    const uint32 Result = Geometry->GetOffset("ReturnValue");
    const uint32 Context = ToScreen->GetOffset("WorldContextObject");
    const uint32 Input = ToScreen->GetOffset("Geometry");
    const uint32 View = ToScreen->GetOffset("ViewportPosition");
    const int32 Bytes = Geometry->GetPropertiesSize() - (int32)Result;
    if (Result > 0x100 || Context > 0x100 || Input > 0x100 || View > 0x100 || Bytes <= 0 || Bytes > 0x80)
        return false;

    alignas(16) uint8 Found[0x200] = {};
    alignas(16) uint8 Ask[0x200] = {};
    Widget->ProcessEvent((UFunction*)Geometry, Found);
    *(UObject**)(Ask + Context) = Widget;
    memcpy(Ask + Input, Found + Result, Bytes);
    Library->ProcessEvent((UFunction*)ToScreen, Ask);

    At[0] = *(const float*)(Ask + View);
    At[1] = *(const float*)(Ask + View + 4);
    Size[0] = Size[1] = WidthOf(Widget);
    return Size[0] >= 50.f;
}

static void MoveBy(UObject* Widget, float X, float Y)
{
    if (auto Function = Widget->GetFunction("SetRenderTranslation"))
    {
        float By[2] = { X, Y };
        Widget->ProcessEvent((UFunction*)Function, By);
    }
}

// The mini map is moved in from the corner so the N and E tabs stay on screen,
// and the row under it is moved down to make room for S. HUD units at 1920x1080.
static constexpr float MapMoveLeft = 20.f;
static constexpr float MapMoveDown = 14.f;
static constexpr float RowMoveDown = 44.f;

// ---- the teardrop player marker: one picture over the middle of the minimap ----
// The picture (kMapArrow) is square with the round part's centre in the middle, so it turns about your position.
static constexpr float kArrowTurn = 0.f;      // change to 90 or -90 if the tip does not point where you face
static constexpr float kArrowSize = 32.f;     // HUD units for the whole square; the teardrop is about 23 tall
static float GMinimapX = 0.f, GMinimapY = 0.f;
static UObject* GMinimapOverlay = nullptr;
static int32 GMinimapOverlayIndex = -1;

static void PlayerArrowTick(ULONGLONG Now)
{
    static UObject* Marker = nullptr;
    static int32 MarkerIndex = -1;
    static UObject* BuiltIn = nullptr;
    static ULONGLONG LastRun = 0;

    if (Now - LastRun < 33)
        return;
    LastRun = Now;

    auto Controller = LocalController();
    if (!Controller || (!GArrowIcon.Picture && !TakeScanTurn(Now)) || !FetchIcon(GArrowIcon, Now))
        return;
    if (!StillThere(GMinimapOverlay, GMinimapOverlayIndex))
        return;

    if (BuiltIn != GMinimapOverlay || !StillThere(Marker, MarkerIndex))
    {
        Marker = AddLayer(GMinimapOverlay, 0.f);
        if (!Marker)
            return;
        MarkerIndex = Marker->Index;
        BuiltIn = GMinimapOverlay;

        UObject* Slot = ObjectAt(Marker, "Slot");
        uint8 Centre = 2;
        if (Slot)
        {
            if (auto F = Slot->GetFunction("SetHorizontalAlignment")) Slot->ProcessEvent((UFunction*)F, &Centre);
            if (auto F = Slot->GetFunction("SetVerticalAlignment")) Slot->ProcessEvent((UFunction*)F, &Centre);
        }
        SetPicture(Marker, "SetBrushFromTextureDynamic", GArrowIcon.Picture);
    }

    // Scaled from the size the image really has, which may be the picture's own 128 and not an empty image's 32.
    static auto BrushInfo = FindStruct("SlateBrush");
    const uint32 SizeAt = BrushInfo ? BrushInfo->GetOffset("ImageSize") : (uint32)-1;
    const int32 BrushAt = ReflectedOffset(Marker, "Brush");
    float Drawn = 0.f;
    if (SizeAt != (uint32)-1 && BrushAt >= 0)
        Drawn = GetFromOffset<float>(Marker, (uint32)BrushAt + SizeAt);
    if (Drawn < 1.f)
        Drawn = 128.f;
    if (auto F = Marker->GetFunction("SetRenderScale"))
    {
        float Scale[2] = { kArrowSize / Drawn, kArrowSize / Drawn };
        Marker->ProcessEvent((UFunction*)F, Scale);
    }

    SetShown(Marker, true);
    Remember(Marker, "Ours", [](UObject* O) { SetShown(O, false); });
    MoveBy(Marker, GMinimapX, GMinimapY);

    const int32 At = ReflectedOffset((const UObject*)Controller, "ControlRotation");
    if (At < 0)
        return;
    float Angle = *(const float*)((const uint8*)Controller + At + 4) + kArrowTurn;
    if (auto F = Marker->GetFunction("SetRenderAngle"))
        Marker->ProcessEvent((UFunction*)F, &Angle);
}

static void CompassTick(ULONGLONG Now)
{
    struct FPart
    {
        UObject* Object = nullptr;
        int32 Index = -1;
        void Set(UObject* Value) { Object = Value; Index = Value ? Value->Index : -1; }
        bool Alive() const { return StillThere(Object, Index); }
    };
    static ULONGLONG LastRun = 0, LastScan = 0;
    static FPart Overlay, Container, Frame, Tabs, Letters[4], Row[3];
    // Where each letter sits from the middle of the map, as a fraction of its width.
    // The middle of each tab in the compass picture, in map widths from the middle of the map.
    static constexpr float Spot[4][2] = { { 0.000f, -0.544f }, { 0.000f, 0.544f }, { -0.544f, 0.000f }, { 0.544f, 0.000f } };
    static const wchar_t* const Names[4] = { L"N", L"S", L"W", L"E" };

    if (Now - LastRun < 250 || !LocalController() || !FetchIcon(GCompassPicture, Now))
        return;
    LastRun = Now;

    if (!Tabs.Alive() || !Frame.Alive() || !Overlay.Alive() || !Container.Alive())
    {
        if (Now - LastScan < 2000 || !TakeScanTurn(Now))
            return;
        LastScan = Now;

        static auto WidgetClass = FindClass("Widget");
        if (!WidgetClass)
            return;

        UObject* Map = nullptr;
        const UObject* HealthText = nullptr;
        for (auto& Part : Row)
            Part.Set(nullptr);
        for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"Widget"); }))
        {
            auto Object = (UObject*)Item;
            if (!Object || !Object->Class || !Object->IsA(WidgetClass) || Object->IsDefaultObject())
                continue;

            const std::wstring& Class = WideObjectName((const UObject*)Object->Class);
            const bool bMap = Class == L"AthenaMinimapContainer_C";
            const int Info = Class == L"AthenaGamePhaseWidget_C" ? 0 : Class == L"AthenaPlayersLeftWidget_C" ? 1
                : Class == L"AthenaKillsWidget_C" ? 2 : -1;
            const bool bHealth = WideObjectName((const UObject*)Object) == L"TextCurrentStat";
            if (!bMap && Info < 0 && !bHealth)
                continue;

            bool bLive = false;
            int Depth = 0;
            const std::wstring In = PathWithin((const UObject*)Object, bHealth ? L"HitPointBarHealth" : L"AthenaHUD", bLive, Depth);
            if (!bLive || In.empty())
                continue;

            if (bMap)
                Map = Object;
            else if (bHealth)
                HealthText = (const UObject*)Object;
            else
                Row[Info].Set(Object);
        }

        UObject* Root = HeldObject(HeldObject(Map, "WidgetTree"), "RootWidget");
        UObject* Parent = HeldObject(HeldObject(Map, "Slot"), "Parent");
        float At[2], Size[2];
        if (!HealthText || !Root || !IsOverlay(Parent) || !Measure(Root, At, Size))
            return;

        UObject* Image = AddLayer(Parent, 0.f);
        if (!Image)
            return;
        SetPicture(Image, "SetBrushFromTextureDynamic", GCompassPicture.Picture);
        SetShown(Image, true);

        Overlay.Set(Parent);
        Container.Set(Map);
        Frame.Set(Root);
        Tabs.Set(Image);
        for (int n = 0; n < 4; n++)
            Letters[n].Set(AddLetter(Parent, HealthText, Names[n], Size[0]));
    }

    // Shown again after the switch has been off, and hidden again by the undo list.
    auto Ours = [](UObject* W)
        {
            SetShown(W, true);
            Remember(W, "Ours", [](UObject* O) { SetShown(O, false); });
        };
    if (Tabs.Alive())
        Ours(Tabs.Object);
    for (auto& Letter : Letters)
        if (Letter.Alive())
            Ours(Letter.Object);

    KeepTranslation(Container.Object);
    for (auto& Part : Row)
        if (Part.Alive())
            KeepTranslation(Part.Object);
    MoveBy(Container.Object, -MapMoveLeft, MapMoveDown);
    for (auto& Part : Row)
        if (Part.Alive())
            MoveBy(Part.Object, -MapMoveLeft, RowMoveDown);

    // Measured every time, so the compass follows the map wherever the HUD puts it.
    float MapAt[2], MapSize[2], BoxAt[2], BoxSize[2];
    if (!Measure(Frame.Object, MapAt, MapSize) || !Measure(Overlay.Object, BoxAt, BoxSize))
        return;

    // The overlay is wider than the map, so both of its sides are needed.
    float BoxHeight = BoxSize[1];
    {
        auto Geometry = Overlay.Object->GetFunction("GetCachedGeometry");
        static auto Class = (UClass*)TUObjectArray::FindObject("SlateBlueprintLibrary", 0x20);
        UObject* Library = Class ? (UObject*)Class->GetDefaultObj() : nullptr;
        auto Local = Library ? Library->GetFunction("GetLocalSize") : nullptr;
        if (Geometry && Local)
        {
            alignas(16) uint8 Found[0x200] = {};
            alignas(16) uint8 Ask[0x200] = {};
            const uint32 Result = Geometry->GetOffset("ReturnValue");
            const uint32 Input = Local->GetOffset("Geometry");
            const uint32 Output = Local->GetOffset("ReturnValue");
            const int32 Bytes = Geometry->GetPropertiesSize() - (int32)Result;
            if (Result <= 0x100 && Input <= 0x100 && Output <= 0x100 && Bytes > 0 && Bytes <= 0x80)
            {
                Overlay.Object->ProcessEvent((UFunction*)Geometry, Found);
                memcpy(Ask + Input, Found + Result, Bytes);
                Library->ProcessEvent((UFunction*)Local, Ask);
                BoxHeight = *(const float*)(Ask + Output + 4);
            }
        }
    }
    if (BoxHeight < 50.f)
        return;

    const float Width = MapSize[0];
    const float X = MapAt[0] + Width / 2.f - (BoxAt[0] + BoxSize[0] / 2.f);
    const float Y = MapAt[1] + Width / 2.f - (BoxAt[1] + BoxHeight / 2.f);

    MoveBy(Tabs.Object, X, Y);
    GMinimapX = X;
    GMinimapY = Y;
    GMinimapOverlay = Overlay.Object;
    GMinimapOverlayIndex = Overlay.Object->Index;
    if (auto Function = Tabs.Object->GetFunction("SetRenderScale"))
    {
        const float Whole = Width * (1.f + 2.f * CompassTabDepth);
        float Scale[2] = { Whole / BoxSize[0], Whole / BoxHeight };
        Tabs.Object->ProcessEvent((UFunction*)Function, Scale);
    }
    for (int n = 0; n < 4; n++)
        if (Letters[n].Alive())
            MoveBy(Letters[n].Object, X + Spot[n][0] * Width, Y + Spot[n][1] * Width);
}

// Sets a widget's text, only when it says something else.
static void KeepText(UObject* TextBlock, const wchar_t* Wanted)
{
    const int32 Offset = ReflectedOffset((const UObject*)TextBlock, "Text");
    if (Offset < 0 || TextToWide(GetFromOffset<FText>((const UObject*)TextBlock, (uint32)Offset)) == Wanted)
        return;
    FText Text = MakeText(Wanted);
    if (auto Function = TextBlock->GetFunction("SetText"))
        TextBlock->ProcessEvent((UFunction*)Function, &Text);
}

static void SetVisibilityOf(UObject* Widget, uint8 Visibility)
{
    if (auto Function = Widget->GetFunction("SetVisibility"))
        Widget->ProcessEvent((UFunction*)Function, &Visibility);
}

// The lobby: only the Play button at the bottom, and our own news at the top left.
static void LobbyScreenTick(ULONGLONG Now)
{
    const wchar_t* Header = L"Battle Royale - Public Test";
    const wchar_t* Body =
        L"Welcome to the Fortnite Battle Royale\nPvP Public Test.\n\n"
        L"We expect the servers will probably\nbreak and there will be other crashes\n"
        L"and bugs. We hope you enjoy the mode\nand look forward to your feedback.\n\n"
        L"You\u2019ll have 99 enemies, but a husk ain\u2019t\none!\n\n"
        L"P.S. - Squads are coming. Until then no\nteaming, it\u2019s cheating and a bannable\noffense.";

    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) {
        return ClassHas(C, L"TextBlock") || ClassHas(C, L"Rotator") || ClassHas(C, L"Border") ||
               ClassHas(C, L"Blur") || ClassHas(C, L"HorizontalBox") || ClassHas(C, L"Image") ||
               ClassHas(C, L"LobbyPlayer"); }))
    {
        auto Object = (UObject*)Item;
        if (!Object || !Object->Class || Object->IsDefaultObject())
            continue;

        // The plus signs in the empty party spots, and the name and "Not Ready" above your character.
        const std::wstring& Kind = WideObjectName((const UObject*)Object->Class);
        if (Kind == L"LobbyPlayerAddPlayer_C" || Kind == L"LobbyPlayerPadTop_C")
        {
            SetVisibilityOf(Object, 1);   // collapsed
            continue;
        }

        // Only parts placed directly in the matchmaking box, the news box or the lobby itself.
        auto Tree = (const UObject*)Object->Outer;
        auto Owner = Tree ? (const UObject*)Tree->Outer : nullptr;
        if (!Owner || !Owner->Class)
            continue;
        const std::wstring& OwnerClass = WideObjectName((const UObject*)Owner->Class);
        const std::wstring& Name = WideObjectName((const UObject*)Object);
        const std::wstring& Class = WideObjectName((const UObject*)Object->Class);

        if (OwnerClass == L"AthenaMatchmakingWidget_C")
        {
            if (Name == L"CommonTextBlock_0" || Name == L"CommonTextBlock_1" || Name == L"PlaylistRotator" ||
                Name == L"TeamFillRotator" || Name == L"TeamFillRow")
                SetVisibilityOf(Object, 1);   // collapsed
            else if (Name == L"CommonBorder_3")
            {
                // The see-through panel behind them. Only its colour goes, so nothing inside it does.
                float Clear[4] = {};
                if (auto Function = Object->GetFunction("SetBrushColor"))
                    Object->ProcessEvent((UFunction*)Function, Clear);
            }
            else if (Name == L"BackgroundBlur_0")
            {
                float None = 0.f;
                if (auto Function = Object->GetFunction("SetBlurStrength"))
                    Object->ProcessEvent((UFunction*)Function, &None);
            }
        }
        else if (OwnerClass == L"AthenaLobby_C" && Name == L"Image_0")
        {
            // The Fortnite Battle Royale logo, grown from its top-right corner so it stays on screen.
            float TopRight[2] = { 1.f, 0.f };
            float Scale[2] = { 1.5f, 1.5f };
            if (auto Function = Object->GetFunction("SetRenderTransformPivot"))
                Object->ProcessEvent((UFunction*)Function, TopRight);
            if (auto Function = Object->GetFunction("SetRenderScale"))
                Object->ProcessEvent((UFunction*)Function, Scale);
        }
        else if (OwnerClass == L"AthenaNews_C" && Class.find(L"TextBlock") != std::wstring::npos)
        {
            if (Name == L"NewsHeader")
                KeepText(Object, Header);
            else if (Name == L"GeneralNews")
            {
                KeepText(Object, Body);
                SetVisibilityOf(Object, 3);   // shown, and clicks pass through
            }
        }
    }
}

// ---- the Play button ----
// The game's own Play only shows "Waiting for players to ready up" here, so that message starts our search.
static bool ShownOnScreen(UObject* Widget)
{
    // the widget and every panel and user widget around it
    for (int Depth = 0; Widget && Depth < 32; Depth++)
    {
        auto Visible = Widget->GetFunction("IsVisible");
        if (Visible)
        {
            alignas(16) uint8 Params[0x10] = {};
            Widget->ProcessEvent((UFunction*)Visible, Params);
            if (!Params[0])
                return false;
        }

        UObject* Parent = nullptr;
        if (auto Function = Widget->GetFunction("GetParent"))
            Widget->ProcessEvent((UFunction*)Function, &Parent);

        if (!Parent)
        {
            // the top of a widget tree: go on with the user widget that owns it
            auto Tree = (UObject*)Widget->Outer;
            auto Owner = Tree ? (UObject*)Tree->Outer : nullptr;
            if (Owner && Owner->Class && Owner->GetFunction("IsVisible"))
                Parent = Owner;
        }
        Widget = Parent;
    }
    return true;
}

static void PlayButtonSearch(bool bWaiting)
{
    static bool bStarted = false;   // this search came from Play
    static bool bWas = false;
    static int Gone = 0;

    if (bWaiting)
    {
        Gone = 0;
        if (!bWas && !Matchmaking::IsSearching())
        {
            Matchmaking::Search();
            bStarted = true;
            CrashLog::Write("matchmaking: searching (Play button)");
        }
        bWas = true;
    }
    else if (bWas && ++Gone >= 2)   // cancelled in the menu
    {
        if (bStarted && Matchmaking::IsSearching())
        {
            Matchmaking::Cancel();
            CrashLog::Write("matchmaking: cancelled (menu)");
        }
        bStarted = bWas = false;
    }
}

// Takes the Leaderboards and Stats tabs off the top of the lobby, leaving the Lobby tab.
// They are found by their labels: the button or tab that holds the label is collapsed.
static void LobbyTabsTick(ULONGLONG Now)
{
    static ULONGLONG LastRun = 0;
    if (Now - LastRun < 1000 || !TakeLobbyScanTurn(Now))   // was 16: two full widget scans every frame
        return;
    LastRun = Now;

    // Apply both lobby changes together on the first available lobby scan.
    LobbyScreenTick(Now);

    bool bWaiting = false;

    for (FObjectPtr Item : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"TextBlock"); }))
    {
        auto Object = (UObject*)Item;
        if (!Object || !Object->Class || Object->IsDefaultObject())
            continue;

        const int32 TextOffset = ReflectedOffset((const UObject*)Object, "Text");
        if (!bWaiting && TextOffset >= 0 &&
            Lowered(TextToWide(GetFromOffset<FText>((const UObject*)Object, (uint32)TextOffset))).find(L"players to ready up") != std::wstring::npos)
            bWaiting = ShownOnScreen(Object);

        // The nearest button or tab around the text. The cheap checks come first.
        UObject* Button = nullptr;
        bool bLive = false, bInventory = false;
        for (auto Outer = (UObject*)Object->Outer; Outer; Outer = (UObject*)Outer->Outer)
        {
            const std::wstring& OuterName = WideObjectName((const UObject*)Outer);
            bLive |= OuterName.find(L"FortGameInstance") != std::wstring::npos;
            bInventory |= OuterName.rfind(L"ItemManagementScreen", 0) == 0;   // has a Stats tab of its own
            if (!Button && Outer->Class)
            {
                const std::wstring& Class = WideObjectName((const UObject*)Outer->Class);
                if (Class.find(L"Button") != std::wstring::npos || Class.find(L"Tab") != std::wstring::npos)
                    Button = Outer;
            }
        }
        if (!Button || !bLive || bInventory)
            continue;

        const int32 Offset = ReflectedOffset((const UObject*)Object, "Text");
        if (Offset < 0)
            continue;

        const std::wstring Label = Lowered(TextToWide(GetFromOffset<FText>((const UObject*)Object, (uint32)Offset)));
        if (Label != L"leaderboards" && Label != L"leaderboard" && Label != L"stats")
            continue;

        if (auto Function = Button->GetFunction("SetVisibility"))
        {
            uint8 Collapsed = 1;
            Button->ProcessEvent((UFunction*)Function, &Collapsed);
        }
    }

    // only in the menu: a match has a connection
    auto World = UWorld::GetWorld();
    PlayButtonSearch(bWaiting && World && !World->NetDriver);
}

// The client fires the gun, so it needs the same stats as the server.
static void NocturnoTick(ULONGLONG Now)
{
    static ULONGLONG LastRun = 0;
    if (Now - LastRun < 5000 || !LocalController() || !TakeScanTurn(Now))
        return;
    LastRun = Now;

    const UObject* Gun = (const UObject*)TUObjectArray::FindObject(Nocturno::kName);
    if (Gun)
        Nocturno::Apply(Gun, (const UObject*)TUObjectArray::FindObject(Nocturno::kBaseName));
}

// ---- Jonesy in the lobby ----
// The server dresses players as Jonesy in a match; the menu's character is drawn by this game alone.
static const UObject* LobbyObjectProperty(const UObject* Object, const char* Name)
{
    const int32 Offset = ReflectedOffset(Object, Name);
    return Offset < 0 ? nullptr : GetFromOffset<const UObject*>(Object, (uint32)Offset);
}

static bool FindJonesyParts(const UObject* (&Parts)[6])
{
    auto Outfit = FindObject<UObject>(L"/Game/Athena/Items/Cosmetics/Characters/CID_005_Athena_Commando_M_Default.CID_005_Athena_Commando_M_Default");
    auto Hero = Outfit ? LobbyObjectProperty(Outfit, "HeroDefinition") : nullptr;
    auto SpecClass = FindClass("FortHeroSpecialization");
    auto PartClass = FindClass("CustomCharacterPart");
    const int32 SpecsOffset = ReflectedOffset(Hero, "Specializations");

    if (!Hero || !SpecClass || !PartClass || SpecsOffset < 0)
        return false;

    const int32 Stride = (VersionInfo.EngineVersion <= 4.16) ? 0x20 : (int32)FSoftObjectPtr::Size();
    auto& Specs = GetFromOffset<TArray<FSoftObjectPtr>>(Hero, (uint32)SpecsOffset);

    for (int s = 0; s < Specs.Num(); s++)
    {
        auto Spec = Specs.Get(s, Stride).InternalGet(SpecClass);
        const int32 PartsOffset = ReflectedOffset(Spec, "CharacterParts");

        if (PartsOffset < 0)
            continue;

        auto& List = GetFromOffset<TArray<FSoftObjectPtr>>(Spec, (uint32)PartsOffset);

        for (int j = 0; j < List.Num(); j++)
        {
            auto Part = List.Get(j, Stride).InternalGet(PartClass);
            const int32 TypeOffset = ReflectedOffset(Part, "CharacterPartType");

            if (TypeOffset < 0)
                continue;

            const uint8 Type = GetFromOffset<uint8>(Part, (uint32)TypeOffset);

            if (Type < 6)
                Parts[Type] = Part;
        }
    }

    return Parts[0] && Parts[1];   // head and body
}

struct FRawArray
{
    uint8* Data;
    int32 Num;
    int32 Max;
};

// Leaves the game no other character to pick: every outfit gets Jonesy's hero, and every hero gets his parts.
// Only what is in memory changes, so this runs again for anything loaded later. Returns how much it changed.
static int OnlyJonesyExists()
{
    auto Outfit = FindObject<UObject>(L"/Game/Athena/Items/Cosmetics/Characters/CID_005_Athena_Commando_M_Default.CID_005_Athena_Commando_M_Default");
    auto Hero = Outfit ? LobbyObjectProperty(Outfit, "HeroDefinition") : nullptr;
    auto SpecClass = FindClass("FortHeroSpecialization");
    const int32 SpecsOffset = ReflectedOffset(Hero, "Specializations");

    // The soft pointer layout below is the one this game's engine uses.
    if (!Hero || !SpecClass || SpecsOffset < 0 || VersionInfo.EngineVersion <= 4.16)
        return 0;

    const int32 Stride = (int32)FSoftObjectPtr::Size();
    auto& Specs = GetFromOffset<TArray<FSoftObjectPtr>>(Hero, (uint32)SpecsOffset);

    std::vector<const UObject*> JonesySpecs;
    const FRawArray* Wanted = nullptr;

    for (int i = 0; i < Specs.Num(); i++)
        if (auto Spec = Specs.Get(i, Stride).InternalGet(SpecClass))
        {
            JonesySpecs.push_back(Spec);
            const int32 Offset = ReflectedOffset(Spec, "CharacterParts");

            if (!Wanted && Offset >= 0 && GetFromOffset<FRawArray>(Spec, (uint32)Offset).Num > 0)
                Wanted = &GetFromOffset<FRawArray>(Spec, (uint32)Offset);
        }

    if (!Wanted || Wanted->Num > 16)
        return 0;

    // Copying the entries byte for byte is only safe while none of them owns a string.
    for (int i = 0; i < Wanted->Num; i++)
        if (((FSoftObjectPtr*)(Wanted->Data + i * Stride))->ObjectID.SubPathString.Num() > 0)
            return 0;

    int Changed = 0;

    for (FObjectPtr Filed : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"FortHeroSpecialization"); }))
    {
        auto Spec = (UObject*)Filed;
        if (!Spec || Spec->IsDefaultObject() ||
            std::find(JonesySpecs.begin(), JonesySpecs.end(), (const UObject*)Spec) != JonesySpecs.end())
            continue;

        const int32 Offset = ReflectedOffset(Spec, "CharacterParts");
        if (Offset < 0)
            continue;

        auto& Parts = GetFromOffset<FRawArray>(Spec, (uint32)Offset);
        bool bSame = Parts.Num == Wanted->Num;

        for (int i = 0; bSame && i < Wanted->Num; i++)
            bSame = !memcmp(&((FSoftObjectPtr*)(Parts.Data + i * Stride))->ObjectID.AssetPathName,
                            &((FSoftObjectPtr*)(Wanted->Data + i * Stride))->ObjectID.AssetPathName, sizeof(FName));

        if (bSame)
            continue;

        // A new list from the game's own allocator, so the game can free it like any other.
        uint8* Copy = (uint8*)FMemory::Malloc((size_t)Wanted->Num * Stride);
        memcpy(Copy, Wanted->Data, (size_t)Wanted->Num * Stride);
        Parts.Data = Copy;
        Parts.Num = Parts.Max = Wanted->Num;
        Changed++;
    }

    for (FObjectPtr Filed : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"AthenaCharacterItemDefinition"); }))
    {
        auto Item = (UObject*)Filed;
        if (!Item || Item->IsDefaultObject())
            continue;

        const int32 Offset = ReflectedOffset(Item, "HeroDefinition");

        if (Offset >= 0 && GetFromOffset<const UObject*>(Item, (uint32)Offset) != Hero)
        {
            GetFromOffset<const UObject*>(Item, (uint32)Offset) = Hero;
            Changed++;
        }
    }

    return Changed;
}

static void LobbyJonesyTick(ULONGLONG Now)
{
    static ULONGLONG LastRun = 0;
    if (Now - LastRun < 250)
        return;
    LastRun = Now;

    // Only in the menu: in a match there is a connection, and the server picks the parts.
    auto World = UWorld::GetWorld();
    if (!World || World->NetDriver)
        return;

    const int Changed = OnlyJonesyExists();
    static bool bRedraw = false;

    if (Changed > 0)
    {
        bRedraw = true;
        CrashLog::Write("lobby jonesy: replaced %d hero and outfit entries", Changed);
    }

    static ULONGLONG LastDress = 0;
    if (Now - LastDress < 1000)
        return;
    LastDress = Now;

    int Dressed = 0;

    for (FObjectPtr Filed : ObjectsWhere([](const UClass* C) { return ClassHas(C, L"PlayerPawn"); }))
    {
        auto Pawn = (UObject*)Filed;
        if (!Pawn || Pawn->IsDefaultObject())
            continue;

        auto Function = Pawn->GetFunction("ServerChoosePart");
        if (!Function)
            continue;

        // Looked up every time: the menu's assets can be unloaded between matches.
        const UObject* Parts[6] = {};
        if (!FindJonesyParts(Parts))
            break;

        auto Params = Function->GetParamsNamed();
        if (Params.NameOffsetMap.size() < 2 || Params.Size > 0x40)
            break;

        // After a replacement, forget the recorded parts so that choosing Jonesy again redraws the character.
        if (bRedraw)
            if (auto State = LobbyObjectProperty(Pawn, "PlayerState"))
            {
                const int32 Offset = ReflectedOffset(State, "CharacterParts");

                if (Offset >= 0)
                    memset(&GetFromOffset<uint8>(State, (uint32)Offset), 0, 6 * sizeof(void*));
            }

        for (uint8 Type = 0; Type < 6; Type++)
        {
            if (!Parts[Type])
                continue;

            alignas(16) uint8 Buffer[0x40] = {};
            Buffer[Params.NameOffsetMap[0].Offset] = Type;
            *(const UObject**)(Buffer + Params.NameOffsetMap[1].Offset) = Parts[Type];
            Pawn->ProcessEvent(Function, Buffer);
        }

        // Makes the pawn redraw with the new parts.
        if (auto State = (UObject*)LobbyObjectProperty(Pawn, "PlayerState"))
            if (auto Redraw = State->GetFunction("OnRep_CharacterParts"))
                State->ProcessEvent(Redraw, nullptr);

        Dressed++;
    }

    if (Dressed > 0)
        bRedraw = false;

    static int LastDressed = -1;
    if (Dressed != LastDressed)
    {
        LastDressed = Dressed;
        CrashLog::Write("lobby jonesy: dressed %d pawn(s)", Dressed);
    }
}

static void GameThreadTick()
{
    const ULONGLONG Now = GetTickCount64();

    // This is called after every game event, which is many times a frame. Once per clock step
    // (about 15 ms) is enough for everything below, and saves walking thousands of objects each time.
    static ULONGLONG LastTick = 0;
    if (Now == LastTick)
        return;
    LastTick = Now;

    GTickCount++;
    GTickStage = 0;
    IndexObjectsStep();

    static ULONGLONG LastTurbo = 0, LastKillFeed = 0, LastStorm = 0, LastGliders = 0;

    // The HUD is rebuilt between matches, so look for it again every couple of seconds.
    static ULONGLONG LastBars = 0, LastTips = 0;
    const bool bHud16 = GameOptions::bHud16.load();
    if (!bHud16)
        RunStep(16, L"HudRestoreTick", HudRestoreTick, Now);

    if (bHud16 && Now - LastBars >= 2000 && TakeScanTurn(Now))
    {
        LastBars = Now;
        GTickStage = 1;
        LongHealthBarsTick();
    }
    else if (bHud16 && Now - LastTips >= 2000 && TakeScanTurn(Now))
    {
        LastTips = Now;
        GTickStage = 1;
        RemoveBarTips();
    }

    if (bHud16)
        NamePanelGuarded(Now);

    if (GFaultToReport)
    {
        GFaultToReport = false;
        TellServer(L"the client DLL's round-4 code hit a fault -- the killfeed lines and F7 turbo building are switched off for the "
                   L"rest of this game" + std::wstring(GStormReportBroken ? L" (and these reports too)" : L"") + L".");
    }

    if (const int Toggles = GTurboToggles.exchange(0))
    {
        (void)Toggles;
    }

    if (Now - LastTurbo >= 16)
    {
        LastTurbo = Now;
        RunStep(0, L"TurboBuildTick", TurboBuildTick, Now);
        RunStep(1, L"EditHoldTick", EditHoldTick, Now);
        RunStep(2, L"EditAimAssistTick", [](ULONGLONG) { EditAimAssistTick(); }, Now);
        RunStep(3, L"BuildImmediatelyTick", [](ULONGLONG) { BuildImmediatelyTick(); }, Now);
        RunStep(4, L"BuilderProTick", BuilderProTick, Now);
        RunStep(5, L"AutoMaterialTick", AutoMaterialTick, Now);
        RunStep(6, L"BuildExtrasTick", BuildExtrasTick, Now);
        RunStep(7, L"WeaponSpreadTick", WeaponSpreadTick, Now);
        RunStep(8, L"RenameWeaponsTick", RenameWeaponsTick, Now);
        RunStep(9, L"RarityColorsTick", RarityColorsTick, Now);
        RunStep(10, L"AimAccuracyTick", AimAccuracyTick, Now);
        RunStep(11, L"PotatoTick", PotatoTick, Now);
        RunStep(12, L"ScarFireRateTick", ScarFireRateTick, Now);
        RunStep(13, L"MapTextureTick", MapTextureTick, Now);
        RunStep(14, L"Gameplay16Tick", Gameplay16Tick, Now);
        if (GameOptions::bHud16.load())
            RunStep(15, L"PlayerIconTick", PlayerIconTick, Now);
        // MapArrowTick is not run: the map could not draw the downloaded picture, which left no arrow at all.
        if (GameOptions::bHud16.load())
            RunStep(16, L"PlayerArrowTick", PlayerArrowTick, Now);
        if (GameOptions::bHud16.load())
            RunStep(17, L"HotbarGradientTick", HotbarGradientTick, Now);
        if (GameOptions::bHud16.load())
            RunStep(18, L"CompassTick", CompassTick, Now);
        RunStep(19, L"NocturnoTick", NocturnoTick, Now);
        RunStep(20, L"LobbyTabsTick", LobbyTabsTick, Now);
        RunStep(21, L"LobbyJonesyTick", LobbyJonesyTick, Now);
        RunStep(22, L"TrainingTick", TrainingTick, Now);
        GTickStage = 6;
    }

    if (!GKillFeedBroken && !GNoKillerDeaths.empty() && Now - LastKillFeed >= 250)
    {
        LastKillFeed = Now;

        if (LookAtTheKillFeed())
            RefreshKillFeedWidget();
    }

    if (!GStormReportBroken && Now - LastStorm >= 1000)
    {
        LastStorm = Now;
        ReportStorm();
    }

    if (!GGliderReportBroken && !GReportsBroken && Now - LastGliders >= 1000 && TakeScanTurn(Now))
    {
        LastGliders = Now;

        if (ReportGlidersGuarded(Now))
        {
            GGliderReportBroken = true;
            TellServer(L"gliders on this screen: the client DLL's glider check hit a fault -- that check is switched off (nothing else is).");
        }
    }
}

static int BeforeEventGuarded(UObject* Object, UFunction* Function, void* Params)
{
    __try
    {
        BeforeEvent(Object, Function, Params);
        return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 1;
    }
}

static int GameThreadTickGuarded()
{
    __try
    {
        GameThreadTick();
        return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 1;
    }
}

static void ProcessEventHook(UObject* Object, UFunction* Function, void* Params)
{
    const DWORD GameThread = GGameThreadId.load(std::memory_order_relaxed);

    if (GInOurCode || GameThread == 0 || !Function || GetCurrentThreadId() != GameThread)
        return ProcessEventOG(Object, Function, Params);

    if (Params && Function->Name.ComparisonIndex == GNameClientMessage.ComparisonIndex)
    {
        GInOurCode++;
        const bool bOurs = HandleSpreadMessage(Params) || HandleWideSpreadMessage(Params);
        GInOurCode--;

        if (bOurs)
            return;
    }

    if (GFaults >= 3)
        return ProcessEventOG(Object, Function, Params);

    GInOurCode++;
    const int BeforeFault = BeforeEventGuarded(Object, Function, Params);
    GInOurCode--;

    ProcessEventOG(Object, Function, Params);

    GInOurCode++;
    const int TickFault = GameThreadTickGuarded();
    GInOurCode--;

    if (BeforeFault || TickFault)
    {

        GTickFaults++;
        GFaultStage = TickFault ? GTickStage : -1;
        GFaults++;
        GTurboBroken = true;
        GKillFeedBroken = true;

        if (GFaults == 1)
        {
            GFaultToReport = true;
        }
        else
        {
            GReportsBroken = true;
            GStormReportBroken = true;
            GFaultToReport = false;
        }
    }
}

static HWND GGameWindow = nullptr;
static WNDPROC GGameWindowProcOG = nullptr;
static UINT GInstallHookMessage = 0;
static std::atomic<bool> GHookInstalled{ false };

static void InstallProcessEventHookNow()
{
    auto DefaultObject = UObject::StaticClass() ? UObject::StaticClass()->GetDefaultObj() : nullptr;
    void* ProcessEventAddress = DefaultObject ? DefaultObject->Vft[Offsets::ProcessEventVft] : nullptr;

    if (ProcessEventAddress)
        Hooking::Hook(ProcessEventAddress, (void*)ProcessEventHook, ProcessEventOG);
}

static LRESULT CALLBACK GameWindowProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
    if (GInstallHookMessage != 0 && Message == GInstallHookMessage)
    {
        if (!GHookInstalled.exchange(true))
            InstallProcessEventHookNow();

        return 0;
    }

    return CallWindowProcW(GGameWindowProcOG, Window, Message, WParam, LParam);
}

static void AskTheGameThreadForTheHook()
{
    if (GHookInstalled.load())
        return;

    if (!GGameWindow)
    {
        FGameWindow Found{};
        EnumWindows(FindGameWindow, (LPARAM)&Found);

        if (!Found.Window || !Found.Thread)
            return;

        GInstallHookMessage = RegisterWindowMessageW(L"Four_E_Zero_H 1.8.2 client: install the game-thread hook");

        if (!GInstallHookMessage)
            return;

        GGameWindowProcOG = (WNDPROC)GetWindowLongPtrW(Found.Window, GWLP_WNDPROC);

        if (!GGameWindowProcOG)
            return;

        SetWindowLongPtrW(Found.Window, GWLP_WNDPROC, (LONG_PTR)GameWindowProc);

        GGameWindow = Found.Window;
        GGameThreadId.store(Found.Thread);
    }

    PostMessageW(GGameWindow, GInstallHookMessage, 0, 0);
}

static void InstallGameThreadHook()
{
    GNameOnRepDeathInfo = FName(L"OnRep_DeathInfo");
    GNameUpdateKillFeed = FName(L"UpdateKillFeed");
    GNameClientReportKill = FName(L"ClientReportKill");
    GNameClientMessage = FName(L"ClientMessage");
    GNameServerCreateBuildingActor = FName(L"ServerCreateBuildingActor");

}

void ClientThread()
{
    bool bPressed = false;

    DWORD LastJoinTick = 0;

    while (true)
    {
        if (UWorld::GetWorld() && UWorld::GetWorld()->OwningGameInstance)
        {
            auto& LocalPlayers = UWorld::GetWorld()->OwningGameInstance->LocalPlayers;

            if (LocalPlayers.Num() > 0)
            {
                auto PlayerController = (AFortPlayerControllerAthena*)LocalPlayers[0]->PlayerController;

                if (PlayerController && !PlayerController->CheatManager)
                {
                    PlayerController->CheatManager = (UFortCheatManager*)UGameplayStatics::SpawnObject(PlayerController->CheatClass.Get(), PlayerController);
                    PlayerController->CheatManager->ObjectFlags &= ~0x1000000;
                    TUObjectArray::GetItemByIndex(PlayerController->CheatManager->Index)->Flags &= ~0x4000000;
                }
            }
        }

        AskTheGameThreadForTheHook();

        if (!bPressed && GetAsyncKeyState(VK_F8))
        {
            bPressed = true;

            bEOREnabled ^= 1;
        }
        else if (!bPressed && GetAsyncKeyState(VK_F4))
        {
            bPressed = true;

            bDisablePreEdits ^= 1;
        }
        else if (!bPressed && GetAsyncKeyState(VK_F5))
        {
            bPressed = true;

            const DWORD Now = GetTickCount();

            if (LastJoinTick == 0 || Now - LastJoinTick > 3000)
            {
                LastJoinTick = Now;

                // F5 starts searching, F5 again cancels.
                if (Matchmaking::IsSearching())
                {
                    Matchmaking::Cancel();
                    CrashLog::Write("matchmaking: cancelled");
                }
                else
                {
                    Matchmaking::Search();
                    CrashLog::Write("matchmaking: searching");
                }
            }
        }

        else if (!bPressed && GetAsyncKeyState(VK_F7))
        {
            bPressed = true;

            GameOptions::bTurboBuild.store(!GameOptions::bTurboBuild.load());
            GameOptions::Save();
            GTurboToggles++;
        }

        else if (!GetAsyncKeyState(VK_F8) && !GetAsyncKeyState(VK_F4) && !GetAsyncKeyState(VK_F5) && !GetAsyncKeyState(VK_F7))
            bPressed = false;

        std::string Address;
        int Port = 0;

        if (Matchmaking::TakeResult(Address, Port))
            JoinServer(Address, Port);

        Sleep(33);
    }
}

void Client::Init()
{
    UEngine::GetEngine()->GameViewport->ViewportConsole = UGameplayStatics::SpawnObject(UEngine::GetEngine()->ConsoleClass, UEngine::GetEngine()->GameViewport);

    if (VersionInfo.FortniteVersion >= 10 || FConfiguration::bForceRespawns)
    {
        auto PrimarySlot = uint8_t(EPlaylistUIExtensionSlot::StaticEnum() ? EPlaylistUIExtensionSlot::GetPrimary() : EUIExtensionSlot::GetPrimary());

        TArray<FUIExtension> ArenaExtensions, ShowdownExtensions;

        FUIExtension ArenaUIExtension{};
        ArenaUIExtension.Slot = PrimarySlot;
        if (VersionInfo.FortniteVersion < 23)
            ArenaUIExtension.WidgetClass.ObjectID.AssetPathName = FName(L"/Game/UI/Competitive/Arena/ArenaScoringHUD.ArenaScoringHUD_C");
        else
        {
            auto& PackageName = *(FName*)(__int64(&ArenaUIExtension.WidgetClass) + (VersionInfo.EngineVersion < 5.3 ? 0x10 : 0x8));
            auto& AssetName = *(FName*)(__int64(&ArenaUIExtension.WidgetClass) + (VersionInfo.EngineVersion < 5.3 ? 0x14 : 0xC));
            auto& SubPathString = *(FString*)(__int64(&ArenaUIExtension.WidgetClass) + (VersionInfo.EngineVersion < 5.3 ? 0x18 : 0x10));

            PackageName = FName(L"/Game/UI/Competitive/Arena/ArenaScoringHUD");
            AssetName = FName(L"ArenaScoringHUD_C");
            SubPathString = FString();
        }

        FUIExtension ShowdownUIExtension{};
        ShowdownUIExtension.Slot = PrimarySlot;
        if (VersionInfo.FortniteVersion < 23)
            ShowdownUIExtension.WidgetClass.ObjectID.AssetPathName = FName(L"/Game/UI/Frontend/Showdown/ShowdownScoringHUD.ShowdownScoringHUD_C");
        else
        {
            auto& PackageName = *(FName*)(__int64(&ShowdownUIExtension.WidgetClass) + (VersionInfo.EngineVersion < 5.3 ? 0x10 : 0x8));
            auto& AssetName = *(FName*)(__int64(&ShowdownUIExtension.WidgetClass) + (VersionInfo.EngineVersion < 5.3 ? 0x14 : 0xC));
            auto& SubPathString = *(FString*)(__int64(&ShowdownUIExtension.WidgetClass) + (VersionInfo.EngineVersion < 5.3 ? 0x18 : 0x10));

            PackageName.ComparisonIndex = FName(L"/Game/UI/Frontend/Showdown/ShowdownScoringHUD").ComparisonIndex;
            AssetName.ComparisonIndex = FName(L"ShowdownScoringHUD_C").ComparisonIndex;
            SubPathString = FString();
        }

        auto PlaylistClass = FindClass("FortPlaylistAthena");

        for (int i = 0; i < TUObjectArray::Num(); i++)
        {
            auto Object = TUObjectArray::GetObjectByIndex(i);

            if (Object && Object->IsA((UClass*)PlaylistClass))
            {
                auto Playlist = (UFortPlaylistAthena*)Object;

                if (FConfiguration::bForceRespawns)
                {
                    if (Playlist->HasbRespawnInAir())
                        Playlist->bRespawnInAir = true;
                    if (Playlist->HasRespawnHeight())
                    {
                        Playlist->RespawnHeight.Curve.CurveTable = nullptr;
                        Playlist->RespawnHeight.Curve.RowName = FName();
                        Playlist->RespawnHeight.Value = 20000;
                    }
                    if (Playlist->HasRespawnTime())
                    {
                        Playlist->RespawnTime.Curve.CurveTable = nullptr;
                        Playlist->RespawnTime.Curve.RowName = FName();
                        Playlist->RespawnTime.Value = 3;
                    }
                    Playlist->RespawnType = 1;
                    if (Playlist->HasbAllowJoinInProgress())
                        Playlist->bAllowJoinInProgress = true;

                    if (Playlist->HasbForceCameraFadeOnRespawn())
                        Playlist->bForceCameraFadeOnRespawn = true;
                }
                if (VersionInfo.FortniteVersion >= 10)
                {
                    auto Name = Object->Name.ToString();
                    if (Name.contains("Showdown"))
                        Playlist->UIExtensions.Add(Name.contains("ShowdownAlt") ? ArenaUIExtension : ShowdownUIExtension);
                }
            }
        }
    }

    if (VersionInfo.FortniteVersion < 24.30)
    {
        auto EditModeInputComponent = Memcury::Scanner::FindStringRef<const wchar_t*>(L"EditModeInputComponent0");

        auto rdataSect = Memcury::PE::Section::GetSection(".rdata");
        for (int i = 1; i < 0x5000; i++)
        {
            auto Addr = (uint8_t*)EditModeInputComponent.Get() + i;

            if (*Addr == 0x48 && *(Addr + 1) == 0x8D)
            {
                auto Rel = Memcury::Scanner(Addr).RelativeOffset(3);

                if (rdataSect.isInSection(Rel.Get()) && strcmp((char*)Rel.Get(), "CompleteBuildingEditInteraction") == 0)
                {
                    CompleteBuildingEditInteraction = Memcury::Scanner(Addr).ScanFor({ 0x48, 0x8D }, false).RelativeOffset(3).GetAs<void (*)(void*)>();
                    break;
                }
            }
        }

        auto SelectEditScanner = EditModeInputComponent;
        SelectEditScanner.ScanFor({ 0x48, 0x8D, 0x05 }, true, 1);

        if (VersionInfo.FortniteVersion < 24.30)
        {
            auto SelectResetScanner = SelectEditScanner;
            auto SelectResetAddr = SelectResetScanner.ScanFor({ 0x48, 0x8D, 0x05 }, true).RelativeOffset(3).Get();

            Hooking::Hook(SelectResetAddr, SelectReset, SelectResetOG);
        }

        if (VersionInfo.FortniteVersion < 11)
        {
            auto SelectEditAddr = SelectEditScanner.RelativeOffset(3).Get();

            Hooking::Hook(SelectEditAddr, SelectEdit, SelectEditOG);
        }

        if (VersionInfo.FortniteVersion < 15.20)
        {
            auto rdataSect = Memcury::PE::Section::GetSection(".rdata");
            for (int i = 1; i < 0x5000; i++)
            {
                auto Addr = (uint8_t*)EditModeInputComponent.Get() - i;

                if (*Addr == 0x48 && *(Addr + 1) == 0x8D)
                {
                    auto Rel = Memcury::Scanner(Addr).RelativeOffset(3);

                    if (rdataSect.isInSection(Rel.Get()) && strcmp((char*)Rel.Get(), "PerformBuildingEditInteraction") == 0)
                    {
                        auto PerformBuildingEditInteractionAddr = Memcury::Scanner(Addr).ScanFor({ 0x48, 0x8D }, false).RelativeOffset(3).Get();

                        Hooking::Hook(PerformBuildingEditInteractionAddr, PerformBuildingEditInteraction, PerformBuildingEditInteractionOG);
                        break;
                    }
                }
            }
        }
    }

    InstallGameThreadHook();

    CreateThread(0, 0, (LPTHREAD_START_ROUTINE)ClientThread, 0, 0, 0);
    GameOptions::DumpHud = DumpHudGuarded;
    GameOptions::DumpAim = DumpAimGuarded;
    CreateThread(0, 0, GameOptions::Run, 0, 0, 0);
}
