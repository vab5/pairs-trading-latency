#include "project.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>

namespace {

// ---------------------------------------------------------------------------
// Decoupled send mode ("--send-mode decoupled").
//
// In the default ("coupled") mode one thread sends each event to every
// subscriber in turn, so a subscriber whose socket buffer is full blocks the
// send() and holds up every other subscriber. In decoupled mode the event is
// generated and timestamped exactly as before, then copied into a
// preallocated single-producer/single-consumer queue per subscriber, and one
// sender thread per subscriber does the send() calls. A slow subscriber then
// only backs up its own queue. One send() per message in both modes.
// ---------------------------------------------------------------------------
struct FeedMessage {
    std::array<char, 128> bytes{};
    std::uint32_t size = 0;
    bool end = false;
};

inline void feed_cpu_relax() {
#if defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

class SenderQueue {
public:
    explicit SenderQueue(std::size_t capacity_pow2)
        : mask_(capacity_pow2 - 1), slots_(capacity_pow2) {}

    // Producer (generator thread). Waits only if this subscriber is more than
    // `capacity` messages behind.
    void push(const char* data, std::size_t size, bool end) {
        const long long next = write_.load(std::memory_order_relaxed);
        while (next - read_.load(std::memory_order_acquire) >
               static_cast<long long>(mask_)) {
            std::this_thread::yield();
        }
        FeedMessage& slot = slots_[static_cast<std::size_t>(next) & mask_];
        std::memcpy(slot.bytes.data(), data, size);
        slot.size = static_cast<std::uint32_t>(size);
        slot.end = end;
        write_.store(next + 1, std::memory_order_release);
        if (sleeping_.load(std::memory_order_seq_cst)) {
            std::lock_guard<std::mutex> lock(mutex_);
            cv_.notify_one();
        }
    }

    // Consumer (sender thread). Spins briefly, then yields, then sleeps on a
    // condition variable so an idle sender does not burn a core at low rates.
    const FeedMessage& wait_front() {
        const long long next = read_.load(std::memory_order_relaxed);
        int spins = 0;
        while (write_.load(std::memory_order_acquire) <= next) {
            if (++spins < 2000) {
                feed_cpu_relax();
            } else if (spins < 2200) {
                std::this_thread::yield();
            } else {
                std::unique_lock<std::mutex> lock(mutex_);
                sleeping_.store(true, std::memory_order_seq_cst);
                if (write_.load(std::memory_order_seq_cst) <= next) {
                    cv_.wait_for(lock, std::chrono::milliseconds(1));
                }
                sleeping_.store(false, std::memory_order_relaxed);
                spins = 0;
            }
        }
        return slots_[static_cast<std::size_t>(next) & mask_];
    }

    void pop() { read_.store(read_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

private:
    std::size_t mask_;
    std::vector<FeedMessage> slots_;
    alignas(64) std::atomic<long long> write_{0};
    alignas(64) std::atomic<long long> read_{0};
    alignas(64) std::atomic<bool> sleeping_{false};
    std::mutex mutex_;
    std::condition_variable cv_;
};

struct Subscriber {
    int fd;
    std::string client_id;
    std::unique_ptr<peng::LineReader> reader;
};

std::pair<double, double> prices_for_event(long long seq, long long seed) {
    const long long phase = (seq + seed) % 64;
    const double common = static_cast<double>((seq * 7 + seed) % 31) * 0.25;
    const double noise = static_cast<double>((seq * 17 + seed * 3) % 13 - 6) * 0.3;
    double shock = 0.0;
    if (phase == 24) {
        shock = 8.0;
    } else if (phase == 48) {
        shock = -8.0;
    }
    const double b_mid = 5000.0 + common;
    const double a_mid = 10000.0 + common + noise + shock;
    return {a_mid, b_mid};
}

void usage() {
    std::cout << "market_feed --port PORT --clients N --events N "
                 "[--rate-hz HZ] [--seed N] [--barrier --control-port PORT --reset-depth N] "
                 "[--send-mode coupled|decoupled]\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::signal(SIGPIPE, SIG_IGN);
        const auto args = peng::parse_args(argc, argv);
        if (args.count("help")) {
            usage();
            return 0;
        }
        const int port = peng::arg_int(args, "port", 7410);
        const int client_count = peng::arg_int(args, "clients", 2);
        const long long event_count = peng::arg_ll(args, "events", 1024);
        const long long seed = peng::arg_ll(args, "seed", 17);
        const double rate_hz = peng::arg_double(args, "rate-hz", 0.0);
        const bool barrier = args.count("barrier") != 0;
        const int control_port = peng::arg_int(args, "control-port", 7420);
        const long long reset_depth = peng::arg_ll(args, "reset-depth", 1);
        const std::string send_mode = peng::arg(args, "send-mode", "coupled");
        if (send_mode != "coupled" && send_mode != "decoupled") {
            throw std::runtime_error("--send-mode must be coupled or decoupled");
        }
        const bool decoupled = send_mode == "decoupled";
        if (client_count < 1 || event_count < 1 || rate_hz < 0.0) {
            throw std::runtime_error("clients/events must be positive and rate-hz nonnegative");
        }
        if (barrier && reset_depth <= 0) {
            throw std::runtime_error("reset-depth must be positive");
        }

        const int server = peng::listen_tcp(port, 32,
                                            peng::arg(args, "bind", "127.0.0.1"));
        int control_fd = -1;
        std::unique_ptr<peng::LineReader> control_reader;
        if (barrier) {
            control_fd = peng::connect_tcp(peng::arg(args, "control-host", "127.0.0.1"),
                                           control_port);
            control_reader = std::make_unique<peng::LineReader>(control_fd);
            if (!peng::send_line(control_fd, "HELLO|controller")) {
                throw std::runtime_error("could not register exchange reset controller");
            }
            std::string ready;
            if (!control_reader->read_line(ready) || ready != "READY|controller") {
                throw std::runtime_error("exchange did not accept reset controller: " + ready);
            }
        }
        std::cout << "feed listening on port " << port << ", waiting for "
                  << client_count << " strategy client(s)\n";

        std::vector<Subscriber> subscribers;
        subscribers.reserve(static_cast<std::size_t>(client_count));
        while (static_cast<int>(subscribers.size()) < client_count) {
            sockaddr_storage peer{};
            socklen_t peer_size = sizeof(peer);
            const int fd = ::accept(server, reinterpret_cast<sockaddr*>(&peer), &peer_size);
            peng::maybe_set_nodelay(fd);
            if (fd < 0) {
                if (errno == EINTR) {
                    continue;
                }
                throw std::runtime_error("accept failed: " + std::string(std::strerror(errno)));
            }
            peng::LineReader reader(fd);
            std::string hello;
            if (!reader.read_line(hello)) {
                ::close(fd);
                continue;
            }
            const auto fields = peng::split(hello, '|');
            if (fields.size() < 2 || fields[0] != "HELLO") {
                peng::send_line(fd, "ERROR|expected HELLO|client_id|mode");
                ::close(fd);
                continue;
            }
            const std::string id = fields[1];
            subscribers.push_back({fd, id, std::make_unique<peng::LineReader>(fd)});
            std::cout << "registered strategy client " << id << '\n';
            peng::send_line(fd, "READY|" + std::to_string(subscribers.size()));
        }

        // Decoupled mode: one preallocated queue and sender thread per subscriber.
        std::vector<std::unique_ptr<SenderQueue>> queues;
        std::vector<std::thread> senders;
        std::vector<std::string> sender_errors(subscribers.size());
        if (decoupled) {
            std::size_t capacity = 1024;
            while (capacity < static_cast<std::size_t>(std::min<long long>(event_count + 2, 1LL << 20))) {
                capacity <<= 1;
            }
            for (std::size_t i = 0; i < subscribers.size(); ++i) {
                queues.push_back(std::make_unique<SenderQueue>(capacity));
            }
            for (std::size_t i = 0; i < subscribers.size(); ++i) {
                senders.emplace_back([&, i] {
                    SenderQueue& queue = *queues[i];
                    const int fd = subscribers[i].fd;
                    for (;;) {
                        const FeedMessage& message = queue.wait_front();
                        const bool end = message.end;
                        std::size_t sent = 0;
                        while (sent < message.size) {
                            const ssize_t count = ::send(fd, message.bytes.data() + sent,
                                                         message.size - sent, 0);
                            if (count < 0 && errno == EINTR) {
                                continue;
                            }
                            if (count <= 0) {
                                sender_errors[i] = "failed to send market event to " +
                                                   subscribers[i].client_id;
                                break;
                            }
                            sent += static_cast<std::size_t>(count);
                        }
                        queue.pop();
                        if (end || !sender_errors[i].empty()) {
                            // Keep draining so the generator never blocks on a dead queue.
                            if (!end) {
                                continue;
                            }
                            return;
                        }
                    }
                });
            }
        }
        struct DetachSenders {
            std::vector<std::thread>& threads;
            ~DetachSenders() {
                for (auto& thread : threads) {
                    if (thread.joinable()) {
                        thread.detach();
                    }
                }
            }
        } detach_senders{senders};
        std::cout << "send mode " << send_mode << '\n';

        const auto start = std::chrono::steady_clock::now();
        const auto interval = rate_hz > 0.0
                                  ? std::chrono::duration<double>(1.0 / rate_hz)
                                  : std::chrono::duration<double>(0.0);
        for (long long seq = 0; seq < event_count; ++seq) {
            if (barrier) {
                if (!peng::send_line(control_fd, "RESET|" + std::to_string(seq) + "|" +
                                                     std::to_string(reset_depth))) {
                    throw std::runtime_error("could not reset exchange book before trial");
                }
                std::string reset_response;
                if (!control_reader->read_line(reset_response) ||
                    reset_response != "RESET_DONE|" + std::to_string(seq)) {
                    throw std::runtime_error("unexpected exchange reset response: " +
                                             reset_response);
                }
            }
            const long long emit_ns = peng::monotonic_ns();
            const auto [a_mid, b_mid] = prices_for_event(seq, seed);
            std::ostringstream event;
            event.precision(10);
            event << "MARKET|" << seq << '|' << emit_ns << '|' << a_mid << '|' << b_mid;

            if (decoupled) {
                std::string text = event.str();
                text.push_back('\n');
                if (text.size() > sizeof(FeedMessage::bytes)) {
                    throw std::runtime_error("market message too long");
                }
                for (std::size_t offset = 0; offset < subscribers.size(); ++offset) {
                    const std::size_t i = (static_cast<std::size_t>(seq) + offset) % subscribers.size();
                    queues[i]->push(text.data(), text.size(), false);
                }
            }
            // Rotate the first recipient to avoid always favoring the same client.
            for (std::size_t offset = 0; !decoupled && offset < subscribers.size(); ++offset) {
                const std::size_t i = (static_cast<std::size_t>(seq) + offset) % subscribers.size();
                if (!peng::send_line(subscribers[i].fd, event.str())) {
                    throw std::runtime_error("failed to send market event to " +
                                             subscribers[i].client_id);
                }
            }
            if (barrier) {
                for (const auto& subscriber : subscribers) {
                    std::string acknowledgement;
                    if (!subscriber.reader->read_line(acknowledgement) ||
                        acknowledgement != "ACK|" + std::to_string(seq)) {
                        throw std::runtime_error("invalid trial acknowledgement from " +
                                                 subscriber.client_id + ": " + acknowledgement);
                    }
                }
            }
            if (rate_hz > 0.0) {
                std::this_thread::sleep_until(start + interval * (seq + 1));
            }
        }

        if (decoupled) {
            const std::string end_line = "END|" + std::to_string(event_count) + "\n";
            for (auto& queue : queues) {
                queue->push(end_line.data(), end_line.size(), true);
            }
            for (auto& sender : senders) {
                sender.join();
            }
            for (const auto& error : sender_errors) {
                if (!error.empty()) {
                    throw std::runtime_error(error);
                }
            }
        }
        for (const auto& subscriber : subscribers) {
            if (!decoupled) {
                peng::send_line(subscriber.fd, "END|" + std::to_string(event_count));
            }
            ::shutdown(subscriber.fd, SHUT_WR);
            ::close(subscriber.fd);
        }
        if (control_fd >= 0) {
            peng::send_line(control_fd, "QUIT");
            ::shutdown(control_fd, SHUT_RDWR);
            ::close(control_fd);
        }
        ::close(server);
        const double elapsed_s = std::chrono::duration<double>(
                                     std::chrono::steady_clock::now() - start)
                                     .count();
        std::cout << "feed sent " << event_count << " events in " << elapsed_s
                  << " s (" << event_count / elapsed_s << " events/s)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "market_feed: " << error.what() << '\n';
        return 1;
    }
}
