#include "atlas/pg/result.hpp"
#include "pg/detail/result_handle_adopter.hpp"

#include <boost/ut.hpp>
#include <libpq-fe.h>

#include <array>
#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace ut = boost::ut;

namespace result_fixture {

// Two rows of two columns, made without a server: ("1", "Ada") and ("2", NULL).
[[nodiscard]] auto make_result() -> atlas::pg::result {
    using namespace ut;

    std::string id_name{"id"};
    std::string name_name{"name"};
    std::array<PGresAttDesc, 2> columns{};
    columns[0].name = id_name.data();
    columns[0].typid = 20;
    columns[1].name = name_name.data();
    columns[1].typid = 25;

    atlas::pg::detail::result_handle handle{PQmakeEmptyPGresult(nullptr, PGRES_TUPLES_OK)};
    std::string first{"1"};
    std::string second{"2"};
    std::string ada{"Ada"};
    const bool filled = PQsetResultAttrs(handle.get(), 2, columns.data()) != 0 &&
                        PQsetvalue(handle.get(), 0, 0, first.data(), 1) != 0 &&
                        PQsetvalue(handle.get(), 0, 1, ada.data(), 3) != 0 &&
                        PQsetvalue(handle.get(), 1, 0, second.data(), 1) != 0 &&
                        PQsetvalue(handle.get(), 1, 1, nullptr, -1) != 0;
    expect(filled >> fatal);
    return atlas::pg::detail::result_handle_adopter::make(std::move(handle));
}

// The error of reading a cell, or an empty string when the functions that read
// one do not agree.
[[nodiscard]] auto cell_error(const atlas::pg::result &result, std::size_t row, std::size_t column) -> std::string {
    const auto text = result.get(row, column);
    const auto field = result.field(row, column);
    const auto null = result.is_null(row, column);
    if (text || field || null || field.error().message != text.error().message ||
        null.error().message != text.error().message || field.error().code != text.error().code ||
        null.error().code != text.error().code) {
        return {};
    }
    return text.error().message;
}

} // namespace result_fixture

ut::suite<"pg/result"> result_suite = [] {
    using namespace ut;
    using namespace result_fixture;

    constexpr std::size_t too_large = static_cast<std::size_t>(std::numeric_limits<int>::max()) + 1;

    "a cell holds text or NULL"_test = [] {
        const auto result = make_result();
        const auto name = result.get(0, 1);
        const auto missing = result.get(1, 1);

        expect((name.has_value() && name->has_value()) >> fatal);
        expect(**name == std::string_view{"Ada"});
        expect(missing.has_value() && !missing->has_value());
        expect(result.is_null(0, 1) == false);
        expect(result.is_null(1, 1) == true);
        expect(result.column_type(1) == 25U);
    };

    "an index out of range names the index and the bound"_test = [] {
        const auto result = make_result();

        expect(cell_error(result, 2, 0) == "row index 2 is out of range for bound 2");
        expect(cell_error(result, 0, 2) == "column index 2 is out of range for bound 2");
        expect(cell_error(result, 2, 2) == "column index 2 is out of range for bound 2") << "the column comes first";
        expect(result.get(2, 0).error().code == atlas::pg::errc::invalid_argument);

        const auto type = result.column_type(2);
        expect(!type.has_value() >> fatal);
        expect(type.error().message == "column index 2 is out of range for bound 2");
    };

    "an index that libpq cannot hold has its own error"_test = [] {
        const auto result = make_result();

        expect(cell_error(result, too_large, 0) == "row index 2147483648 exceeds libpq integer limits");
        expect(cell_error(result, 0, too_large) == "column index 2147483648 exceeds libpq integer limits");
        expect(cell_error(result, too_large, too_large) == "row index 2147483648 exceeds libpq integer limits");
        expect(cell_error(result, 2, too_large) == "column index 2147483648 exceeds libpq integer limits");
        expect(cell_error(result, too_large, 2) == "row index 2147483648 exceeds libpq integer limits");
    };

    "a result without a handle has no cells"_test = [] {
        const atlas::pg::result result{};

        expect(cell_error(result, 0, 0) == "result handle is empty");
        expect(cell_error(result, too_large, too_large) == "result handle is empty");
        expect(result.get(0, 0).error().code == atlas::pg::errc::invalid_state);
        expect(!result.column_type(0).has_value());
    };
};
