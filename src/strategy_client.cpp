#include "project.hpp"

#include <array>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <poll.h>
#include <string_view>

namespace {

class RollingZScore {
public:
    RollingZScore(std::string mode, std::size_t window)
        : mode_(std::move(mode)), window_(window), ring_(window, 0.0) {
        if (window_ < 2) {
            throw std::runtime_error("window must be at least 2");
        }
        // "array" and "unrolled" are the Bilokon & Gunduz (2023) variants of
        // the O(window) recomputation: a fixed contiguous ring instead of a
        // deque, and (unrolled) four independent accumulators.
        if (mode_ == "array") {
            windowed_kind_ = 1;
        } else if (mode_ == "unrolled") {
            windowed_kind_ = 2;
        }
    }

    std::optional<double> evaluate_and_add(double value) {
        if (mode_ == "baseline") {
            return baseline(value);
        }
        if (windowed_kind_ != 0) {
            return windowed(value, windowed_kind_ == 2);
        }
        return optimized(value);
    }

private:
    std::optional<double> baseline(double value) {
        if (history_.size() < window_) {
            history_.push_back(value);
            return std::nullopt;
        }
        double sum = 0.0;
        double sum_squares = 0.0;
        for (const double sample : history_) {
            sum += sample;
            sum_squares += sample * sample;
        }
        const double mean = sum / static_cast<double>(window_);
        const double variance = std::max(0.0, sum_squares / static_cast<double>(window_) - mean * mean);
        const double standard_deviation = std::sqrt(variance);
        const double zscore = standard_deviation < 1e-9 ? 0.0 : (value - mean) / standard_deviation;
        history_.pop_front();
        history_.push_back(value);
        return zscore;
    }

    // Still O(window) per event, like baseline(), but over a fixed contiguous
    // ring (no deque, no allocation). With unrolled=true the loop keeps four
    // independent sums so the additions can overlap (and the compiler may use
    // SIMD). The summation order differs from baseline(), so z-scores can
    // differ in the last bits; compare_clients.py checks them to 1e-6.
    std::optional<double> windowed(double value, bool unrolled) {
        if (count_ < window_) {
            ring_[count_++] = value;
            return std::nullopt;
        }
        const double* data = ring_.data();
        double sum = 0.0;
        double sum_squares = 0.0;
        if (unrolled) {
            double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
            double q0 = 0.0, q1 = 0.0, q2 = 0.0, q3 = 0.0;
            std::size_t i = 0;
            for (; i + 4 <= window_; i += 4) {
                const double a = data[i], b = data[i + 1], c = data[i + 2], d = data[i + 3];
                s0 += a; s1 += b; s2 += c; s3 += d;
                q0 += a * a; q1 += b * b; q2 += c * c; q3 += d * d;
            }
            for (; i < window_; ++i) {
                s0 += data[i];
                q0 += data[i] * data[i];
            }
            sum = (s0 + s1) + (s2 + s3);
            sum_squares = (q0 + q1) + (q2 + q3);
        } else {
            for (std::size_t i = 0; i < window_; ++i) {
                sum += data[i];
                sum_squares += data[i] * data[i];
            }
        }
        const double mean = sum / static_cast<double>(window_);
        const double variance = std::max(0.0, sum_squares / static_cast<double>(window_) - mean * mean);
        const double standard_deviation = std::sqrt(variance);
        const double zscore = standard_deviation < 1e-9 ? 0.0 : (value - mean) / standard_deviation;
        ring_[next_] = value;
        next_ = (next_ + 1) % window_;
        return zscore;
    }

    std::optional<double> optimized(double value) {
        if (count_ < window_) {
            ring_[count_++] = value;
            sum_ += value;
            sum_squares_ += value * value;
            return std::nullopt;
        }
        const double mean = sum_ / static_cast<double>(window_);
        const double variance = std::max(0.0, sum_squares_ / static_cast<double>(window_) - mean * mean);
        const double standard_deviation = std::sqrt(variance);
        const double zscore = standard_deviation < 1e-9 ? 0.0 : (value - mean) / standard_deviation;

        const double oldest = ring_[next_];
        ring_[next_] = value;
        sum_ += value - oldest;
        sum_squares_ += value * value - oldest * oldest;
        next_ = (next_ + 1) % window_;
        return zscore;
    }

    std::string mode_;
    int windowed_kind_ = 0;  // 0 = baseline/optimized, 1 = array, 2 = unrolled
    std::size_t window_;
    std::deque<double> history_;
    std::vector<double> ring_;
    std::size_t count_ = 0;
    std::size_t next_ = 0;
    double sum_ = 0.0;
    double sum_squares_ = 0.0;
};

struct OrderResult {
    long long filled = 0;
    long long fill_value = 0;
    long long exchange_receive_ns = 0;
    long long match_complete_ns = 0;
    long long fill_return_ns = 0;
};

long long send_order(int exchange_fd, const std::string& client_id,
                     const std::string& order_id, long long event_seq,
                     long long feed_emit_ns, long long strategy_receive_ns,
                     long long strategy_start_ns, long long order_create_ns,
                     const std::string& symbol, const std::string& side,
                     long long limit_price, long long quantity, double zscore) {
    const long long order_send_ns = peng::monotonic_ns();
    std::ostringstream line;
    line.precision(10);
    line << "ORDER|" << client_id << '|' << order_id << '|' << event_seq << '|'
         << feed_emit_ns << '|' << strategy_receive_ns << '|' << strategy_start_ns << '|'
         << order_create_ns << '|' << order_send_ns << '|' << symbol << '|' << side << '|'
         << limit_price << '|' << quantity << '|' << zscore;
    if (!peng::send_line(exchange_fd, line.str())) {
        throw std::runtime_error("could not send order " + order_id);
    }

    return peng::monotonic_ns();
}

std::unordered_map<std::string, OrderResult> read_order_results(
    peng::LineReader& exchange_reader, const std::vector<std::string>& order_ids) {
    std::unordered_map<std::string, OrderResult> results;
    for (const auto& order_id : order_ids) {
        results.emplace(order_id, OrderResult{});
    }
    std::size_t completed = 0;
    std::string response;
    while (completed < order_ids.size() && exchange_reader.read_line(response)) {
        const auto fields = peng::split(response, '|');
        if (fields.empty()) {
            continue;
        }
        if (fields[0] == "FILL" && fields.size() >= 9 && results.count(fields[1])) {
            auto& result = results.at(fields[1]);
            result.filled += std::stoll(fields[5]);
            result.fill_value += std::stoll(fields[5]) * std::stoll(fields[6]);
            result.exchange_receive_ns = std::stoll(fields[7]);
            result.match_complete_ns = std::stoll(fields[8]);
        } else if (fields[0] == "DONE" && fields.size() >= 6 && results.count(fields[1])) {
            auto& result = results.at(fields[1]);
            result.exchange_receive_ns = std::stoll(fields[4]);
            result.match_complete_ns = std::stoll(fields[5]);
            result.fill_return_ns = peng::monotonic_ns();
            ++completed;
        } else if (fields[0] == "ERROR") {
            throw std::runtime_error("exchange error: " + response);
        }
    }
    if (completed != order_ids.size()) {
        throw std::runtime_error("exchange closed before all pair-order responses arrived");
    }
    return results;
}

// ---------------------------------------------------------------------------
// Optimized order path ("--orders optimized").
//
// The baseline path above builds each leg with std::ostringstream, a fresh
// std::vector of tuples, fresh std::string order ids, one send() per leg, and
// parses exchange replies with peng::split() into an unordered_map keyed by
// std::string. The optimized path below serializes both legs into one
// preallocated, reusable char buffer with std::to_chars (no heap allocation),
// sends the pair with a single send() call, and parses replies in place with
// std::string_view into a fixed two-slot result array. The wire format is
// byte-for-byte the same, so the exchange and the rest of the pipeline are
// unchanged.
// ---------------------------------------------------------------------------
class FastOrderWriter {
public:
    void clear() { size_ = 0; }

    void put(char value) {
        ensure(1);
        buffer_[size_++] = value;
    }

    void put(std::string_view text) {
        ensure(text.size());
        std::memcpy(buffer_.data() + size_, text.data(), text.size());
        size_ += text.size();
    }

    void put(long long value) {
        ensure(24);
        const auto result = std::to_chars(buffer_.data() + size_,
                                          buffer_.data() + buffer_.size(), value);
        size_ = static_cast<std::size_t>(result.ptr - buffer_.data());
    }

    // Matches std::ostringstream with precision(10), which uses %g formatting.
    void put_double(double value) {
        ensure(32);
        const int written = std::snprintf(buffer_.data() + size_, 32, "%.10g", value);
        if (written > 0) {
            size_ += static_cast<std::size_t>(std::min(written, 31));
        }
    }

    std::size_t size() const { return size_; }
    const char* data() const { return buffer_.data(); }

private:
    void ensure(std::size_t extra) {
        if (size_ + extra > buffer_.size()) {
            throw std::runtime_error("order buffer too small");
        }
    }

    std::array<char, 1024> buffer_{};
    std::size_t size_ = 0;
};

struct FastLeg {
    const char* symbol;
    const char* side;
    long long limit_price;
    std::size_t id_begin = 0;  // order id location inside the writer buffer
    std::size_t id_size = 0;
};

bool send_all(int fd, const char* data, std::size_t size) {
    std::size_t sent = 0;
    while (sent < size) {
        const ssize_t count = ::send(fd, data + sent, size - sent, 0);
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

// Splits on '|' into a fixed array of string_views. Returns the field count
// (capped at the array size; extra fields are ignored).
template <std::size_t N>
std::size_t split_view(std::string_view text, std::array<std::string_view, N>& fields) {
    std::size_t count = 0;
    std::size_t start = 0;
    while (count < N) {
        const auto bar = text.find('|', start);
        if (bar == std::string_view::npos) {
            fields[count++] = text.substr(start);
            break;
        }
        fields[count++] = text.substr(start, bar - start);
        start = bar + 1;
    }
    return count;
}

long long to_ll(std::string_view text) {
    long long value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc()) {
        throw std::runtime_error("bad integer in exchange reply: " + std::string(text));
    }
    return value;
}

void read_order_results_fast(peng::LineReader& exchange_reader,
                             const FastOrderWriter& writer,
                             const std::array<FastLeg, 2>& legs,
                             std::array<OrderResult, 2>& results) {
    results = {};
    std::size_t completed = 0;
    std::string response;
    std::array<std::string_view, 10> fields;
    const auto leg_index = [&](std::string_view id) -> int {
        for (int i = 0; i < 2; ++i) {
            if (id == std::string_view(writer.data() + legs[i].id_begin, legs[i].id_size)) {
                return i;
            }
        }
        return -1;
    };
    while (completed < legs.size() && exchange_reader.read_line(response)) {
        const std::size_t count = split_view(std::string_view(response), fields);
        if (count == 0) {
            continue;
        }
        if (fields[0] == "FILL" && count >= 9) {
            const int i = leg_index(fields[1]);
            if (i < 0) {
                continue;
            }
            const long long quantity = to_ll(fields[5]);
            results[i].filled += quantity;
            results[i].fill_value += quantity * to_ll(fields[6]);
            results[i].exchange_receive_ns = to_ll(fields[7]);
            results[i].match_complete_ns = to_ll(fields[8]);
        } else if (fields[0] == "DONE" && count >= 6) {
            const int i = leg_index(fields[1]);
            if (i < 0) {
                continue;
            }
            results[i].exchange_receive_ns = to_ll(fields[4]);
            results[i].match_complete_ns = to_ll(fields[5]);
            results[i].fill_return_ns = peng::monotonic_ns();
            ++completed;
        } else if (fields[0] == "ERROR") {
            throw std::runtime_error("exchange error: " + response);
        }
    }
    if (completed != legs.size()) {
        throw std::runtime_error("exchange closed before all pair-order responses arrived");
    }
}

// ---------------------------------------------------------------------------
// Disruptor-style handoff ("--pipeline disruptor").
//
// The default ("single") pipeline uses one thread that receives a market
// message, parses it, runs the strategy, sends orders and waits for the
// exchange before it reads the next message. With the disruptor pipeline a
// dedicated network thread receives and parses market messages and publishes
// them into a preallocated, power-of-two ring buffer. The strategy thread
// consumes them in order. The two threads coordinate only through two
// monotonically increasing sequence counters (no locks), each on its own cache
// line to avoid false sharing, and each side caches the other's counter so it
// rarely touches the shared cache line. Waiting is a short busy-spin followed
// by yielding the CPU. This is the single-producer / single-consumer case of
// the LMAX Disruptor pattern.
// ---------------------------------------------------------------------------
struct MarketEvent {
    long long seq = 0;
    long long feed_emit_ns = 0;
    long long strategy_receive_ns = 0;
    double a_mid = 0.0;
    double b_mid = 0.0;
    bool end = false;  // END from the feed, connection closed, or an error
};

inline void cpu_relax() {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield");
#endif
}

template <typename T, std::size_t Capacity>
class SpscRing {
    static_assert((Capacity & (Capacity - 1)) == 0, "capacity must be a power of two");

public:
    // Producer side: waits while the ring is full.
    void publish(const T& value) {
        const long long next = write_local_;
        int spins = 0;
        while (next - read_cache_ >= static_cast<long long>(Capacity)) {
            read_cache_ = read_seq_.value.load(std::memory_order_acquire);
            backoff(spins);
        }
        slots_[static_cast<std::size_t>(next) & (Capacity - 1)] = value;
        write_local_ = next + 1;
        write_seq_.value.store(write_local_, std::memory_order_release);
    }

    // Consumer side: waits while the ring is empty.
    T consume() {
        const long long next = read_local_;
        int spins = 0;
        while (next >= write_cache_) {
            write_cache_ = write_seq_.value.load(std::memory_order_acquire);
            if (next < write_cache_) {
                break;
            }
            backoff(spins);
        }
        T value = slots_[static_cast<std::size_t>(next) & (Capacity - 1)];
        read_local_ = next + 1;
        read_seq_.value.store(read_local_, std::memory_order_release);
        return value;
    }

    // Consumer side, nonblocking: returns false if the ring is empty.
    bool try_consume(T& value) {
        const long long next = read_local_;
        if (next >= write_cache_) {
            write_cache_ = write_seq_.value.load(std::memory_order_acquire);
            if (next >= write_cache_) {
                return false;
            }
        }
        value = slots_[static_cast<std::size_t>(next) & (Capacity - 1)];
        read_local_ = next + 1;
        read_seq_.value.store(read_local_, std::memory_order_release);
        return true;
    }

    static void wait_backoff(int& spins) { backoff(spins); }

    // Approximate number of events waiting, read by the consumer.
    long long depth() const {
        return write_seq_.value.load(std::memory_order_relaxed) - read_local_;
    }

private:
public:
    // When true, waiting never yields the CPU (lowest wake-up latency, but the
    // waiting thread keeps a core 100% busy). Set by --wait spin.
    static inline bool busy_spin = false;

private:
    static void backoff(int& spins) {
        if (busy_spin || ++spins < 256) {
            cpu_relax();
        } else {
            std::this_thread::yield();
        }
    }

    struct alignas(64) PaddedSequence {
        std::atomic<long long> value{0};
    };

    PaddedSequence write_seq_;  // last published + 1, written by producer
    PaddedSequence read_seq_;   // last consumed + 1, written by consumer
    // Producer-only state on its own cache line.
    alignas(64) long long write_local_ = 0;
    long long read_cache_ = 0;
    // Consumer-only state on its own cache line.
    alignas(64) long long read_local_ = 0;
    long long write_cache_ = 0;
    alignas(64) std::array<T, Capacity> slots_{};
};

using MarketRing = SpscRing<MarketEvent, 65536>;

// Parses one feed line. Returns false for END. Same parsing as the
// single-thread path, so only the threading differs between the pipelines.
bool parse_market_line(const std::string& line, MarketEvent& event) {
    const auto fields = peng::split(line, '|');
    if (!fields.empty() && fields[0] == "END") {
        return false;
    }
    if (fields.empty() || fields[0] != "MARKET" || fields.size() != 5) {
        throw std::runtime_error("malformed market message: " + line);
    }
    event.seq = std::stoll(fields[1]);
    event.feed_emit_ns = std::stoll(fields[2]);
    event.a_mid = std::stod(fields[3]);
    event.b_mid = std::stod(fields[4]);
    event.strategy_receive_ns = peng::monotonic_ns();
    event.end = false;
    return true;
}

// ---------------------------------------------------------------------------
// Optimization 6b: allocation-free market parsing ("--parse optimized").
// The baseline parse_market_line() builds a std::vector<std::string> with a
// stringstream and converts with std::stoll/std::stod. This version splits a
// std::string_view in place and converts integers with std::from_chars. The
// toolchain here (Apple clang 14 / libc++) does not implement from_chars for
// double, so prices are converted with strtod on a NUL-terminated stack copy:
// that is the same routine std::stod calls, so the parsed values are
// bit-identical to the baseline parse.
// ---------------------------------------------------------------------------
double view_to_double(std::string_view text) {
    char buffer[64];
    if (text.empty() || text.size() >= sizeof(buffer)) {
        throw std::runtime_error("bad price in market message");
    }
    std::memcpy(buffer, text.data(), text.size());
    buffer[text.size()] = '\0';
    char* end = nullptr;
    const double value = std::strtod(buffer, &end);
    if (end == buffer) {
        throw std::runtime_error("bad price in market message");
    }
    return value;
}

long long view_to_ll(std::string_view text) {
    long long value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc()) {
        throw std::runtime_error("bad integer in market message: " + std::string(text));
    }
    return value;
}

bool parse_market_view(std::string_view line, MarketEvent& event) {
    std::array<std::string_view, 6> fields;
    const std::size_t count = split_view(line, fields);
    if (count > 0 && fields[0] == "END") {
        return false;
    }
    if (count != 5 || fields[0] != "MARKET") {
        throw std::runtime_error("malformed market message: " + std::string(line));
    }
    event.seq = view_to_ll(fields[1]);
    event.feed_emit_ns = view_to_ll(fields[2]);
    event.a_mid = view_to_double(fields[3]);
    event.b_mid = view_to_double(fields[4]);
    event.strategy_receive_ns = peng::monotonic_ns();
    event.end = false;
    return true;
}

// ---------------------------------------------------------------------------
// Per-event metrics row. "--metrics-mode stream" (default) formats each row
// through std::ofstream and peng::csv_number as soon as it is final, exactly
// as before. "--metrics-mode buffered" (optimization 6a) stores the plain
// struct in a preallocated vector and formats everything with std::to_chars /
// "%.10g" into one buffer after the run, so no formatting or file I/O
// happens on the hot path. Both writers produce byte-identical CSV.
// ---------------------------------------------------------------------------
struct MetricsRow {
    long long seq = 0;
    bool has_z = false;
    double z = 0.0;
    const char* signal = "";
    long long feed_emit_ns = 0;
    long long strategy_receive_ns = 0;
    long long strategy_start_ns = 0;
    long long order_create_ns = 0;
    long long latest_order_send_ns = 0;
    int orders_sent = 0;
    long long fills_for_event = 0;
    long long filled_qty = 0;
    long long fill_value = 0;
    long long latest_exchange_receive = 0;
    long long latest_match_complete = 0;
    long long latest_fill_return = 0;
    double queue_delay = 0.0;
    double completion_delay = 0.0;
    long long decision_ns = 0;
    long long order_build_start_ns = 0;
    long long orders_send_start_ns = 0;
    long long max_match_service_ns = 0;
    long long max_exchange_response_ns = 0;
    long long handoff_ns = 0;
    long long ring_depth = -1;
    int orders_skipped = 0;
};

const char* signal_literal(const std::string& signal) {
    static const char* const known[] = {"WARMUP", "REARM", "HOLD", "BUY_ALPHA_SELL_BETA",
                                        "SELL_ALPHA_BUY_BETA"};
    for (const char* name : known) {
        if (signal == name) {
            return name;
        }
    }
    throw std::runtime_error("unknown signal " + signal);
}

const char* kMetricsHeader =
    "seq,mode,zscore,signal,feed_emit_ns,strategy_receive_ns,"
    "strategy_start_ns,order_create_ns,order_send_complete_ns,orders_sent,fills,"
    "filled_qty,average_fill_price,"
    "exchange_receive_ns,match_complete_ns,fill_return_ns,"
    "queue_delay_ns,event_to_completion_ns,event_to_fill_ns,"
    "decision_ns,order_build_ns,orders_send_ns,exchange_match_ns,"
    "exchange_response_ns,pair_exchange_span_ns,order_path_ns,handoff_ns,ring_depth,"
    "orders_skipped\n";

double average_price(const MetricsRow& r) {
    return r.filled_qty == 0 ? std::numeric_limits<double>::quiet_NaN()
                             : static_cast<double>(r.fill_value) / r.filled_qty;
}

// The original ostream formatting, unchanged apart from reading a struct.
void write_row_stream(std::ostream& metrics, const MetricsRow& r, const std::string& mode) {
    metrics << r.seq << ',' << mode << ','
            << (r.has_z ? peng::csv_number(r.z) : "") << ','
            << r.signal << ',' << r.feed_emit_ns << ',' << r.strategy_receive_ns << ','
            << r.strategy_start_ns << ',' << r.order_create_ns << ','
            << r.latest_order_send_ns << ',' << r.orders_sent << ',' << r.fills_for_event << ','
            << r.filled_qty << ',' << peng::csv_number(average_price(r)) << ','
            << r.latest_exchange_receive << ',' << r.latest_match_complete << ','
            << r.latest_fill_return << ',' << peng::csv_number(r.queue_delay) << ','
            << peng::csv_number(r.completion_delay) << ','
            << (r.latest_fill_return == 0 ? "" : peng::csv_number(r.latest_fill_return - r.feed_emit_ns))
            << ',' << peng::csv_number(r.decision_ns)
            << ',' << (r.order_build_start_ns == 0 ? "" : peng::csv_number(r.order_create_ns - r.order_build_start_ns))
            << ',' << (r.orders_send_start_ns == 0 ? "" : peng::csv_number(r.latest_order_send_ns - r.orders_send_start_ns))
            << ',' << (r.latest_exchange_receive == 0 ? "" : peng::csv_number(r.max_match_service_ns))
            << ',' << (r.latest_match_complete == 0 ? "" : peng::csv_number(r.max_exchange_response_ns))
            << ',' << (r.latest_exchange_receive == 0 ? "" : peng::csv_number(r.latest_match_complete - r.latest_exchange_receive))
            << ',' << (r.order_build_start_ns == 0 ? "" : peng::csv_number(r.latest_order_send_ns - r.order_build_start_ns))
            << ',' << r.handoff_ns
            << ',' << (r.ring_depth < 0 ? std::string() : std::to_string(r.ring_depth))
            << ',' << r.orders_skipped
            << '\n';
}

class CsvBuffer {
public:
    void reserve(std::size_t bytes) { out_.reserve(bytes); }
    void ch(char c) { out_.push_back(c); }
    void text(const char* t) { out_.append(t); }
    void text(const std::string& t) { out_.append(t); }
    void integer(long long v) {
        char buf[24];
        const auto r = std::to_chars(buf, buf + sizeof(buf), v);
        out_.append(buf, static_cast<std::size_t>(r.ptr - buf));
    }
    // Same output as peng::csv_number (ostream precision 10 == "%.10g").
    void number(double v) {
        if (!std::isfinite(v)) {
            return;
        }
        char buf[40];
        const int n = std::snprintf(buf, sizeof(buf), "%.10g", v);
        out_.append(buf, static_cast<std::size_t>(std::max(0, std::min(n, 39))));
    }
    const std::string& data() const { return out_; }

private:
    std::string out_;
};

void write_row_fast(CsvBuffer& b, const MetricsRow& r, const std::string& mode) {
    b.integer(r.seq); b.ch(','); b.text(mode); b.ch(',');
    if (r.has_z) { b.number(r.z); }
    b.ch(','); b.text(r.signal); b.ch(',');
    b.integer(r.feed_emit_ns); b.ch(','); b.integer(r.strategy_receive_ns); b.ch(',');
    b.integer(r.strategy_start_ns); b.ch(','); b.integer(r.order_create_ns); b.ch(',');
    b.integer(r.latest_order_send_ns); b.ch(','); b.integer(r.orders_sent); b.ch(',');
    b.integer(r.fills_for_event); b.ch(','); b.integer(r.filled_qty); b.ch(',');
    b.number(average_price(r)); b.ch(',');
    b.integer(r.latest_exchange_receive); b.ch(','); b.integer(r.latest_match_complete); b.ch(',');
    b.integer(r.latest_fill_return); b.ch(','); b.number(r.queue_delay); b.ch(',');
    b.number(r.completion_delay); b.ch(',');
    if (r.latest_fill_return != 0) { b.number(static_cast<double>(r.latest_fill_return - r.feed_emit_ns)); }
    b.ch(','); b.number(static_cast<double>(r.decision_ns));
    b.ch(','); if (r.order_build_start_ns != 0) { b.number(static_cast<double>(r.order_create_ns - r.order_build_start_ns)); }
    b.ch(','); if (r.orders_send_start_ns != 0) { b.number(static_cast<double>(r.latest_order_send_ns - r.orders_send_start_ns)); }
    b.ch(','); if (r.latest_exchange_receive != 0) { b.number(static_cast<double>(r.max_match_service_ns)); }
    b.ch(','); if (r.latest_match_complete != 0) { b.number(static_cast<double>(r.max_exchange_response_ns)); }
    b.ch(','); if (r.latest_exchange_receive != 0) { b.number(static_cast<double>(r.latest_match_complete - r.latest_exchange_receive)); }
    b.ch(','); if (r.order_build_start_ns != 0) { b.number(static_cast<double>(r.latest_order_send_ns - r.order_build_start_ns)); }
    b.ch(','); b.integer(r.handoff_ns);
    b.ch(','); if (r.ring_depth >= 0) { b.integer(r.ring_depth); }
    b.ch(','); b.integer(r.orders_skipped);
    b.ch('\n');
}

void usage() {
    std::cout << "strategy_client --id NAME --mode baseline|optimized "
                 "--feed-port PORT --exchange-port PORT [--window N] "
                 "[--entry-z Z] [--exit-z Z] [--qty N] [--metrics FILE] "
                 "[--force-signal BUY_ALPHA_SELL_BETA|SELL_ALPHA_BUY_BETA "
                 "[--force-after-warmup] --ack-events] "
                 "[--rolling baseline|optimized|array|unrolled] [--orders baseline|optimized] "
                 "[--pipeline single|disruptor] [--wait yield|spin] "
                 "[--metrics-mode stream|buffered] [--parse baseline|optimized] "
                 "[--async off|on] [--max-inflight N] [--reserve N] "
                 "[--warm off|on] [--idle block|spin]\n"
                 "  --mode sets the default for --rolling and --orders; pass either\n"
                 "  flag to switch one optimization on or off independently.\n";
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
        const std::string id = peng::arg(args, "id", "client");
        const std::string mode = peng::arg(args, "mode", "baseline");
        if (mode != "baseline" && mode != "optimized") {
            throw std::runtime_error("mode must be baseline or optimized");
        }
        // Each optimization can be toggled on its own so it can be measured in
        // isolation; --mode picks the default for all of them.
        const std::string rolling_mode = peng::arg(args, "rolling", mode);
        const std::string orders_mode = peng::arg(args, "orders", mode);
        if (rolling_mode != "baseline" && rolling_mode != "optimized" &&
            rolling_mode != "array" && rolling_mode != "unrolled") {
            throw std::runtime_error("--rolling must be baseline, optimized, array or unrolled");
        }
        if (orders_mode != "baseline" && orders_mode != "optimized") {
            throw std::runtime_error("--orders must be baseline or optimized");
        }
        const bool fast_orders = orders_mode == "optimized";
        const std::string pipeline = peng::arg(args, "pipeline", "single");
        if (pipeline != "single" && pipeline != "disruptor") {
            throw std::runtime_error("--pipeline must be single or disruptor");
        }
        const bool use_disruptor = pipeline == "disruptor";
        const std::string wait_mode = peng::arg(args, "wait", "yield");
        if (wait_mode != "yield" && wait_mode != "spin") {
            throw std::runtime_error("--wait must be yield or spin");
        }
        MarketRing::busy_spin = wait_mode == "spin";
        const std::string metrics_mode = peng::arg(args, "metrics-mode", "stream");
        if (metrics_mode != "stream" && metrics_mode != "buffered") {
            throw std::runtime_error("--metrics-mode must be stream or buffered");
        }
        const bool buffered_metrics = metrics_mode == "buffered";
        const std::string parse_mode = peng::arg(args, "parse", "baseline");
        if (parse_mode != "baseline" && parse_mode != "optimized") {
            throw std::runtime_error("--parse must be baseline or optimized");
        }
        const bool fast_parse = parse_mode == "optimized";
        const std::string async_mode = peng::arg(args, "async", "off");
        if (async_mode != "off" && async_mode != "on") {
            throw std::runtime_error("--async must be off or on");
        }
        const bool async_orders = async_mode == "on";
        if (async_orders && !fast_orders) {
            throw std::runtime_error("--async on requires --orders optimized");
        }
        const long long reserve_rows = peng::arg_ll(args, "reserve", 65536);
        const long long max_inflight = peng::arg_ll(args, "max-inflight", 1);
        if (max_inflight < 1 || max_inflight > 1024) {
            throw std::runtime_error("--max-inflight must be between 1 and 1024");
        }
        // Cache warming (Bilokon & Gunduz 2023): run the order-building and
        // reply-parsing code on events that do not trade, so it stays in the
        // caches for the next real signal. Nothing extra is sent.
        const std::string warm_mode = peng::arg(args, "warm", "off");
        if (warm_mode != "off" && warm_mode != "on") {
            throw std::runtime_error("--warm must be off or on");
        }
        const bool warm_hot_path = warm_mode == "on";
        if (warm_hot_path && !fast_orders) {
            throw std::runtime_error("--warm on requires --orders optimized");
        }
        // --idle spin: while waiting for the next market message, busy-poll the
        // feed socket instead of blocking in recv(); with --warm on, the hot
        // path is also re-warmed about every 10 us while idle.
        const std::string idle_mode = peng::arg(args, "idle", "block");
        if (idle_mode != "block" && idle_mode != "spin") {
            throw std::runtime_error("--idle must be block or spin");
        }
        const bool idle_spin = idle_mode == "spin";
        if (idle_spin && (!fast_parse || use_disruptor)) {
            throw std::runtime_error("--idle spin requires --parse optimized and --pipeline single");
        }
        const std::string host = peng::arg(args, "host", "127.0.0.1");
        const int feed_port = peng::arg_int(args, "feed-port", 7410);
        const int exchange_port = peng::arg_int(args, "exchange-port", 7420);
        const std::size_t window = static_cast<std::size_t>(peng::arg_int(args, "window", 16));
        const double entry_z = peng::arg_double(args, "entry-z", 2.5);
        const double exit_z = peng::arg_double(args, "exit-z", 1.0);
        const std::string forced_signal = peng::arg(args, "force-signal", "");
        const bool force_after_warmup = args.count("force-after-warmup") != 0;
        const bool acknowledge_events = args.count("ack-events") != 0;
        if (!forced_signal.empty() && forced_signal != "BUY_ALPHA_SELL_BETA" &&
            forced_signal != "SELL_ALPHA_BUY_BETA") {
            throw std::runtime_error("force-signal must be BUY_ALPHA_SELL_BETA or SELL_ALPHA_BUY_BETA");
        }
        const long long quantity = peng::arg_ll(args, "qty", 1);
        const long long a_bid = peng::arg_ll(args, "a-bid", 9999);
        const long long a_ask = peng::arg_ll(args, "a-ask", 10001);
        const long long b_bid = peng::arg_ll(args, "b-bid", 4999);
        const long long b_ask = peng::arg_ll(args, "b-ask", 5001);
        const long long tick = peng::arg_ll(args, "tick", 1);
        if (quantity <= 0 || entry_z <= 0.0 || exit_z < 0.0 || exit_z >= entry_z) {
            throw std::runtime_error("qty must be positive and 0 <= exit-z < entry-z");
        }

        const int feed_fd = peng::connect_tcp(host, feed_port);
        const int exchange_fd = peng::connect_tcp(host, exchange_port);
        peng::LineReader feed_reader(feed_fd);
        peng::LineReader exchange_reader(exchange_fd);
        if (!peng::send_line(feed_fd, "HELLO|" + id + "|" + mode)) {
            throw std::runtime_error("could not register with market feed");
        }
        if (!peng::send_line(exchange_fd, "HELLO|" + id)) {
            throw std::runtime_error("could not register with mock exchange");
        }
        std::string ready;
        if (!feed_reader.read_line(ready) || ready.rfind("READY|", 0) != 0) {
            throw std::runtime_error("market feed did not accept client: " + ready);
        }
        if (!exchange_reader.read_line(ready) || ready.rfind("READY|", 0) != 0) {
            throw std::runtime_error("mock exchange did not accept client: " + ready);
        }

        const std::string metrics_path = peng::arg(args, "metrics", "");
        std::ofstream metrics;
        if (!metrics_path.empty()) {
            metrics.open(metrics_path);
            if (!metrics) {
                throw std::runtime_error("could not open metrics file: " + metrics_path);
            }
            metrics << kMetricsHeader;
        }

        RollingZScore rolling(rolling_mode, window);
        FastOrderWriter order_writer;
        std::array<FastLeg, 2> fast_legs{};
        std::array<OrderResult, 2> fast_results{};
        bool armed = true;
        std::vector<double> queue_delays;
        std::vector<double> completion_delays;
        std::vector<double> fill_delays;
        std::vector<double> decision_delays;
        std::vector<double> build_delays;
        std::vector<double> send_delays;
        std::vector<double> match_delays;
        std::vector<double> response_delays;
        std::vector<double> order_path_delays;
        long long event_count = 0;
        long long signal_count = 0;
        long long fill_count = 0;
        long long run_start_ns = 0;
        long long run_end_ns = 0;
        std::string line;
        // Disruptor pipeline: a network thread receives and parses market
        // messages and publishes them into the ring for this thread.
        std::unique_ptr<MarketRing> ring;
        std::thread receiver;
        std::string receiver_error;
        if (use_disruptor) {
            ring = std::make_unique<MarketRing>();
            receiver = std::thread([&feed_reader, &ring, &receiver_error, fast_parse] {
                std::string received;
                MarketEvent event;
                try {
                    if (fast_parse) {
                        std::string_view view;
                        while (feed_reader.read_line_view(view)) {
                            if (view.empty()) {
                                continue;
                            }
                            if (!parse_market_view(view, event)) {
                                break;
                            }
                            ring->publish(event);
                        }
                    } else
                    while (feed_reader.read_line(received)) {
                        if (received.empty()) {
                            continue;
                        }
                        if (!parse_market_line(received, event)) {
                            break;
                        }
                        ring->publish(event);
                    }
                } catch (const std::exception& error) {
                    receiver_error = error.what();
                }
                MarketEvent end;
                end.end = true;
                ring->publish(end);
            });
        }
        // If the strategy thread exits with an error, detach the receiver so
        // unwinding does not call std::terminate on a joinable thread.
        struct DetachOnExit {
            std::thread& thread;
            ~DetachOnExit() {
                if (thread.joinable()) {
                    thread.detach();
                }
            }
        } detach_guard{receiver};
        std::vector<double> handoff_delays;

        // ---- Metrics rows (stream: written as soon as final; buffered: at exit).
        std::vector<MetricsRow> rows;
        rows.reserve(static_cast<std::size_t>(std::max<long long>(16, reserve_rows)));
        std::size_t rows_flushed = 0;
        const auto flush_rows = [&](std::size_t limit) {
            if (buffered_metrics) {
                return;  // everything is written after the run
            }
            if (metrics) {
                for (std::size_t i = rows_flushed; i < limit; ++i) {
                    write_row_stream(metrics, rows[i], mode);
                }
            }
            if (limit == rows.size()) {
                rows.clear();  // keeps capacity; no allocation in steady state
                rows_flushed = 0;
            } else {
                rows_flushed = limit;
            }
        };

        // ---- Optimization 7: asynchronous order handling ("--async on").
        // At most one order pair is in flight. The strategy keeps reading and
        // evaluating market events while the pair is outstanding; exchange
        // replies are drained between events (nonblocking recv, or poll()
        // when no market data is buffered). An entry signal that fires while
        // a pair is outstanding is still computed and logged, but its orders
        // are skipped and counted in orders_skipped.
        // --max-inflight N: up to N pairs outstanding, each in its own slot
        // of a fixed table with its own copy of the order bytes (for id
        // matching) and its own results, so replies may interleave.
        struct InflightPair {
            bool active = false;
            std::size_t row = 0;
            FastOrderWriter writer;
            std::array<FastLeg, 2> legs{};
            std::array<OrderResult, 2> results{};
            std::size_t completed = 0;
        };
        std::vector<InflightPair> inflight(static_cast<std::size_t>(max_inflight));
        std::size_t inflight_count = 0;
        bool pair_in_flight = false;  // inflight_count > 0
        long long pair_completed_count = 0;
        long long orders_skipped_total = 0;
        long long max_inflight_seen = 0;
        // Oldest row still waiting for a pair (rows are written in order).
        const auto oldest_pending_row = [&]() -> std::size_t {
            std::size_t oldest = rows.size();
            for (const InflightPair& p : inflight) {
                if (p.active) {
                    oldest = std::min(oldest, p.row);
                }
            }
            return oldest;
        };
        bool feed_eof = false;
        std::string exchange_line;

        // Folds a pair's exchange results into its metrics row (same
        // arithmetic as the synchronous path).
        const auto apply_results = [&](const std::array<OrderResult, 2>& results, MetricsRow& row) {
            for (const OrderResult& result : results) {
                if (result.exchange_receive_ns > 0 &&
                    (row.latest_exchange_receive == 0 ||
                     result.exchange_receive_ns < row.latest_exchange_receive)) {
                    row.latest_exchange_receive = result.exchange_receive_ns;
                }
                row.latest_match_complete = std::max(row.latest_match_complete, result.match_complete_ns);
                row.latest_fill_return = std::max(row.latest_fill_return, result.fill_return_ns);
                if (result.match_complete_ns >= result.exchange_receive_ns) {
                    row.max_match_service_ns = std::max(
                        row.max_match_service_ns, result.match_complete_ns - result.exchange_receive_ns);
                }
                if (result.fill_return_ns >= result.match_complete_ns) {
                    row.max_exchange_response_ns = std::max(
                        row.max_exchange_response_ns, result.fill_return_ns - result.match_complete_ns);
                }
                if (result.filled > 0) {
                    ++row.fills_for_event;
                    ++fill_count;
                    row.filled_qty += result.filled;
                    row.fill_value += result.fill_value;
                    fill_delays.push_back(static_cast<double>(result.fill_return_ns - row.feed_emit_ns));
                }
            }
            if (row.max_match_service_ns > 0) {
                match_delays.push_back(static_cast<double>(row.max_match_service_ns));
            }
            if (row.max_exchange_response_ns > 0) {
                response_delays.push_back(static_cast<double>(row.max_exchange_response_ns));
            }
        };

        const auto complete_pair = [&](InflightPair& pair) {
            MetricsRow& row = rows[pair.row];
            apply_results(pair.results, row);
            const long long now = peng::monotonic_ns();
            // The signal event is complete once both legs are done, as in
            // the synchronous path.
            row.completion_delay = static_cast<double>(now - row.feed_emit_ns);
            completion_delays.push_back(row.completion_delay);
            run_end_ns = std::max(run_end_ns, now);
            pair.active = false;
            --inflight_count;
            pair_in_flight = inflight_count > 0;
            ++pair_completed_count;
            flush_rows(oldest_pending_row());
        };

        // Handles one exchange reply for the in-flight pair.
        const auto handle_exchange_line = [&](std::string_view response) {
            std::array<std::string_view, 10> fields;
            const std::size_t count = split_view(response, fields);
            if (count == 0 || !pair_in_flight) {
                return;
            }
            // Finds the slot and leg that own this order id.
            InflightPair* owner = nullptr;
            int i = -1;
            for (InflightPair& p : inflight) {
                if (!p.active) {
                    continue;
                }
                for (int leg = 0; leg < 2; ++leg) {
                    if (fields[1] == std::string_view(p.writer.data() + p.legs[leg].id_begin,
                                                      p.legs[leg].id_size)) {
                        owner = &p;
                        i = leg;
                        break;
                    }
                }
                if (owner != nullptr) {
                    break;
                }
            }
            if (fields[0] == "FILL" && count >= 9) {
                if (owner == nullptr) {
                    return;
                }
                const long long q = to_ll(fields[5]);
                owner->results[i].filled += q;
                owner->results[i].fill_value += q * to_ll(fields[6]);
                owner->results[i].exchange_receive_ns = to_ll(fields[7]);
                owner->results[i].match_complete_ns = to_ll(fields[8]);
            } else if (fields[0] == "DONE" && count >= 6) {
                if (owner == nullptr) {
                    return;
                }
                owner->results[i].exchange_receive_ns = to_ll(fields[4]);
                owner->results[i].match_complete_ns = to_ll(fields[5]);
                owner->results[i].fill_return_ns = peng::monotonic_ns();
                if (++owner->completed == 2) {
                    complete_pair(*owner);
                }
            } else if (fields[0] == "ERROR") {
                throw std::runtime_error("exchange error: " + std::string(response));
            }
        };

        const auto process_exchange_buffer = [&] {
            std::string_view view;
            while (pair_in_flight && exchange_reader.pop_line_view(view)) {
                handle_exchange_line(view);
            }
        };

        // Nonblocking: picks up any replies that have already arrived.
        const auto poll_exchange = [&] {
            process_exchange_buffer();
            while (pair_in_flight) {
                const int got = exchange_reader.recv_some(true);
                if (got == 0) {
                    throw std::runtime_error("exchange closed with an order pair in flight");
                }
                if (got < 0) {
                    break;
                }
                process_exchange_buffer();
            }
        };

        // Blocking: waits until the in-flight pair is complete.
        const auto finish_pair = [&] {
            process_exchange_buffer();
            while (pair_in_flight) {
                if (exchange_reader.recv_some(false) <= 0) {
                    throw std::runtime_error("exchange closed before all pair-order responses arrived");
                }
                process_exchange_buffer();
            }
        };

        // Serializes both legs of a pair into a writer (the optimized order
        // path). Shared by real signals and by cache warming.
        const auto build_pair = [&](FastOrderWriter& writer, std::array<FastLeg, 2>& legs,
                                    long long seq, long long feed_emit_ns,
                                    long long strategy_receive_ns, long long strategy_start_ns,
                                    long long order_create_ns, long long stamp_ns,
                                    double zscore_field) {
            writer.clear();
            for (int leg = 0; leg < 2; ++leg) {
                FastLeg& out = legs[leg];
                writer.put(std::string_view("ORDER|"));
                writer.put(std::string_view(id));
                writer.put('|');
                out.id_begin = writer.size();
                writer.put(std::string_view(id));
                writer.put('-');
                writer.put(seq);
                writer.put('-');
                writer.put(std::string_view(out.symbol));
                writer.put('-');
                writer.put(static_cast<long long>(leg));
                out.id_size = writer.size() - out.id_begin;
                writer.put('|');
                writer.put(seq);
                writer.put('|');
                writer.put(feed_emit_ns);
                writer.put('|');
                writer.put(strategy_receive_ns);
                writer.put('|');
                writer.put(strategy_start_ns);
                writer.put('|');
                writer.put(order_create_ns);
                writer.put('|');
                writer.put(stamp_ns);
                writer.put('|');
                writer.put(std::string_view(out.symbol));
                writer.put('|');
                writer.put(std::string_view(out.side));
                writer.put('|');
                writer.put(out.limit_price);
                writer.put('|');
                writer.put(quantity);
                writer.put('|');
                writer.put_double(zscore_field);
                writer.put('\n');
            }
        };

        // Cache warming: build a dummy pair into a scratch writer and parse a
        // canned FILL and DONE reply with the same code the real path uses.
        // The result feeds a volatile sink so the compiler cannot drop it.
        FastOrderWriter warm_writer;
        std::array<FastLeg, 2> warm_legs{};
        long long warm_calls = 0;
        static volatile long long warm_sink = 0;
        const auto warm_path = [&](long long seq, double zscore_field) {
            const long long now = peng::monotonic_ns();
            const bool buy_alpha = (seq & 1) == 0;
            warm_legs[0] = {"ALPHA", buy_alpha ? "BUY" : "SELL", buy_alpha ? a_ask + tick : a_bid - tick};
            warm_legs[1] = {"BETA", buy_alpha ? "SELL" : "BUY", buy_alpha ? b_bid - tick : b_ask + tick};
            build_pair(warm_writer, warm_legs, seq, now, now, now, now, now, zscore_field);
            std::array<std::string_view, 10> fields;
            static constexpr std::string_view kFill = "FILL|warm-0-ALPHA-0|warm|ALPHA|BUY|1|10001|1000|1001";
            static constexpr std::string_view kDone = "DONE|warm-0-ALPHA-0|warm|1|1000|1001";
            long long check = static_cast<long long>(warm_writer.size());
            if (split_view(kFill, fields) >= 9) {
                check += to_ll(fields[5]) * to_ll(fields[6]) + to_ll(fields[7]) + to_ll(fields[8]);
            }
            if (split_view(kDone, fields) >= 6) {
                check += to_ll(fields[4]) + to_ll(fields[5]);
            }
            check += (fields[1] == std::string_view(warm_writer.data() + warm_legs[0].id_begin,
                                                    warm_legs[0].id_size)) ? 1 : 0;
            warm_sink = warm_sink + check;
            ++warm_calls;
        };

        // Gets the next market event. Returns false at the end of the feed.
        const auto next_event = [&](MarketEvent& event, long long& ring_depth) -> bool {
            ring_depth = -1;
            if (use_disruptor) {
                if (async_orders) {
                    int spins = 0;
                    for (;;) {
                        if (pair_in_flight) {
                            poll_exchange();
                        }
                        if (ring->try_consume(event)) {
                            break;
                        }
                        if (!pair_in_flight) {
                            event = ring->consume();
                            break;
                        }
                        MarketRing::wait_backoff(spins);
                    }
                } else {
                    event = ring->consume();
                }
                if (event.end) {
                    return false;
                }
                ring_depth = ring->depth();
                return true;
            }
            if (async_orders && pair_in_flight) {
                poll_exchange();
                // While a pair is outstanding and no market data is buffered,
                // wait on both sockets so fills are stamped when they arrive.
                while (pair_in_flight && !feed_eof && !feed_reader.has_line()) {
                    pollfd fds[2] = {{feed_fd, POLLIN, 0}, {exchange_fd, POLLIN, 0}};
                    const int ready = ::poll(fds, 2, -1);
                    if (ready < 0) {
                        if (errno == EINTR) {
                            continue;
                        }
                        throw std::runtime_error("poll failed");
                    }
                    if (fds[1].revents != 0) {
                        if (exchange_reader.recv_some(true) == 0) {
                            throw std::runtime_error("exchange closed with an order pair in flight");
                        }
                        process_exchange_buffer();
                    }
                    if (fds[0].revents != 0 && feed_reader.recv_some(true) == 0) {
                        feed_eof = true;
                    }
                }
            }
            if (idle_spin) {
                // Busy-poll the feed socket rather than sleeping in recv().
                long long last_warm_ns = peng::monotonic_ns();
                while (!feed_eof && !feed_reader.has_line()) {
                    const int got = feed_reader.recv_some(true);
                    if (got == 0) {
                        feed_eof = true;
                        break;
                    }
                    if (got < 0 && warm_hot_path) {
                        const long long now = peng::monotonic_ns();
                        if (now - last_warm_ns >= 10000) {
                            warm_path(event_count, 0.0);
                            last_warm_ns = now;
                        }
                    }
                }
            }
            if (fast_parse || async_orders) {
                std::string_view view;
                for (;;) {
                    if (!feed_reader.read_line_view(view)) {
                        return false;
                    }
                    if (view.empty()) {
                        continue;
                    }
                    return fast_parse ? parse_market_view(view, event)
                                      : parse_market_line(std::string(view), event);
                }
            }
            for (;;) {
                if (!feed_reader.read_line(line)) {
                    return false;
                }
                if (line.empty()) {
                    continue;
                }
                return parse_market_line(line, event);
            }
        };

        for (;;) {
            MarketEvent event;
            long long ring_depth = -1;
            if (!next_event(event, ring_depth)) {
                break;
            }

            const long long seq = event.seq;
            const long long feed_emit_ns = event.feed_emit_ns;
            const double a_mid = event.a_mid;
            const double b_mid = event.b_mid;
            const long long strategy_receive_ns = event.strategy_receive_ns;
            if (run_start_ns == 0) {
                run_start_ns = strategy_receive_ns;
            }
            const long long strategy_start_ns = peng::monotonic_ns();
            const long long handoff_ns = strategy_start_ns - strategy_receive_ns;
            handoff_delays.push_back(static_cast<double>(handoff_ns));
            // A constant shift leaves the z-score unchanged and avoids subtracting
            // large, nearly equal squared means in the rolling variance calculation.
            const double spread = a_mid - b_mid - (a_bid - b_bid);
            const auto zscore_value = rolling.evaluate_and_add(spread);

            std::string signal;
            if (!zscore_value) {
                signal = "WARMUP";
            } else if (!armed && std::abs(*zscore_value) <= exit_z) {
                armed = true;
                signal = "REARM";
            } else if (armed && *zscore_value <= -entry_z) {
                signal = "BUY_ALPHA_SELL_BETA";
                armed = false;
            } else if (armed && *zscore_value >= entry_z) {
                signal = "SELL_ALPHA_BUY_BETA";
                armed = false;
            } else {
                signal = "HOLD";
            }
            if (!forced_signal.empty() &&
                (!force_after_warmup || zscore_value.has_value())) {
                signal = forced_signal;
            }
            const long long decision_complete_ns = peng::monotonic_ns();

            int orders_sent = 0;
            int orders_skipped = 0;
            bool deferred = false;
            long long fills_for_event = 0;
            long long filled_qty = 0;
            long long fill_value = 0;
            long long latest_exchange_receive = 0;
            long long latest_match_complete = 0;
            long long latest_fill_return = 0;
            long long max_match_service_ns = 0;
            long long max_exchange_response_ns = 0;
            long long order_create_ns = 0;
            long long latest_order_send_ns = 0;
            long long order_build_start_ns = 0;
            long long orders_send_start_ns = 0;
            if (signal == "BUY_ALPHA_SELL_BETA" || signal == "SELL_ALPHA_BUY_BETA") {
                ++signal_count;
            }
            if ((signal == "BUY_ALPHA_SELL_BETA" || signal == "SELL_ALPHA_BUY_BETA") &&
                async_orders && inflight_count >= inflight.size()) {
                // Signal computed and logged as usual; orders not sent
                // because the in-flight limit is reached.
                orders_skipped = 1;
                ++orders_skipped_total;
            } else if (signal == "BUY_ALPHA_SELL_BETA" || signal == "SELL_ALPHA_BUY_BETA") {
                order_build_start_ns = peng::monotonic_ns();
                if (fast_orders) {
                    // Build and serialize both legs into one reusable buffer.
                    if (signal == "BUY_ALPHA_SELL_BETA") {
                        fast_legs[0] = {"ALPHA", "BUY", a_ask + tick};
                        fast_legs[1] = {"BETA", "SELL", b_bid - tick};
                    } else {
                        fast_legs[0] = {"ALPHA", "SELL", a_bid - tick};
                        fast_legs[1] = {"BETA", "BUY", b_ask + tick};
                    }
                    order_create_ns = peng::monotonic_ns();
                    const long long stamp_ns = order_create_ns;
                    const double zscore_field = zscore_value.value_or(0.0);
                    build_pair(order_writer, fast_legs, seq, feed_emit_ns, strategy_receive_ns,
                               strategy_start_ns, order_create_ns, stamp_ns, zscore_field);
                    orders_send_start_ns = peng::monotonic_ns();
                    // One send() for both legs instead of one per leg.
                    if (!send_all(exchange_fd, order_writer.data(), order_writer.size())) {
                        throw std::runtime_error("could not send order pair");
                    }
                    latest_order_send_ns = peng::monotonic_ns();
                    orders_sent = 2;
                    if (async_orders) {
                        // Do not wait: replies are matched up as they arrive.
                        InflightPair* slot = nullptr;
                        for (InflightPair& p : inflight) {
                            if (!p.active) {
                                slot = &p;
                                break;
                            }
                        }
                        slot->active = true;
                        slot->row = rows.size();  // this event's row, pushed below
                        slot->writer = order_writer;
                        slot->legs = fast_legs;
                        slot->results = {};
                        slot->completed = 0;
                        ++inflight_count;
                        max_inflight_seen = std::max<long long>(max_inflight_seen, inflight_count);
                        pair_in_flight = true;
                        deferred = true;
                    } else {
                    read_order_results_fast(exchange_reader, order_writer, fast_legs, fast_results);
                    MetricsRow folded;
                    folded.feed_emit_ns = feed_emit_ns;
                    apply_results(fast_results, folded);
                    latest_exchange_receive = folded.latest_exchange_receive;
                    latest_match_complete = folded.latest_match_complete;
                    latest_fill_return = folded.latest_fill_return;
                    max_match_service_ns = folded.max_match_service_ns;
                    max_exchange_response_ns = folded.max_exchange_response_ns;
                    fills_for_event = folded.fills_for_event;
                    filled_qty = folded.filled_qty;
                    fill_value = folded.fill_value;
                    }
                } else {
                std::vector<std::tuple<std::string, std::string, long long>> orders;
                if (signal == "BUY_ALPHA_SELL_BETA") {
                    orders.emplace_back("ALPHA", "BUY", a_ask + tick);
                    orders.emplace_back("BETA", "SELL", b_bid - tick);
                } else {
                    orders.emplace_back("ALPHA", "SELL", a_bid - tick);
                    orders.emplace_back("BETA", "BUY", b_ask + tick);
                }
                order_create_ns = peng::monotonic_ns();
                orders_send_start_ns = peng::monotonic_ns();
                int leg = 0;
                std::vector<std::string> order_ids;
                for (const auto& [symbol, side, limit_price] : orders) {
                    const std::string order_id = id + "-" + std::to_string(seq) + "-" +
                                                 symbol + "-" + std::to_string(leg++);
                    latest_order_send_ns = send_order(
                        exchange_fd, id, order_id, seq, feed_emit_ns,
                        strategy_receive_ns, strategy_start_ns, order_create_ns,
                        symbol, side, limit_price, quantity, zscore_value.value_or(0.0));
                    ++orders_sent;
                    order_ids.push_back(order_id);
                }
                const auto results = read_order_results(exchange_reader, order_ids);
                for (const auto& order_id : order_ids) {
                    const OrderResult& result = results.at(order_id);
                    if (result.exchange_receive_ns > 0 &&
                        (latest_exchange_receive == 0 ||
                         result.exchange_receive_ns < latest_exchange_receive)) {
                        latest_exchange_receive = result.exchange_receive_ns;
                    }
                    latest_match_complete = std::max(latest_match_complete,
                                                     result.match_complete_ns);
                    latest_fill_return = std::max(latest_fill_return, result.fill_return_ns);
                    if (result.match_complete_ns >= result.exchange_receive_ns) {
                        max_match_service_ns = std::max(
                            max_match_service_ns,
                            result.match_complete_ns - result.exchange_receive_ns);
                    }
                    if (result.fill_return_ns >= result.match_complete_ns) {
                        max_exchange_response_ns = std::max(
                            max_exchange_response_ns,
                            result.fill_return_ns - result.match_complete_ns);
                    }
                    if (result.filled > 0) {
                        ++fills_for_event;
                        ++fill_count;
                        filled_qty += result.filled;
                        fill_value += result.fill_value;
                        fill_delays.push_back(static_cast<double>(result.fill_return_ns - feed_emit_ns));
                    }
                }
                }  // end baseline order path
                order_path_delays.push_back(static_cast<double>(latest_order_send_ns - order_build_start_ns));
                build_delays.push_back(static_cast<double>(order_create_ns - order_build_start_ns));
                send_delays.push_back(static_cast<double>(latest_order_send_ns - orders_send_start_ns));
                if (!fast_orders) {
                    if (max_match_service_ns > 0) {
                        match_delays.push_back(static_cast<double>(max_match_service_ns));
                    }
                    if (max_exchange_response_ns > 0) {
                        response_delays.push_back(static_cast<double>(max_exchange_response_ns));
                    }
                }
            }

            const long long done_ns = peng::monotonic_ns();
            run_end_ns = std::max(run_end_ns, done_ns);
            const double queue_delay = static_cast<double>(strategy_receive_ns - feed_emit_ns);
            const double completion_delay = static_cast<double>(done_ns - feed_emit_ns);
            queue_delays.push_back(queue_delay);
            if (!deferred) {
                completion_delays.push_back(completion_delay);
            }
            decision_delays.push_back(static_cast<double>(decision_complete_ns - strategy_start_ns));
            ++event_count;

            MetricsRow row;
            row.seq = seq;
            row.has_z = zscore_value.has_value();
            row.z = zscore_value.value_or(0.0);
            row.signal = signal_literal(signal);
            row.feed_emit_ns = feed_emit_ns;
            row.strategy_receive_ns = strategy_receive_ns;
            row.strategy_start_ns = strategy_start_ns;
            row.order_create_ns = order_create_ns;
            row.latest_order_send_ns = latest_order_send_ns;
            row.orders_sent = orders_sent;
            row.fills_for_event = fills_for_event;
            row.filled_qty = filled_qty;
            row.fill_value = fill_value;
            row.latest_exchange_receive = latest_exchange_receive;
            row.latest_match_complete = latest_match_complete;
            row.latest_fill_return = latest_fill_return;
            row.queue_delay = queue_delay;
            row.completion_delay = completion_delay;
            row.decision_ns = decision_complete_ns - strategy_start_ns;
            row.order_build_start_ns = order_build_start_ns;
            row.orders_send_start_ns = orders_send_start_ns;
            row.max_match_service_ns = max_match_service_ns;
            row.max_exchange_response_ns = max_exchange_response_ns;
            row.handoff_ns = handoff_ns;
            row.ring_depth = ring_depth;
            row.orders_skipped = orders_skipped;
            rows.push_back(row);
            flush_rows(oldest_pending_row());

            if (acknowledge_events) {
                // Fill race: a trial ends only when this client's pair is done,
                // so the ACK barrier keeps trials independent in async mode too.
                finish_pair();
                if (!peng::send_line(feed_fd, "ACK|" + std::to_string(seq))) {
                    throw std::runtime_error("could not acknowledge market event to feed");
                }
            }
            if (warm_hot_path && orders_sent == 0) {
                // Keep the order path warm on events that did not trade.
                warm_path(seq, zscore_value.value_or(0.0));
            }
        }
        // Drain the last outstanding pair before closing.
        finish_pair();
        flush_rows(rows.size());
        // The run ends when the last event is handled. A buffered metrics
        // file is written after this point and timed separately.
        const long long loop_end_ns = std::max(run_end_ns, peng::monotonic_ns());
        long long metrics_write_ns = 0;
        if (buffered_metrics && metrics) {
            CsvBuffer out;
            out.reserve(rows.size() * 220 + 64);
            for (const MetricsRow& row : rows) {
                write_row_fast(out, row, mode);
            }
            metrics.write(out.data().data(), static_cast<std::streamsize>(out.data().size()));
            metrics.flush();
            metrics_write_ns = peng::monotonic_ns() - loop_end_ns;
            // Self-check: PENG_METRICS_SELFTEST=1 also writes the same rows
            // through the original ostream writer, for a byte comparison.
            const char* selftest = std::getenv("PENG_METRICS_SELFTEST");
            if (selftest != nullptr && std::string(selftest) == "1") {
                std::ofstream check(metrics_path + ".stream_check");
                check << kMetricsHeader;
                for (const MetricsRow& row : rows) {
                    write_row_stream(check, row, mode);
                }
            }
        }
        run_end_ns = loop_end_ns;
        if (receiver.joinable()) {
            receiver.join();
        }
        if (!receiver_error.empty()) {
            throw std::runtime_error("market receiver: " + receiver_error);
        }
        ::shutdown(feed_fd, SHUT_RDWR);
        ::close(feed_fd);
        ::shutdown(exchange_fd, SHUT_RDWR);
        ::close(exchange_fd);

        const double elapsed_s = run_start_ns == 0 || run_end_ns <= run_start_ns
                                     ? 0.0
                                     : static_cast<double>(run_end_ns - run_start_ns) / 1e9;
        std::cout << "SUMMARY client=" << id << " mode=" << mode
                  << " rolling=" << rolling_mode << " orders=" << orders_mode
                  << " pipeline=" << pipeline << " wait=" << wait_mode
                  << " metrics_mode=" << metrics_mode << " parse=" << parse_mode
                  << " async=" << async_mode << " max_inflight=" << max_inflight
                  << " max_inflight_seen=" << max_inflight_seen
                  << " warm=" << warm_mode << " idle=" << idle_mode << " warm_calls=" << warm_calls
                  << " events=" << event_count << " signals=" << signal_count
                  << " filled_orders=" << fill_count
                  << " orders_skipped=" << orders_skipped_total
                  << " deferred_metrics_write_ms=" << metrics_write_ns / 1e6
                  << " events_per_second=" << (elapsed_s > 0.0 ? event_count / elapsed_s : 0.0)
                  << " queue_ms_p50=" << peng::percentile(queue_delays, 0.50) / 1e6
                  << " queue_ms_p95=" << peng::percentile(queue_delays, 0.95) / 1e6
                  << " queue_ms_p99=" << peng::percentile(queue_delays, 0.99) / 1e6
                  << " event_to_completion_ms_p50=" << peng::percentile(completion_delays, 0.50) / 1e6
                  << " event_to_completion_ms_p95=" << peng::percentile(completion_delays, 0.95) / 1e6
                  << " event_to_completion_ms_p99=" << peng::percentile(completion_delays, 0.99) / 1e6
                  << " event_to_fill_ms_p50=" << peng::percentile(fill_delays, 0.50) / 1e6
                  << " event_to_fill_ms_p95=" << peng::percentile(fill_delays, 0.95) / 1e6
                  << " event_to_fill_ms_p99=" << peng::percentile(fill_delays, 0.99) / 1e6
                  << " decision_us_p50=" << peng::percentile(decision_delays, 0.50) / 1e3
                  << " decision_us_p95=" << peng::percentile(decision_delays, 0.95) / 1e3
                  << " decision_us_p99=" << peng::percentile(decision_delays, 0.99) / 1e3
                  << " order_build_us_p50=" << peng::percentile(build_delays, 0.50) / 1e3
                  << " order_build_us_p95=" << peng::percentile(build_delays, 0.95) / 1e3
                  << " order_build_us_p99=" << peng::percentile(build_delays, 0.99) / 1e3
                  << " handoff_us_p50=" << peng::percentile(handoff_delays, 0.50) / 1e3
                  << " handoff_us_p99=" << peng::percentile(handoff_delays, 0.99) / 1e3
                  << " order_path_us_p50=" << peng::percentile(order_path_delays, 0.50) / 1e3
                  << " order_path_us_p95=" << peng::percentile(order_path_delays, 0.95) / 1e3
                  << " order_path_us_p99=" << peng::percentile(order_path_delays, 0.99) / 1e3
                  << " order_send_ms_p50=" << peng::percentile(send_delays, 0.50) / 1e6
                  << " order_send_ms_p95=" << peng::percentile(send_delays, 0.95) / 1e6
                  << " order_send_ms_p99=" << peng::percentile(send_delays, 0.99) / 1e6
                  << " exchange_match_us_p50=" << peng::percentile(match_delays, 0.50) / 1e3
                  << " exchange_match_us_p95=" << peng::percentile(match_delays, 0.95) / 1e3
                  << " exchange_match_us_p99=" << peng::percentile(match_delays, 0.99) / 1e3
                  << " exchange_response_ms_p50=" << peng::percentile(response_delays, 0.50) / 1e6
                  << " exchange_response_ms_p95=" << peng::percentile(response_delays, 0.95) / 1e6
                  << " exchange_response_ms_p99=" << peng::percentile(response_delays, 0.99) / 1e6
                  << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "strategy_client: " << error.what() << '\n';
        return 1;
    }
}
