#pragma once

// A directory of migrations on disk, and the commands run on it.

#include "atlas/migrate/command.hpp"
#include "atlas/migrate/schema.hpp"
#include "atlas/migrate/snapshot.hpp"

#include <boost/ut.hpp>

#include <algorithm>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

namespace migrate_test {

struct command_result {
    int status{};
    std::string output{};
    std::string errors{};
};

// Starts without a directory, and removes it at the end.
class migrations_directory {
public:
    migrations_directory()
        : root_(std::filesystem::temp_directory_path() / std::format("atlas_migrations_{}_{}", ::getpid(), ++count_)) {
        std::filesystem::remove_all(root_);
    }
    ~migrations_directory() {
        std::error_code ignored;
        std::filesystem::remove_all(root_, ignored);
    }
    migrations_directory(const migrations_directory &) = delete;
    migrations_directory(migrations_directory &&) = delete;
    auto operator=(const migrations_directory &) -> migrations_directory & = delete;
    auto operator=(migrations_directory &&) -> migrations_directory & = delete;

    [[nodiscard]] auto path(std::string_view name = {}) const -> std::filesystem::path {
        return name.empty() ? root_ : root_ / name;
    }

    void write(std::string_view name, std::string_view text) const {
        std::filesystem::create_directories(path(name).parent_path());
        std::ofstream{path(name), std::ios::binary} << text;
    }

    // Writes the next migration, with a snapshot without tables, and returns its folder.
    auto add(std::string_view name, std::string_view up_sql) -> std::string {
        using namespace boost::ut;
        const auto snapshot = atlas::migrate::write_snapshot({.parent = newest_});
        expect(snapshot.has_value() >> fatal);
        auto folder = std::format("{:04}_{}", ++added_, name);
        write(folder + "/up.sql", up_sql);
        write(folder + "/schema.json", *snapshot);
        write("head", folder + "\n");
        newest_ = folder;
        return folder;
    }

    // An empty text when there is no such file.
    [[nodiscard]] auto read(std::string_view name) const -> std::string {
        std::ifstream file{path(name), std::ios::binary};
        return {std::istreambuf_iterator<char>{file}, {}};
    }

    void remove(std::string_view name) const {
        std::filesystem::remove_all(path(name));
    }

    // Every file with its contents, to see whether a command changed anything.
    [[nodiscard]] auto files() const -> std::vector<std::string> {
        std::vector<std::string> files;
        if (std::filesystem::exists(root_)) {
            for (const auto &entry : std::filesystem::recursive_directory_iterator{root_}) {
                const auto name = entry.path().lexically_relative(root_).generic_string();
                files.push_back(entry.is_directory() ? name + "/" : name + "\n" + read(name));
            }
        }
        std::ranges::sort(files);
        return files;
    }

    [[nodiscard]] auto run(const std::vector<std::string> &arguments,
                           const std::expected<atlas::migrate::schema, atlas::pg::error> &mapping) const
        -> command_result {
        std::ostringstream output;
        std::ostringstream errors;
        const int status = atlas::migrate::run_command(arguments, mapping, root_, output, errors);
        return {.status = status, .output = output.str(), .errors = errors.str()};
    }

private:
    static inline int count_ = 0;
    std::filesystem::path root_;
    int added_ = 0;
    std::optional<std::string> newest_{};
};

// Checks the status and that the messages are where they belong.
inline void expect_status(const command_result &result, int status) {
    using namespace boost::ut;
    expect(eq(result.status, status)) << result.output << result.errors;
    expect(eq(result.errors.empty(), status == 0)) << result.errors;
}

} // namespace migrate_test
