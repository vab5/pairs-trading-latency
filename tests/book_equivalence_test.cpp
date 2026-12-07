// Checks that the tree, bounded, and array order books produce exactly the
// same fills (quantity and price, in order) for the same sequence of orders.
// Build and run with: make test
#define main mock_exchange_main
#include "../src/mock_exchange.cpp"
#undef main

#include <random>

int main() {
    std::mt19937_64 rng(12345);
    int failures = 0;
    long long checked = 0;
    for (int scenario = 0; scenario < 200; ++scenario) {
        const long long depth = 1 + static_cast<long long>(rng() % 5);
        const int levels = 1 + static_cast<int>(rng() % 40);
        const long long tick = 1 + static_cast<long long>(rng() % 3);
        Exchange tree(depth, levels, 9999, 10001, 4999, 5001, tick, "tree");
        Exchange bounded(depth, levels, 9999, 10001, 4999, 5001, tick, "bounded");
        Exchange array(depth, levels, 9999, 10001, 4999, 5001, tick, "array");
        for (int step = 0; step < 300; ++step) {
            if (rng() % 50 == 0) {
                const long long new_depth = 1 + static_cast<long long>(rng() % 5);
                tree.reset_depth(new_depth);
                bounded.reset_depth(new_depth);
                array.reset_depth(new_depth);
                continue;
            }
            Order order{};
            const bool alpha = rng() % 2 == 0;
            const bool buy = rng() % 2 == 0;
            order.symbol = alpha ? "ALPHA" : "BETA";
            order.side = buy ? "BUY" : "SELL";
            const long long ask = alpha ? 10001 : 5001;
            const long long bid = alpha ? 9999 : 4999;
            const long long reach = static_cast<long long>(rng() % (levels * tick + 6)) - 3;
            order.limit_price = buy ? ask + reach : bid - reach;
            order.quantity = 1 + static_cast<long long>(rng() % 12);
            const auto a = tree.match(order);
            const auto b = bounded.match(order);
            const auto c = array.match(order);
            ++checked;
            const auto same = [](const std::vector<Fill>& x, const std::vector<Fill>& y) {
                if (x.size() != y.size()) return false;
                for (std::size_t i = 0; i < x.size(); ++i) {
                    if (x[i].quantity != y[i].quantity || x[i].price != y[i].price) return false;
                }
                return true;
            };
            if (!same(a, b) || !same(a, c)) {
                if (++failures <= 5) {
                    std::cerr << "mismatch: scenario " << scenario << " step " << step << " "
                              << order.symbol << ' ' << order.side << " limit "
                              << order.limit_price << " qty " << order.quantity
                              << " fills tree/bounded/array " << a.size() << '/'
                              << b.size() << '/' << c.size() << '\n';
                }
            }
        }
    }
    std::cout << "book equivalence: " << checked << " orders checked, "
              << failures << " mismatches\n";
    return failures == 0 ? 0 : 1;
}
