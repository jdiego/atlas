#include "command_line.hpp"

#include "atlas/migrate/describe.hpp"
#include "checks.hpp"
#include "history.hpp"
#include "text.hpp"

#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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

} // namespace

auto parse_command_line(std::span<const std::string> arguments) -> std::expected<command_line, pg::error> {
    if (arguments.empty()) {
        return wrong("a command is missing");
    }
    command_line result;
    const auto &command_name = arguments.front();
    auto rest = arguments.subspan(1);
    if (command_name == "check") {
        if (!rest.empty()) {
            return wrong("check has no options");
        }
        result.selected = command::check;
        return result;
    }
    if (command_name != "make") {
        return wrong("unknown command " + printable(command_name));
    }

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
