// Compiled once per case by check_cpp26_baseline.cmake, with ATLAS_CASE set to
// one of the constants below. Each case includes one of the public headers that
// include no other Atlas header; every other public header reaches at least one
// of them, so each must stop a compiler without structured binding packs.

#define baseline_all 0
#define baseline_type_utils 1
#define baseline_pg_error 2
#define baseline_pg_types 3
#define baseline_sql_command 4
#define baseline_query_source 5
#define baseline_schema_constraints 6
#define baseline_schema_identifier 7
#define baseline_schema_type_traits 8

#if ATLAS_CASE == baseline_all || ATLAS_CASE == baseline_type_utils
#include "atlas/detail/type_utils.hpp"
#endif
#if ATLAS_CASE == baseline_all || ATLAS_CASE == baseline_pg_error
#include "atlas/pg/error.hpp"
#endif
#if ATLAS_CASE == baseline_all || ATLAS_CASE == baseline_pg_types
#include "atlas/pg/types.hpp"
#endif
#if ATLAS_CASE == baseline_all || ATLAS_CASE == baseline_sql_command
#include "atlas/postgres/sql_command.hpp"
#endif
#if ATLAS_CASE == baseline_all || ATLAS_CASE == baseline_query_source
#include "atlas/query/source.hpp"
#endif
#if ATLAS_CASE == baseline_all || ATLAS_CASE == baseline_schema_constraints
#include "atlas/schema/constraints.hpp"
#endif
#if ATLAS_CASE == baseline_all || ATLAS_CASE == baseline_schema_identifier
#include "atlas/schema/identifier.hpp"
#endif
#if ATLAS_CASE == baseline_all || ATLAS_CASE == baseline_schema_type_traits
#include "atlas/schema/type_traits.hpp"
#endif

int main() {
}
