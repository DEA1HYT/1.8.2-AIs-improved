// Built without the precompiled header: winsock2.h has to come before windows.h.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <atomic>
#include <string>
#include <thread>
#include "../Public/MapPicture.h"
#include "../Public/MapServer.h"

#pragma comment(lib, "ws2_32.lib")

namespace
{
    std::atomic<int> GHits{ 0 };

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
            if (recv(Client, Request, sizeof(Request), 0) > 0)
            {
                const std::string Header = "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: " +
                    std::to_string(sizeof(kMapPicture)) + "\r\nConnection: close\r\n\r\n";

                if (SendAll(Client, Header.c_str(), (int)Header.size()) &&
                    SendAll(Client, (const char*)kMapPicture, (int)sizeof(kMapPicture)))
                    GHits++;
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
