#include "endpoints/deferred_response.h"

#include <chrono>
#include <future>
#include <memory>
#include <semaphore>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <crow.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "util/http/http_client.h"

namespace Endpoints {
namespace {

using ::testing::HasSubstr;
using namespace std::chrono_literals;

// A server with one thread for its connections, so a handler that waited would
// be seen to block the rest.
struct LateServer {
    LateServer() {
        app.loglevel(crow::LogLevel::Critical);
        CROW_ROUTE(app, "/late")([this](const crow::request& request, crow::response& response) {
            response.set_header("X-Handler", "yes");
            late.push_back(std::make_shared<DeferredResponse>(request, response));
            asked.release();
        });
        CROW_ROUTE(app, "/dropped")([](const crow::request& request, crow::response& response) {
            DeferredResponse dropped(request, response);
        });
        CROW_ROUTE(app, "/released")([](const crow::request& request, crow::response& response) {
            {
                DeferredResponse deferred(request, response);
                deferred.Release();
                deferred.Finish(crow::response(500));
            }
            response.code = 202;
            response.end();
        });
        CROW_ROUTE(app, "/now")([] { return "now"; });
        done = app.bindaddr("127.0.0.1").port(0).concurrency(2).run_async();
        app.wait_for_server_start();
        url = "http://127.0.0.1:" + std::to_string(app.port());
    }
    ~LateServer() {
        late.clear();
        app.stop();
        done.wait();
    }

    Http::HttpResponse Get(const std::string& path) {
        Http::HttpRequest request;
        request.url = url + path;
        request.method = "GET";
        request.timeoutMilliseconds = 10'000;
        return Http::MakeHttpClient()->Execute(request);
    }
    std::future<Http::HttpResponse> GetLater(const std::string& path) {
        return std::async(std::launch::async, [this, path] { return Get(path); });
    }

    // Sends `text` as it is and returns the socket, to read from or to close.
    std::unique_ptr<asio::ip::tcp::socket> Raw(const std::string& text) {
        auto socket = std::make_unique<asio::ip::tcp::socket>(context);
        socket->connect({asio::ip::make_address("127.0.0.1"), app.port()});
        asio::write(*socket, asio::buffer(text));
        return socket;
    }

    crow::SimpleApp app;
    asio::io_context context;
    std::vector<std::shared_ptr<DeferredResponse>> late;  // read after `asked`
    std::counting_semaphore<> asked{0};
    std::future<void> done;
    std::string url;
};

crow::response Answer(int code, const std::string& body) {
    crow::response answer(code, body);
    answer.set_header("X-Answer", "late");
    return answer;
}

TEST(DeferredResponseTest, AnswersFromAnotherThreadWhileOthersAreServed) {
    LateServer server;
    std::future<Http::HttpResponse> late = server.GetLater("/late");
    ASSERT_TRUE(server.asked.try_acquire_for(5s));
    EXPECT_EQ(server.Get("/now").body, "now") << "nothing waits for the late one";
    EXPECT_EQ(late.wait_for(0s), std::future_status::timeout);
    std::thread([&] {
        server.late[0]->Finish(Answer(201, "at last"));
        server.late[0]->Finish(Answer(500, "again"));
    }).join();
    const Http::HttpResponse answer = late.get();
    EXPECT_EQ(answer.statusCode, 201);
    EXPECT_EQ(answer.body, "at last");
}

TEST(DeferredResponseTest, HeadersOfBothAreSent) {
    LateServer server;
    auto socket = server.Raw("GET /late HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    ASSERT_TRUE(server.asked.try_acquire_for(5s));
    server.late[0]->Finish(Answer(200, "body"));
    std::string text;
    asio::error_code ended;
    asio::read(*socket, asio::dynamic_buffer(text), ended);
    EXPECT_THAT(text, HasSubstr("X-Handler: yes"));
    EXPECT_THAT(text, HasSubstr("X-Answer: late"));
    EXPECT_THAT(text, ::testing::EndsWith("body"));
}

TEST(DeferredResponseTest, ABrowserThatLeftIsNoTrouble) {
    LateServer server;
    for (int i = 0; i < 20; ++i) {
        auto socket = server.Raw("GET /late HTTP/1.1\r\nHost: x\r\n\r\n");
        ASSERT_TRUE(server.asked.try_acquire_for(5s));
        socket->close();
        // Some finish before the server has seen it go, some after.
        if (i % 2 == 0) std::this_thread::sleep_for(10ms);
        server.late[i]->Finish(Answer(200, std::string(100'000, 'x')));
    }
    EXPECT_EQ(server.Get("/now").body, "now");
}

TEST(DeferredResponseTest, ASecondRequestOnTheSameConnectionIsNoTrouble) {
    LateServer server;
    auto socket = server.Raw("GET /late HTTP/1.1\r\nHost: x\r\n\r\nGET /now HTTP/1.1\r\nHost: x\r\n\r\n");
    ASSERT_TRUE(server.asked.try_acquire_for(5s));
    std::this_thread::sleep_for(10ms);
    server.late[0]->Finish(Answer(200, "first"));
    EXPECT_EQ(server.Get("/now").body, "now");
}

TEST(DeferredResponseTest, OneNobodyAnswersIs503) {
    LateServer server;
    EXPECT_EQ(server.Get("/dropped").statusCode, 503);
}

TEST(DeferredResponseTest, OneThatWasReleasedIsTheHandlers) {
    LateServer server;
    EXPECT_EQ(server.Get("/released").statusCode, 202);
}

TEST(DeferredResponseTest, WithoutAServerItAnswersAtOnce) {
    crow::request request;
    crow::response response;
    response.set_header("X-Handler", "yes");
    DeferredResponse deferred(request, response);
    deferred.Finish(Answer(201, "body"));
    EXPECT_EQ(response.code, 201);
    EXPECT_EQ(response.body, "body");
    EXPECT_EQ(response.get_header_value("X-Handler"), "yes");
    EXPECT_EQ(response.get_header_value("X-Answer"), "late");
    EXPECT_TRUE(response.is_completed());
}

}  // namespace
}  // namespace Endpoints
