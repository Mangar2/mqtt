#include <catch2/catch_test_macros.hpp>

#include "httplib.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

#include "yaha/remote_service/remote_service_component.h"

namespace {

using std::chrono::steady_clock;

constexpr const char* kLocalHost{"127.0.0.1"};
constexpr const char* kMappingPath{"/remoteservice/mapping"};
constexpr int kHttpStatusOk{200};
constexpr int kHttpStatusInternalServerError{500};

/// FileStore mock. The port is bound on construction, so clients can connect immediately.
class MappingServer {
public:
    MappingServer(const int port, const int statusCode) {
        server_.Get(kMappingPath, [this, statusCode](const httplib::Request&, httplib::Response& response) {
            ++requestCount_;
            response.status = statusCode;
            response.set_content(
                R"({"services":[{"path":"/light","devices":{"kitchen":"house/kitchen/light/set"}}]})",
                "application/json");
        });
        if (port == 0) {
            port_ = server_.bind_to_any_port(kLocalHost);
        } else {
            port_ = server_.bind_to_port(kLocalHost, port) ? port : -1;
        }
        REQUIRE(port_ > 0);
        serverThread_ = std::thread([this]() { server_.listen_after_bind(); });
        server_.wait_until_ready();
    }

    ~MappingServer() {
        server_.stop();
        serverThread_.join();
    }

    MappingServer(const MappingServer&) = delete;
    MappingServer& operator=(const MappingServer&) = delete;
    MappingServer(MappingServer&&) = delete;
    MappingServer& operator=(MappingServer&&) = delete;

    [[nodiscard]] int port() const { return port_; }
    [[nodiscard]] int requestCount() const { return requestCount_.load(); }

private:
    httplib::Server server_;
    std::thread serverThread_;
    std::atomic<int> requestCount_{0};
    int port_{0};
};

[[nodiscard]] int findUnusedPort() {
    httplib::Server probeServer;
    return probeServer.bind_to_any_port(kLocalHost);
}

[[nodiscard]] yaha::RemoteServiceConfig makeConfig(const int port) {
    yaha::RemoteServiceConfig config{};
    config.fileStoreHost = kLocalHost;
    config.fileStorePort = static_cast<std::uint16_t>(port);
    config.mappingKeyPath = kMappingPath;
    return config;
}

[[nodiscard]] yaha::RemoteServiceCommandRequest makeRequest(const std::string& deviceId) {
    return {.path = "/light", .deviceId = deviceId, .state = yaha::Value{std::string{"on"}}, .token = "token"};
}

} // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("remote_service_retry_loads_mapping_after_filestore_becomes_available", "[remote_service]") {
    const int port = findUnusedPort();
    yaha::RemoteServiceComponent component{makeConfig(port)};
    component.setPublishCallback([](const yaha::Message&) { return yaha::PublishResult::ok(); });

    component.run();
    REQUIRE(component.publishCommand(makeRequest("kitchen")).status
            == yaha::RemoteServiceCommandStatus::ServiceNotFound);

    const MappingServer fileStore{port, kHttpStatusOk};
    component.retryMappingLoadIfDue(steady_clock::now() + yaha::kInitialMappingRetryDelay);

    CHECK(component.publishCommand(makeRequest("kitchen")).isSuccess());
    component.close();
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("remote_service_retry_waits_with_doubling_delay", "[remote_service]") {
    const MappingServer fileStore{0, kHttpStatusInternalServerError};
    yaha::RemoteServiceComponent component{makeConfig(fileStore.port())};

    const auto beforeRun = steady_clock::now();
    component.run();
    REQUIRE(fileStore.requestCount() == 1);

    component.retryMappingLoadIfDue(beforeRun);
    CHECK(fileStore.requestCount() == 1);

    const auto firstRetry = steady_clock::now() + yaha::kInitialMappingRetryDelay;
    component.retryMappingLoadIfDue(firstRetry);
    CHECK(fileStore.requestCount() == 2);

    component.retryMappingLoadIfDue(firstRetry + yaha::kInitialMappingRetryDelay);
    CHECK(fileStore.requestCount() == 2);

    component.retryMappingLoadIfDue(firstRetry + 2 * yaha::kInitialMappingRetryDelay);
    CHECK(fileStore.requestCount() == 3);
    component.close();
}

TEST_CASE("remote_service_retry_stops_after_successful_load", "[remote_service]") {
    const MappingServer fileStore{0, kHttpStatusOk};
    yaha::RemoteServiceComponent component{makeConfig(fileStore.port())};

    component.run();
    component.retryMappingLoadIfDue(steady_clock::now() + std::chrono::hours{1});

    CHECK(fileStore.requestCount() == 1);
    component.close();
}

TEST_CASE("remote_service_retry_does_nothing_when_not_running", "[remote_service]") {
    const MappingServer fileStore{0, kHttpStatusInternalServerError};
    yaha::RemoteServiceComponent component{makeConfig(fileStore.port())};
    const auto farFuture = steady_clock::now() + std::chrono::hours{1};

    component.retryMappingLoadIfDue(farFuture);
    CHECK(fileStore.requestCount() == 0);

    component.run();
    component.close();
    component.retryMappingLoadIfDue(farFuture);
    CHECK(fileStore.requestCount() == 1);
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("remote_service_logs_rejected_command_reason", "[remote_service]") {
    const MappingServer fileStore{0, kHttpStatusOk};
    yaha::RemoteServiceComponent component{makeConfig(fileStore.port())};

    std::ostringstream captured{};
    std::streambuf* const originalBuffer = std::cerr.rdbuf(captured.rdbuf());
    (void)component.publishCommand(makeRequest("garage"));
    component.run();
    (void)component.publishCommand(makeRequest("two\nlines" + std::string(100U, 'x') + "end"));
    std::cerr.rdbuf(originalBuffer);

    const std::string logText = captured.str();
    CHECK(logText.find("reason=mapping_not_loaded path=/light deviceId=garage\n") != std::string::npos);
    CHECK(logText.find("reason=service_not_found path=/light deviceId=two?linesx") != std::string::npos);
    CHECK(logText.find("end") == std::string::npos);
    component.close();
}
