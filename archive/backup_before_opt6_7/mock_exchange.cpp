#include "project.hpp"

#include <atomic>
#include <mutex>

namespace {

struct RestingLiquidity {
    long long quantity;
    std::string order_id;
};

// Cache-friendly price level for the "array" book: a small fixed-capacity
// FIFO of resting quantities stored inline, so a level is one contiguous
// 64-byte block with no heap pointers to chase.
struct alignas(64) ArrayLevel {
    static constexpr int kCapacity = 6;
    long long quantity[kCapacity];
    int32_t head = 0;
    int32_t count = 0;
};

struct Book {
    std::map<long long, std::deque<RestingLiquidity>> asks;
    std::map<long long, std::deque<RestingLiquidity>, std::greater<long long>> bids;
    long long minimum_price = 0;
    std::vector<std::deque<RestingLiquidity>> ask_slots;
    std::vector<std::deque<RestingLiquidity>> bid_slots;
    // "array" book: preallocated once, reset in place, and tracks the best
    // price index so matching never scans empty slots from the start.
    std::vector<ArrayLevel> ask_levels;
    std::vector<ArrayLevel> bid_levels;
    long long best_ask = 0;  // index into ask_levels; == size() when empty
    long long best_bid = -1; // index into bid_levels; == -1 when empty
};

struct Order {
    std::string client_id;
    std::string order_id;
    long long event_seq;
    long long feed_emit_ns;
    long long strategy_receive_ns;
    long long strategy_start_ns;
    long long order_create_ns;
    long long order_send_ns;
    std::string symbol;
    std::string side;
    long long limit_price;
    long long quantity;
    double zscore;
};

struct Fill {
    long long quantity;
    long long price;
};

class Exchange {
public:
    Exchange(long long depth, int levels, long long a_bid, long long a_ask,
             long long b_bid, long long b_ask, long long tick,
             std::string book_kind)
        : depth_(depth), levels_(levels), a_bid_(a_bid), a_ask_(a_ask),
          b_bid_(b_bid), b_ask_(b_ask), tick_(tick),
          book_kind_(std::move(book_kind)) {
        if (depth <= 0 || levels <= 0 || tick <= 0) {
            throw std::runtime_error("depth, levels, and tick must be positive");
        }
        if (book_kind_ != "tree" && book_kind_ != "bounded" && book_kind_ != "array") {
            throw std::runtime_error("book must be tree, bounded, or array");
        }
        reset_book("ALPHA", a_bid_, a_ask_);
        reset_book("BETA", b_bid_, b_ask_);
    }

    void reset_depth(long long depth) {
        if (depth <= 0) {
            throw std::runtime_error("reset depth must be positive");
        }
        std::lock_guard<std::mutex> lock(mutex_);
        depth_ = depth;
        reset_book("ALPHA", a_bid_, a_ask_);
        reset_book("BETA", b_bid_, b_ask_);
    }

    std::vector<Fill> match(const Order& order) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto found = books_.find(order.symbol);
        if (found == books_.end()) {
            throw std::runtime_error("unknown symbol: " + order.symbol);
        }
        Book& book = found->second;
        long long remaining = order.quantity;
        std::vector<Fill> fills;
        const auto consume = [&](std::deque<RestingLiquidity>& queue, long long price) {
            while (!queue.empty() && remaining > 0) {
                auto& liquidity = queue.front();
                const long long quantity = std::min(remaining, liquidity.quantity);
                fills.push_back({quantity, price});
                remaining -= quantity;
                liquidity.quantity -= quantity;
                if (liquidity.quantity == 0) {
                    queue.pop_front();
                }
            }
        };
        if (book_kind_ == "array") {
            match_array(book, order, remaining, fills);
            return fills;
        }
        if (order.side == "BUY") {
            if (book_kind_ == "tree") {
                auto level = book.asks.begin();
                while (level != book.asks.end() && level->first <= order.limit_price && remaining > 0) {
                    consume(level->second, level->first);
                    if (level->second.empty()) {
                        level = book.asks.erase(level);
                    } else {
                        ++level;
                    }
                }
            } else {
                long long best = order.limit_price;
                for (std::size_t i = 0; i < book.ask_slots.size(); ++i) {
                    if (!book.ask_slots[i].empty()) {
                        best = book.minimum_price + static_cast<long long>(i);
                        break;
                    }
                }
                if (best <= order.limit_price) {
                    const long long last_price = std::min(
                        order.limit_price,
                        book.minimum_price + static_cast<long long>(book.ask_slots.size()) - 1);
                    for (long long price = best; price <= last_price && remaining > 0; ++price) {
                        consume(book.ask_slots[static_cast<std::size_t>(price - book.minimum_price)], price);
                    }
                }
            }
        } else if (order.side == "SELL") {
            if (book_kind_ == "tree") {
                auto level = book.bids.begin();
                while (level != book.bids.end() && level->first >= order.limit_price && remaining > 0) {
                    consume(level->second, level->first);
                    if (level->second.empty()) {
                        level = book.bids.erase(level);
                    } else {
                        ++level;
                    }
                }
            } else {
                long long best = -1;
                for (std::size_t i = book.bid_slots.size(); i > 0; --i) {
                    if (!book.bid_slots[i - 1].empty()) {
                        best = book.minimum_price + static_cast<long long>(i - 1);
                        break;
                    }
                }
                if (best >= order.limit_price) {
                    const long long last_price = std::max(order.limit_price, book.minimum_price);
                    for (long long price = best; price >= last_price && remaining > 0; --price) {
                        consume(book.bid_slots[static_cast<std::size_t>(price - book.minimum_price)], price);
                    }
                }
            }
        } else {
            throw std::runtime_error("side must be BUY or SELL");
        }
        return fills;
    }

    long long remaining_after_match(const std::vector<Fill>& fills,
                                    long long quantity) const {
        long long filled = 0;
        for (const auto& fill : fills) {
            filled += fill.quantity;
        }
        return quantity - filled;
    }

private:
    static long long consume_level(ArrayLevel& level, long long& remaining,
                                   long long price, std::vector<Fill>& fills) {
        while (level.count > 0 && remaining > 0) {
            long long& resting = level.quantity[level.head];
            const long long quantity = std::min(remaining, resting);
            fills.push_back({quantity, price});
            remaining -= quantity;
            resting -= quantity;
            if (resting == 0) {
                level.head = (level.head + 1) % ArrayLevel::kCapacity;
                --level.count;
            }
        }
        return level.count;
    }

    void match_array(Book& book, const Order& order, long long& remaining,
                     std::vector<Fill>& fills) const {
        const long long slots = static_cast<long long>(book.ask_levels.size());
        if (order.side == "BUY") {
            const long long last = std::min(order.limit_price - book.minimum_price, slots - 1);
            long long index = book.best_ask;
            while (index <= last && remaining > 0) {
                if (consume_level(book.ask_levels[static_cast<std::size_t>(index)], remaining,
                                  book.minimum_price + index, fills) > 0) {
                    break;  // level still has liquidity, so the order is done
                }
                // Level emptied: advance to the next non-empty level.
                ++index;
                while (index < slots && book.ask_levels[static_cast<std::size_t>(index)].count == 0) {
                    ++index;
                }
            }
            book.best_ask = index;
        } else if (order.side == "SELL") {
            const long long last = std::max(order.limit_price - book.minimum_price, 0LL);
            long long index = book.best_bid;
            while (index >= last && index >= 0 && remaining > 0) {
                if (consume_level(book.bid_levels[static_cast<std::size_t>(index)], remaining,
                                  book.minimum_price + index, fills) > 0) {
                    break;
                }
                --index;
                while (index >= 0 && book.bid_levels[static_cast<std::size_t>(index)].count == 0) {
                    --index;
                }
            }
            book.best_bid = index;
        } else {
            throw std::runtime_error("side must be BUY or SELL");
        }
    }

    void reset_array_book(const std::string& symbol, long long bid, long long ask) {
        Book& book = books_[symbol];
        const long long padding = tick_ * static_cast<long long>(levels_ + 4);
        const long long minimum_price = std::max(0LL, std::min(bid, ask) - padding);
        const long long maximum_price = std::max(bid, ask) + padding;
        const auto slot_count = static_cast<std::size_t>(maximum_price - minimum_price + 1);
        if (slot_count > 1000000) {
            throw std::runtime_error("array book price range exceeds 1,000,000 ticks");
        }
        // Allocate once; later resets only clear the levels in place.
        if (book.ask_levels.size() != slot_count || book.minimum_price != minimum_price) {
            book.ask_levels.assign(slot_count, ArrayLevel{});
            book.bid_levels.assign(slot_count, ArrayLevel{});
            book.minimum_price = minimum_price;
        } else {
            for (auto& level : book.ask_levels) { level.head = 0; level.count = 0; }
            for (auto& level : book.bid_levels) { level.head = 0; level.count = 0; }
        }
        const long long slots = static_cast<long long>(slot_count);
        book.best_ask = slots;
        book.best_bid = -1;
        for (int level = 0; level < levels_; ++level) {
            const long long bid_index = bid - static_cast<long long>(level) * tick_ - minimum_price;
            const long long ask_index = ask + static_cast<long long>(level) * tick_ - minimum_price;
            if (bid_index >= 0) {
                ArrayLevel& slot = book.bid_levels[static_cast<std::size_t>(bid_index)];
                slot.quantity[(slot.head + slot.count) % ArrayLevel::kCapacity] = depth_;
                ++slot.count;
                book.best_bid = std::max(book.best_bid, bid_index);
            }
            ArrayLevel& slot = book.ask_levels[static_cast<std::size_t>(ask_index)];
            slot.quantity[(slot.head + slot.count) % ArrayLevel::kCapacity] = depth_;
            ++slot.count;
            book.best_ask = std::min(book.best_ask, ask_index);
        }
    }

    void reset_book(const std::string& symbol, long long bid, long long ask) {
        if (book_kind_ == "array") {
            reset_array_book(symbol, bid, ask);
            return;
        }
        Book book;
        if (book_kind_ == "bounded") {
            const long long padding = tick_ * static_cast<long long>(levels_ + 4);
            book.minimum_price = std::max(0LL, std::min(bid, ask) - padding);
            const long long maximum_price = std::max(bid, ask) + padding;
            const auto slot_count = static_cast<std::size_t>(maximum_price - book.minimum_price + 1);
            if (slot_count > 1000000) {
                throw std::runtime_error("bounded book price range exceeds 1,000,000 ticks");
            }
            book.ask_slots.resize(slot_count);
            book.bid_slots.resize(slot_count);
        }
        for (int level = 0; level < levels_; ++level) {
            const long long bid_price = bid - static_cast<long long>(level) * tick_;
            const long long ask_price = ask + static_cast<long long>(level) * tick_;
            if (book_kind_ == "tree") {
                book.bids[bid_price].push_back({depth_, "LIQUIDITY-BID-" + symbol});
                book.asks[ask_price].push_back({depth_, "LIQUIDITY-ASK-" + symbol});
            } else {
                book.bid_slots[static_cast<std::size_t>(bid_price - book.minimum_price)]
                    .push_back({depth_, "LIQUIDITY-BID-" + symbol});
                book.ask_slots[static_cast<std::size_t>(ask_price - book.minimum_price)]
                    .push_back({depth_, "LIQUIDITY-ASK-" + symbol});
            }
        }
        books_[symbol] = std::move(book);
    }

    long long depth_;
    int levels_;
    long long a_bid_;
    long long a_ask_;
    long long b_bid_;
    long long b_ask_;
    long long tick_;
    std::string book_kind_;
    std::map<std::string, Book> books_;
    std::mutex mutex_;
};

Order parse_order(const std::vector<std::string>& fields) {
    if (fields.size() != 14 || fields[0] != "ORDER") {
        throw std::runtime_error("malformed ORDER message");
    }
    return {fields[1], fields[2], std::stoll(fields[3]), std::stoll(fields[4]),
            std::stoll(fields[5]), std::stoll(fields[6]), std::stoll(fields[7]),
            std::stoll(fields[8]), fields[9], fields[10], std::stoll(fields[11]),
            std::stoll(fields[12]), std::stod(fields[13])};
}

void serve_client(int fd, Exchange& exchange, std::atomic<long long>& order_count,
                  std::atomic<long long>& fill_count) {
    peng::LineReader reader(fd);
    std::string line;
    if (!reader.read_line(line)) {
        ::close(fd);
        return;
    }
    const auto hello = peng::split(line, '|');
    if (hello.size() < 2 || hello[0] != "HELLO") {
        peng::send_line(fd, "ERROR|expected HELLO|client_id");
        ::close(fd);
        return;
    }
    peng::send_line(fd, "READY|" + hello[1]);
    if (hello[1] == "controller") {
        while (reader.read_line(line)) {
            const auto fields = peng::split(line, '|');
            if (fields.size() == 3 && fields[0] == "RESET") {
                try {
                    exchange.reset_depth(std::stoll(fields[2]));
                    peng::send_line(fd, "RESET_DONE|" + fields[1]);
                } catch (const std::exception& error) {
                    peng::send_line(fd, "ERROR|" + std::string(error.what()));
                }
            } else if (line == "QUIT") {
                break;
            } else {
                peng::send_line(fd, "ERROR|expected RESET|sequence|depth");
            }
        }
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
        return;
    }

    while (reader.read_line(line)) {
        if (line == "QUIT") {
            break;
        }
        try {
            const Order order = parse_order(peng::split(line, '|'));
            const long long receive_ns = peng::monotonic_ns();
            const auto fills = exchange.match(order);
            const long long match_ns = peng::monotonic_ns();
            long long total_filled = 0;
            for (const auto& fill : fills) {
                total_filled += fill.quantity;
                ++fill_count;
                std::ostringstream message;
                message << "FILL|" << order.order_id << '|' << order.event_seq << '|'
                        << order.symbol << '|' << order.side << '|' << fill.quantity << '|'
                        << fill.price << '|' << receive_ns << '|' << match_ns;
                if (!peng::send_line(fd, message.str())) {
                    ::close(fd);
                    return;
                }
            }
            std::ostringstream done;
            done << "DONE|" << order.order_id << '|' << total_filled << '|'
                 << exchange.remaining_after_match(fills, order.quantity) << '|'
                 << receive_ns << '|' << match_ns;
            if (!peng::send_line(fd, done.str())) {
                break;
            }
            ++order_count;
        } catch (const std::exception& error) {
            peng::send_line(fd, "ERROR|" + std::string(error.what()));
        }
    }
    ::shutdown(fd, SHUT_RDWR);
    ::close(fd);
}

void usage() {
    std::cout << "mock_exchange --port PORT [--depth N] [--levels N] "
                 "[--book tree|bounded|array] [--a-bid PX --a-ask PX --b-bid PX --b-ask PX --tick PX]\n";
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
        const int port = peng::arg_int(args, "port", 7420);
        const long long depth = peng::arg_ll(args, "depth", 1000000);
        const int levels = peng::arg_int(args, "levels", 2);
        const long long tick = peng::arg_ll(args, "tick", 1);
        const std::string book_kind = peng::arg(args, "book", "tree");
        Exchange exchange(depth, levels,
                          peng::arg_ll(args, "a-bid", 9999),
                          peng::arg_ll(args, "a-ask", 10001),
                          peng::arg_ll(args, "b-bid", 4999),
                          peng::arg_ll(args, "b-ask", 5001), tick, book_kind);
        const int server = peng::listen_tcp(port, 32,
                                            peng::arg(args, "bind", "127.0.0.1"));
        std::atomic<long long> orders{0};
        std::atomic<long long> fills{0};
        std::cout << "mock exchange listening on port " << port << " using " << book_kind
                  << " book with " << levels << " price level(s) per side\n";
        for (;;) {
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
            std::thread(serve_client, fd, std::ref(exchange), std::ref(orders),
                        std::ref(fills)).detach();
        }
    } catch (const std::exception& error) {
        std::cerr << "mock_exchange: " << error.what() << '\n';
        return 1;
    }
}
