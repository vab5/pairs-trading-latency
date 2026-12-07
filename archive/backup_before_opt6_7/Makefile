CXX ?= clang++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread
CPPFLAGS ?= -Iinclude
BUILD_DIR := build
BIN_DIR := $(BUILD_DIR)/bin

PROGRAMS := $(BIN_DIR)/market_feed $(BIN_DIR)/strategy_client $(BIN_DIR)/mock_exchange $(BIN_DIR)/delay_proxy

.PHONY: all clean test bench loadgen

all: $(PROGRAMS)

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

$(BIN_DIR)/market_feed: src/market_feed.cpp include/project.hpp | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

$(BIN_DIR)/strategy_client: src/strategy_client.cpp include/project.hpp | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

$(BIN_DIR)/mock_exchange: src/mock_exchange.cpp include/project.hpp | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

$(BIN_DIR)/book_equivalence_test: tests/book_equivalence_test.cpp src/mock_exchange.cpp include/project.hpp | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

test: $(BIN_DIR)/book_equivalence_test
	$(BIN_DIR)/book_equivalence_test

$(BIN_DIR)/book_benchmark: tests/book_benchmark.cpp src/mock_exchange.cpp include/project.hpp | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

bench: $(BIN_DIR)/book_benchmark
	$(BIN_DIR)/book_benchmark

$(BIN_DIR)/delay_proxy: tools/delay_proxy.cpp include/project.hpp | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

$(BIN_DIR)/exchange_loadgen: tools/exchange_loadgen.cpp include/project.hpp | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< -o $@

loadgen: $(BIN_DIR)/exchange_loadgen

clean:
	rm -rf $(BUILD_DIR)
