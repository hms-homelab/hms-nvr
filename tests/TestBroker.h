#pragma once

// The MQTT tests need a THROWAWAY broker: they publish camera-down alerts and
// take over client ids, so on a real broker every alert consumer would see it.
// They are skipped unless HMS_NVR_TEST_MQTT=host:port is set, for example:
//
//   docker run --rm -d --name hms-nvr-test-mqtt -p 127.0.0.1:18831:1883 eclipse-mosquitto:2 mosquitto -c /mosquitto-no-auth.conf
//   HMS_NVR_TEST_MQTT=127.0.0.1:18831 ./build/run_tests

#include <unistd.h>

#include <cstdlib>
#include <string>

namespace hms_nvr_test {

inline const char* const kNoBrokerReason =
    "HMS_NVR_TEST_MQTT not set (host:port of a throwaway MQTT broker)";

// "tcp://host:port" from HMS_NVR_TEST_MQTT, or "" when it is not set.
inline std::string testBrokerUri() {
    const char* env = std::getenv("HMS_NVR_TEST_MQTT");
    if (env == nullptr || *env == '\0') return "";
    std::string address(env);
    return address.find("://") == std::string::npos ? "tcp://" + address : address;
}

inline std::string uniqueClientId(const std::string& role) {
    return "hms_nvr_test_" + role + "_" + std::to_string(::getpid());
}

}  // namespace hms_nvr_test
