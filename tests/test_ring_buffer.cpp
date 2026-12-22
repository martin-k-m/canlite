#include <algorithm>
#include <iterator>
#include <memory>
#include <numeric>
#include <ranges>
#include <vector>

#include "doctest.h"
#include "tracelite/ring_buffer.hpp"

namespace {

// Everything the buffer promises is also checked at compile time: it is a constexpr type.
constexpr int sum_of_last_three() {
    tl::RingBuffer<int, 3> ring;
    for (int i = 1; i <= 10; ++i) {
        ring.push(i);
    }
    int total = 0;
    for (const int v : ring) {
        total += v;
    }
    return total;
}

static_assert(sum_of_last_three() == 8 + 9 + 10);
static_assert(tl::RingBuffer<int, 5>::capacity() == 5);
static_assert(std::forward_iterator<tl::RingBuffer<int, 4>::const_iterator>);
static_assert(std::ranges::forward_range<tl::RingBuffer<int, 4>>);
static_assert(tl::RingItem<int> && tl::RingItem<std::int64_t>);
static_assert(!tl::RingItem<std::unique_ptr<int>>); // not copyable: the concept refuses it

} // namespace

TEST_CASE("an empty ring buffer") {
    tl::RingBuffer<int, 4> ring;
    CHECK(ring.empty());
    CHECK_FALSE(ring.full());
    CHECK(ring.size() == 0);
    CHECK(ring.begin() == ring.end());
    ring.pop_front(); // harmless
    CHECK(ring.empty());
}

TEST_CASE("items come back oldest first") {
    tl::RingBuffer<int, 4> ring;
    ring.push(10);
    ring.push(20);
    ring.push(30);
    CHECK(ring.size() == 3);
    CHECK(ring.front() == 10);
    CHECK(ring.back() == 30);
    CHECK(ring[1] == 20);
    CHECK(std::vector<int>(ring.begin(), ring.end()) == std::vector<int>{10, 20, 30});
}

TEST_CASE("a full ring buffer drops the oldest item") {
    tl::RingBuffer<int, 3> ring;
    for (int i = 1; i <= 7; ++i) {
        ring.push(i);
        CHECK(ring.back() == i);
        CHECK(ring.size() == static_cast<std::size_t>(std::min(i, 3)));
    }
    CHECK(ring.full());
    CHECK(std::vector<int>(ring.begin(), ring.end()) == std::vector<int>{5, 6, 7});
}

TEST_CASE("pop_front and clear") {
    tl::RingBuffer<int, 3> ring;
    for (int i = 1; i <= 5; ++i) {
        ring.push(i); // holds 3 4 5, head has moved
    }
    ring.pop_front();
    CHECK(std::vector<int>(ring.begin(), ring.end()) == std::vector<int>{4, 5});
    ring.push(6);
    ring.push(7); // 4 5 6 7 -> 5 6 7
    CHECK(std::vector<int>(ring.begin(), ring.end()) == std::vector<int>{5, 6, 7});
    ring.clear();
    CHECK(ring.empty());
    ring.push(1);
    CHECK(ring.front() == 1);
}

TEST_CASE("a ring buffer of one item") {
    tl::RingBuffer<int, 1> ring;
    ring.push(1);
    ring.push(2);
    CHECK(ring.size() == 1);
    CHECK(ring.front() == 2);
    CHECK(ring.back() == 2);
}

TEST_CASE("works with the standard algorithms and ranges") {
    tl::RingBuffer<int, 8> ring;
    for (int i = 0; i < 20; ++i) {
        ring.push(i);
    }
    CHECK(std::accumulate(ring.begin(), ring.end(), 0) == 12 + 13 + 14 + 15 + 16 + 17 + 18 + 19);
    CHECK(std::ranges::distance(ring) == 8);
    CHECK(std::ranges::is_sorted(ring));
    auto big = ring | std::views::filter([](int v) { return v > 16; });
    CHECK(std::vector<int>(big.begin(), big.end()) == std::vector<int>{17, 18, 19});
}

TEST_CASE("sliding window by time: how many items in the last 10 units") {
    tl::RingBuffer<int, 64> times;
    int in_window = 0;
    for (int t = 0; t < 100; t += 3) {
        times.push(t);
        while (times.front() < t - 10) {
            times.pop_front();
        }
        in_window = static_cast<int>(times.size());
    }
    // times 90, 93, 96, 99 are within 10 of 99 -> also 90 (99-90 = 9). 87 is not (12).
    CHECK(in_window == 4);
}
