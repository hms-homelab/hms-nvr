// MqttClient threading contract: a Paho callback must never wait on a lock that
// another thread holds while calling into Paho.
//
// Paho runs the connection callbacks (connection lost, connected) on its
// receive thread while holding its own internal lock, and MqttClient's
// publish() and isConnected() hold connection_mutex_ while calling into Paho.
// A callback that waits on connection_mutex_ closes the cycle: both threads
// block for good, events stop and the health endpoint hangs.
//
// The replay holds connection_mutex_ on one thread, the way publish() and
// isConnected() do, keeps calling isConnected() under it, and has the broker
// drop the connection (another connection takes over its client id) so Paho
// reports the loss and reconnects. It runs in a child process (a gtest death
// test) with every wait bounded, so the old code fails within seconds instead
// of hanging the suite. Needs a throwaway broker (TestBroker.h).

#include "TestBroker.h"
#include "mqtt/MqttClient.h"

#include <gtest/gtest.h>
#include <mqtt/async_client.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

namespace hms_nvr {

// Friend of MqttClient: the lock publish() and isConnected() hold while calling
// into Paho, and the client id the broker knows the connection by.
class MqttClientTestAccess {
public:
    static std::recursive_mutex& connectionMutex(MqttClient& client) {
        return client.connection_mutex_;
    }
    static std::string brokerClientId(MqttClient& client) {
        return client.client_->get_client_id();
    }
};

}  // namespace hms_nvr

namespace {

using namespace std::chrono_literals;
using hms_nvr::MqttClient;
using hms_nvr::MqttClientTestAccess;

[[noreturn]] void exitWith(int code, const std::string& message) {
    std::fprintf(stderr, "%s\n", message.c_str());
    std::fflush(stderr);
    std::_Exit(code);
}

bool waitForPhase(const std::atomic<int>& phase, int wanted, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (phase.load() < wanted) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(10ms);
    }
    return true;
}

// Connects with `clientId` over a plain socket (MQTT 3.1.1 CONNECT, no Paho, so
// it shares nothing with the client under test), which makes the broker drop
// the older connection that uses the same id. True once the broker accepted it.
bool takeOverClientId(const std::string& uri, const std::string& clientId) {
    const std::string hostPort = uri.substr(uri.find("://") + 3);
    const auto colon = hostPort.rfind(':');
    if (colon == std::string::npos) return false;

    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(hostPort.substr(0, colon).c_str(), hostPort.substr(colon + 1).c_str(),
                    &hints, &found) != 0) {
        return false;
    }
    const int fd = socket(found->ai_family, found->ai_socktype, found->ai_protocol);
    const bool connected = fd >= 0 && ::connect(fd, found->ai_addr, found->ai_addrlen) == 0;
    freeaddrinfo(found);
    if (!connected) {
        if (fd >= 0) ::close(fd);
        return false;
    }

    // Protocol "MQTT" level 4, clean session, keep-alive 60 s, then the client id.
    std::string body("\x00\x04MQTT\x04\x02\x00\x3c", 10);
    body += static_cast<char>(clientId.size() >> 8);
    body += static_cast<char>(clientId.size() & 0xff);
    body += clientId;
    bool accepted = false;
    if (body.size() <= 127) {  // fits a one-byte remaining length
        const std::string packet = std::string(1, '\x10') + static_cast<char>(body.size()) + body;
        timeval timeout{5, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        unsigned char connack[4] = {};
        accepted = ::send(fd, packet.data(), packet.size(), 0) == static_cast<ssize_t>(packet.size())
                   && ::recv(fd, connack, sizeof connack, MSG_WAITALL) == 4
                   && connack[0] == 0x20 && connack[3] == 0x00;
    }
    ::close(fd);
    return accepted;
}

// Runs in the death-test child and never returns. Exits 0 once the connection
// went down and came back while another thread held connection_mutex_.
[[noreturn]] void replayReconnectWhileLockIsHeld(const std::string& uri) {
    // Last-resort bound for the waits that have no timeout of their own.
    std::thread([] {
        std::this_thread::sleep_for(40s);
        exitWith(2, "TIMEOUT: the replay did not finish within 40 s");
    }).detach();

    // Leaked on purpose: once deadlocked it can be neither used nor destroyed.
    auto* client = new MqttClient(hms_nvr_test::uniqueClientId("lock"));
    if (!client->connect(uri, "", "")) exitWith(3, "could not connect to the test broker");

    // -1 = starting, 0 = holding the lock, 1 = saw the drop, 2 = saw the reconnect
    std::atomic<int> phase{-1};
    std::thread([client, &phase] {
        std::lock_guard<std::recursive_mutex> hold(MqttClientTestAccess::connectionMutex(*client));
        phase = 0;
        while (client->isConnected()) std::this_thread::sleep_for(10ms);
        phase = 1;
        while (!client->isConnected()) std::this_thread::sleep_for(10ms);
        phase = 2;
    }).detach();
    if (!waitForPhase(phase, 0, 5s)) exitWith(4, "the holder thread never got connection_mutex_");

    if (!takeOverClientId(uri, MqttClientTestAccess::brokerClientId(*client))) {
        exitWith(5, "the broker did not accept the takeover connection");
    }

    // Paho sees the drop within milliseconds; its reconnect takes a few seconds.
    if (!waitForPhase(phase, 1, 5s) || !waitForPhase(phase, 2, 20s)) {
        exitWith(1, std::string("DEADLOCK: while another thread held connection_mutex_ the "
                                "connection callbacks never got through (")
                        + (phase.load() < 1 ? "the drop was never seen" : "the reconnect was never seen")
                        + ")");
    }
    exitWith(0, "reconnected while another thread held connection_mutex_");
}

// Named *DeathTest so gtest runs it before the other tests.
TEST(MqttClientDeathTest, ConnectionCallbacksDoNotWaitOnConnectionMutex) {
    const std::string uri = hms_nvr_test::testBrokerUri();
    if (uri.empty()) GTEST_SKIP() << hms_nvr_test::kNoBrokerReason;

    // The child re-executes this binary instead of forking a process that may
    // already run Paho threads.
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT(replayReconnectWhileLockIsHeld(uri), ::testing::ExitedWithCode(0),
                "reconnected while another thread held connection_mutex_");
}

}  // namespace
