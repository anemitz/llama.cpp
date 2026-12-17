#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace jinja {

// A resource must outlive all values and containers allocated from it.
struct render_resource {
    virtual ~render_resource() = default;
    virtual void * allocate(size_t bytes, size_t alignment) = 0;
    virtual void deallocate(void * ptr, size_t bytes, size_t alignment) noexcept = 0;
};

// One caller-owned buffer per simultaneous render. Never spills to the heap.
class render_buffer final : public render_resource {
    void * start;
    size_t capacity;
    size_t offset = 0;
public:
    render_buffer(void * data, size_t size) : start(data), capacity(size) {}
    render_buffer(const render_buffer &) = delete;
    render_buffer & operator=(const render_buffer &) = delete;

    void * allocate(size_t bytes, size_t alignment) override {
        size_t space = capacity - offset;
        if (!start || bytes > space) {
            throw std::bad_alloc();
        }
        void * pos = static_cast<unsigned char *>(start) + offset;
        if (!std::align(alignment, bytes, pos, space)) {
            throw std::bad_alloc();
        }
        offset = capacity - space + bytes;
        return pos;
    }
    void deallocate(void *, size_t, size_t) noexcept override {}
    size_t used() const noexcept { return offset; }
    // Reset only after the last value and its shared ownership records have died.
    void reset() noexcept { offset = 0; }
};

struct budget_exceeded : std::exception {
    const char * what() const noexcept override { return "Jinja render budget exceeded"; }
};

// Scope a fresh context, its input values and evaluation together. Compilation
// and any result that must outlive the resource belong outside this scope.
class render_budget {
    // A DLL and its callers must share the same per-thread state.
    static render_budget * & active() noexcept;
    render_budget * previous;
    size_t steps_left;
    size_t bytes_left;
    render_resource * storage;

public:
    explicit render_budget(size_t steps = SIZE_MAX, size_t bytes = SIZE_MAX, render_resource * resource = nullptr)
        : previous(active()), steps_left(steps), bytes_left(bytes), storage(resource) {
        active() = this;
    }
    render_budget(const render_budget &) = delete;
    render_budget & operator=(const render_budget &) = delete;
    ~render_budget() { active() = previous; }

    static render_resource * resource() noexcept {
        auto * current = active();
        return current ? current->storage : nullptr;
    }
    static void work(size_t n = 1) {
        auto * current = active();
        if (!current) return;
        if (n > current->steps_left) throw budget_exceeded();
        current->steps_left -= n;
    }
    static void bytes(size_t n, size_t unit = 1) {
        auto * current = active();
        if (!current || !unit) return;
        if (n > current->bytes_left / unit) throw budget_exceeded();
        current->bytes_left -= n * unit;
    }
};

// Capture the resource on construction. A nested render may be active when
// a container grows or when its last shared reference is released.
template<class T>
struct render_allocator {
    using value_type = T;
    render_resource * resource = render_budget::resource();

    render_allocator() noexcept = default;
    template<class U> render_allocator(const render_allocator<U> & other) noexcept : resource(other.resource) {}
    template<class U> bool operator==(const render_allocator<U> & rhs) const noexcept { return resource == rhs.resource; }
    template<class U> bool operator!=(const render_allocator<U> & rhs) const noexcept { return !(*this == rhs); }

    T * allocate(size_t n) {
        if (n > SIZE_MAX / sizeof(T)) throw std::bad_alloc();
        render_budget::bytes(n, sizeof(T));
        if (!resource) return std::allocator<T>{}.allocate(n);
        void * ptr = resource->allocate(n * sizeof(T), alignof(T));
        if (!ptr) throw std::bad_alloc();
        return static_cast<T *>(ptr);
    }
    void deallocate(T * ptr, size_t n) noexcept {
        if (resource) resource->deallocate(ptr, n * sizeof(T), alignof(T));
        else std::allocator<T>{}.deallocate(ptr, n);
    }
    render_allocator select_on_container_copy_construction() const noexcept { return {}; }
};

using render_string = std::basic_string<char, std::char_traits<char>, render_allocator<char>>;

} // namespace jinja
