#pragma once
#include <string>

// LAN / VPN matchmaking over UDP, used by both DLLs. No game or Windows headers here.
namespace Matchmaking
{
    // UDP port that servers listen on for searches. The game port is sent back in the reply.
    constexpr int DiscoveryPort = 7776;

    // Server: answer searches for a server listening on GamePort. Safe to call again for a new match.
    void Host(int GamePort, bool bCloseWhenMatchStarts);

    // Server: lets searches be answered on the game port too, so one tunnel is enough.
    // Hook ws2_32's recvfrom with this detour, storing the original in GameSocketOriginal().
    void* GameSocketDetour();
    void** GameSocketOriginal();

    // Server: the bus has left.
    void MatchStarted();

    // Client: search until a joinable server is found. Returns at once.
    void Search();
    void Cancel();
    bool IsSearching();

    // Client: true once, when a search has found a server.
    bool TakeResult(std::string& Address, int& GamePort);
}
