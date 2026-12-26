#include "command_line.hpp"

#include "atlas/migrate/describe.hpp"
#include "checks.hpp"
#include "history.hpp"
#include "text.hpp"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace atlas::migrate::detail {

namespace {

constexpr std::string_view rename_table_flag = "--rename-table";
constexpr std::string_view rename_column_flag = "--rename-column";

[[nodiscard]] auto wrong(std::string message) -> std::unexpected<pg::error> {
    return std::unexpected(pg::error{std::move(message), pg::errc::invalid_argument});
}

struct text_pair {
    std::string_view first;
    std::string_view second;
};

// Splits text at a position, without the character there. Neither part can be empty.
[[nodiscard]] auto split(std::string_view text, std::size_t position) -> std::optional<text_pair> {
    if (position == std::string_view::npos || position == 0 || position + 1 == text.size()) {
        return std::nullopt;
    }
    return text_pair{.first = text.substr(0, position), .second = text.substr(position + 1)};
}

[[nodiscard]] auto parse_table_rename(std::string_view text) -> std::optional<table_rename> {
    return split(text, text.find('=')).transform([](const text_pair &names) {
        return table_rename{.from = make_table_name(names.first), .to = make_table_name(names.second)};
    });
}

[[nodiscard]] auto parse_column_rename(std::string_view text) -> std::optional<column_rename> {
    const auto names = split(text, text.find('='));
    if (!names) {
        return std::nullopt;
    }
    // The table can have a schema, so its name ends at the last dot.
    return split(names->first, names->first.rfind('.')).transform([&](const text_pair &old) {
        return column_rename{
            .table = make_table_name(old.first), .from = std::string{old.second}, .to = std::string{names->second}};
    });
}

// One word of a shell command, with quotes only if it needs them.
[[nodiscard]] auto shell_word(std::string_view text) -> std::string {
    constexpr std::string_view plain = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.=-";
    if (text.find_first_not_of(plain) == std::string_view::npos) {
        return std::string{text};
    }
    std::string word{'\''};
    for (const char character : text) {
        if (character == '\'') {
            word += R"('\'')";
        } else {
            word.push_back(character);
        }
    }
    word.push_back('\'');
    return word;
}

// An argument can be a connection string in the wrong place, and that can have a
// password. So this only shows what is clearly a word or the name of an option.
[[nodiscard]] auto shown(std::string_view argument) -> std::string {
    if (argument.find_first_not_of("abcdefghijklmnopqrstuvwxyz-") == std::string_view::npos) {
        return printable(argument);
    }
    return "(not shown, because it can have a password)";
}

[[nodiscard]] auto parse_make(std::span<const std::string> rest) -> std::expected<command_line, pg::error> {
    command_line result;
    result.selected = command::make;
    std::optional<std::string> name;
    while (!rest.empty()) {
        const auto &argument = rest.front();
        rest = rest.subspan(1);
        if (argument == "--allow-destructive") {
            result.allow_destructive = true;
        } else if (argument == "--empty") {
            result.empty = true;
        } else if (argument == "--manual") {
            result.manual = true;
        } else if (argument == rename_table_flag) {
            auto rename = rest.empty() ? std::nullopt : parse_table_rename(rest.front());
            if (!rename) {
                return wrong(std::format("{} needs <old>=<new>", rename_table_flag));
            }
            result.renamed.tables.push_back(*std::move(rename));
            rest = rest.subspan(1);
        } else if (argument == rename_column_flag) {
            auto rename = rest.empty() ? std::nullopt : parse_column_rename(rest.front());
            if (!rename) {
                return wrong(std::format("{} needs <table>.<old>=<new>", rename_column_flag));
            }
            result.renamed.columns.push_back(*std::move(rename));
            rest = rest.subspan(1);
        } else if (argument.starts_with('-')) {
            return wrong("unknown option " + printable(argument));
        } else if (name) {
            return wrong(std::format("make needs one name, not {} and {}", printable(*name), printable(argument)));
        } else {
            name = argument;
        }
    }
    if (!name) {
        return wrong("make needs a name");
    }
    if (!is_migration_name(*name)) {
        return wrong(
            std::format("the name {} must have only lower-case letters, digits and underscores", printable(*name)));
    }
    if (result.empty && result.manual) {
        return wrong("--empty is for a mapping without changes and --manual for one with changes; use only one");
    }
    result.name = *std::move(name);
    return result;
}

[[nodiscard]] auto parse_seconds(std::string_view text) -> std::optional<std::uint32_t> {
    // PostgreSQL holds lock_timeout in milliseconds, in 31 bits.
    constexpr std::uint32_t most = 2'147'483;
    std::uint32_t seconds = 0;
    const auto *const end = text.data() + text.size();
    const auto [stopped, failure] = std::from_chars(text.data(), end, seconds);
    return failure == std::errc{} && stopped == end && seconds <= most ? std::optional{seconds} : std::nullopt;
}

[[nodiscard]] auto parse_database_command(command selected, std::string_view name, std::span<const std::string> rest)
    -> std::expected<command_line, pg::error> {
    std::optional<std::string> database;
    std::optional<std::string> directory;
    std::optional<std::string> lock_timeout;
    std::optional<std::string> retry;
    std::optional<std::string> migration;
    while (!rest.empty()) {
        const auto &option = rest.front();
        auto *const value = option == "--database"                                     ? &database
                            : option == "--directory"                                  ? &directory
                            : option == "--lock-timeout" && selected == command::apply ? &lock_timeout
                            : option == "--retry" && selected == command::apply        ? &retry
                                                                                       : nullptr;
        if (value == nullptr) {
            if (selected != command::adopt || option.empty() || option.starts_with('-') || migration) {
                return wrong(std::format("{} does not know the argument {}", name, shown(option)));
            }
            migration = option;
            rest = rest.subspan(1);
            continue;
        }
        if (value->has_value()) {
            return wrong(option + " is given twice");
        }
        if (rest.size() == 1) {
            return wrong(option + " needs a value");
        }
        *value = rest[1];
        rest = rest.subspan(2);
    }

    command_line result{.selected = selected};
    if (selected == command::adopt && !migration) {
        return wrong("adopt needs a migration, such as 0001_initial");
    }
    if (lock_timeout) {
        const auto seconds = parse_seconds(*lock_timeout);
        if (!seconds) {
            return wrong("--lock-timeout needs a whole number of seconds, from 0 to 2147483");
        }
        result.database.lock_timeout_seconds = *seconds;
    }
    result.database.database = std::move(database).value_or("");
    result.database.directory = std::move(directory);
    result.database.retry = std::move(retry);
    result.database.migration = std::move(migration).value_or("");
    return result;
}

} // namespace

auto parse_command_line(std::span<const std::string> arguments) -> std::expected<command_line, pg::error> {
    if (arguments.empty()) {
        return wrong("a command is missing");
    }
    const auto &command_name = arguments.front();
    const auto rest = arguments.subspan(1);
    if (command_name == "make") {
        return parse_make(rest);
    }
    for (const auto &[name, selected] :
         std::array{std::pair{"apply", command::apply}, std::pair{"plan", command::plan},
                    std::pair{"status", command::status}, std::pair{"adopt", command::adopt}}) {
        if (command_name == name) {
            return parse_database_command(selected, name, rest);
        }
    }
    if (command_name != "check") {
        return wrong("unknown command " + shown(command_name));
    }
    if (!rest.empty()) {
        return wrong("check has no options");
    }
    return command_line{.selected = command::check};
}

auto rename_option(const table_rename &rename) -> std::optional<std::string> {
    const auto text = std::format("{}={}", spelled_name(rename.from), spelled_name(rename.to));
    const auto read = parse_table_rename(text);
    if (!read || read->from != rename.from || read->to != rename.to) {
        return std::nullopt;
    }
    return std::format("{} {}", rename_table_flag, shell_word(text));
}

auto rename_option(const column_rename &rename) -> std::optional<std::string> {
    const auto text = std::format("{}.{}={}", spelled_name(rename.table), rename.from, rename.to);
    const auto read = parse_column_rename(text);
    if (!read || read->table != rename.table || read->from != rename.from || read->to != rename.to) {
        return std::nullopt;
    }
    return std::format("{} {}", rename_column_flag, shell_word(text));
}

} // namespace atlas::migrate::detail
