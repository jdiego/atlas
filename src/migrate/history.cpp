#include "history.hpp"

#include "atlas/migrate/snapshot.hpp"
#include "consistency.hpp"
#include "text.hpp"
#include "up_sql.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace atlas::migrate::detail {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view head_file = "head";
constexpr std::string_view up_sql_file = "up.sql";
constexpr std::string_view snapshot_file = "schema.json";

// The number of a folder that make could have named, or nullopt.
[[nodiscard]] auto migration_number(std::string_view folder) -> std::optional<std::uint64_t> {
    constexpr std::size_t least_digits = 4;
    const auto digits = folder.substr(0, folder.find('_'));
    if (digits.size() < least_digits || digits.size() == folder.size() ||
        !is_migration_name(folder.substr(digits.size() + 1))) {
        return std::nullopt;
    }
    std::uint64_t number = 0;
    const auto *const end = digits.data() + digits.size();
    const auto [stopped, failure] = std::from_chars(digits.data(), end, number);
    return failure == std::errc{} && stopped == end ? std::optional{number} : std::nullopt;
}

// The text of a file, or what is wrong with it: "is missing".
[[nodiscard]] auto read_file(const fs::path &path) -> std::expected<std::string, std::string> {
    std::error_code failure;
    const auto status = fs::status(path, failure);
    if (status.type() == fs::file_type::not_found) {
        return std::unexpected("is missing");
    }
    if (status.type() != fs::file_type::none && status.type() != fs::file_type::regular) {
        return std::unexpected("is not a file");
    }
    const auto size = failure ? 0 : fs::file_size(path, failure);
    if (failure) {
        return std::unexpected("cannot be read: " + failure.message());
    }
    // A stream can end early without an error, so the size is what says that all was read.
    std::string text(static_cast<std::size_t>(size), '\0');
    std::ifstream file{path, std::ios::binary};
    file.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file || static_cast<std::size_t>(file.gcount()) != text.size()) {
        return std::unexpected("cannot be read");
    }
    return text;
}

[[nodiscard]] auto write_failure(const fs::path &path, std::string_view reason) -> std::unexpected<pg::error> {
    return std::unexpected(
        pg::error{std::format("{} cannot be written{}{}", printable(path.string()), reason.empty() ? "" : ": ", reason),
                  pg::errc::invalid_state});
}

[[nodiscard]] auto write_file(const fs::path &path, std::string_view text) -> std::expected<void, pg::error> {
    std::ofstream file{path, std::ios::binary | std::ios::trunc};
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.close(); // a full disk can fail only here
    if (!file) {
        return write_failure(path, {});
    }
    return {};
}

// Puts the new name in place in one step, so that `head` is never half written.
[[nodiscard]] auto write_head(const fs::path &directory, std::string_view folder) -> std::expected<void, pg::error> {
    const auto temporary = directory / "head.new";
    std::error_code failure;
    auto written = write_file(temporary, std::string{folder} + "\n");
    if (written) {
        fs::rename(temporary, directory / head_file, failure);
        if (failure) {
            written = write_failure(directory / head_file, failure.message());
        }
    }
    if (!written) {
        fs::remove(temporary, failure);
    }
    return written;
}

struct recorded_migration {
    std::string folder{};
    std::optional<std::uint64_t> number{}; // empty when the name of the folder is wrong
    std::string up_sql{};
    std::optional<snapshot> state{}; // empty when it cannot be read
};

// Reads a directory and collects what is wrong with it. One mistake should give one
// problem, so what depends on a file that cannot be read is not checked.
class history_reader {
public:
    explicit history_reader(const fs::path &directory) : directory_(directory) {
    }

    [[nodiscard]] auto read() -> std::expected<history, pg::error> {
        if (!find_folders()) {
            return refuse();
        }
        for (auto &migration : migrations_) {
            read_migration(migration);
        }
        check_chain();
        check_head();
        if (!problems_.empty()) {
            return refuse();
        }
        if (migrations_.empty()) {
            return history{};
        }
        auto &newest = migrations_.back();
        // read_snapshot() does not check this, and the next migration needs it.
        if (const auto checked = check_consistency(newest.state->contents, constraint_names::required); !checked) {
            fail(printable(newest.folder + "/" + std::string{snapshot_file}) + ": " + checked.error().message);
            return refuse();
        }
        history result{
            .newest = newest.folder, .newest_number = *newest.number, .contents = std::move(newest.state->contents)};
        for (auto &migration : migrations_) {
            result.migrations.push_back({.number = *migration.number,
                                         .folder = std::move(migration.folder),
                                         .up_sql = std::move(migration.up_sql)});
        }
        return result;
    }

private:
    void fail(std::string problem) {
        problems_ += (problems_.empty() ? "" : "\n") + std::move(problem);
    }

    [[nodiscard]] auto refuse() const -> std::unexpected<pg::error> {
        return std::unexpected(pg::error{problems_, pg::errc::invalid_state});
    }

    [[nodiscard]] auto find_folders() -> bool {
        const auto name = printable(directory_.string());
        std::error_code failure;
        const auto status = fs::status(directory_, failure);
        if (status.type() == fs::file_type::not_found) {
            return true;
        }
        if (!failure && status.type() != fs::file_type::directory) {
            fail(name + " is not a directory");
            return false;
        }
        for (fs::directory_iterator entry{directory_, failure}; !failure && entry != fs::directory_iterator{};
             entry.increment(failure)) {
            auto folder = entry->path().filename().string();
            std::error_code not_a_folder; // such as a link to nothing
            if (folder != head_file && entry->is_directory(not_a_folder)) {
                const auto number = migration_number(folder);
                migrations_.push_back({.folder = std::move(folder), .number = number});
            }
        }
        if (failure) {
            fail(std::format("{} cannot be read: {}", name, failure.message()));
            return false;
        }
        // Not by name: 10000_b comes after 9999_a.
        std::ranges::sort(migrations_, {}, [](const auto &item) { return std::tie(item.number, item.folder); });
        return true;
    }

    void read_migration(recorded_migration &migration) {
        if (!migration.number) {
            fail(std::format("the folder {} is not named like \"0001_add_users\"", printable(migration.folder)));
            return;
        }
        const auto read = [&](std::string_view file, auto use) {
            const auto name = std::format("{}/{}", migration.folder, file);
            if (const auto text = read_file(directory_ / name)) {
                use(name, *text);
            } else {
                fail(printable(name) + " " + text.error());
            }
        };
        read(up_sql_file, [&](const std::string &name, std::string_view text) {
            for (const auto &problem : up_sql_problems(text)) {
                fail(printable(name) + ", " + problem);
            }
            migration.up_sql = text;
        });
        read(snapshot_file, [&](const std::string &name, std::string_view text) {
            if (auto state = read_snapshot(text, name)) {
                migration.state = *std::move(state);
            } else {
                fail(std::move(state.error().message));
            }
        });
    }

    void check_chain() {
        for (auto current = migrations_.begin(); current != migrations_.end(); ++current) {
            if (!current->state) {
                continue;
            }
            const auto &parent = current->state->parent;
            const auto sibling = std::ranges::find_if(migrations_.begin(), current, [&](const auto &earlier) {
                return earlier.state && earlier.state->parent == parent;
            });
            if (sibling != current) {
                const auto both = printable(sibling->folder) + " and " + printable(current->folder);
                fail(parent ? std::format("{} have the same parent, {}", both, printable(*parent))
                            : both + " have no parent, but only the first migration can");
            } else {
                check_number(*current);
            }
        }
    }

    void check_number(const recorded_migration &migration) {
        const auto name = printable(migration.folder);
        const auto &parent = migration.state->parent;
        if (!parent) {
            if (migration.number != 1) {
                fail(name + " is the first migration, so its number must be 0001");
            }
            return;
        }
        const auto previous = std::ranges::find(migrations_, *parent, &recorded_migration::folder);
        if (previous == migrations_.end()) {
            fail(std::format("{} has the parent {}, which does not exist", name, printable(*parent)));
        } else if (previous->number && *migration.number != *previous->number + 1) {
            fail(std::format("{} follows {}, so its number must be {:04}", name, printable(*parent),
                             *previous->number + 1));
        }
    }

    void check_head() {
        const auto text = read_file(directory_ / head_file);
        const auto newest = std::ranges::max_element(migrations_, {}, &recorded_migration::number);
        const bool has_migrations = newest != migrations_.end() && newest->number;
        if (!text) {
            const bool is_missing = text.error() == "is missing";
            if (is_missing && has_migrations) {
                fail(
                    std::format("\"{}\" is missing; the newest migration is {}", head_file, printable(newest->folder)));
            } else if (!is_missing) {
                fail(std::format("\"{}\" {}", head_file, text.error()));
            }
            return;
        }
        const auto name = std::string_view{*text}.substr(0, text->find_last_not_of(" \t\r\n") + 1);
        if (!has_migrations) {
            fail(std::format("\"{}\" names {}, but there are no migrations", head_file, printable(name)));
        } else if (std::ranges::none_of(migrations_, [&](const auto &item) {
                       return item.number == newest->number && item.folder == name;
                   })) {
            fail(std::format("\"{}\" names {}, but the newest migration is {}", head_file, printable(name),
                             printable(newest->folder)));
        }
    }

    const fs::path &directory_;
    std::vector<recorded_migration> migrations_;
    std::string problems_;
};

} // namespace

auto is_migration_name(std::string_view name) -> bool {
    return !name.empty() && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string_view::npos;
}

auto migration_folder(std::uint64_t number, std::string_view name) -> std::string {
    return std::format("{:04}_{}", number, name);
}

auto read_history(const fs::path &directory) -> std::expected<history, pg::error> {
    return history_reader{directory}.read();
}

auto write_migration(const fs::path &directory, const migration_files &files) -> std::expected<void, pg::error> {
    const auto folder = directory / files.folder;
    std::error_code failure;
    fs::create_directories(directory, failure);
    if (failure) {
        return write_failure(directory, failure.message());
    }
    if (!fs::create_directory(folder, failure)) {
        return write_failure(folder, failure ? failure.message() : "it already exists");
    }
    return write_file(folder / up_sql_file, files.up_sql)
        .and_then([&] { return write_file(folder / snapshot_file, files.schema_json); })
        .and_then([&] { return write_head(directory, files.folder); })
        .transform_error([&](pg::error problem) {
            problem.message += std::format("\nThe migration is not complete. Delete the folder {} and run make again.",
                                           printable(folder.string()));
            return problem;
        });
}

} // namespace atlas::migrate::detail
