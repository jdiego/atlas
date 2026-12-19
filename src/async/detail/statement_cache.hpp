#pragma once

#include <cstddef>
#include <cstdint>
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
    statement_cache(std::size_t capacity, int backend_pid)
        : capacity_{capacity}, prefix_{std::format("atlas_{:016x}_{}_", random_prefix(), backend_pid)} {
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

    // 64 bits, drawn once per connection.
    [[nodiscard]] static auto random_prefix() -> std::uint64_t {
        std::random_device source;
        return (std::uint64_t{source()} << 32U) ^ std::uint64_t{source()};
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
