// Built without the precompiled header: winsock2.h has to come before windows.h.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <atomic>
#include <string>
#include <thread>
#include "../Public/MapPicture.h"
#include "../Public/PlayerIcon.h"
#include "../Public/RarityPictures.h"
#include "../Public/CompassPicture.h"
#include "../Public/ExtraPicture.h"
#include "../Public/MapServer.h"

#pragma comment(lib, "ws2_32.lib")

namespace
{
    std::atomic<int> GHits{ 0 };
    std::atomic<int> GIconHits{ 0 };
    std::atomic<int> GArrowHits{ 0 };
    std::atomic<int> GCompassHits{ 0 };
    std::atomic<int> GExtraHits{ 0 };
    std::atomic<int> GRarityHits[5]{};

    bool SendAll(SOCKET Client, const char* Data, int Size)
    {
        while (Size > 0)
        {
            const int Sent = send(Client, Data, Size, 0);
            if (Sent <= 0)
                return false;
            Data += Sent;
            Size -= Sent;
        }
        return true;
    }

    void Serve(SOCKET Listener)
    {
        for (;;)
        {
            const SOCKET Client = accept(Listener, nullptr, nullptr);
            if (Client == INVALID_SOCKET)
            {
                Sleep(100);
                continue;
            }

            const DWORD Timeout = 5000;
            setsockopt(Client, SOL_SOCKET, SO_RCVTIMEO, (const char*)&Timeout, sizeof(Timeout));
            setsockopt(Client, SOL_SOCKET, SO_SNDTIMEO, (const char*)&Timeout, sizeof(Timeout));

            char Request[4096];
            const int Received = recv(Client, Request, sizeof(Request), 0);
            if (Received > 0)
            {
                // The file name in the request says which picture is wanted.
                const std::string Line(Request, Received);
                const char* Body = (const char*)kMapPicture;
                int Size = (int)sizeof(kMapPicture);
                const char* Type = "image/jpeg";
                std::atomic<int>* Count = &GHits;

                if (Line.find("FourEZeroH_players.png") != std::string::npos)
                {
                    Body = (const char*)kPlayerIcon;
                    Size = (int)sizeof(kPlayerIcon);
                    Type = "image/png";
                    Count = &GIconHits;
                }
                else if (Line.find("FourEZeroH_arrow.png") != std::string::npos)
                {
                    Body = (const char*)kMapArrow;
                    Size = (int)sizeof(kMapArrow);
                    Type = "image/png";
                    Count = &GArrowHits;
                }

                if (Line.find("FourEZeroH_compass.png") != std::string::npos)
                {
                    Body = (const char*)kCompass;
                    Size = (int)sizeof(kCompass);
                    Type = "image/png";
                    Count = &GCompassHits;
                }

                if (Line.find("FourEZeroH_extra.png") != std::string::npos)
                {
                    Body = (const char*)kExtra;
                    Size = (int)sizeof(kExtra);
                    Type = "image/png";
                    Count = &GExtraHits;
                }

                const unsigned char* Rarities[5] = { kRarity0, kRarity1, kRarity2, kRarity3, kRarity4 };
                const int RaritySizes[5] = { (int)sizeof(kRarity0), (int)sizeof(kRarity1), (int)sizeof(kRarity2),
                    (int)sizeof(kRarity3), (int)sizeof(kRarity4) };
                for (int n = 0; n < 5; n++)
                    if (Line.find("FourEZeroH_rarity" + std::to_string(n) + ".png") != std::string::npos)
                    {
                        Body = (const char*)Rarities[n];
                        Size = RaritySizes[n];
                        Type = "image/png";
                        Count = &GRarityHits[n];
                    }

                const std::string Header = std::string("HTTP/1.1 200 OK\r\nContent-Type: ") + Type +
                    "\r\nContent-Length: " + std::to_string(Size) + "\r\nConnection: close\r\n\r\n";

                if (SendAll(Client, Header.c_str(), (int)Header.size()) && SendAll(Client, Body, Size))
                    (*Count)++;
            }

            shutdown(Client, SD_SEND);
            closesocket(Client);
        }
    }

    int Open()
    {
        WSADATA Data{};
        if (WSAStartup(MAKEWORD(2, 2), &Data) != 0)
            return 0;

        const SOCKET Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (Listener == INVALID_SOCKET)
            return 0;

        sockaddr_in Address{};
        Address.sin_family = AF_INET;
        Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Address.sin_port = 0;   // any free port
        int Length = sizeof(Address);

        if (bind(Listener, (const sockaddr*)&Address, sizeof(Address)) != 0 || listen(Listener, 4) != 0 ||
            getsockname(Listener, (sockaddr*)&Address, &Length) != 0)
        {
            closesocket(Listener);
            return 0;
        }

        std::thread(Serve, Listener).detach();
        return ntohs(Address.sin_port);
    }
}

int MapServer::Start()
{
    static const int Port = Open();
    return Port;
}

int MapServer::Hits()
{
    return GHits;
}

int MapServer::IconHits()
{
    return GIconHits;
}

int MapServer::RarityHits(int Rarity)
{
    return GRarityHits[Rarity];
}

int MapServer::CompassHits()
{
    return GCompassHits;
}

int MapServer::ExtraHits()
{
    return GExtraHits;
}

int MapServer::ArrowHits()
{
    return GArrowHits;
}
