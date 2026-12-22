// A fixed-size ring buffer: the newest N items, no heap, usable at compile time.
//
// push() on a full buffer drops the oldest item. Items are numbered from the
// oldest (index 0) to the newest (index size() - 1). That is what a sliding
// time window needs: "how many frames in the last 10 ms" is a question about
// the last few items, and old items fall out by themselves.
#ifndef TRACELITE_RING_BUFFER_HPP
#define TRACELITE_RING_BUFFER_HPP

#include <array>
#include <concepts>
#include <cstddef>
#include <iterator>

namespace tl {

template <typename T>
concept RingItem = std::default_initializable<T> && std::copyable<T>;

template <RingItem T, std::size_t N>
    requires(N > 0)
class RingBuffer {
  public:
    using value_type = T;

    class const_iterator {
      public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = T;
        using difference_type = std::ptrdiff_t;
        using pointer = const T *;
        using reference = const T &;

        constexpr const_iterator() = default;
        constexpr const_iterator(const RingBuffer *owner, std::size_t index) noexcept
            : owner_(owner), index_(index) {
        }
        constexpr reference operator*() const noexcept {
            return (*owner_)[index_];
        }
        constexpr pointer operator->() const noexcept {
            return &(*owner_)[index_];
        }
        constexpr const_iterator &operator++() noexcept {
            ++index_;
            return *this;
        }
        constexpr const_iterator operator++(int) noexcept {
            const_iterator before = *this;
            ++index_;
            return before;
        }
        constexpr bool operator==(const const_iterator &other) const noexcept {
            return owner_ == other.owner_ && index_ == other.index_;
        }

      private:
        const RingBuffer *owner_{nullptr};
        std::size_t index_{0};
    };

    [[nodiscard]] static constexpr std::size_t capacity() noexcept {
        return N;
    }
    [[nodiscard]] constexpr std::size_t size() const noexcept {
        return size_;
    }
    [[nodiscard]] constexpr bool empty() const noexcept {
        return size_ == 0;
    }
    [[nodiscard]] constexpr bool full() const noexcept {
        return size_ == N;
    }

    // Add an item as the newest. If the buffer is full the oldest one is dropped.
    constexpr void push(const T &item) {
        data_[(head_ + size_) % N] = item;
        if (size_ == N) {
            head_ = (head_ + 1) % N;
        } else {
            ++size_;
        }
    }

    // Drop the oldest item. Does nothing on an empty buffer.
    constexpr void pop_front() noexcept {
        if (size_ > 0) {
            head_ = (head_ + 1) % N;
            --size_;
        }
    }

    constexpr void clear() noexcept {
        head_ = 0;
        size_ = 0;
    }

    // index 0 is the oldest item. Out-of-range index is the caller's bug.
    [[nodiscard]] constexpr const T &operator[](std::size_t index) const noexcept {
        return data_[(head_ + index) % N];
    }
    [[nodiscard]] constexpr const T &front() const noexcept {
        return (*this)[0];
    }
    [[nodiscard]] constexpr const T &back() const noexcept {
        return (*this)[size_ - 1];
    }

    [[nodiscard]] constexpr const_iterator begin() const noexcept {
        return {this, 0};
    }
    [[nodiscard]] constexpr const_iterator end() const noexcept {
        return {this, size_};
    }

  private:
    std::array<T, N> data_{};
    std::size_t head_{0};
    std::size_t size_{0};
};

} // namespace tl

#endif
