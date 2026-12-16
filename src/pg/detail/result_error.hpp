#pragma once

#include "atlas/pg/error.hpp"

#include <libpq-fe.h>

namespace atlas::pg::detail {

// Builds the public error from a failed libpq result, keeping every diagnostic
// field the server reported. Accepts a null handle.
[[nodiscard]] auto make_result_error(const PGresult *handle) -> error;

} // namespace atlas::pg::detail
