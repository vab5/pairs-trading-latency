// Microbenchmark of Exchange::match() for the tree, bounded, and array books.
// Build and run with: make bench
//
// Scenario "top": deep resting quantity, every order fills at the best level
//   (measures best-price lookup plus one fill).
// Scenario "sweep": one unit per level, each order takes `sweep` levels, and
//   the book is reset whenever it runs low (reset time excluded).
#define main mock_exchange_main
#include "../src/mock_exchange.cpp"
#undef main

namespace {

double time_top(const std::string& kind, int levels, int orders) {
    Exchange exchange(1000000000LL, levels, 9999, 10001, 4999, 5001, 1, kind);
    Order buy{};
    buy.symbol = "ALPHA"; buy.side = "BUY"; buy.limit_price = 10001; buy.quantity = 1;
    Order sell = buy; sell.side = "SELL"; sell.limit_price = 9999;
    long long sink = 0;
    const long long start = peng::monotonic_ns();
    for (int i = 0; i < orders; ++i) {
        sink += static_cast<long long>(exchange.match(i % 2 ? buy : sell).size());
    }
    const long long elapsed = peng::monotonic_ns() - start;
    if (sink != orders) throw std::runtime_error("unexpected fills");
    return static_cast<double>(elapsed) / orders;
}

double time_sweep(const std::string& kind, int levels, int sweep, int orders) {
    Exchange exchange(1, levels, 9999, 10001, 4999, 5001, 1, kind);
    Order buy{};
    buy.symbol = "ALPHA"; buy.side = "BUY"; buy.limit_price = 10001 + levels; buy.quantity = sweep;
    long long elapsed = 0;
    int remaining_levels = levels;
    for (int i = 0; i < orders; ++i) {
        if (remaining_levels < sweep) {
            exchange.reset_depth(1);
            remaining_levels = levels;
        }
        const long long start = peng::monotonic_ns();
        const auto fills = exchange.match(buy);
        elapsed += peng::monotonic_ns() - start;
        if (static_cast<int>(fills.size()) != sweep) throw std::runtime_error("unexpected sweep");
        remaining_levels -= sweep;
    }
    return static_cast<double>(elapsed) / orders;
}

}  // namespace

int main() {
    const std::vector<std::string> kinds = {"tree", "bounded", "array"};
    std::cout << "scenario,levels,book,ns_per_match\n";
    for (int levels : {2, 16, 128, 1024}) {
        for (const auto& kind : kinds) {
            time_top(kind, levels, 20000);  // warm-up
            std::cout << "top," << levels << ',' << kind << ','
                      << time_top(kind, levels, 400000) << '\n';
        }
    }
    for (int levels : {16, 128, 1024}) {
        for (const auto& kind : kinds) {
            std::cout << "sweep4," << levels << ',' << kind << ','
                      << time_sweep(kind, levels, 4, 100000) << '\n';
        }
    }
    return 0;
}
