// A smoke test of a running server (tools/build-linux-server.sh --test): several clients of this process connect as the
// game does (ENet, the key exchange, the sealed Hello), and one's game message must reach every other one as the server
// relays it: [id][sender][payload]. It says nothing about a game: only that this build speaks the protocol.
//
//   server-smoke <port> <players>
#include <enet/enet.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "common/api/net/Kex.h"
#include "common/api/net/Net.h"
#include "common/api/protocol/Protocol.h"
#include "common/config/version/Version.h"
#include "common/lib/util/Util.h"

using namespace coop;

namespace {

struct Client {
    ENetHost* host = nullptr;
    ENetPeer* peer = nullptr;
    crypto::KexPair pair;
    net::KexHello hello;
    crypto::Channel channel;
    bool secure = false, welcomed = false;
    uint8_t id = 0xFF;
    std::string name;
    std::vector<std::vector<uint8_t>> relayed;  // the game messages it got
    int joinsSeen = 0;

    void Send(uint8_t ch, const Writer& w) {
        std::vector<uint8_t> sealed;
        channel.Seal(w.Data(), w.Size(), sealed);
        ENetPacket* p = net::MakePacket(sealed.data(), sealed.size(), ch);
        if (enet_peer_send(peer, ch, p) != 0) enet_packet_destroy(p);
    }

    bool Service(std::string& error) {
        ENetEvent ev;
        while (enet_host_service(host, &ev, 0) > 0) {
            if (ev.type == ENET_EVENT_TYPE_CONNECT) {
                pair = crypto::NewKexPair();
                hello = net::NewKexHello(pair, false);
                Writer w(proto::C_HELLO);
                hello.Write(w);
                ENetPacket* p = net::MakePacket(w.Data(), w.Size(), proto::CH_RELIABLE);
                enet_peer_send(peer, proto::CH_RELIABLE, p);
            } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
                error = name + ": the server ended the connection";
                return false;
            } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                std::vector<uint8_t> data(ev.packet->data, ev.packet->data + ev.packet->dataLength);
                enet_packet_destroy(ev.packet);
                if (!secure) {
                    if (data.empty() || data[0] != proto::S_KEX) {
                        error = name + ": no key exchange answer (message " + std::to_string(data.empty() ? -1 : data[0]) + ")";
                        return false;
                    }
                    net::KexReply reply;
                    Reader r(data.data() + 1, data.size() - 1);
                    if (!reply.Read(r) || !net::ClientFinish(pair, hello, reply, nullptr, channel)) {
                        error = name + ": the key exchange failed";
                        return false;
                    }
                    secure = true;
                    proto::Hello h;
                    h.protocol = kProtocolVersion;
                    h.version = COOP_VERSION_STR;
                    h.name = name;
                    h.exeSize = kSupportedExeSize;
                    Writer w(proto::C_HELLO);
                    h.Write(w);
                    Send(proto::CH_RELIABLE, w);
                    continue;
                }
                std::vector<uint8_t> open;
                if (!channel.Open(data.data(), data.size(), open) || open.empty()) {
                    error = name + ": a sealed packet did not open";
                    return false;
                }
                uint8_t msg = open[0];
                Reader r(open.data() + 1, open.size() - 1);
                if (msg == proto::S_WELCOME) {
                    proto::Welcome w;
                    if (!w.Read(r)) {
                        error = name + ": the welcome does not read";
                        return false;
                    }
                    id = w.yourId, welcomed = true;
                    // in the game: the server keeps states from a player that is still loading
                    Writer st(proto::C_STATUS);
                    st.U8(proto::STATUS_INGAME);
                    Send(proto::CH_RELIABLE, st);
                } else if (msg == proto::S_REJECT) {
                    error = name + ": refused: " + r.Str(512) + " / " + r.Str(512);
                    return false;
                } else if (msg == proto::S_PLAYER_JOIN) ++joinsSeen;
                else if (proto::IsRelayed(msg)) relayed.push_back(open);
            }
        }
        return true;
    }
};

}  // namespace

int main(int argc, char** argv) {
    int port = argc > 1 ? atoi(argv[1]) : kDefaultPort, players = argc > 2 ? atoi(argv[2]) : 2;
    if (!net::Init()) return 2;
    std::vector<Client> clients(players);
    ENetAddress to{};
    enet_address_set_host(&to, "127.0.0.1");
    to.port = (enet_uint16)port;
    for (int i = 0; i < players; ++i) {
        Client& c = clients[i];
        c.name = "smoke" + std::to_string(i + 1);
        c.host = enet_host_create(nullptr, 1, proto::CH_COUNT, 0, 0);
        if (!c.host) return 2;
        enet_host_compress_with_range_coder(c.host);
        c.peer = enet_host_connect(c.host, &to, proto::CH_COUNT, 0);
    }
    auto run = [&](int ms, auto done) {
        std::string error;
        for (uint64_t until = NowMs() + ms; NowMs() < until;) {
            for (Client& c : clients)
                if (!c.Service(error)) {
                    printf("FAIL %s\n", error.c_str());
                    exit(1);
                }
            if (done()) return true;
            usleep(2000);
        }
        return false;
    };
    if (!run(8000, [&] {
            for (Client& c : clients)
                if (!c.welcomed) return false;
            return true;
        })) {
        int in = 0;
        for (Client& c : clients) in += c.welcomed;
        printf("FAIL only %d of %d players were welcomed\n", in, players);
        return 1;
    }
    std::string ids;
    for (Client& c : clients) ids += std::to_string(c.id) + " ";
    printf("ok   %d players welcomed, ids %s\n", players, ids.c_str());
    run(300, [] { return false; });  // every status has reached the server

    // the first one's state reaches every other one, with its id put in by the server
    const uint8_t payload[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    for (int k = 0; k < 2; ++k) {
        Client& from = clients[k ? players - 1 : 0];
        for (Client& c : clients) c.relayed.clear();
        Writer w(k ? proto::G_PLAYER_SPAWN : proto::G_PLAYER_ONFOOT);
        w.Raw(payload, sizeof(payload));
        from.Send(k ? proto::CH_RELIABLE : proto::CH_STATE, w);
        bool all = run(3000, [&] {
            for (Client& c : clients)
                if (&c != &from && c.relayed.empty()) return false;
            return true;
        });
        if (!all) {
            printf("FAIL a %s message of player %d did not reach every other player\n", k ? "reliable" : "state", from.id);
            return 1;
        }
        for (Client& c : clients) {
            if (&c == &from) {
                if (!c.relayed.empty()) {
                    printf("FAIL the sender got its own message back\n");
                    return 1;
                }
                continue;
            }
            const auto& m = c.relayed[0];
            if (m.size() != 2 + sizeof(payload) || m[1] != from.id || memcmp(m.data() + 2, payload, sizeof(payload)) != 0) {
                printf("FAIL %s got another message than the one sent (%zu bytes, sender %d)\n", c.name.c_str(), m.size(), m.size() > 1 ? m[1] : -1);
                return 1;
            }
        }
        printf("ok   a %s message of player %d reached the %d others unchanged\n", k ? "reliable" : "state", from.id, players - 1);
    }
    // leave as a game that closes does; the server's own goodbye to each is not a failure now
    for (Client& c : clients) enet_peer_disconnect(c.peer, proto::kByeLeaving);
    for (uint64_t until = NowMs() + 300; NowMs() < until; usleep(2000))
        for (Client& c : clients) {
            ENetEvent ev;
            while (enet_host_service(c.host, &ev, 0) > 0)
                if (ev.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(ev.packet);
        }
    printf("PASS\n");
    return 0;
}
