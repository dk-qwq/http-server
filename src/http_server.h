#pragma once

#include <sys/epoll.h>

#include <string>
#include <cstdint>
#include <thread>
#include <unordered_map>
#include <functional>
#include <utility>
#include <mutex>
#include <atomic>
#include <memory>

#include "http_message.h"
#include "connection.h"
#include "config.h"

using HttpRequestHandler_t = std::function<HttpResponse(const HttpRequest&)>;

class HttpServer {
public:
    explicit HttpServer(const std::string& host, const std::uint16_t& port);
    ~HttpServer() = default;

    HttpServer(HttpServer&&) = delete;
    HttpServer& operator=(HttpServer&&) = delete;

    void Start();
    void Stop();

    void RegisterHttpRequestHandler(const std::string& path, HttpMethod method,
                                    const HttpRequestHandler_t& callback) {
        RegisterHttpRequestHandler(Uri(path), method, callback);
    }

    void RegisterHttpRequestHandler(const Uri& uri, HttpMethod method,
                                    const HttpRequestHandler_t& callback) {
        request_handlers_[uri].insert(std::make_pair(method, callback));
    }

private:
    static constexpr int KBackLogSiz = 1000;

    static constexpr size_t kThreadPollSize = 5;
    static constexpr size_t kMaxConnections = 10000;
    static constexpr size_t kMaxEvents = 10000;
    
    std::atomic<bool> running_;

    std::string host_;
    std::uint16_t port_;
    int server_fd_;
    std::thread listener_thread_;
    std::thread epoll_thread_[kThreadPollSize];
    int epoll_fd_[kThreadPollSize];
    epoll_event events_[kThreadPollSize][kMaxEvents];

    std::map<Uri, std::map<HttpMethod, HttpRequestHandler_t>> request_handlers_;

    // The registry owns each socket. Exactly one worker borrows it through epoll.
    std::mutex clients_mutex_;
    std::unordered_map<int, std::unique_ptr<Connection>> clients_;
    
    void SetUpEpoll();
    void Listen();
    void ProcessEvent(int worker_id);
    void HandlerEpollEvent(int epoll_fd, std::uint32_t event, Connection* connection);
    bool ControlEpollEvent(int epoll_fd, int op, int fd,
                                 std::uint32_t event = 0);

    HttpResponse HandlerHttpRequest(const HttpRequest& request);
};
