#include "pch.h"
#include "../Public/Admin.h"
#include "../Public/GUI.h"
#include "../../FortniteGame/Public/BattleRoyaleGamePhaseLogic.h"
#include "../../FortniteGame/Public/BuildingSMActor.h"
#include "../../ImGui/imgui.h"
#include "../../ImGui/imgui_impl_dx11.h"
#include "../../ImGui/imgui_impl_win32.h"
#include "../Public/BotAI.h"
#include "../Public/Configuration.h"
#include "../Public/Events.h"
#include "../../FortniteGame/Public/LootControl.h"
#include <d3d11.h>
#include <commdlg.h>
#include <fstream>
#include <sstream>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "comdlg32.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

UINT g_ResizeWidth = 0, g_ResizeHeight = 0;

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg)
    {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED)
            return 0;
        g_ResizeWidth = (UINT)LOWORD(lParam);
        g_ResizeHeight = (UINT)HIWORD(lParam);
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU)
            return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProc(hWnd, msg, wParam, lParam);
}

auto WindowWidth = 533;
auto WindowHeight = 400;

static void DrawLootPool()
{
    static int Where = 0;
    static char Filter[64] = "";
    bool bChanged = false;

    ImGui::Separator();
    ImGui::Text("Loot pool (100%% = normal, 0%% = removed)");
    ImGui::Combo("Location", &Where, LootControl::LocationNames, LootControl::LocationCount);
    ImGui::InputText("Search", Filter, sizeof(Filter));

    {
        std::lock_guard<std::mutex> Guard(LootControl::Lock);

        if (LootControl::Items.empty())
        {
            ImGui::TextWrapped("The item list appears once the server has loaded its loot tables.");
            return;
        }

        auto Lower = [](std::string Text)
        {
            for (auto& Ch : Text)
                Ch = (char)tolower((unsigned char)Ch);
            return Text;
        };
        const std::string Wanted = Lower(Filter);

        ImGui::BeginChild("LootList", ImVec2(0, 200), ImGuiChildFlags_Borders);
        for (auto& [Key, Item] : LootControl::Items)
        {
            if (!Wanted.empty() && Lower(Item.Label).find(Wanted) == std::string::npos)
                continue;

            ImGui::PushID(Key);
            bool bIn = Item.Rate[Where] > 0;
            if (ImGui::Checkbox("##in", &bIn))
            {
                Item.Rate[Where] = bIn ? 100 : 0;
                bChanged = true;
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(Item.Label.c_str());
            ImGui::SliderInt("##rate", &Item.Rate[Where], 0, 500, "%d%%", ImGuiSliderFlags_AlwaysClamp);
            bChanged |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::PopID();
        }
        ImGui::EndChild();

        if (ImGui::Button("Reset this location"))
        {
            for (auto& [_, Item] : LootControl::Items)
                Item.Rate[Where] = 100;
            bChanged = true;
        }
    }

    // Saving takes the lock itself, so it happens after the guard is gone.
    if (bChanged)
        LootControl::Save();
}

static bool PickSettingsFile(HWND Owner, bool bSave, wchar_t (&Path)[MAX_PATH])
{
    OPENFILENAMEW Dialog{};
    Dialog.lStructSize = sizeof(Dialog);
    Dialog.hwndOwner = Owner;
    Dialog.lpstrFilter = L"Server settings (*.txt)\0*.txt\0All files\0*.*\0";
    Dialog.lpstrFile = Path;
    Dialog.nMaxFile = MAX_PATH;
    Dialog.lpstrDefExt = L"txt";
    // NOCHANGEDIR: Restart relies on the game's working folder staying put.
    Dialog.Flags = OFN_NOCHANGEDIR | (bSave ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);

    return bSave ? GetSaveFileNameW(&Dialog) : GetOpenFileNameW(&Dialog);
}

static const char* ExportSettings(HWND Owner)
{
    wchar_t Path[MAX_PATH] = L"ServerSettings.txt";
    if (!PickSettingsFile(Owner, true, Path))
        return "";

    std::ofstream Out(Path, std::ios::trunc);
    Out << "TeamSize " << FConfiguration::TeamSize << '\n'
        << "SquadFill " << (int)FConfiguration::bSquadFill << '\n'
        << "BotTeammates " << (int)FConfiguration::bBotTeammates << '\n'
        << "SniperNoSpread " << (int)FConfiguration::bSniperNoSpread << '\n'
        << "GunsLessAccurate " << (int)FConfiguration::bGunsLessAccurate << '\n'
        << "LateGame " << (int)FConfiguration::bLateGame << '\n'
        << "AutoRestart " << (int)Admin::bAutoRestart << '\n'
        << "BotDifficulty " << FConfiguration::BotDifficulty << '\n'
        << "BotCount " << FConfiguration::BotCount << '\n'
        << "BotsPerWave " << FConfiguration::AutoFillBatchSize << '\n'
        << "SecondsPerWave " << FConfiguration::AutoFillIntervalSeconds << '\n'
        << "InfiniteMats " << (int)FConfiguration::bInfiniteMats << '\n'
        << "InfiniteAmmo " << (int)FConfiguration::bInfiniteAmmo << '\n'
        << "KeepInventory " << (int)FConfiguration::bKeepInventory << '\n'
        << "Siphon " << FConfiguration::SiphonAmount << '\n'
        << "TickRate " << FConfiguration::MaxTickRate << '\n';
    LootControl::Write(Out, LootControl::Current(), "loot ");

    Out.close();
    return Out ? "Exported" : "Export failed";
}

static const char* ImportSettings(HWND Owner, bool bBeforeMatch)
{
    wchar_t Path[MAX_PATH] = L"";
    if (!PickSettingsFile(Owner, false, Path))
        return "";

    std::ifstream In(Path);
    std::map<std::string, int> Values;
    LootControl::FRates Loot;
    std::string Line;
    while (std::getline(In, Line))
    {
        std::istringstream Stream(Line);
        std::string Key;
        int Value = 0;
        if (!(Stream >> Key))
            continue;

        if (Key == "loot")
            LootControl::ParseRateLine(Stream, Loot);
        else if (Stream >> Value)
            Values[Key] = Value;
    }

    if (!Values.count("BotCount"))
        return "Not a settings file";

    auto Get = [&](const char* Key, int Now, int Low, int High)
    {
        auto Found = Values.find(Key);
        return Found == Values.end() ? Now : (Found->second < Low ? Low : (Found->second > High ? High : Found->second));
    };

    // Mode and Lategame are locked once a match is running, the same as their controls.
    if (bBeforeMatch)
    {
        const int Team = Get("TeamSize", FConfiguration::TeamSize, 1, 4);
        if (Team == 1 || Team == 2 || Team == 4)
            FConfiguration::TeamSize = Team;
        FConfiguration::bSquadFill = Get("SquadFill", FConfiguration::bSquadFill, 0, 1) != 0;
        FConfiguration::bBotTeammates = Get("BotTeammates", FConfiguration::bBotTeammates, 0, 1) != 0;
        FConfiguration::bLateGame = Get("LateGame", FConfiguration::bLateGame, 0, 1) != 0;
    }

    Admin::bAutoRestart = Get("AutoRestart", Admin::bAutoRestart, 0, 1) != 0;
    FConfiguration::BotDifficulty = Get("BotDifficulty", FConfiguration::BotDifficulty, 0, 5);
    FConfiguration::ApplyBotDifficulty();
    FConfiguration::BotCount = Get("BotCount", FConfiguration::BotCount, 1, 99);
    FConfiguration::AutoFillBatchSize = Get("BotsPerWave", FConfiguration::AutoFillBatchSize, 1, 10);
    FConfiguration::AutoFillIntervalSeconds = Get("SecondsPerWave", FConfiguration::AutoFillIntervalSeconds, 1, 10);
    FConfiguration::bInfiniteMats = Get("InfiniteMats", FConfiguration::bInfiniteMats, 0, 1) != 0;
    FConfiguration::bInfiniteAmmo = Get("InfiniteAmmo", FConfiguration::bInfiniteAmmo, 0, 1) != 0;
    FConfiguration::bKeepInventory = Get("KeepInventory", FConfiguration::bKeepInventory, 0, 1) != 0;
    FConfiguration::SiphonAmount = Get("Siphon", FConfiguration::SiphonAmount, 0, 200);
    FConfiguration::MaxTickRate = Get("TickRate", FConfiguration::MaxTickRate, 30, 120);
    FConfiguration::bSniperNoSpread = Get("SniperNoSpread", FConfiguration::bSniperNoSpread, 0, 1) != 0;
    FConfiguration::bGunsLessAccurate = Get("GunsLessAccurate", FConfiguration::bGunsLessAccurate, 0, 1) != 0;
    LootControl::Replace(Loot);

    return "Imported";
}

void GUI::Init()
{
    ImGui_ImplWin32_EnableDpiAwareness();
    float main_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));

    WNDCLASS wc{};
    wc.lpszClassName = L"4e0h GameserverWC";
    wc.lpfnWndProc = WndProc;
    RegisterClass(&wc);

    wchar_t buffer[67];
    swprintf_s(buffer,
               VersionInfo.EngineVersion >= 5.0 ? L"4e0h Gameserver (FN %.2f, UE %.1f)"
                                                : (VersionInfo.FortniteVersion >= 5.00 || VersionInfo.FortniteVersion < 1.2 ? L"4e0h Gameserver (FN %.2f, UE %.2f)" : L"4e0h Gameserver (FN %.1f, UE %.2f)"),
               VersionInfo.FortniteVersion, VersionInfo.EngineVersion);
    auto hWnd = CreateWindow(wc.lpszClassName, buffer, WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX & ~WS_THICKFRAME, 100, 100, (int)(WindowWidth * main_scale), (int)(WindowHeight * main_scale), nullptr, nullptr, nullptr,
                             nullptr);

    IDXGISwapChain* g_pSwapChain = nullptr;
    ID3D11Device* g_pd3dDevice = nullptr;
    ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;

    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT createDeviceFlags = 0;

    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL featureLevelArray[2] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_0,
    };
    HRESULT res =
        D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createDeviceFlags, featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res == DXGI_ERROR_UNSUPPORTED)
        res =
            D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, createDeviceFlags, featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res != S_OK)
        return;

    ID3D11RenderTargetView* g_mainRenderTargetView;

    ID3D11Texture2D* pBackBuffer;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
    pBackBuffer->Release();

    ShowWindow(hWnd, SW_SHOWDEFAULT);
    UpdateWindow(hWnd);
    DWORD dwMyID = ::GetCurrentThreadId();
    DWORD dwCurID = ::GetWindowThreadProcessId(hWnd, NULL);
    AttachThreadInput(dwCurID, dwMyID, TRUE);
    SetWindowPos(hWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE);
    SetWindowPos(hWnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_SHOWWINDOW | SWP_NOSIZE | SWP_NOMOVE);
    SetForegroundWindow(hWnd);
    SetFocus(hWnd);
    SetActiveWindow(hWnd);
    AttachThreadInput(dwCurID, dwMyID, FALSE);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    (void)io;
    io.IniFilename = NULL;

    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;

    ImFontConfig FontConfig;
    FontConfig.FontDataOwnedByAtlas = false;
    ImGui::GetIO().Fonts->AddFontFromMemoryTTF((void*)font, sizeof(font), 17.f, &FontConfig);

    auto& mStyle = ImGui::GetStyle();
    mStyle.WindowRounding = 0.f;
    mStyle.ItemSpacing = ImVec2(20, 6);
    mStyle.ItemInnerSpacing = ImVec2(8, 4);
    mStyle.FrameRounding = 4.5f;
    mStyle.GrabMinSize = 14.0f;
    mStyle.GrabRounding = 16.0f;
    mStyle.ScrollbarSize = 12.0f;
    mStyle.ScrollbarRounding = 16.0f;
    mStyle.ChildRounding = 8.f;

    ImGuiStyle& style = mStyle;
    style.Colors[ImGuiCol_Text] = ImVec4(0.85f, 0.95f, 0.90f, 0.80f);
    style.Colors[ImGuiCol_TextDisabled] = ImVec4(0.85f, 0.95f, 0.90f, 0.30f);
    style.Colors[ImGuiCol_TitleBg] = ImVec4(0.29f, 0.29f, 0.29f, 1.00f);
    style.Colors[ImGuiCol_TitleBgCollapsed] = ImVec4(0.20f, 0.22f, 0.27f, 0.75f);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.29f, 0.29f, 0.29f, 1.00f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.29f, 0.29f, 0.29f, 1.00f);
    style.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.43f, 0.43f, 0.43f, 0.85f);
    style.Colors[ImGuiCol_FrameBgActive] = ImVec4(0.46f, 0.46f, 0.46f, 1.00f);
    style.Colors[ImGuiCol_MenuBarBg] = ImVec4(0.20f, 0.22f, 0.27f, 0.47f);
    style.Colors[ImGuiCol_CheckMark] = ImVec4(0.67f, 0.67f, 0.67f, 1.00f);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.20f, 0.20f, 0.20f, 0.67f);
    style.Colors[ImGuiCol_SliderGrabActive] = ImVec4(0.59f, 0.59f, 0.59f, 1.00f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.25f, 0.25f, 0.25f, 0.75f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.43f, 0.43f, 0.43f, 0.85f);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.46f, 0.46f, 0.46f, 1.00f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.92f, 0.18f, 0.29f, 0.76f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.92f, 0.18f, 0.29f, 0.86f);
    style.Colors[ImGuiCol_HeaderActive] = ImVec4(0.92f, 0.18f, 0.29f, 1.00f);
    style.Colors[ImGuiCol_TextSelectedBg] = ImVec4(0.92f, 0.18f, 0.29f, 0.43f);
    style.Colors[ImGuiCol_PopupBg] = ImVec4(0.20f, 0.22f, 0.27f, 0.9f);
    style.Colors[ImGuiCol_Tab] = ImVec4(0.25f, 0.25f, 0.25f, 1.0f);
    style.Colors[ImGuiCol_TabSelected] = ImVec4(0.29f, 0.29f, 0.29f, 1.0f);
    style.Colors[ImGuiCol_TabHovered] = ImVec4(0.32f, 0.32f, 0.32f, 1.0f);

    style.ScaleAllSizes(main_scale);
    style.FontScaleDpi = main_scale;

    ImGui_ImplWin32_Init(hWnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    ImVec4 clear_color = ImVec4(0.45f, 0.55f, 0.60f, 1.00f);
    bool done = false;
    bool g_SwapChainOccluded = false;

    while (!done)
    {
        MSG msg;

        while (PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT)
                done = true;
        }

        if (done)
            break;

        if (g_SwapChainOccluded && g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
        {
            Sleep(10);
            continue;
        }

        if (g_ResizeWidth != 0 && g_ResizeHeight != 0)
        {
            g_mainRenderTargetView->Release();

            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;

            ID3D11Texture2D* pBackBuffer;
            g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
            g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
            pBackBuffer->Release();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        main_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));
        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(WindowWidth * main_scale, WindowHeight * main_scale), ImGuiCond_Always);

        ImGui::Begin("4e0h Gameserver", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar);

        static int SelectedUI = 0;
        static int hasEvent = 0;

        if (hasEvent == 0)
        {
            hasEvent = 1;
            for (auto& Event : Events::EventsArray)
            {
                if (Event.EventVersion != VersionInfo.FortniteVersion)
                    continue;

                hasEvent = 2;
            }
        }
        // Export and Import sit in the top right, above the tabs.
        {
            static const char* SettingsMessage = "";
            const auto& Style = ImGui::GetStyle();
            const float Width = ImGui::CalcTextSize("Export Settings").x + ImGui::CalcTextSize("Import Settings").x
                                + Style.FramePadding.x * 4 + Style.ItemSpacing.x;

            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(SettingsMessage);
            ImGui::SameLine(ImGui::GetWindowWidth() - Width - Style.WindowPadding.x);
            if (ImGui::Button("Export Settings"))
                SettingsMessage = ExportSettings(hWnd);
            ImGui::SameLine();
            if (ImGui::Button("Import Settings"))
                SettingsMessage = ImportSettings(hWnd, gsStatus <= Joinable);
        }

        if (ImGui::BeginTabBar(""))
        {
            if (ImGui::BeginTabItem("Main"))
            {
                SelectedUI = 0;
                ImGui::EndTabItem();
            }

            if (gsStatus == StartedMatch)
            {
                if (ImGui::BeginTabItem("Zones"))
                {
                    SelectedUI = 1;
                    ImGui::EndTabItem();
                }

                if (hasEvent == 2 && ImGui::BeginTabItem("Events"))
                {
                    SelectedUI = 2;
                    ImGui::EndTabItem();
                }
            }

            if (ImGui::BeginTabItem("Dump"))
            {
                SelectedUI = 4;
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Misc"))
            {
                SelectedUI = 3;
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Bots"))
            {
                SelectedUI = 5;
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Players"))
            {
                SelectedUI = 6;
                ImGui::EndTabItem();
            }

            if (ImGui::TabItemButton("Made by Sarah (@ustruct on Discord)"))
                ImGui::EndTabItem();

            ImGui::EndTabBar();
        }

        static char commandBuffer[1024] = { 0 };
        auto GameMode = UWorld::GetWorld() ? (AFortGameMode*)UWorld::GetWorld()->AuthorityGameMode : nullptr;
        switch (SelectedUI)
        {
        case 0:
            if (gsStatus >= Joinable)
                ImGui::BeginChild("ServerInfo", ImVec2(245 * main_scale, 130 * main_scale), ImGuiChildFlags_Borders );
            ImGui::Text((std::string("Status: ") + (gsStatus == NotReady ? (bStartRequested ? "Setting up the server..." : "Not started") : (gsStatus == Joinable ? "Joinable!" : "Match Started"))).c_str());
            if (gsStatus >= Joinable)
            {
                ImGui::Text((std::string("Player Count: ") + std::to_string(GameMode->HasAlivePlayers() ? GameMode->AlivePlayers.Num() : 0)).c_str());
                ImGui::Text((std::string("Port: ") + std::to_string(FConfiguration::Port)).c_str());

                auto Playlist = VersionInfo.FortniteVersion >= 3.5 && GameMode->HasWarmupRequiredPlayerCount()
                                    ? (GameMode->GameState->HasCurrentPlaylistInfo() ? GameMode->GameState->CurrentPlaylistInfo.BasePlaylist : GameMode->GameState->CurrentPlaylistData)
                                    : nullptr;

                if (Playlist)
                {
                    FString Name = UKismetTextLibrary::Conv_TextToString(Playlist->UIDisplayName);
                    ImGui::Text((UEAllocatedString("Playlist: ") + Name.ToString()).c_str());
                }
                ImGui::Text((std::string("Running for ") + std::to_string((int)floor(UGameplayStatics::GetTimeSeconds(GameMode))) + "s").c_str());
            }
            if (gsStatus >= Joinable)
            {
                ImGui::EndChild();
                ImGui::Spacing();
            }

            if (!bStartRequested && ImGui::Button("Start Server"))
                bStartRequested = true;

            if (gsStatus <= Joinable)
            {
                ImGui::Text("Mode (pick before players join):");
                ImGui::RadioButton("Solo", &FConfiguration::TeamSize, 1);
                ImGui::SameLine();
                ImGui::RadioButton("Duo", &FConfiguration::TeamSize, 2);
                ImGui::SameLine();
                ImGui::RadioButton("Squad", &FConfiguration::TeamSize, 4);

                bool bFill = FConfiguration::bSquadFill && FConfiguration::TeamSize > 1;
                if (ImGui::Checkbox("Squad Fill (put real players together)", &bFill))
                {
                    FConfiguration::bSquadFill = bFill;
                    // Fill needs a team to fill, so ticking it in Solo switches to Duo.
                    if (bFill && FConfiguration::TeamSize == 1)
                        FConfiguration::TeamSize = 2;
                }

                bool bMates = FConfiguration::bBotTeammates && FConfiguration::TeamSize > 1;
                if (ImGui::Checkbox("Bot teammates (fill my empty slots with bots)", &bMates))
                {
                    FConfiguration::bBotTeammates = bMates;
                    if (bMates && FConfiguration::TeamSize == 1)
                        FConfiguration::TeamSize = 2;
                }
            }
            else
                ImGui::Text("Mode: %s", FConfiguration::TeamSize == 4 ? "Squad" : (FConfiguration::TeamSize == 2 ? "Duo" : "Solo"));

            if (gsStatus <= Joinable)
                ImGui::Checkbox("Lategame", &FConfiguration::bLateGame);

            if (gsStatus == Joinable && ImGui::Button("Start Bus Early"))
            {
                BotAI::ClearBusForLaunch("the Start Bus Early button was pressed");

                if (UFortGameStateComponent_BattleRoyaleGamePhaseLogic::GetDefaultObj())
                {
                    UFortGameStateComponent_BattleRoyaleGamePhaseLogic::bStartAircraft = true;
                }
                else
                    UKismetSystemLibrary::ExecuteConsoleCommand(UWorld::GetWorld(), FString(L"startaircraft"), nullptr);
            }

            if (ImGui::Button("Restart"))
                Admin::Restart();
            ImGui::SameLine();
            {
                bool bAuto = Admin::bAutoRestart;
                if (ImGui::Checkbox("Auto restart when everyone leaves", &bAuto))
                    Admin::bAutoRestart = bAuto;
            }
            ImGui::TextWrapped("%s", Admin::GetSnapshot().LastMessage.c_str());

            ImGui::InputText("Console Command", commandBuffer, 1024);

            if (ImGui::Button("Execute"))
            {
                std::string str = commandBuffer;
                auto wstr = std::wstring(str.begin(), str.end());

                UKismetSystemLibrary::ExecuteConsoleCommand(UWorld::GetWorld(), FString(wstr.c_str()), nullptr);
            }
            break;
        case 1:
            if (ImGui::Button("Pause Safe Zone"))
            {
                UFortGameStateComponent_BattleRoyaleGamePhaseLogic::bPausedZone = true;
                if (GameMode->HasbSafeZonePaused())
                    GameMode->bSafeZonePaused = true;
                UKismetSystemLibrary::ExecuteConsoleCommand(UWorld::GetWorld(), FString(L"pausesafezone"), nullptr);
            }

            if (ImGui::Button("Resume Safe Zone"))
            {
                UFortGameStateComponent_BattleRoyaleGamePhaseLogic::bPausedZone = false;
                if (GameMode->HasbSafeZonePaused())
                    GameMode->bSafeZonePaused = false;
                UKismetSystemLibrary::ExecuteConsoleCommand(UWorld::GetWorld(), FString(L"startsafezone"), nullptr);
            }

            if (ImGui::Button("Skip Safe Zone"))
            {
                if (GameMode->HasSafeZoneIndicator())
                {
                    if (GameMode->SafeZoneIndicator)
                    {
                        GameMode->SafeZoneIndicator->SafeZoneStartShrinkTime = (float)UGameplayStatics::GetTimeSeconds(UWorld::GetWorld());
                        GameMode->SafeZoneIndicator->SafeZoneFinishShrinkTime = GameMode->SafeZoneIndicator->SafeZoneStartShrinkTime + 0.05f;
                    }
                }
                else
                {
                    auto GamePhaseLogic = UFortGameStateComponent_BattleRoyaleGamePhaseLogic::Get(UWorld::GetWorld());

                    if (GamePhaseLogic->SafeZoneIndicator)
                    {
                        GamePhaseLogic->SafeZoneIndicator->SafeZoneStartShrinkTime = (float)UGameplayStatics::GetTimeSeconds(UWorld::GetWorld());
                        GamePhaseLogic->SafeZoneIndicator->SafeZoneFinishShrinkTime = GamePhaseLogic->SafeZoneIndicator->SafeZoneStartShrinkTime + 0.05f;
                    }
                }
            }

            if (ImGui::Button("Start Shrinking Safe Zone"))
            {
                if (GameMode->HasSafeZoneIndicator())
                {
                    if (GameMode->SafeZoneIndicator)
                        GameMode->SafeZoneIndicator->SafeZoneStartShrinkTime = (float)UGameplayStatics::GetTimeSeconds(UWorld::GetWorld());
                }
                else
                {
                    auto GamePhaseLogic = UFortGameStateComponent_BattleRoyaleGamePhaseLogic::Get(UWorld::GetWorld());

                    if (GamePhaseLogic->SafeZoneIndicator)
                        GamePhaseLogic->SafeZoneIndicator->SafeZoneStartShrinkTime = (float)UGameplayStatics::GetTimeSeconds(UWorld::GetWorld());
                }
            }

            break;
        case 2:
            if (ImGui::Button("Start Event"))
                Events::StartEvent();

            break;
        case 6:
        {
            const auto Snapshot = Admin::GetSnapshot();
            if (Snapshot.Players.empty())
            {
                ImGui::Text("No real players yet.");
                break;
            }

            static int Picked = 0;
            static bool bAll = false;
            if (Picked >= (int)Snapshot.Players.size())
                Picked = 0;

            ImGui::Checkbox("Apply to all players", &bAll);
            for (int i = 0; i < (int)Snapshot.Players.size(); i++)
            {
                const auto& P = Snapshot.Players[i];
                const std::string Label = P.Name + " (team " + std::to_string(P.Team) + (P.bAlive ? ")" : ", dead)") + "##" + std::to_string(i);
                if (ImGui::Selectable(Label.c_str(), Picked == i))
                    Picked = i;
            }

            auto Each = [&](auto Action)
            {
                for (int i = 0; i < (int)Snapshot.Players.size(); i++)
                    if (bAll || i == Picked)
                        Action(Snapshot.Players[i].Controller);
            };

            static int Health = 100, Shield = 100, Count = 1;
            static char Item[256] = "WID_Sniper_AMR_Athena_SR_Ore_T03";
            static char NewName[64] = "";

            ImGui::SliderInt("Health", &Health, 1, 100);
            ImGui::SliderInt("Shield", &Shield, 0, 100);
            if (ImGui::Button("Set health and shield"))
                Each([&](void* C) { Admin::SetVitals(C, (float)Health, (float)Shield); });
            if (ImGui::Button("God on"))
                Each([](void* C) { Admin::God(C, true); });
            ImGui::SameLine();
            if (ImGui::Button("God off"))
                Each([](void* C) { Admin::God(C, false); });

            ImGui::InputText("Item ID", Item, sizeof(Item));
            ImGui::InputInt("Amount", &Count);
            if (Count < 1)
                Count = 1;
            if (ImGui::Button("Give item"))
                Each([&](void* C) { Admin::Give(C, Item, Count); });
            ImGui::SameLine();
            if (ImGui::Button("Max materials"))
                Each([](void* C)
                {
                    for (auto Name : { "WoodItemData", "StoneItemData", "MetalItemData" })
                        Admin::Give(C, Name, 999);
                });
            ImGui::SameLine();
            if (ImGui::Button("Max ammo"))
                Each([](void* C)
                {
                    for (auto Name : { "AthenaAmmoDataBulletsLight", "AthenaAmmoDataBulletsMedium", "AthenaAmmoDataBulletsHeavy",
                                       "AthenaAmmoDataShells", "AmmoDataRockets" })
                        Admin::Give(C, Name, 999);
                });

            if (ImGui::Button("Launch into sky"))
                Each([](void* C) { Admin::Launch(C); });
            ImGui::SameLine();
            if (ImGui::Button("Bring others here"))
                for (const auto& P : Snapshot.Players)
                    if (P.Controller != Snapshot.Players[Picked].Controller)
                        Admin::TeleportTo(P.Controller, Snapshot.Players[Picked].Controller);
            if (ImGui::Button("Chest"))
                Each([](void* C) { Admin::SpawnChest(C); });
            ImGui::SameLine();
            if (ImGui::Button("Supply drop"))
                Each([](void* C) { Admin::SpawnSupplyDrop(C, 3000.f); });

            ImGui::InputText("New name", NewName, sizeof(NewName));
            if (ImGui::Button("Rename selected") && NewName[0])
                Admin::Rename(Snapshot.Players[Picked].Controller, NewName);

            ImGui::TextWrapped("%s", Snapshot.LastMessage.c_str());
            break;
        }
        case 5:
        {
            static const char* Names[6] = { "Stupid", "Bad", "Normal", "Ok", "Pro", "Extreme" };
            static const char* About[6] = {
                "Very slow to react, barely aims, jogs, never builds.",
                "Slow and inaccurate, jogs, never builds.",
                "Sprints, rarely builds, one ramp at most, no skybases.",
                "Sharper aim, builds sometimes, up to two ramps.",
                "Fast and accurate, builds often, up to four ramps and skybases.",
                "Near-instant reactions, almost never misses, builds nearly every fight."
            };

            if (ImGui::SliderInt("Skill", &FConfiguration::BotDifficulty, 0, 5, Names[FConfiguration::BotDifficulty], ImGuiSliderFlags_NoInput))
                FConfiguration::ApplyBotDifficulty();

            ImGui::TextWrapped("%s", About[FConfiguration::BotDifficulty]);

            ImGui::Separator();
            ImGui::SliderInt("Bots", &FConfiguration::BotCount, 1, 99, "%d", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SliderInt("Bots per wave", &FConfiguration::AutoFillBatchSize, 1, 10, "%d", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SliderInt("Seconds per wave", &FConfiguration::AutoFillIntervalSeconds, 1, 10, "%d", ImGuiSliderFlags_AlwaysClamp);
            break;
        }
        case 3:
            ImGui::Checkbox("Infinite Materials", &FConfiguration::bInfiniteMats);
            ImGui::Checkbox("Infinite Ammo", &FConfiguration::bInfiniteAmmo);
            ImGui::Checkbox("Keep Inventory", &FConfiguration::bKeepInventory);

            ImGui::SliderInt("Siphon Amount:", &FConfiguration::SiphonAmount, 0, 200);
            ImGui::SliderInt("Tick Rate:", &FConfiguration::MaxTickRate, 30, 120);

            if (ImGui::Button("Reset Builds"))
            {
                TArray<ABuildingSMActor*> Builds;
                Utils::GetAll<ABuildingSMActor>(Builds);

                for (auto& Build : Builds)
                    if (Build->bPlayerPlaced)
                        Build->K2_DestroyActor();

                Builds.Free();
            }

            if (ImGui::Button("Destroy Floor Loot"))
            {
                TArray<AFortPickupAthena*> Pickups;
                Utils::GetAll<AFortPickupAthena>(Pickups);

                for (auto& Pickup : Pickups)
                    Pickup->K2_DestroyActor();

                Pickups.Free();
            }
            ImGui::Checkbox("100% sniper accuracy", &FConfiguration::bSniperNoSpread);
            ImGui::Checkbox("1.6 gun accuracy", &FConfiguration::bGunsLessAccurate);
            if (ImGui::SliderFloat("Time of day", &FConfiguration::TimeOfDay, 0.f, 100.f, "%.1f", ImGuiSliderFlags_AlwaysClamp))
                FConfiguration::bTimeOfDayChanged = true;
            DrawLootPool();
            break;
        case 4:
            static auto PlaylistClass = UFortPlaylistAthena::StaticClass();

            if (ImGui::Button("Dump Items"))
            {
                std::stringstream ss;

                ss << "Generated by 4e0h Gameserver (https://github.com/plooshi/4e0h Gameserver)\n";
                char version[6];

                sprintf_s(version, VersionInfo.FortniteVersion >= 5.00 || VersionInfo.FortniteVersion < 1.2 ? "%.2f" : "%.1f", VersionInfo.FortniteVersion);
                ss << "Fortnite version: " << version << "\n\n";

                auto RarityEnum = EFortRarity::StaticEnum();
                for (int i = 0; i < TUObjectArray::Num(); i++)
                {
                    auto Object = TUObjectArray::GetObjectByIndex(i);
                    if (!Object || !Object->Class || Object->IsDefaultObject() || !Object->IsA<UFortWorldItemDefinition>())
                        continue;
                    auto Item = (UFortWorldItemDefinition*)Object;

                    FString Name = UKismetTextLibrary::Conv_TextToString(Item->HasDisplayName() ? Item->DisplayName : Item->ItemName);

                    ss << "- " << UKismetSystemLibrary::GetPathName(Item).ToString() << "\n";
                    ss << "-     Name: " << (Name.GetData() ? Name.ToString() : "None") << "\n";

                    auto Names = *(TArray<TPair<FName, int64>>*)(__int64(RarityEnum) + 0x40);

                    for (int i = 0; i < Names.Num(); i++)
                    {
                        auto& Pair = Names[i];
                        auto& Name = Pair.Key();
                        auto& Value = Pair.Value();

                        if (Value == Item->Rarity)
                        {
                            auto str = Name.ToString();
                            auto colcolIdx = str.find_last_of("::");

                            auto RealName = colcolIdx == -1 ? str : str.substr(colcolIdx + 1);

                            ss << "-     Rarity: " << RealName << "\n";
                        }
                    }
                }

                std::ofstream of("DumpedItems.txt", std::ios::trunc);

                of << ss.str();
                of.close();
            }
            else if (PlaylistClass && ImGui::Button("Dump Playlists"))
            {
                std::stringstream ss;

                ss << "Generated by 4e0h Gameserver (https://github.com/plooshi/4e0h Gameserver)\n";
                char version[6];

                sprintf_s(version, VersionInfo.FortniteVersion >= 5.00 || VersionInfo.FortniteVersion < 1.2 ? "%.2f" : "%.1f", VersionInfo.FortniteVersion);
                ss << "Fortnite version: " << version << "\n\n";

                auto RarityEnum = EFortRarity::StaticEnum();
                for (int i = 0; i < TUObjectArray::Num(); i++)
                {
                    auto Object = TUObjectArray::GetObjectByIndex(i);
                    if (!Object || !Object->Class || Object->IsDefaultObject() || !Object->IsA<UFortPlaylistAthena>())
                        continue;
                    auto Playlist = (UFortPlaylistAthena*)Object;

                    FString Name = UKismetTextLibrary::Conv_TextToString(Playlist->UIDisplayName);

                    ss << "- " << UKismetSystemLibrary::GetPathName(Playlist).ToString() << "\n";
                    ss << "-     Name: " << (Name.GetData() ? Name.ToString() : "None") << "\n";
                    if (Playlist->HasMaxPlayers())
                        ss << "-     Max players: " << std::to_string(Playlist->MaxPlayers) << "\n";
                    if (Playlist->HasMaxSquadSize())
                        ss << "-     Squad size: " << std::to_string(Playlist->MaxSquadSize) << "\n";
                }

                std::ofstream of("DumpedPlaylists.txt", std::ios::trunc);

                of << ss.str();
                of.close();
            }

            break;
        }

        ImGui::End();

        ImGui::Render();
        const float clear_color_with_alpha[4] = { clear_color.x * clear_color.w, clear_color.y * clear_color.w, clear_color.z * clear_color.w, clear_color.w };
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color_with_alpha);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        HRESULT hr = g_pSwapChain->Present(1, 0);
        g_SwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    g_pSwapChain->Release();
    g_pd3dDeviceContext->Release();
    g_pd3dDevice->Release();
    DestroyWindow(hWnd);
    UnregisterClass(wc.lpszClassName, wc.hInstance);
    TerminateProcess(GetCurrentProcess(), 0);
}
