// Error handling and memory: no exceptions, every allocation goes through a hook.
#pragma once

#include <cstddef>
#include <cstdint>
#include <new>
#include <string_view>
#include <type_traits>
#include <utility>

namespace stone {

enum class ErrorCode : std::uint8_t { NotImplemented, OutOfMemory, InputTooLarge, Syntax, BadJson, BadEdit };

struct Error {
    ErrorCode code;
    const char* message;  // static storage
};

inline constexpr Error kOutOfMemory{ErrorCode::OutOfMemory, "out of memory"};

template <class T, class E = Error>
class [[nodiscard]] Expected {
public:
    Expected(T value) : has_value_(true) { new (&value_) T(std::move(value)); }
    Expected(E error) : has_value_(false) { new (&error_) E(std::move(error)); }
    Expected(Expected&& other) noexcept : has_value_(other.has_value_) {
        if (has_value_) new (&value_) T(std::move(other.value_));
        else new (&error_) E(std::move(other.error_));
    }
    Expected(const Expected&) = delete;
    Expected& operator=(const Expected&) = delete;
    Expected& operator=(Expected&&) = delete;
    ~Expected() {
        if (has_value_) value_.~T();
        else error_.~E();
    }

    explicit operator bool() const { return has_value_; }
    // Precondition for value access: has a value. For error(): has none.
    T& value() { return value_; }
    const T& value() const { return value_; }
    T& operator*() { return value_; }
    T* operator->() { return &value_; }
    const E& error() const { return error_; }

private:
    bool has_value_;
    union {
        T value_;
        E error_;
    };
};

// reallocate(context, block, old_size, new_size): new_size 0 frees and returns null;
// otherwise null means failure and the old block stays valid.
struct Allocator {
    void* (*reallocate)(void* context, void* block, std::size_t old_size, std::size_t new_size);
    void* context;
};

Allocator default_allocator();

// A growable array of trivially copyable values. Growth can fail and says so.
template <class T>
class Vec {
    static_assert(std::is_trivially_copyable_v<T>);

public:
    explicit Vec(Allocator allocator = default_allocator()) : allocator_(allocator) {}
    Vec(Vec&& other) noexcept
        : allocator_(other.allocator_), data_(other.data_), size_(other.size_), capacity_(other.capacity_) {
        other.data_ = nullptr;
        other.size_ = other.capacity_ = 0;
    }
    Vec& operator=(Vec&& other) noexcept {
        if (this != &other) {
            release();
            allocator_ = other.allocator_;
            data_ = std::exchange(other.data_, nullptr);
            size_ = std::exchange(other.size_, 0);
            capacity_ = std::exchange(other.capacity_, 0);
        }
        return *this;
    }
    Vec(const Vec&) = delete;
    Vec& operator=(const Vec&) = delete;
    ~Vec() { release(); }

    [[nodiscard]] bool reserve(std::size_t wanted) {
        if (wanted <= capacity_) return true;
        std::size_t next = capacity_ < kFirstCapacity ? kFirstCapacity : capacity_ * 2;
        if (next < wanted) next = wanted;
        if (next > SIZE_MAX / sizeof(T)) return false;
        void* block = allocator_.reallocate(allocator_.context, data_, capacity_ * sizeof(T), next * sizeof(T));
        if (block == nullptr) return false;
        data_ = static_cast<T*>(block);
        capacity_ = next;
        return true;
    }
    [[nodiscard]] bool push(const T& value) {
        const T copy = value;  // value may live in this buffer
        if (!reserve(size_ + 1)) return false;
        data_[size_++] = copy;
        return true;
    }
    // items must not point into this buffer.
    [[nodiscard]] bool append(const T* items, std::size_t count) {
        if (count > SIZE_MAX - size_ || !reserve(size_ + count)) return false;
        for (std::size_t i = 0; i < count; ++i) data_[size_ + i] = items[i];
        size_ += count;
        return true;
    }
    void truncate(std::size_t count) {
        if (count < size_) size_ = count;
    }
    void clear() { size_ = 0; }
    void pop() { --size_; }

    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    T* data() { return data_; }
    const T* data() const { return data_; }
    T& operator[](std::size_t i) { return data_[i]; }
    const T& operator[](std::size_t i) const { return data_[i]; }
    T& back() { return data_[size_ - 1]; }
    T* begin() { return data_; }
    T* end() { return data_ + size_; }
    const T* begin() const { return data_; }
    const T* end() const { return data_ + size_; }
    Allocator allocator() const { return allocator_; }

private:
    static constexpr std::size_t kFirstCapacity = 16;
    void release() {
        if (data_ != nullptr) allocator_.reallocate(allocator_.context, data_, capacity_ * sizeof(T), 0);
        data_ = nullptr;
    }
    Allocator allocator_;
    T* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t capacity_ = 0;
};

using Text = Vec<char>;

inline std::string_view view(const Text& text) { return {text.data(), text.size()}; }

}  // namespace stone
