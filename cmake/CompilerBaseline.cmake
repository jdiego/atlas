# SPEC-0008: Atlas needs C++26 structured binding packs (P1061). Probe for them before any dependency is fetched, so an
# older compiler stops here with one clear message instead of a template error deep inside a view. The probe sets the
# standard itself, so a parent project that asks for an older CMAKE_CXX_STANDARD still gets a C++26 answer. The
# standard is not required: on a compiler that CMake cannot put in C++26 mode, a required standard would stop the probe
# with CMake's own error, while an optional one lets the probe fail and this file report it.
include(CheckCXXSourceCompiles)

block()
    set(CMAKE_CXX_STANDARD 26)
    set(CMAKE_CXX_STANDARD_REQUIRED OFF)
    check_cxx_source_compiles(
        [[
struct three { int a; int b; int c; };
template <class T> constexpr auto count_members() { auto [... members] = T{}; return sizeof...(members); }
static_assert(count_members<three>() == 3);
int main() {}
]]
        ATLAS_HAS_STRUCTURED_BINDING_PACKS
    )
endblock()

if(NOT ATLAS_HAS_STRUCTURED_BINDING_PACKS)
    message(
        FATAL_ERROR
            "Atlas requires a C++26 compiler with structured binding packs: GCC 16, Clang 21 or Apple Clang 21, or newer."
    )
endif()
