#pragma once

#include <cstddef>
#include <vector>

namespace ob {

// Fixed-capacity pool of T objects.
//
// All memory is allocated once, in the constructor. After that, allocate()
// and release() are O(1) and never touch the heap: they just pop and push a
// pointer on a free-list stack whose capacity was reserved up front.
//
// Objects are handed out in address order at first, so a fresh book keeps its
// orders packed together in memory.
template <typename T>
class ObjectPool {
public:
    explicit ObjectPool(std::size_t capacity) : storage_(capacity) {
        freeList_.reserve(capacity);
        // Push in reverse so the first allocate() returns storage_[0].
        for (std::size_t i = capacity; i > 0; --i) {
            freeList_.push_back(&storage_[i - 1]);
        }
    }

    ObjectPool(const ObjectPool&) = delete;
    ObjectPool& operator=(const ObjectPool&) = delete;

    // Returns nullptr when the pool is exhausted.
    [[nodiscard]] T* allocate() noexcept {
        if (freeList_.empty()) {
            return nullptr;
        }
        T* object = freeList_.back();
        freeList_.pop_back();
        return object;
    }

    // `object` must have come from this pool and must not be released twice.
    void release(T* object) noexcept { freeList_.push_back(object); }

    [[nodiscard]] std::size_t capacity() const noexcept { return storage_.size(); }
    [[nodiscard]] std::size_t available() const noexcept { return freeList_.size(); }
    [[nodiscard]] std::size_t inUse() const noexcept { return capacity() - available(); }

private:
    std::vector<T> storage_;
    std::vector<T*> freeList_;
};

}  // namespace ob
