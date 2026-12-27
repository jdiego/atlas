#pragma once

#include "atlas/pg/error.hpp"

#include <expected>

// The names that an application uses for errors, whichever database it has (SPEC-0015).
namespace atlas {

using error = pg::error;
using errc = pg::errc;

template <typename T>
using expected = std::expected<T, error>;

} // namespace atlas
