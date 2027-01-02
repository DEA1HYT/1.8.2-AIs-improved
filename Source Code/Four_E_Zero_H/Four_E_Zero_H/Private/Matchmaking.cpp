// Built without the precompiled header: winsock2.h has to come before windows.h.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>
#include "../Public/Matchmaking.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace
{
    const char* const kQuery = "4E0H1 WHO";
    // Extra servers to ask, one "address" or "address:port" per line. Names and IPv4 numbers both work.
    const char* const kServerList = "C:\\4e0h\\servers.txt";

    // Internet servers that are always checked, after this PC and the local network.
    const char* const kInternetServers[] = { "sincerely-honourable.tun.ply.gg:32816", "147.185.221.218:32816" };

    std::atomic<bool> GHosting{ false };
    std::atomic<bool> GOpen{ true };
    std::atomic<bool> GCloseOnStart{ true };
    std::atomic<int> GGamePort{ 7777 };

    std::atomic<unsigned> GSearch{ 0 };   // bumped to end the running search
    std::atomic<bool> GSearching{ false };
    std::mutex GResultLock;
    std::string GResultAddress;
    int GResultPort = 0;

    bool StartWinsock()
    {
        WSADATA Data;
        return WSAStartup(MAKEWORD(2, 2), &Data) == 0;
    }

    void Reply(SOCKET Socket, const sockaddr* To, int ToSize)
    {
        char Text[64];
        const int Length = snprintf(Text, sizeof(Text), "4E0H1 HERE %d %d", GGamePort.load(), GOpen.load() ? 1 : 0);
        sendto(Socket, Text, Length, 0, To, ToSize);
    }

    using RecvFromFn = int (WSAAPI*)(SOCKET, char*, int, int, sockaddr*, int*);
    RecvFromFn GRecvFromOG = nullptr;

    // The game's own receive call: answer searches and keep them away from the game.
    int WSAAPI GameRecvFrom(SOCKET Socket, char* Buffer, int Size, int Flags, sockaddr* From, int* FromSize)
    {
        for (;;)
        {
            const int Received = GRecvFromOG(Socket, Buffer, Size, Flags, From, FromSize);
            const int QueryLength = (int)strlen(kQuery);

            if (Received != QueryLength || !From || !FromSize || memcmp(Buffer, kQuery, QueryLength) != 0)
                return Received;

            Reply(Socket, From, *FromSize);

            // A peek leaves the packet queued, so take it out before reading on.
            if (Flags & MSG_PEEK)
                GRecvFromOG(Socket, Buffer, Size, Flags & ~MSG_PEEK, From, FromSize);
        }
    }

    void Answer(SOCKET Socket)
    {
        for (;;)
        {
            char Buffer[64] = {};
            sockaddr_in From{};
            int FromSize = sizeof(From);
            const int Received = recvfrom(Socket, Buffer, sizeof(Buffer) - 1, 0, (sockaddr*)&From, &FromSize);

            if (Received <= 0)
            {
                Sleep(50);
                continue;
            }

            if (strcmp(Buffer, kQuery) != 0)
                continue;

            Reply(Socket, (const sockaddr*)&From, FromSize);
        }
    }

    sockaddr_in At(unsigned long Address, int Port)
    {
        sockaddr_in Out{};
        Out.sin_family = AF_INET;
        Out.sin_port = htons((u_short)Port);
        Out.sin_addr.s_addr = Address;
        return Out;
    }

    // This PC and the broadcast address of every adapter (LAN, Radmin, Hamachi, ZeroTier).
    std::vector<sockaddr_in> LocalTargets()
    {
        std::vector<sockaddr_in> Out;
        auto Add = [&Out](unsigned long Address) { Out.push_back(At(Address, Matchmaking::DiscoveryPort)); };

        Add(htonl(INADDR_LOOPBACK));
        Add(htonl(INADDR_BROADCAST));

        ULONG Size = 16 * 1024;
        std::vector<unsigned char> Memory;
        ULONG Result = ERROR_BUFFER_OVERFLOW;

        for (int Try = 0; Try < 3 && Result == ERROR_BUFFER_OVERFLOW; Try++)
        {
            Memory.resize(Size);
            Result = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                          nullptr, (IP_ADAPTER_ADDRESSES*)Memory.data(), &Size);
        }

        if (Result == NO_ERROR)
        {
            for (auto Adapter = (IP_ADAPTER_ADDRESSES*)Memory.data(); Adapter; Adapter = Adapter->Next)
            {
                if (Adapter->OperStatus != IfOperStatusUp || Adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
                    continue;

                for (auto Unicast = Adapter->FirstUnicastAddress; Unicast; Unicast = Unicast->Next)
                {
                    const int Bits = Unicast->OnLinkPrefixLength;

                    if (Bits <= 0 || Bits >= 31)
                        continue;

                    const auto Ip = ntohl(((sockaddr_in*)Unicast->Address.lpSockaddr)->sin_addr.s_addr);
                    Add(htonl(Ip | (0xFFFFFFFFu >> Bits)));
                }
            }
        }

        return Out;
    }

    // Looks up "address" or "address:port" and adds it.
    void AddServer(std::vector<sockaddr_in>& Out, std::string Line)
    {
        while (!Line.empty() && (Line.back() == '\r' || Line.back() == ' ' || Line.back() == '\t'))
            Line.pop_back();

        int Port = Matchmaking::DiscoveryPort;
        const auto Colon = Line.rfind(':');

        if (Colon != std::string::npos)
        {
            Port = atoi(Line.c_str() + Colon + 1);
            Line.resize(Colon);
        }

        if (Line.empty() || Port <= 0 || Port > 65535)
            return;

        addrinfo Hints{};
        Hints.ai_family = AF_INET;
        Hints.ai_socktype = SOCK_DGRAM;
        addrinfo* Found = nullptr;

        if (getaddrinfo(Line.c_str(), nullptr, &Hints, &Found) != 0 || !Found)
            return;

        Out.push_back(At(((sockaddr_in*)Found->ai_addr)->sin_addr.s_addr, Port));
        freeaddrinfo(Found);
    }

    std::vector<sockaddr_in> InternetTargets()
    {
        std::vector<sockaddr_in> Out;

        for (const char* Server : kInternetServers)
            AddServer(Out, Server);

        std::ifstream List(kServerList);
        std::string Line;

        while (std::getline(List, Line))
            AddServer(Out, Line);

        return Out;
    }

    // One round of asking. A server on this PC wins, otherwise the first to answer.
    bool Ask(SOCKET Socket, const std::vector<sockaddr_in>& Targets, int WaitMs, std::string& Address, int& GamePort)
    {
        for (const sockaddr_in& To : Targets)
            sendto(Socket, kQuery, (int)strlen(kQuery), 0, (const sockaddr*)&To, sizeof(To));

        bool bFound = false;
        const ULONGLONG Deadline = GetTickCount64() + WaitMs;
        while (GetTickCount64() < Deadline)
        {
            fd_set Read;
            FD_ZERO(&Read);
            FD_SET(Socket, &Read);
            timeval Wait{ 0, 100000 };

            if (select((int)Socket + 1, &Read, nullptr, nullptr, &Wait) <= 0)
                continue;

            char Buffer[64] = {};
            sockaddr_in From{};
            int FromSize = sizeof(From);

            if (recvfrom(Socket, Buffer, sizeof(Buffer) - 1, 0, (sockaddr*)&From, &FromSize) <= 0)
                continue;

            int Port = 0, Open = 0;

            if (sscanf_s(Buffer, "4E0H1 HERE %d %d", &Port, &Open) != 2 || !Open || Port <= 0 || Port > 65535)
                continue;

            const bool bLocal = From.sin_addr.s_addr == htonl(INADDR_LOOPBACK);
            char Text[INET_ADDRSTRLEN] = {};

            if ((!bFound || bLocal) && inet_ntop(AF_INET, &From.sin_addr, Text, sizeof(Text)))
            {
                Address = Text;
                // A reply from the game port itself may have come through a tunnel: join the address it came from.
                GamePort = ntohs(From.sin_port) == Matchmaking::DiscoveryPort ? Port : ntohs(From.sin_port);
                bFound = true;

                if (bLocal)
                    break;
            }
        }

        return bFound;
    }

    void SearchThread(unsigned Id)
    {
        SOCKET Socket = INVALID_SOCKET;

        if (StartWinsock())
            Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

        if (Socket != INVALID_SOCKET)
        {
            const BOOL Yes = TRUE;
            setsockopt(Socket, SOL_SOCKET, SO_BROADCAST, (const char*)&Yes, sizeof(Yes));

            while (GSearch.load() == Id)
            {
                std::string Address;
                int Port = 0;

                // Local servers first; the internet ones only when nothing local answered.
                if (Ask(Socket, LocalTargets(), 1000, Address, Port) ||
                    (GSearch.load() == Id && Ask(Socket, InternetTargets(), 2000, Address, Port)))
                {
                    std::lock_guard<std::mutex> Lock(GResultLock);

                    if (GSearch.load() == Id)
                    {
                        GResultAddress = Address;
                        GResultPort = Port;
                        GSearching = false;
                    }

                    break;
                }

                Sleep(1000);
            }

            closesocket(Socket);
        }
        else if (GSearch.load() == Id)
            GSearching = false;
    }
}

void Matchmaking::Host(int GamePort, bool bCloseWhenMatchStarts)
{
    GGamePort = GamePort;
    GCloseOnStart = bCloseWhenMatchStarts;
    GOpen = true;

    if (GHosting.exchange(true))
        return;

    SOCKET Socket = INVALID_SOCKET;

    if (StartWinsock())
        Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    sockaddr_in Address{};
    Address.sin_family = AF_INET;
    Address.sin_port = htons(DiscoveryPort);
    Address.sin_addr.s_addr = htonl(INADDR_ANY);

    if (Socket == INVALID_SOCKET || bind(Socket, (const sockaddr*)&Address, sizeof(Address)) != 0)
    {
        printf("[MATCHMAKING] Could not open UDP port %d (error %d).\n", DiscoveryPort, WSAGetLastError());

        if (Socket != INVALID_SOCKET)
            closesocket(Socket);

        GHosting = false;
        return;
    }

    printf("[MATCHMAKING] Visible to players on UDP port %d.\n", DiscoveryPort);
    std::thread(Answer, Socket).detach();
}

void* Matchmaking::GameSocketDetour()
{
    return (void*)GameRecvFrom;
}

void** Matchmaking::GameSocketOriginal()
{
    return (void**)&GRecvFromOG;
}

void Matchmaking::MatchStarted()
{
    if (GCloseOnStart)
        GOpen = false;
}

void Matchmaking::Search()
{
    std::lock_guard<std::mutex> Lock(GResultLock);
    GResultAddress.clear();
    GSearching = true;
    std::thread(SearchThread, ++GSearch).detach();
}

void Matchmaking::Cancel()
{
    std::lock_guard<std::mutex> Lock(GResultLock);
    ++GSearch;
    GResultAddress.clear();
    GSearching = false;
}

bool Matchmaking::IsSearching()
{
    return GSearching;
}

bool Matchmaking::TakeResult(std::string& Address, int& GamePort)
{
    std::lock_guard<std::mutex> Lock(GResultLock);

    if (GResultAddress.empty())
        return false;

    Address = GResultAddress;
    GamePort = GResultPort;
    GResultAddress.clear();
    return true;
}
