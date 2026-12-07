#pragma once

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <cstdlib>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/types.h>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>
#include <unistd.h>

namespace peng {

using Args = std::unordered_map<std::string, std::string>;

inline Args parse_args(int argc, char** argv) {
    Args args;
    for (int i = 1; i < argc; ++i) {
        std::string key = argv[i];
        if (key.rfind("--", 0) != 0) {
            throw std::runtime_error("unexpected argument: " + key);
        }
        key = key.substr(2);
        if (key == "help") {
            args[key] = "true";
            continue;
        }
        if (i + 1 >= argc || std::string(argv[i + 1]).rfind("--", 0) == 0) {
            args[key] = "true";
        } else {
            args[key] = argv[++i];
        }
    }
    return args;
}

inline std::string arg(const Args& args, const std::string& key,
                       const std::string& fallback) {
    const auto it = args.find(key);
    return it == args.end() ? fallback : it->second;
}

inline int arg_int(const Args& args, const std::string& key, int fallback) {
    const auto it = args.find(key);
    return it == args.end() ? fallback : std::stoi(it->second);
}

inline long long arg_ll(const Args& args, const std::string& key,
                        long long fallback) {
    const auto it = args.find(key);
    return it == args.end() ? fallback : std::stoll(it->second);
}

inline double arg_double(const Args& args, const std::string& key,
                         double fallback) {
    const auto it = args.find(key);
    return it == args.end() ? fallback : std::stod(it->second);
}

inline long long monotonic_ns() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}

inline std::vector<std::string> split(const std::string& text, char delimiter) {
    std::vector<std::string> parts;
    std::stringstream stream(text);
    std::string part;
    while (std::getline(stream, part, delimiter)) {
        parts.push_back(part);
    }
    if (!text.empty() && text.back() == delimiter) {
        parts.emplace_back();
    }
    return parts;
}

class LineReader {
public:
    explicit LineReader(int fd) : fd_(fd) {}

    // Original reader: one std::string per line (substr) and an erase/memmove
    // of the pending buffer per line. Kept unchanged as the baseline.
    bool read_line(std::string& line) {
        compact();
        for (;;) {
            const auto newline = pending_.find('\n');
            if (newline != std::string::npos) {
                line = pending_.substr(0, newline);
                pending_.erase(0, newline + 1);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                return true;
            }

            char buffer[4096];
            const ssize_t count = ::recv(fd_, buffer, sizeof(buffer), 0);
            if (count == 0) {
                return false;
            }
            if (count < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            pending_.append(buffer, static_cast<std::size_t>(count));
        }
    }

    // ----- Allocation-free variants (used by --parse optimized and --async on).
    // Lines are consumed by advancing a head offset instead of erasing; the
    // buffer is compacted only when it is fully consumed or the consumed
    // prefix is large. A returned string_view is valid until the next call
    // on this reader.

    bool has_line() const { return pending_.find('\n', head_) != std::string::npos; }

    bool pop_line_view(std::string_view& line) {
        const auto newline = pending_.find('\n', head_);
        if (newline == std::string::npos) {
            return false;
        }
        std::size_t size = newline - head_;
        if (size > 0 && pending_[head_ + size - 1] == '\r') {
            --size;
        }
        line = std::string_view(pending_.data() + head_, size);
        head_ = newline + 1;
        return true;
    }

    bool pop_line(std::string& line) {
        std::string_view view;
        if (!pop_line_view(view)) {
            return false;
        }
        line.assign(view.data(), view.size());
        return true;
    }

    // Reads once from the socket. Returns 1 if data arrived, 0 if the peer
    // closed (or a hard error), -1 if nonblocking and nothing was ready.
    int recv_some(bool nonblocking) {
        if (head_ == pending_.size() || head_ > 65536) {
            compact();
        }
        char buffer[4096];
        for (;;) {
            const ssize_t count = ::recv(fd_, buffer, sizeof(buffer),
                                         nonblocking ? MSG_DONTWAIT : 0);
            if (count > 0) {
                pending_.append(buffer, static_cast<std::size_t>(count));
                return 1;
            }
            if (count == 0) {
                return 0;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return -1;
            }
            return 0;
        }
    }

    bool read_line_view(std::string_view& line) {
        for (;;) {
            if (pop_line_view(line)) {
                return true;
            }
            if (recv_some(false) <= 0) {
                return false;
            }
        }
    }

private:
    void compact() {
        if (head_ > 0) {
            pending_.erase(0, head_);
            head_ = 0;
        }
    }

    int fd_;
    std::string pending_;
    std::size_t head_ = 0;
};

inline bool send_line(int fd, const std::string& message) {
    std::string bytes = message;
    bytes.push_back('\n');
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const ssize_t count = ::send(fd, bytes.data() + sent,
                                     bytes.size() - sent, 0);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (count == 0) {
            return false;
        }
        sent += static_cast<std::size_t>(count);
    }
    return true;
}

// Disables Nagle's algorithm on a socket when PENG_TCP_NODELAY=1. Nagle can
// hold back a small write (for example the second order leg, or a DONE reply
// after a FILL) until the previous segment is acknowledged, which interacts
// badly with delayed ACKs. Off by default so earlier results stay comparable.
inline void maybe_set_nodelay(int fd) {
    static const bool enabled = [] {
        const char* value = std::getenv("PENG_TCP_NODELAY");
        return value != nullptr && std::string(value) == "1";
    }();
    if (enabled && fd >= 0) {
        int flag = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));
    }
}

inline int listen_tcp(int port, int backlog = 32,
                      const std::string& bind_address = "127.0.0.1") {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        throw std::runtime_error("socket failed: " + std::string(std::strerror(errno)));
    }
    int reuse = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    if (::inet_pton(AF_INET, bind_address.c_str(), &address.sin_addr) != 1) {
        ::close(fd);
        throw std::runtime_error("invalid IPv4 bind address: " + bind_address);
    }
    address.sin_port = htons(static_cast<uint16_t>(port));
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        const std::string message = "bind failed on port " + std::to_string(port) +
                                    ": " + std::strerror(errno);
        ::close(fd);
        throw std::runtime_error(message);
    }
    if (::listen(fd, backlog) < 0) {
        const std::string message = "listen failed: " + std::string(std::strerror(errno));
        ::close(fd);
        throw std::runtime_error(message);
    }
    return fd;
}

inline int connect_tcp(const std::string& host, int port, int attempts = 40) {
    for (int attempt = 0; attempt < attempts; ++attempt) {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* result = nullptr;
        const std::string service = std::to_string(port);
        const int lookup = ::getaddrinfo(host.c_str(), service.c_str(), &hints, &result);
        if (lookup != 0) {
            throw std::runtime_error("getaddrinfo failed: " +
                                     std::string(gai_strerror(lookup)));
        }

        int connected = -1;
        for (addrinfo* item = result; item != nullptr; item = item->ai_next) {
            const int fd = ::socket(item->ai_family, item->ai_socktype,
                                    item->ai_protocol);
            if (fd < 0) {
                continue;
            }
            if (::connect(fd, item->ai_addr, item->ai_addrlen) == 0) {
                maybe_set_nodelay(fd);
                connected = fd;
                break;
            }
            ::close(fd);
        }
        ::freeaddrinfo(result);
        if (connected >= 0) {
            return connected;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    throw std::runtime_error("could not connect to " + host + ":" +
                             std::to_string(port));
}

inline double percentile(std::vector<double> values, double p) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const std::size_t index = static_cast<std::size_t>(
        std::ceil(p * static_cast<double>(values.size()))) - 1;
    return values[std::min(index, values.size() - 1)];
}

inline std::string csv_number(double value) {
    if (!std::isfinite(value)) {
        return "";
    }
    std::ostringstream out;
    out.precision(10);
    out << value;
    return out.str();
}

}  // namespace peng
