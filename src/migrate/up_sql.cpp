#include "up_sql.hpp"

#include "instructions.hpp"
#include "text.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace atlas::migrate::detail {

namespace {

[[nodiscard]] auto without_byte_order_mark(std::string_view text) -> std::string_view {
    constexpr std::string_view mark = "\xEF\xBB\xBF"; // psql skips it too
    return text.starts_with(mark) ? text.substr(mark.size()) : text;
}

[[nodiscard]] auto without_blanks_at_end(std::string_view line) -> std::string_view {
    return line.substr(0, line.find_last_not_of(blanks) + 1);
}

// What follows a block comment. PostgreSQL lets them contain each other.
[[nodiscard]] auto after_block_comment(std::string_view sql) -> std::string_view {
    std::size_t depth = 0;
    while (!sql.empty()) {
        if (sql.starts_with("/*")) {
            ++depth;
            sql.remove_prefix(2);
        } else if (sql.starts_with("*/")) {
            --depth;
            sql.remove_prefix(2);
            if (depth == 0) {
                break;
            }
        } else {
            sql.remove_prefix(1);
        }
    }
    return sql;
}

// The text from the first statement on, or nothing when there is none.
[[nodiscard]] auto from_first_statement(std::string_view sql) -> std::string_view {
    while (!sql.empty()) {
        if (blanks.contains(sql.front()) || sql.front() == '\n') {
            sql.remove_prefix(1);
        } else if (sql.starts_with("--")) {
            std::ignore = take_line(sql);
        } else if (sql.starts_with("/*")) {
            sql = after_block_comment(sql);
        } else {
            break;
        }
    }
    return sql;
}

// The word at the start of sql, in upper case.
[[nodiscard]] auto first_word(std::string_view sql) -> std::string {
    std::string word;
    for (const char character : sql) {
        const bool is_lower = character >= 'a' && character <= 'z';
        const bool is_other_letter =
            (character >= 'A' && character <= 'Z') || static_cast<std::uint8_t>(character) >= 0x80;
        const bool is_digit = character >= '0' && character <= '9';
        if (!is_lower && !is_other_letter && !is_digit && character != '_' && character != '$') {
            break;
        }
        word.push_back(is_lower ? static_cast<char>(character - 'a' + 'A') : character);
    }
    return word;
}

[[nodiscard]] auto controls_transaction(std::string_view word) -> bool {
    constexpr std::array<std::string_view, 6> words{"BEGIN", "START", "COMMIT", "END", "ROLLBACK", "ABORT"};
    return std::ranges::contains(words, word);
}

struct problem {
    std::size_t line{};
    std::string text{};
};

// Reads the file once. Instructions other than the marker stay in the text of their
// section.
class reader {
public:
    explicit reader(std::string_view up_sql) {
        auto rest = without_byte_order_mark(up_sql);
        for (std::size_t line = 1; !rest.empty(); ++line) {
            read_line(line, take_line(rest));
        }
        check_sections();
    }

    std::vector<section> sections{{.line = 1}};
    std::vector<problem> problems{};
    std::optional<std::size_t> no_transaction_line{};
    bool is_destructive{};

private:
    void read_line(std::size_t number, std::string_view line) {
        if (is_instruction(line)) {
            const auto instruction = without_blanks_at_end(line);
            if (instruction == next_instruction) {
                sections.push_back({.line = number + 1});
                return;
            }
            check_instruction(number, instruction);
        }
        sections.back().text += line;
        sections.back().text += '\n';
    }

    void check_instruction(std::size_t line, std::string_view instruction) {
        if (instruction == todo_instruction) {
            problems.push_back({.line = line, .text = "a step is not written yet"});
            return;
        }
        if (instruction != destructive_instruction && instruction != no_transaction_instruction) {
            problems.push_back({.line = line, .text = "unknown instruction " + printable(instruction)});
            return;
        }
        if (sections.size() > 1 || !from_first_statement(sections.back().text).empty()) {
            problems.push_back(
                {.line = line, .text = std::format("\"{}\" must come before the first statement", instruction)});
        }
        if (instruction == no_transaction_instruction && !no_transaction_line) {
            no_transaction_line = line;
        }
        is_destructive = is_destructive || instruction == destructive_instruction;
    }

    void check_sections() {
        for (std::size_t index = 0; index < sections.size(); ++index) {
            const auto statement = from_first_statement(sections[index].text);
            const auto word = first_word(statement);
            std::string text;
            if (statement.empty()) {
                text = "has no statement";
            } else if (controls_transaction(word)) {
                text = std::format("starts with {}, but up.sql cannot control the transaction", word);
            } else {
                continue;
            }
            problems.push_back({.line = sections[index].line, .text = std::format("section {} {}", index + 1, text)});
        }
        if (no_transaction_line && sections.size() > 1) {
            problems.push_back({.line = *no_transaction_line,
                                .text = std::format("a file with \"{}\" must have one section, not {}",
                                                    no_transaction_instruction, sections.size())});
        }
        std::ranges::stable_sort(problems, {}, &problem::line);
    }
};

} // namespace

auto on_one_line(std::string_view text) -> std::string {
    std::string line;
    for (std::size_t index = 0; index < text.size(); ++index) {
        if (text[index] == '\r' && text.substr(index + 1).starts_with('\n')) {
            continue;
        }
        const bool is_break = text[index] == '\n' || text[index] == '\r';
        line.push_back(is_break ? ' ' : text[index]);
    }
    return line;
}

void append_section(std::string &up_sql, std::string_view instruction, const std::vector<std::string> &comments,
                    std::string_view statement) {
    const auto write_line = [&](std::string_view line) {
        up_sql += line;
        up_sql += '\n';
    };
    if (!up_sql.empty()) {
        write_line(next_instruction);
    }
    if (!instruction.empty()) {
        write_line(instruction);
    }
    for (const auto &comment : comments) {
        write_line("-- " + on_one_line(comment));
    }
    write_line(statement);
}

void append_step_by_hand(std::string &up_sql, const std::vector<std::string> &comments) {
    append_section(up_sql, todo_instruction, comments, "SELECT 'this step is not written yet'::integer;");
}

void mark_destructive(std::string &up_sql) {
    up_sql.insert(0, std::string{destructive_instruction} + "\n");
}

auto read_sections(std::string_view up_sql) -> std::vector<section> {
    return std::move(reader{up_sql}.sections);
}

auto runs_without_transaction(std::string_view up_sql) -> bool {
    return reader{up_sql}.no_transaction_line.has_value();
}

auto is_destructive(std::string_view up_sql) -> bool {
    return reader{up_sql}.is_destructive;
}

auto read_warnings(std::string_view up_sql) -> std::vector<std::string> {
    std::vector<std::string> warnings;
    auto rest = without_byte_order_mark(up_sql);
    while (!rest.empty()) {
        const auto line = without_blanks_at_end(take_line(rest));
        if (line.starts_with("-- warning:")) {
            warnings.push_back(is_utf8(line) && !has_control_character(line) ? std::string{line} : printable(line));
        }
    }
    return warnings;
}

auto up_sql_problems(std::string_view up_sql) -> std::vector<std::string> {
    std::vector<std::string> problems;
    for (const auto &[line, text] : reader{up_sql}.problems) {
        problems.push_back(std::format("line {}: {}", line, text));
    }
    return problems;
}

} // namespace atlas::migrate::detail
