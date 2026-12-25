#pragma once

// The text of schema.json, which records the schema after a migration:
//
//   write_snapshot(snapshot)   — the text, with the same bytes on every compiler
//   read_snapshot(text, file)  — the snapshot again, or an error
//
// SPEC-0009, rules 1 to 8, and SPEC-0010, rules 10 to 14, define the format.
// Neither function opens a file, and neither throws on bad input.

#include "atlas/migrate/schema.hpp"
#include "atlas/pg/error.hpp"

#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace atlas::migrate {

struct snapshot {
    std::optional<std::string> parent{}; // the folder of the previous migration; empty for the first
    schema contents{};

    [[nodiscard]] auto operator==(const snapshot &) const -> bool = default;
};

// Tables are written in the order of their schema and name; everything else keeps
// its order. It is an error if a constraint has no name, or if describe() would
// refuse a name or a text.
[[nodiscard]] auto write_snapshot(const snapshot &source) -> std::expected<std::string, pg::error>;

// Accepts any JSON with the same meaning, whatever its spacing and the order of
// its fields. It is an error if anything in it is unknown, repeated, missing or of
// the wrong type, or if it is for another database. `file` is only used to name the
// snapshot in errors.
[[nodiscard]] auto read_snapshot(std::string_view text, std::string_view file) -> std::expected<snapshot, pg::error>;

} // namespace atlas::migrate
