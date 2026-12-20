#pragma once

#include "atlas/detail/baseline.hpp"

#include <optional>
#include <string>
#include <vector>

namespace atlas {

// The text of one bound value. An empty optional is SQL NULL, which differs
// from an empty string.
using sql_parameter = std::optional<std::string>;
using sql_parameters = std::vector<sql_parameter>;

// A statement ready to send: placeholder $N refers to parameters[N - 1].
struct sql_command {
    std::string sql;
    sql_parameters parameters;
};

} // namespace atlas
