// ConfigLoader defaults are generic.
//
// An MQTT setting the config file leaves out falls back to localhost with no
// credentials, never to the details of one particular installation.

#include "ConfigLoader.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <string>
#include <unistd.h>

using hms_nvr::ConfigLoader;

namespace {

// load() refuses a config without cameras, so every test config carries one.
const char* const kOneCamera =
    "cameras:\n"
    "  - id: \"test_cam\"\n"
    "    host: \"192.0.2.20\"\n"
    "    password: \"x\"\n";

std::string writeConfig(const std::string& body) {
    std::string path = "/tmp/hms-nvr-config-test-" + std::to_string(::getpid()) + ".yaml";
    std::ofstream(path) << body << kOneCamera;
    return path;
}

}  // namespace

TEST(ConfigLoader, AConfigWithoutMqttCredentialsGetsNoBuiltInOnes) {
    const std::string path = writeConfig("mqtt:\n  client_id: \"hms_nvr_test\"\n");
    const auto config = ConfigLoader::load(path);
    std::remove(path.c_str());

    EXPECT_EQ(config.mqtt_broker, "localhost");
    EXPECT_TRUE(config.mqtt_username.empty()) << "default username: " << config.mqtt_username;
    EXPECT_TRUE(config.mqtt_password.empty()) << "a password is compiled in as the default";
}

TEST(ConfigLoader, CredentialsInTheConfigFileStillWin) {
    const std::string path = writeConfig(
        "mqtt:\n  broker: \"192.0.2.10\"\n  username: \"user\"\n  password: \"secret\"\n");
    const auto config = ConfigLoader::load(path);
    std::remove(path.c_str());

    EXPECT_EQ(config.mqtt_broker, "192.0.2.10");
    EXPECT_EQ(config.mqtt_username, "user");
    EXPECT_EQ(config.mqtt_password, "secret");
}
