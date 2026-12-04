#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "ob/types.hpp"

namespace ob {

// Open-addressing hash map from OrderId to Value, with linear probing.
//
// Why not std::unordered_map? It allocates a node on every insert, which is a
// heap allocation on the hot path. This map is one flat array sized once in
// the constructor (at least 2x the max number of entries, so the load factor
// stays <= 0.5 and probe chains stay short).
//
// Key 0 marks an empty slot, so 0 is not a valid OrderId.
// Deletion uses backward-shift instead of tombstones, so lookups never slow
// down as orders come and go.
template <typename Value>
class OrderIdMap {
public:
    static constexpr OrderId kEmptyKey = 0;

    explicit OrderIdMap(std::size_t maxEntries)
        : slots_(std::bit_ceil(std::max<std::size_t>(maxEntries * 2, 16))),
          mask_(slots_.size() - 1),
          shift_(64 - std::countr_zero(slots_.size())),
          maxEntries_(maxEntries) {}

    // Returns false if the key is already present or the map is full.
    bool insert(OrderId key, Value value) noexcept {
        if (size_ >= maxEntries_) {
            return false;
        }
        std::size_t i = home(key);
        while (slots_[i].key != kEmptyKey) {
            if (slots_[i].key == key) {
                return false;
            }
            i = (i + 1) & mask_;
        }
        slots_[i] = Slot{key, value};
        ++size_;
        return true;
    }

    // Returns a pointer to the stored value, or nullptr if the key is absent.
    [[nodiscard]] Value* find(OrderId key) noexcept {
        const std::size_t i = indexOf(key);
        return i == kNotFound ? nullptr : &slots_[i].value;
    }

    [[nodiscard]] const Value* find(OrderId key) const noexcept {
        const std::size_t i = indexOf(key);
        return i == kNotFound ? nullptr : &slots_[i].value;
    }

    bool erase(OrderId key) noexcept {
        std::size_t hole = indexOf(key);
        if (hole == kNotFound) {
            return false;
        }
        // Backward-shift deletion: walk the rest of the probe run and pull any
        // entry that is allowed to sit at `hole` back into it. An entry at j
        // may move to `hole` if its home slot is at or before `hole`
        // (cyclically), i.e. moving it does not put it before its home.
        std::size_t j = hole;
        while (true) {
            j = (j + 1) & mask_;
            if (slots_[j].key == kEmptyKey) {
                break;
            }
            const std::size_t homeOfJ = home(slots_[j].key);
            const std::size_t distFromHome = (j - homeOfJ) & mask_;
            const std::size_t distFromHole = (j - hole) & mask_;
            if (distFromHome >= distFromHole) {
                slots_[hole] = slots_[j];
                hole = j;
            }
        }
        slots_[hole] = Slot{};
        --size_;
        return true;
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t slotCount() const noexcept { return slots_.size(); }

private:
    struct Slot {
        OrderId key = kEmptyKey;
        Value value{};
    };

    static constexpr std::size_t kNotFound = static_cast<std::size_t>(-1);

    // Fibonacci hashing: multiply by 2^64 / golden ratio and keep the top bits.
    // Sequential ids (very common for order ids) spread evenly across slots.
    [[nodiscard]] std::size_t home(OrderId key) const noexcept {
        return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ULL) >> shift_);
    }

    [[nodiscard]] std::size_t indexOf(OrderId key) const noexcept {
        std::size_t i = home(key);
        while (slots_[i].key != kEmptyKey) {
            if (slots_[i].key == key) {
                return i;
            }
            i = (i + 1) & mask_;
        }
        return kNotFound;
    }

    std::vector<Slot> slots_;
    std::size_t mask_;
    int shift_;
    std::size_t maxEntries_;
    std::size_t size_ = 0;
};

}  // namespace ob
