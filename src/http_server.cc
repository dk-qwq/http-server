#include "http_server.h"

#include <sys/epoll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstring>

#include <iostream>
#include <stdexcept>
#include <chrono>
#include <memory>

#include "http_message.h"
#include "connection.h"

HttpServer::HttpServer(const std::string& host, const std::uint16_t& port)
    :running_(false),
    host_(host),
    port_(port),
    server_fd_(-1) {

}

void HttpServer::Start() {
    if((server_fd_ = socket(AF_INET, SOCK_STREAM, 0)) < 0) {
        throw std::runtime_error("Failed to create socket");
    }

    int flag = fcntl(server_fd_, F_GETFL);
    fcntl(server_fd_, F_SETFL, flag | O_NONBLOCK);


    sockaddr_in address;
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = inet_addr(host_.c_str());
    address.sin_port = htons(port_);

    if(bind(server_fd_, (sockaddr *)&address, sizeof(address)) < 0) {
        throw std::runtime_error("Failed to bind");
    }

    if(listen(server_fd_, KBackLogSiz) < 0) {
        throw std::runtime_error("Failed to listen");
    }

    running_ = true;
    SetUpEpoll();
    listener_thread_ = std::thread(&HttpServer::Listen, this);

    for(int i = 0; i < kThreadPollSize; i++) {
        epoll_thread_[i] = std::thread(&HttpServer::ProcessEvent, this, i);
    }
}

void HttpServer::Stop(){
    if(!running_.exchange(false)) return;
    listener_thread_.join();

    for(int i = 0; i < kThreadPollSize; i++) {
        epoll_thread_[i].join();
        close(epoll_fd_[i]);
    }
    // All producers and borrowers have stopped, including idle clients.
    clients_.clear();
    close(server_fd_);
    server_fd_ = -1;
}

void HttpServer::SetUpEpoll() {
    for(int i = 0; i < kThreadPollSize; i++) {
        if((epoll_fd_[i] = epoll_create1(0)) < 0) {
            throw std::runtime_error("Fail to create epoll");
        }
    }
}

void HttpServer::Listen() {
    int client_fd, next_worker_index = 0;

    std::unique_ptr<Connection> connection;    

    bool active = true;

    while(running_) {
        if(!active) {
            std::this_thread::sleep_for(
                std::chrono::microseconds(100)
            );
        }

        client_fd = accept4(server_fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if(client_fd == -1) {
            active = false;
            continue;
        }

        std::cout << "new client connection" << std::endl;
        
        active = true;

        connection = std::make_unique<Connection>(
            client_fd,
            [this](const HttpRequest& request) -> HttpResponse {
                return this->HandlerHttpRequest(request);
            }
        );

        {
            std::lock_guard lock(clients_mutex_);
            clients_.emplace(client_fd, std::move(connection));
            if(!ControlEpollEvent(epoll_fd_[next_worker_index], EPOLL_CTL_ADD, client_fd, EPOLLIN)) {
                clients_.erase(client_fd);
                continue;
            }
        }

        next_worker_index++;
        if(next_worker_index == kThreadPollSize) next_worker_index = 0;
        
    }
}

void HttpServer::ProcessEvent(int worker_id) {
    int epoll_fd = epoll_fd_[worker_id];
    epoll_event* events = events_[worker_id];

    while(running_) {
        int nfds = epoll_wait(epoll_fd, events, kMaxEvents, 20);
        for(int i = 0; i < nfds; i++) {
            Connection* connection;
            {
                std::lock_guard lock(clients_mutex_);
                auto it = clients_.find(events[i].data.fd);
                if(it == clients_.end()) continue;
                connection = it->second.get();
            }
            auto flags = events[i].events;
            if(flags & (EPOLLHUP | EPOLLERR)) {
                connection->handler_close();
            } else {
                HandlerEpollEvent(epoll_fd, flags, connection);
            }
            if(connection->Closing()) {
                int fd = connection->fd();
                ControlEpollEvent(epoll_fd, EPOLL_CTL_DEL, fd);
                std::lock_guard lock(clients_mutex_);
                clients_.erase(fd);
            }
        }
    }
}

void HttpServer::HandlerEpollEvent(int epoll_fd, std::uint32_t event, Connection* connection) {
    // only EPOLLIN / EPOLLOUT
    int fd = connection->fd();

    try{
        if(event & EPOLLIN) {
            if(connection->Reading() != true) {
                throw std::logic_error("ConnectionState is not in expectation");
            }
            connection->handler_read();
        }
        else if(event & EPOLLOUT) {
            if(connection->Writing() != true) {
                throw std::logic_error("ConnectionState is not in expectation");
            }
            connection->handler_write();
        }
    } catch(const std::logic_error& e) {
        std::cerr << "Logic error in HandlerEpollEvent: " << e.what() << std::endl;
        connection->handler_close();
    }

    if(connection->Closing()) return;
    auto interest = connection->Reading() ? EPOLLIN : EPOLLOUT;
    if(!ControlEpollEvent(epoll_fd, EPOLL_CTL_MOD, fd, interest)) {
        connection->handler_close();
    }
}

bool HttpServer::ControlEpollEvent(int epoll_fd, int op, int fd, std::uint32_t event) {
    epoll_event ev{};
    ev.events = event;
    ev.data.fd = fd;
    if(epoll_ctl(epoll_fd, op, fd, op == EPOLL_CTL_DEL ? nullptr : &ev) == 0) return true;
    std::cerr << "epoll_ctl failed for fd " << fd << std::endl;
    return false;
}

HttpResponse HttpServer::HandlerHttpRequest(const HttpRequest& request) {
    auto it = request_handlers_.find(request.uri());
    if(it == request_handlers_.end()) {
        return HttpResponse(HttpStatusCode::NotFound);
    }

    auto callback_it = it->second.find(request.method());
    if(callback_it == (it->second).end()) {
        return HttpResponse(HttpStatusCode::MethodNotAllowed);
    }

    return callback_it->second(request);
}