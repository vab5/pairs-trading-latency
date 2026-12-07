// delay_proxy: TCP relay that adds a fixed one-way delay in microseconds.
//
// Toxiproxy's latency toxic only accepts whole milliseconds, which is far too
// coarse for colocation-scale experiments (about 5-100 us one way). This proxy
// listens on --listen-port, connects each accepted connection to
// --target-port, and forwards bytes in both directions, delaying every chunk
// by --delay-us (plus optional uniform --jitter-us) in each direction.
//
// Each direction has a reader thread and a writer thread. The reader stamps
// every chunk with the time it was received and queues it; the writer sends
// each chunk at recv_time + delay. Many chunks can be in flight at once, as
// on a real link: latency is added but throughput is not limited by the
// delay. Deadlines never decrease, so jitter never reorders bytes.
//
// Waiting: the writer sleeps until about --spin-us before a deadline and then
// busy-spins to it. When its queue is empty it polls for --idle-spin-us
// before blocking on a condition variable, so a burst of traffic is picked up
// without a thread wake-up. The proxy reports how accurate it was (actual
// send time minus the intended time) per connection and in total at exit.

#include "project.hpp"

#include <atomic>
#include <condition_variable>
#include <csignal>
#include <deque>
#include <memory>
#include <mutex>
#include <poll.h>
#include <random>

namespace {

struct Settings {
    std::string target_host = "127.0.0.1";
    int listen_port = 0;
    int target_port = 0;
    long long delay_ns = 0;
    long long jitter_ns = 0;
    long long spin_ns = 50'000;
    long long idle_spin_ns = 50'000;
    std::string name = "delay_proxy";
};

struct Chunk {
    std::vector<char> data;
    long long recv_ns = 0;
    bool end = false;
};

class ChunkQueue {
public:
    void push(Chunk chunk) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            chunks_.push_back(std::move(chunk));
            size_.fetch_add(1, std::memory_order_release);
        }
        if (sleeping_.load(std::memory_order_acquire)) {
            cv_.notify_one();
        }
    }

    Chunk pop(long long idle_spin_ns) {
        const long long spin_until = peng::monotonic_ns() + idle_spin_ns;
        while (size_.load(std::memory_order_acquire) == 0 && peng::monotonic_ns() < spin_until) {
            relax();
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (chunks_.empty()) {
            sleeping_.store(true, std::memory_order_release);
            cv_.wait(lock, [&] { return !chunks_.empty(); });
            sleeping_.store(false, std::memory_order_release);
        }
        Chunk chunk = std::move(chunks_.front());
        chunks_.pop_front();
        size_.fetch_sub(1, std::memory_order_release);
        return chunk;
    }

    static void relax() {
#if defined(__aarch64__) || defined(__arm__)
        __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#endif
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Chunk> chunks_;
    std::atomic<long long> size_{0};
    std::atomic<bool> sleeping_{false};
};

// Accuracy statistics: lateness = actual send start - intended send time.
struct Stats {
    std::mutex mutex;
    std::vector<double> lateness_ns;
    long long chunks = 0;
    long long bytes = 0;

    void add(const std::vector<double>& values, long long count, long long byte_count) {
        std::lock_guard<std::mutex> lock(mutex);
        lateness_ns.insert(lateness_ns.end(), values.begin(), values.end());
        chunks += count;
        bytes += byte_count;
    }
};

std::string describe(const std::vector<double>& lateness, long long chunks, long long bytes) {
    double mean = 0.0;
    for (double v : lateness) {
        mean += v;
    }
    mean = lateness.empty() ? 0.0 : mean / static_cast<double>(lateness.size());
    std::ostringstream out;
    out << "chunks=" << chunks << " bytes=" << bytes
        << " lateness_us_mean=" << mean / 1e3
        << " lateness_us_p50=" << peng::percentile(lateness, 0.50) / 1e3
        << " lateness_us_p99=" << peng::percentile(lateness, 0.99) / 1e3
        << " lateness_us_max=" << (lateness.empty() ? 0.0 : *std::max_element(lateness.begin(), lateness.end()) / 1e3);
    return out.str();
}

Stats g_total;
const Settings* g_settings = nullptr;

void sleep_until_ns(long long deadline, long long spin_ns) {
    for (;;) {
        const long long now = peng::monotonic_ns();
        if (now >= deadline) {
            return;
        }
        if (deadline - now > spin_ns) {
            std::this_thread::sleep_for(std::chrono::nanoseconds(deadline - now - spin_ns));
        } else {
            ChunkQueue::relax();
        }
    }
}

bool send_all(int fd, const char* data, std::size_t size) {
    std::size_t sent = 0;
    while (sent < size) {
        const ssize_t n = ::send(fd, data + sent, size - sent, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

// Forwards from `from` to `to` with the configured delay. Returns when the
// source closes (or either side fails) and everything queued has been sent.
void relay_direction(int from, int to, const Settings& s, unsigned seed,
                     std::vector<double>& lateness, long long& chunks, long long& bytes) {
    ChunkQueue queue;
    std::thread reader([&] {
        for (;;) {
            Chunk chunk;
            chunk.data.resize(65536);
            const ssize_t n = ::recv(from, chunk.data.data(), chunk.data.size(), 0);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            chunk.recv_ns = peng::monotonic_ns();
            if (n <= 0) {
                chunk.data.clear();
                chunk.end = true;
                queue.push(std::move(chunk));
                return;
            }
            chunk.data.resize(static_cast<std::size_t>(n));
            queue.push(std::move(chunk));
        }
    });

    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<long long> jitter(-s.jitter_ns, s.jitter_ns);
    long long last_deadline = 0;
    bool ok = true;
    for (;;) {
        Chunk chunk = queue.pop(s.idle_spin_ns);
        if (chunk.end) {
            break;
        }
        if (!ok) {
            continue;  // drain until the reader stops
        }
        long long delay = s.delay_ns + (s.jitter_ns > 0 ? jitter(rng) : 0);
        delay = std::max(0LL, delay);
        const long long deadline = std::max(chunk.recv_ns + delay, last_deadline);
        last_deadline = deadline;
        sleep_until_ns(deadline, s.spin_ns);
        const long long send_ns = peng::monotonic_ns();
        lateness.push_back(static_cast<double>(send_ns - deadline));
        ++chunks;
        bytes += static_cast<long long>(chunk.data.size());
        if (!send_all(to, chunk.data.data(), chunk.data.size())) {
            ok = false;
            ::shutdown(from, SHUT_RD);  // stop the reader
        }
    }
    ::shutdown(to, SHUT_WR);  // propagate end of stream
    reader.join();
}

void serve(int client_fd, const Settings& s, int connection_id) {
    int target_fd = -1;
    try {
        target_fd = peng::connect_tcp(s.target_host, s.target_port);
    } catch (const std::exception& error) {
        std::cerr << s.name << ": " << error.what() << '\n';
        ::close(client_fd);
        return;
    }
    peng::maybe_set_nodelay(client_fd);
    peng::maybe_set_nodelay(target_fd);

    std::vector<double> up_lateness, down_lateness;
    long long up_chunks = 0, down_chunks = 0, up_bytes = 0, down_bytes = 0;
    std::thread up([&] {
        relay_direction(client_fd, target_fd, s, 2u * static_cast<unsigned>(connection_id) + 1u,
                        up_lateness, up_chunks, up_bytes);
    });
    relay_direction(target_fd, client_fd, s, 2u * static_cast<unsigned>(connection_id) + 2u,
                    down_lateness, down_chunks, down_bytes);
    up.join();
    ::close(client_fd);
    ::close(target_fd);

    std::vector<double> all = up_lateness;
    all.insert(all.end(), down_lateness.begin(), down_lateness.end());
    g_total.add(all, up_chunks + down_chunks, up_bytes + down_bytes);
    std::cout << "CONNECTION " << s.name << " id=" << connection_id
              << " delay_us=" << s.delay_ns / 1e3 << " jitter_us=" << s.jitter_ns / 1e3 << ' '
              << describe(all, up_chunks + down_chunks, up_bytes + down_bytes) << std::endl;
}

int g_signal_pipe[2] = {-1, -1};

void on_signal(int) {
    const char byte = 1;
    [[maybe_unused]] const ssize_t ignored = ::write(g_signal_pipe[1], &byte, 1);
}

void print_total(const Settings& s) {
    std::lock_guard<std::mutex> lock(g_total.mutex);
    std::cout << "TOTAL " << s.name << " delay_us=" << s.delay_ns / 1e3
              << " jitter_us=" << s.jitter_ns / 1e3 << ' '
              << describe(g_total.lateness_ns, g_total.chunks, g_total.bytes) << std::endl;
}

void usage() {
    std::cout << "delay_proxy --listen-port P --target-port P [--target-host H] "
                 "[--delay-us D] [--jitter-us J] [--spin-us S] [--idle-spin-us S] [--name TEXT]\n"
                 "  Adds D microseconds (plus uniform +/-J, never negative, never reordering)\n"
                 "  to each direction of every proxied connection. Reports timing accuracy\n"
                 "  per connection and in total on exit (SIGTERM/SIGINT).\n";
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
        static Settings s;
        s.listen_port = peng::arg_int(args, "listen-port", 0);
        s.target_port = peng::arg_int(args, "target-port", 0);
        s.target_host = peng::arg(args, "target-host", s.target_host);
        s.delay_ns = static_cast<long long>(peng::arg_double(args, "delay-us", 0.0) * 1e3);
        s.jitter_ns = static_cast<long long>(peng::arg_double(args, "jitter-us", 0.0) * 1e3);
        s.spin_ns = static_cast<long long>(peng::arg_double(args, "spin-us", 50.0) * 1e3);
        s.idle_spin_ns = static_cast<long long>(peng::arg_double(args, "idle-spin-us", 50.0) * 1e3);
        s.name = peng::arg(args, "name", s.name);
        if (s.listen_port <= 0 || s.target_port <= 0) {
            throw std::runtime_error("--listen-port and --target-port are required");
        }
        if (s.delay_ns < 0 || s.jitter_ns < 0 || s.jitter_ns > s.delay_ns) {
            throw std::runtime_error("require delay-us >= 0 and 0 <= jitter-us <= delay-us");
        }
        g_settings = &s;

        if (::pipe(g_signal_pipe) != 0) {
            throw std::runtime_error("pipe failed");
        }
        std::signal(SIGTERM, on_signal);
        std::signal(SIGINT, on_signal);

        const int server = peng::listen_tcp(s.listen_port, 32, "127.0.0.1");
        std::cout << s.name << " listening on " << s.listen_port << " -> " << s.target_host << ':'
                  << s.target_port << " delay_us=" << s.delay_ns / 1e3
                  << " jitter_us=" << s.jitter_ns / 1e3 << std::endl;
        int connection_id = 0;
        for (;;) {
            pollfd fds[2] = {{server, POLLIN, 0}, {g_signal_pipe[0], POLLIN, 0}};
            if (::poll(fds, 2, -1) < 0) {
                if (errno == EINTR) {
                    continue;
                }
                throw std::runtime_error("poll failed");
            }
            if (fds[1].revents != 0) {
                break;
            }
            if (fds[0].revents & POLLIN) {
                const int fd = ::accept(server, nullptr, nullptr);
                if (fd < 0) {
                    continue;
                }
                std::thread(serve, fd, std::cref(s), connection_id++).detach();
            }
        }
        print_total(s);
        std::_Exit(0);  // detached relay threads may still be blocked in recv
    } catch (const std::exception& error) {
        std::cerr << "delay_proxy: " << error.what() << '\n';
        return 1;
    }
}
