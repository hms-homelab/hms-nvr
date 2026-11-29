# Changelog

All notable changes to this project will be documented in this file.

## [Unreleased]

### Fixed
- MQTT settings the config file leaves out now fall back to generic defaults: `localhost` and no credentials. A config that sets them behaves exactly as before.
- `hms-nvr.service` orders itself after `mosquitto.service` instead of wanting and ordering after `emqx.service`, runs as a dedicated `hms-nvr` account and has no machine-specific working directory. The install steps create the account.
- Example addresses in the README, `config/hms-nvr.yaml.example` and code comments are documentation addresses (192.0.2.x) instead of private LAN addresses.

### Added
- `tests/ConfigLoaderTest.cpp`: a config without MQTT credentials gets none built in, and credentials in the config still win.

## [1.1.2] - 2026-11-28

### Fixed
- Camera-down alerts are no longer retained. `hms_nvr/alert/camera_down` was published with the retain flag, so the broker kept the last alert and replayed it to every client that subscribed later: each Home Assistant restart re-delivered an old alert and fired its camera-down notification again. An alert is an event, so it now goes out with `retain=false`, like the motion and doorbell events. `hms_nvr/status` stays retained (it is state). A retained alert left on a broker by an earlier version stays there until cleared: `mosquitto_pub -h <broker> -t hms_nvr/alert/camera_down -r -n`.
- MQTT deadlock: Paho runs the connection callbacks on its receive thread while holding its own lock, and the connection-lost and reconnected handlers then waited on `MqttClient`'s `connection_mutex_`, which `publish()` and `isConnected()` hold while calling into Paho. A publish or health check that met a (re)connect blocked both threads for good: no more events and a hung health endpoint. It could hit at startup (the first status publish racing the initial connect callback) and on any broker reconnect; the 1.1.1 QoS and timeout changes did not remove it. The handlers now only set an atomic flag and never take the lock.
- Version strings aligned: the startup banner said v1.1.0, the health endpoint `version` said 1.0.0 and `CMakeLists.txt` said 1.1.0. All now say 1.1.2, matching `VERSION`.

### Added
- First tests (configure with `-DBUILD_TESTS=ON`). They need a throwaway MQTT broker given in `HMS_NVR_TEST_MQTT` and are skipped when it is unset:
  - `tests/NvrManagerTest.cpp`: drives a camera-down alert through `NvrManager` and checks that a connected subscriber gets it while one that subscribes afterwards does not.
  - `tests/MqttClientTest.cpp`: holds `connection_mutex_` on one thread while the broker drops the connection and Paho reconnects. It runs in a child process with every wait bounded, so a deadlock fails it within seconds instead of hanging.

## [1.1.1] - 2026-05-06

### Fixed
- MQTT publish deadlock on startup: `client_->publish()` with QoS 1 could block indefinitely when EMQX dropped the connection between `connect()` and `NvrManager::start()`, leaving paho's internal reconnect loop holding a mutex. Status publishes (`hms_nvr/status`) downgraded to QoS 0 (fire-and-forget); all QoS > 0 publishes now use `wait_for(5s)` to guarantee they cannot block forever.

## [1.1.0] - 2026-03-08

### Fixed
- Add `&heartbeat=5` to event stream URL — cameras send keepalives every 5s, preventing false 120s timeout disconnects during quiet periods
- Filter heartbeat lines in stream parser to avoid log noise
- Enable `MessageEnable=true` on cameras that had it disabled (required for HTTP event stream to receive events)

## [1.0.0] - 2026-03-08

### Added
- Amcrest camera HTTP event stream long-polling with libcurl digest auth
- Multi-camera support with per-camera event filtering
- MQTT publishing for motion start/stop, doorbell, and connection failure events
- Configurable `publish_motion_stop` flag (for YOLO recording window compatibility)
- Connection failure alerting after consecutive failures (`hms_nvr/alert/camera_down`)
- Health endpoint with per-camera status (connected, has_events, failure count)
- Automatic reconnection with configurable delay
- YAML configuration with camera credentials and event stream settings
- Systemd service file with TimeoutStopSec for graceful curl cleanup
- Docker multi-stage build (Debian Trixie) with GHCR publishing
- Multi-arch support (amd64 + arm64)
