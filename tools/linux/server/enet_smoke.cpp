#include <enet/enet.h>
#include <cstdio>

int main()
{
    if (enet_initialize() != 0) {
        std::fprintf(stderr, "ENet initialization failed\n");
        return 1;
    }

    ENetAddress address{};

    if (enet_address_set_host(&address, "127.0.0.1") != 0) {
        enet_deinitialize();
        return 1;
    }

    address.port = 0;

    ENetHost* server = enet_host_create(
        &address, 2, 2, 0, 0
    );

    if (!server) {
        std::fprintf(stderr, "ENet host creation failed\n");
        enet_deinitialize();
        return 1;
    }

    std::printf(
        "Native ENet host created successfully on UDP port %u\n",
        static_cast<unsigned>(server->address.port)
    );

    enet_host_destroy(server);
    enet_deinitialize();

    return 0;
}
