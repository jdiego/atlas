#pragma once

// The mapping of the programs that the tests build with atlas_add_migrations(), before
// and after a change.

#include "atlas/schema/mapping.hpp"
#include "atlas/schema/storage.hpp"

#include <cstdint>
#include <string>

namespace migrations_program {

struct Note {
    std::int64_t id{};
    std::string text{};
};

constexpr auto atlas_mapping(Note * /*unused*/) {
    return atlas::make_table<Note>("notes",
                                   atlas::make_column("id", &Note::id, atlas::primary_key(), atlas::generated()),
                                   atlas::make_column("text", &Note::text));
}

inline constexpr auto schema = atlas::make_schema<Note>();

inline constexpr auto next_schema = atlas::make_storage(
    atlas::make_table<Note>("notes", atlas::make_column("id", &Note::id, atlas::primary_key(), atlas::generated()),
                            atlas::make_column("text", &Note::text, atlas::unique())));

} // namespace migrations_program
