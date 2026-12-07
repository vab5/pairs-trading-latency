// exchange_loadgen: drives mock_exchange directly, with no market feed or
// strategy client, to measure how many orders per second the exchange can
// match and how its response time changes with load.
//
// One sender thread and one receiver thread per connection. The sender writes
// ORDER lines in the exact 14-field format the exchange parses; the receiver
// reads FILL/DONE replies. For each order we record the round trip from just
// before the order is written to the socket until its DONE line is read, and
// the exchange's own match time (match_ns - receive_ns from the DONE line).
//
// Load control:
//   --window W   orders in flight per connection. 1 = closed loop (send, wait
//                for DONE, send the next). W > 1 pipelines up to W orders.
//   --rate R     total orders/s across all connections, open loop (orders are
//                sent on a fixed schedule; the window then only acts as a
//                safety cap). 0 = as fast as the window allows.
//
// Book coverage:
//   --levels-sweep K  each order's limit reaches K price levels through the
//                touch (K = 1: touch only). Combine with --qty and a shallow
//                book to make every order sweep several levels.
//   --reset-every N   (one connection only) after every N orders, wait for all
//                replies, then reset the exchange book through its controller
//                connection (HELLO|controller, RESET|seq|depth). Used for the
//                sweep test, where a shallow book would otherwise run dry.
//                Reset time is excluded from round trips but included in
//                orders_per_second.

#include "project.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <fstream>
#include <memory>

namespace {

struct Settings {
    std::string host = "127.0.0.1";
    int port = 7420;
    int connections = 1;
    long long orders = 50000;
    long long warmup = 2000;
    int window = 1;
    double rate = 0.0;
    std::string symbol = "ALPHA";  // ALPHA, BETA, or BOTH (alternate)
    int levels_sweep = 1;
    long long qty = 1;
    long long tick = 1;
    long long reset_every = 0;
    long long reset_depth = 1;
};

struct PerOrder {
    std::unique_ptr<std::atomic<long long>[]> send_ns;
    std::vector<long long> done_ns;
    std::vector<long long> match_ns;
    std::vector<long long> filled;
};

struct ConnectionResult {
    PerOrder orders;
    long long fills = 0;
    long long done = 0;
    long long errors = 0;
    std::string error;
};

// Touch prices match mock_exchange defaults (--a-bid 9999 --a-ask 10001
// --b-bid 4999 --b-ask 5001).
long long limit_for(const std::string& symbol, bool buy, const Settings& s) {
    const long long reach = static_cast<long long>(s.levels_sweep - 1) * s.tick;
    if (symbol == "ALPHA") {
        return buy ? 10001 + reach : 9999 - reach;
    }
    return buy ? 5001 + reach : 4999 - reach;
}

void append_number(std::string& out, long long value) {
    char buffer[24];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, result.ptr);
}

void build_order(std::string& out, const std::string& client, long long index,
                 long long now_ns, const Settings& s) {
    const std::string& symbol = s.symbol == "BOTH"
        ? ((index & 2) == 0 ? std::string("ALPHA") : std::string("BETA"))
        : s.symbol;
    const bool buy = (index & 1) == 0;  // alternate buy and sell
    out.clear();
    out += "ORDER|";
    out += client;
    out += '|';
    out += client;
    out += '-';
    append_number(out, index);
    out += '|';
    append_number(out, index);  // event_seq
    for (int i = 0; i < 5; ++i) {  // feed_emit, receive, start, create, send
        out += '|';
        append_number(out, now_ns);
    }
    out += '|';
    out += symbol;
    out += buy ? "|BUY|" : "|SELL|";
    append_number(out, limit_for(symbol, buy, s));
    out += '|';
    append_number(out, s.qty);
    out += "|2.5\n";
}

bool send_all(int fd, const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, 0);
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

void run_connection(const Settings& s, int id, ConnectionResult& result) {
    const std::string client = "loadgen" + std::to_string(id);
    const int fd = peng::connect_tcp(s.host, s.port);
    peng::LineReader reader(fd);
    std::string line;
    if (!peng::send_line(fd, "HELLO|" + client) || !reader.read_line(line) ||
        line != "READY|" + client) {
        result.error = "handshake failed: " + line;
        ::close(fd);
        return;
    }
    int control_fd = -1;
    std::unique_ptr<peng::LineReader> control_reader;
    if (s.reset_every > 0) {
        control_fd = peng::connect_tcp(s.host, s.port);
        control_reader = std::make_unique<peng::LineReader>(control_fd);
        if (!peng::send_line(control_fd, "HELLO|controller") || !control_reader->read_line(line) ||
            line != "READY|controller") {
            result.error = "controller handshake failed: " + line;
            ::close(fd);
            ::close(control_fd);
            return;
        }
    }

    const auto n = static_cast<std::size_t>(s.orders);
    result.orders.send_ns.reset(new std::atomic<long long>[n]);
    result.orders.done_ns.assign(n, 0);
    result.orders.match_ns.assign(n, 0);
    result.orders.filled.assign(n, 0);
    std::atomic<long long> done{0};
    std::atomic<bool> failed{false};
    // Unblocks the receiver if the sender gives up.
    const auto fail = [&] {
        failed = true;
        ::shutdown(fd, SHUT_RDWR);
    };

    std::thread sender([&] {
        const double per_conn_rate = s.rate / s.connections;
        const long long interval_ns = per_conn_rate > 0.0
            ? static_cast<long long>(1e9 / per_conn_rate) : 0;
        long long next_ns = peng::monotonic_ns() + (interval_ns > 0 ? interval_ns * id / s.connections : 0);
        std::string order;
        order.reserve(192);
        long long reset_seq = 0;
        for (long long i = 0; i < s.orders && !failed.load(std::memory_order_relaxed); ++i) {
            if (s.reset_every > 0 && i > 0 && i % s.reset_every == 0) {
                while (done.load(std::memory_order_acquire) < i && !failed.load()) {
                    std::this_thread::yield();
                }
                std::string reply;
                const std::string seq = std::to_string(reset_seq++);
                if (!peng::send_line(control_fd, "RESET|" + seq + "|" + std::to_string(s.reset_depth)) ||
                    !control_reader->read_line(reply) || reply != "RESET_DONE|" + seq) {
                    fail();
                    break;
                }
            }
            if (interval_ns > 0) {
                long long now = peng::monotonic_ns();
                while (now < next_ns) {
                    if (next_ns - now > 200000) {
                        std::this_thread::sleep_for(std::chrono::nanoseconds(next_ns - now - 100000));
                    }
                    now = peng::monotonic_ns();
                }
                next_ns += interval_ns;
            }
            while (i - done.load(std::memory_order_acquire) >= s.window) {
                if (failed.load(std::memory_order_relaxed)) {
                    return;
                }
                std::this_thread::yield();
            }
            const long long t = peng::monotonic_ns();
            build_order(order, client, i, t, s);
            result.orders.send_ns[static_cast<std::size_t>(i)].store(t, std::memory_order_release);
            if (!send_all(fd, order)) {
                fail();
                break;
            }
        }
    });

    long long count = 0;
    while (count < s.orders && reader.read_line(line)) {
        const long long now = peng::monotonic_ns();
        if (line.rfind("FILL|", 0) == 0) {
            ++result.fills;
            continue;
        }
        if (line.rfind("DONE|", 0) == 0) {
            // DONE|<client>-<index>|filled|remaining|receive_ns|match_ns
            const auto fields = peng::split(line, '|');
            if (fields.size() == 6) {
                const auto dash = fields[1].rfind('-');
                const long long i = std::stoll(fields[1].substr(dash + 1));
                const auto k = static_cast<std::size_t>(i);
                result.orders.done_ns[k] = now;
                result.orders.filled[k] = std::stoll(fields[2]);
                result.orders.match_ns[k] = std::stoll(fields[5]) - std::stoll(fields[4]);
            }
            ++count;
            done.store(count, std::memory_order_release);
            continue;
        }
        if (line.rfind("ERROR|", 0) == 0) {
            ++result.errors;
            if (result.error.empty()) {
                result.error = line;
            }
            ++count;
            done.store(count, std::memory_order_release);
        }
    }
    if (count < s.orders) {
        failed = true;
        if (result.error.empty()) {
            result.error = "connection closed after " + std::to_string(count) + " replies";
        }
    }
    sender.join();
    result.done = count;
    peng::send_line(fd, "QUIT");
    ::shutdown(fd, SHUT_RDWR);
    ::close(fd);
    if (control_fd >= 0) {
        peng::send_line(control_fd, "QUIT");
        ::close(control_fd);
    }
}

void usage() {
    std::cout << "exchange_loadgen [--host H] [--port P] [--connections N] [--orders N] "
                 "[--warmup N] [--window W] [--rate R] [--symbol ALPHA|BETA|BOTH] "
                 "[--levels-sweep K] [--qty Q] [--tick T] [--reset-every N --reset-depth D] "
                 "[--label TEXT] [--csv PER_ORDER_FILE]\n"
                 "  --orders and --warmup are per connection; the first --warmup orders\n"
                 "  of each connection are excluded from all statistics.\n";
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
        Settings s;
        s.host = peng::arg(args, "host", s.host);
        s.port = peng::arg_int(args, "port", s.port);
        s.connections = peng::arg_int(args, "connections", s.connections);
        s.orders = peng::arg_ll(args, "orders", s.orders);
        s.warmup = peng::arg_ll(args, "warmup", s.warmup);
        s.window = peng::arg_int(args, "window", s.window);
        s.rate = peng::arg_double(args, "rate", s.rate);
        s.symbol = peng::arg(args, "symbol", s.symbol);
        s.levels_sweep = peng::arg_int(args, "levels-sweep", s.levels_sweep);
        s.qty = peng::arg_ll(args, "qty", s.qty);
        s.tick = peng::arg_ll(args, "tick", s.tick);
        s.reset_every = peng::arg_ll(args, "reset-every", s.reset_every);
        s.reset_depth = peng::arg_ll(args, "reset-depth", s.reset_depth);
        const std::string label = peng::arg(args, "label", "");
        const std::string csv_path = peng::arg(args, "csv", "");
        if (s.connections < 1 || s.window < 1 || s.orders <= s.warmup || s.warmup < 0 ||
            s.levels_sweep < 1 || s.qty < 1) {
            throw std::runtime_error("need connections>=1, window>=1, orders>warmup>=0, levels-sweep>=1, qty>=1");
        }
        if (s.symbol != "ALPHA" && s.symbol != "BETA" && s.symbol != "BOTH") {
            throw std::runtime_error("--symbol must be ALPHA, BETA or BOTH");
        }
        if (s.reset_every > 0 && s.connections != 1) {
            throw std::runtime_error("--reset-every needs exactly one connection");
        }

        std::vector<ConnectionResult> results(static_cast<std::size_t>(s.connections));
        std::vector<std::thread> threads;
        for (int i = 0; i < s.connections; ++i) {
            threads.emplace_back(run_connection, std::cref(s), i,
                                 std::ref(results[static_cast<std::size_t>(i)]));
        }
        for (auto& thread : threads) {
            thread.join();
        }

        std::vector<double> rtt;
        std::vector<double> match;
        long long fills = 0, errors = 0, measured = 0, filled_qty = 0;
        long long first_send = 0, last_done = 0;
        std::string first_error;
        for (const auto& r : results) {
            fills += r.fills;
            errors += r.errors;
            if (first_error.empty() && !r.error.empty()) {
                first_error = r.error;
            }
            for (long long i = s.warmup; i < r.done && r.orders.send_ns; ++i) {
                const auto k = static_cast<std::size_t>(i);
                const long long sent = r.orders.send_ns[k].load();
                const long long received = r.orders.done_ns[k];
                if (received == 0) {
                    continue;
                }
                rtt.push_back(static_cast<double>(received - sent));
                match.push_back(static_cast<double>(r.orders.match_ns[k]));
                filled_qty += r.orders.filled[k];
                ++measured;
                if (first_send == 0 || sent < first_send) {
                    first_send = sent;
                }
                last_done = std::max(last_done, received);
            }
        }
        const double elapsed_s = last_done > first_send ? (last_done - first_send) / 1e9 : 0.0;
        const double throughput = elapsed_s > 0.0 ? measured / elapsed_s : 0.0;
        const double rtt_max = rtt.empty() ? 0.0 : *std::max_element(rtt.begin(), rtt.end());

        std::cout << "SUMMARY label=" << label << " connections=" << s.connections
                  << " window=" << s.window << " offered_rate=" << s.rate
                  << " symbol=" << s.symbol << " levels_sweep=" << s.levels_sweep
                  << " qty=" << s.qty << " reset_every=" << s.reset_every
                  << " measured_orders=" << measured
                  << " orders_per_second=" << throughput
                  << " rtt_us_p50=" << peng::percentile(rtt, 0.50) / 1e3
                  << " rtt_us_p95=" << peng::percentile(rtt, 0.95) / 1e3
                  << " rtt_us_p99=" << peng::percentile(rtt, 0.99) / 1e3
                  << " rtt_us_max=" << rtt_max / 1e3
                  << " exchange_match_us_p50=" << peng::percentile(match, 0.50) / 1e3
                  << " exchange_match_us_p99=" << peng::percentile(match, 0.99) / 1e3
                  << " fills=" << fills << " filled_qty=" << filled_qty
                  << " errors=" << errors << '\n';
        if (!first_error.empty()) {
            std::cout << "FIRST_ERROR " << first_error << '\n';
        }
        if (!csv_path.empty()) {
            std::ofstream csv(csv_path);
            csv << "connection,order,send_ns,done_ns,rtt_ns,match_ns,filled\n";
            for (std::size_t c = 0; c < results.size(); ++c) {
                const auto& r = results[c];
                for (long long i = 0; i < r.done && r.orders.send_ns; ++i) {
                    const auto k = static_cast<std::size_t>(i);
                    const long long sent = r.orders.send_ns[k].load();
                    csv << c << ',' << i << ',' << sent << ',' << r.orders.done_ns[k] << ','
                        << (r.orders.done_ns[k] - sent) << ',' << r.orders.match_ns[k] << ','
                        << r.orders.filled[k] << '\n';
                }
            }
        }
        return errors == 0 && first_error.empty() ? 0 : 2;
    } catch (const std::exception& error) {
        std::cerr << "exchange_loadgen: " << error.what() << '\n';
        return 1;
    }
}
