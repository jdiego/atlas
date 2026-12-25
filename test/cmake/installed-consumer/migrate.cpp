// The part of the installed-package contract that needs atlas::migrate: it
// describes a mapping, generates its first migration, then writes and reads its
// snapshot, through the installed headers and library. The build also checks that
// this file does not link with atlas::atlas alone.

#include "atlas/migrate/describe.hpp"
#include "atlas/migrate/generate.hpp"
#include "atlas/migrate/snapshot.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace consumer {

struct Note {
    std::int64_t id{};
    std::string text{};
};

constexpr auto atlas_mapping(Note * /*unused*/) {
    return atlas::make_table<Note>("notes",
                                   atlas::make_column("id", &Note::id, atlas::primary_key(), atlas::generated()),
                                   atlas::make_column("text", &Note::text));
}

} // namespace consumer

auto main() -> int {
    const auto described = atlas::migrate::describe(atlas::make_schema<consumer::Note>());
    if (!described) {
        std::cerr << "installed consumer: describe failed: " << described.error().message << '\n';
        return EXIT_FAILURE;
    }
    if (described->tables.size() != 1 || described->tables.front().columns.size() != 2 ||
        described->tables.front().columns.front().type != "bigint") {
        std::cerr << "installed consumer: describe returned a different schema\n";
        return EXIT_FAILURE;
    }

    const auto migration = atlas::migrate::generate_migration({}, *described);
    if (!migration || !migration->up_sql.starts_with("CREATE TABLE \"notes\" (")) {
        std::cerr << "installed consumer: generate_migration did not create the table\n";
        return EXIT_FAILURE;
    }

    const atlas::migrate::snapshot snapshot{.contents = migration->contents};
    const auto text = atlas::migrate::write_snapshot(snapshot);
    if (!text) {
        std::cerr << "installed consumer: write_snapshot failed: " << text.error().message << '\n';
        return EXIT_FAILURE;
    }
    const auto read = atlas::migrate::read_snapshot(*text, "schema.json");
    if (!read || *read != snapshot) {
        std::cerr << "installed consumer: read_snapshot returned a different snapshot\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
