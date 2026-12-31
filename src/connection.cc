#include "connection.h"

#include <sys/socket.h>

#include <unistd.h>

#include <iostream>
#include <algorithm>
#include <sstream>

#include "http_message.h"

Connection::Connection(int fd, RequestHandler request_handler, ConnectionState state)
    :fd_(fd),
    read_buffer_(),
    write_buffer_(),
    write_offset_(),
    parser_(),
    request_handler_(request_handler),
    state_(state)
     {}

Connection::~Connection() {
    if(fd_ >= 0) ::close(fd_);
}

int Connection::fd() const {
    return fd_;
}

void Connection::handler_read() {
    state_ = ConnectionState::Reading;

    ssize_t byte_count =  recv(fd_, read_buffer_, kMaxBufferSize, 0);
    if(byte_count > 0) {
        parser_.feed(read_buffer_, byte_count);
    } else {
        if(byte_count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        handler_close();
        return;
    }
    prepare_response();
}

void Connection::prepare_response() {
    if(parser_.has_error()) {
        handler_close();
        return;
    }
    if(parser_.is_done()) {
        std::cout << "Request: " << std::endl
                << to_string(parser_.request()) << std::endl;
        HttpResponse response = request_handler_(parser_.request());
        close_after_write_ = parser_.request().version() != HttpVersion::HTTP_1_1;
        std::istringstream options(parser_.request().header("Connection"));
        for(std::string option; std::getline(options, option, ','); ) {
            std::erase_if(option, [](unsigned char c){ return std::isspace(c); });
            std::transform(option.begin(), option.end(), option.begin(),
                           [](unsigned char c){ return std::tolower(c); });
            if(option == "close") close_after_write_ = true;
        }
        if(close_after_write_) response.SetHeader("Connection", "close");
        if(response.header("Content-Length").empty()) response.SetContent(response.content());
        write_buffer_ = to_string(response, parser_.request().method() != HttpMethod::HEAD);
        std::cout << "Response: " << std::endl
                << write_buffer_ << std::endl;
        state_ = ConnectionState::Writing;
    }
}

void Connection::handler_write() {
    state_ = ConnectionState::Writing;

    ssize_t byte_count =  send(fd_,
                        write_buffer_.data() + write_offset_,
                        write_buffer_.size() - write_offset_, MSG_NOSIGNAL);
    if(byte_count > 0) {
        write_offset_ += byte_count;
    } else {
        if(byte_count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        handler_close();
        return;
    }

    if(write_offset_ == write_buffer_.size()) {
        if(close_after_write_) {
            handler_close();
            return;
        }
        state_ = ConnectionState::Reading;
        write_buffer_.clear();
        write_offset_ = 0;
        parser_.advance();
        prepare_response();
    }
}

void Connection::handler_close() {
    state_ = ConnectionState::Closing;
}

bool Connection::Reading() const {
    return state_ == ConnectionState::Reading;
}

bool Connection::Writing() const {
    return state_ == ConnectionState::Writing;
}

bool Connection::Closing() const {
    return state_ == ConnectionState::Closing;
}

void Connection::reset() {
    write_buffer_.clear();
    write_offset_ = 0;

    parser_.reset();
}

// ConnectionState Connection::state() {
//     return state_;
// }
