#pragma once

#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <iterator>
#include <list>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace atlas::detail {

// Which statements one connection has prepared, by SQL text, up to `capacity`.
// The least recently used one makes room for the next.
//
// It only keeps the books: the connection talks to the server. A name counts as
// abandoned from before its prepare is sent until the server acknowledges it,
// and again once its entry is evicted or discarded. A coroutine cancelled at
// any point therefore leaves the name listed for closing, and never an entry
// for a statement the server may not have.
class statement_cache {
public:
    // 64 bits for the names' prefix. It may throw; the cache then falls back.
    using entropy_source = auto (*)() -> std::uint64_t;

    statement_cache(std::size_t capacity, int backend_pid, entropy_source source = random_device_bits)
        : capacity_{capacity}, prefix_{std::format("atlas_{:016x}_{}_", draw_prefix(source, this), backend_pid)} {
    }

    // `by_sql_` points into `entries_`.
    statement_cache(const statement_cache &) = delete;
    auto operator=(const statement_cache &) -> statement_cache & = delete;

    [[nodiscard]] auto enabled() const noexcept -> bool {
        return capacity_ > 0;
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t {
        return entries_.size();
    }

    // The name prepared for `sql`, or nullptr. Marks it as the most recently used.
    [[nodiscard]] auto find(std::string_view sql) -> const std::string * {
        const auto found = by_sql_.find(sql);
        if (found == by_sql_.end()) {
            return nullptr;
        }
        entries_.splice(entries_.begin(), entries_, found->second);
        return &found->second->name;
    }

    // A name for the next prepare. Names are never reused, and start with a
    // random prefix so that connections sharing one server session, as they do
    // behind a transaction pooler, cannot run each other's statements. The
    // backend pid alone would not do: a pooler may report the same pid to
    // several clients. At most 55 bytes long, a name stays within the 63 that
    // PostgreSQL compares.
    [[nodiscard]] auto begin_prepare() -> std::string {
        abandoned_.push_back(prefix_ + std::to_string(++last_number_));
        return abandoned_.back();
    }

    // Records a statement whose prepare the server acknowledged.
    void finish_prepare(std::string_view sql, std::string name) {
        discard(sql);
        forget_abandoned(name);
        entries_.push_front(entry{std::string{sql}, std::move(name)});
        by_sql_.emplace(entries_.front().sql, entries_.begin());
        if (entries_.size() > capacity_) {
            abandon(std::prev(entries_.end()));
        }
    }

    // Drops the entry for `sql`, if there is one, and lists it for closing.
    void discard(std::string_view sql) {
        if (const auto found = by_sql_.find(sql); found != by_sql_.end()) {
            abandon(found->second);
        }
    }

    // A statement the server may still hold but no entry uses, or nullptr.
    [[nodiscard]] auto next_abandoned() const noexcept -> const std::string * {
        return abandoned_.empty() ? nullptr : &abandoned_.front();
    }

    // Records that the server does not hold `name`.
    void forget_abandoned(std::string_view name) {
        std::erase(abandoned_, name);
    }

private:
    struct entry {
        std::string sql;
        std::string name;
    };

    [[nodiscard]] static auto random_device_bits() -> std::uint64_t {
        std::random_device device;
        return (std::uint64_t{device()} << 32U) ^ std::uint64_t{device()};
    }

    // Drawn once per connection. `std::random_device` may throw, when it is
    // built or called, if the platform has no entropy; a cache must still be
    // built, so the prefix then comes from the clocks, the cache's address and
    // a count of such caches, which keeps two built in one clock tick apart.
    [[nodiscard]] static auto draw_prefix(entropy_source source, const void *salt) noexcept -> std::uint64_t {
        try {
            return source();
        } catch (const std::exception &) {
            return fallback_prefix(salt);
        }
    }

    [[nodiscard]] static auto fallback_prefix(const void *salt) noexcept -> std::uint64_t {
        static std::atomic<std::uint64_t> drawn{0};
        auto mixed =
            splitmix64(static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
        mixed =
            splitmix64(mixed ^ static_cast<std::uint64_t>(std::chrono::system_clock::now().time_since_epoch().count()));
        const std::uint64_t address = std::bit_cast<std::uintptr_t>(salt);
        mixed = splitmix64(mixed ^ address);
        return splitmix64(mixed ^ drawn.fetch_add(1, std::memory_order_relaxed));
    }

    // Spreads close inputs over unrelated outputs.
    [[nodiscard]] static constexpr auto splitmix64(std::uint64_t value) noexcept -> std::uint64_t {
        value += 0x9e3779b97f4a7c15U;
        value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9U;
        value = (value ^ (value >> 27U)) * 0x94d049bb133111ebU;
        return value ^ (value >> 31U);
    }

    void abandon(std::list<entry>::iterator unused) {
        by_sql_.erase(unused->sql);
        abandoned_.push_back(std::move(unused->name));
        entries_.erase(unused);
    }

    std::size_t capacity_;
    std::string prefix_;
    std::size_t last_number_ = 0;
    std::list<entry> entries_; // most recently used first
    std::unordered_map<std::string_view, std::list<entry>::iterator> by_sql_;
    std::vector<std::string> abandoned_;
};

} // namespace atlas::detail
