#include "http_parser.h"

#include <sstream>
#include <algorithm>
#include <charconv>

HttpParser::HttpParser()
    :state_(ParseState::REQUEST_LINE),
    buffer(),
    content_length_(),
    body_read_(),
    request_() {}

void HttpParser::feed(const char* data, size_t len) {
    buffer.append(data, len);
    parse();
}

void HttpParser::parse() {
    if(state_ == ParseState::REQUEST_LINE) {
        if(parse_request_line()) state_ = ParseState::HEADERS;
    }
    if(state_ == ParseState::HEADERS) {
        if(parse_headers()) state_ = ParseState::BODY;
    }
    if(state_ == ParseState::BODY) {
        if(parse_body()) state_ = ParseState::DONE;
    }
}

bool HttpParser::is_done() const {
    return state_ == ParseState::DONE;
}

bool HttpParser::has_error() const {
    return state_ == ParseState::ERROR;
}

const HttpRequest& HttpParser::request() const {
    return request_;
}

void HttpParser::reset() {
    *this = HttpParser();
}

// A single recv may already contain the next message or part of it.
void HttpParser::advance() {
    std::string pending;
    pending.swap(buffer);
    reset();
    buffer.swap(pending);
    parse();
}

bool HttpParser::parse_request_line() {
    size_t lpos = 0, rpos = 0;
    rpos = buffer.find("\r\n", lpos);
    if(rpos == std::string::npos) return false;

    std::istringstream iss;
    std::string start_line;

    start_line = buffer.substr(lpos, rpos - lpos);
    buffer.erase(lpos, rpos - lpos + 2);
    iss.str(start_line);

    std::string method_string, path, version_string;
    if(iss >> method_string >> path >> version_string) ;
    else {
        state_ = ParseState::ERROR;
    }
    if(!iss.good() && !iss.eof()) {
        state_ = ParseState::ERROR;
    }
    if(state_ == ParseState::ERROR) return false;

    try {
        request_.SetMethod(method_string);
        request_.SetUri(path);
        request_.SetVersion(version_string);
    } catch(const std::exception& e) {
        state_ = ParseState::ERROR;        
    }

    if(state_ == ParseState::ERROR) return false;
    return true;
}

bool HttpParser::parse_headers() {
    size_t lpos = 0, rpos = 0;
    rpos = buffer.find("\r\n\r\n", lpos);
    if(rpos == std::string::npos) return false;

    std::string headers, line, key, value;
    headers = buffer.substr(lpos, rpos - lpos);
    buffer.erase(lpos, rpos - lpos + 4);
    std::istringstream iss;

    iss.str(headers);
    bool have_length = false;
    while(std::getline(iss, line)) {
        auto colon = line.find(':');
        if(colon == std::string::npos || colon == 0) {
            state_ = ParseState::ERROR;
            return false;
        }
        key = line.substr(0, colon);
        value = line.substr(colon + 1);
        value.erase(0, value.find_first_not_of(" \t"));
        value.erase(value.find_last_not_of(" \t\r") + 1);
        std::string lower = key;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char ch){ return std::tolower(ch); });
        if(lower == "transfer-encoding") {
            // This server only implements fixed-length framing.
            state_ = ParseState::ERROR;
            return false;
        }
        if(lower == "content-length") {
            const char* end = value.data() + value.size();
            const auto n = std::from_chars(value.data(), end, content_length_);
            if(have_length || n.ec != std::errc{} || n.ptr != end) {
                state_ = ParseState::ERROR;
                return false;
            }
            have_length = true;
            key = "Content-Length";
        } else if(lower == "connection") {
            key = "Connection";
            auto previous = request_.header(key);
            if(!previous.empty()) value = previous + "," + value;
        }
        request_.SetHeader(key, value);
    }

    return true;
}

bool HttpParser::parse_body() {
    size_t need = content_length_ - body_read_;
    if(buffer.size() < need) {
        request_.AppendContent(buffer);
        body_read_ += buffer.size();
        buffer.clear();
        return false;
    }

    request_.AppendContent(buffer.substr(0, need));
    buffer.erase(0, need);
    body_read_ += need;

    return true;
}
