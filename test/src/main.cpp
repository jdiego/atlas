#include <boost/ut.hpp>

// Run the suites here instead of leaving them to Boost.UT's global destructor:
// Clang writes coverage counters before that destructor runs, so the tests
// would count as never executed.
int main() {
    return boost::ut::cfg<>.run({.report_errors = true}) ? 1 : 0;
}
