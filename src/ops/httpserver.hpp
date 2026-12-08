#pragma once

#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace scopes
{
struct HttpRequest
{
    std::string method;
    std::string path;
    std::string query;
    std::string body;
    std::map<std::string, std::string> headers;
};

struct HttpResponse
{
    int status = 200;
    std::string contentType = "text/plain";
    std::string body;
    bool websocket = false;
    // The WebSocket's channel: broadcast() sends to "events" (the default), broadcastBinary() to
    // its own channel.
    std::string channel = "events";
    // Extra response headers (CSP of the widget routes, CORS of /widgets).
    std::vector<std::pair<std::string, std::string>> headers{};
};

using HttpHandler = std::function<HttpResponse(HttpRequest const&)>;

class HttpServer
{
public:
    HttpServer();
    ~HttpServer();
    HttpServer(HttpServer const&) = delete;
    HttpServer& operator=(HttpServer const&) = delete;

    void start(int port, HttpHandler handler);
    void stop();
    [[nodiscard]] int port() const;
    void broadcast(std::string const& text);
    // A binary message to the WebSockets of `channel`. A client still sending an earlier one
    // skips this one (the newest wins; a slow client gets fewer, none is dropped for it).
    void broadcastBinary(std::string const& data, std::string const& channel);
    // Open WebSockets of `channel`.
    [[nodiscard]] int subscribers(std::string const& channel) const;

private:
    struct Impl;
    Impl* impl_;
};
} // namespace scopes
