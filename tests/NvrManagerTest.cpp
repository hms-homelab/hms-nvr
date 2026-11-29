// NvrManager -> MQTT contract tests, against a throwaway broker (TestBroker.h).

#include "TestBroker.h"
#include "amcrest/NvrManager.h"
#include "mqtt/MqttClient.h"

#include <gtest/gtest.h>
#include <json/json.h>
#include <mqtt/async_client.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace hms_nvr {

// Friend of NvrManager: calls its private event handler, the same entry point
// AmcrestStream uses to report a camera that failed MAX_FAILURES_BEFORE_ALERT
// times in a row.
class NvrManagerTestAccess {
public:
    static void onCameraEvent(NvrManager& nvr, const CameraEvent& event) {
        nvr.onCameraEvent(event);
    }
};

}  // namespace hms_nvr

namespace {

using namespace std::chrono_literals;
using hms_nvr::CameraEvent;
using hms_nvr::MqttClient;
using hms_nvr::NvrManager;
using hms_nvr::NvrManagerTestAccess;
using hms_nvr_test::testBrokerUri;
using hms_nvr_test::uniqueClientId;

const std::string kAlertTopic = "hms_nvr/alert/camera_down";

struct ReceivedMessage {
    std::string payload;
    bool retained = false;
};

// Its own MQTT connection, subscribed to the alert topic, recording what arrives.
class AlertSubscriber {
public:
    AlertSubscriber(const std::string& uri, const std::string& role)
        : client_(uri, uniqueClientId(role)) {
        client_.set_message_callback([this](mqtt::const_message_ptr msg) {
            std::lock_guard<std::mutex> lock(mutex_);
            messages_.push_back({msg->get_payload_str(), msg->is_retained()});
            cv_.notify_all();
        });
        mqtt::connect_options opts;
        opts.set_clean_session(true);
        client_.connect(opts)->wait();
        client_.subscribe(kAlertTopic, 1)->wait();
    }

    ~AlertSubscriber() {
        try {
            client_.disconnect()->wait();
        } catch (const mqtt::exception&) {
        }
    }

    // Everything received so far, after waiting up to `timeout` for the first message.
    std::vector<ReceivedMessage> waitForMessages(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, timeout, [this] { return !messages_.empty(); });
        return messages_;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<ReceivedMessage> messages_;
    mqtt::async_client client_;  // last, so it is destroyed before what its callback uses
};

// Deletes any retained message on the alert topic (zero-length retained publish).
void clearRetainedAlert(const std::string& uri) {
    mqtt::async_client client(uri, uniqueClientId("clear"));
    mqtt::connect_options opts;
    opts.set_clean_session(true);
    client.connect(opts)->wait();
    auto msg = mqtt::make_message(kAlertTopic, std::string());
    msg->set_qos(1);
    msg->set_retained(true);
    client.publish(msg)->wait();
    client.disconnect()->wait();
}

class CameraDownAlertTest : public ::testing::Test {
protected:
    void SetUp() override {
        uri_ = testBrokerUri();
        if (uri_.empty()) GTEST_SKIP() << hms_nvr_test::kNoBrokerReason;
        clearRetainedAlert(uri_);  // a leftover from an earlier run must not count
    }

    void TearDown() override {
        if (!uri_.empty()) clearRetainedAlert(uri_);
    }

    std::string uri_;
};

// An alert is an event. A retained alert is replayed by the broker to every
// client that subscribes later (Home Assistant after each restart, for one),
// which then reports a camera that went down long ago as down right now.
TEST_F(CameraDownAlertTest, ReachesLiveSubscribersButIsNotRetained) {
    AlertSubscriber live(uri_, "live");

    auto mqtt = std::make_shared<MqttClient>(uniqueClientId("nvr"));
    ASSERT_TRUE(mqtt->connect(uri_, "", ""));
    {
        NvrManager nvr(mqtt, {}, false);

        CameraEvent alert;  // what AmcrestStream reports after 5 failures in a row
        alert.camera_id = "test_cam";
        alert.event_code = "ConnectionFailure";
        alert.action = "Alert";
        alert.index = 5;
        NvrManagerTestAccess::onCameraEvent(nvr, alert);

        // Disconnect first so ~NvrManager() does not publish a retained
        // hms_nvr/status "offline" to the broker.
        mqtt->disconnect();
    }

    auto delivered = live.waitForMessages(5s);
    ASSERT_EQ(delivered.size(), 1u) << "a connected subscriber did not get the alert";

    Json::Value payload;
    std::string errors;
    std::istringstream in(delivered[0].payload);
    ASSERT_TRUE(Json::parseFromStream(Json::CharReaderBuilder(), in, &payload, &errors))
        << errors;
    EXPECT_EQ(payload["camera_id"].asString(), "test_cam");
    EXPECT_EQ(payload["event"].asString(), "connection_failure");
    EXPECT_EQ(payload["failures"].asInt(), 5);

    AlertSubscriber late(uri_, "late");
    auto replayed = late.waitForMessages(2s);
    EXPECT_TRUE(replayed.empty())
        << "a subscriber that connected after the alert still got it (retain flag "
        << (!replayed.empty() && replayed[0].retained) << "): "
        << (replayed.empty() ? "" : replayed[0].payload);
}

}  // namespace
