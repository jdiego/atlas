// SPEC-0008: Atlas builds as C++26, so a structured binding pack can count an
// aggregate's members (SPEC-0006 views rely on this).
#include <boost/ut.hpp>
#include <cstddef>

static_assert(__cplusplus > 202302L, "the test suite must build as C++26");

namespace ut = boost::ut;

namespace {

struct three {
    int a;
    int b;
    int c;
};

template <class T>
constexpr auto count_members() -> std::size_t {
    auto [... members] = T{};
    return sizeof...(members);
}

} // namespace

ut::suite<"AtlasTestSuite"> baseline_suite = [] {
    using namespace ut;
    "a structured binding pack counts an aggregate's members"_test = [] { expect(count_members<three>() == 3_ul); };
};
