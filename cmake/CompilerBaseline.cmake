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
    # Forget the failure, so the next configure probes again after the compiler is upgraded in place.
    unset(ATLAS_HAS_STRUCTURED_BINDING_PACKS CACHE)
    message(
        FATAL_ERROR
            "Atlas requires a C++26 compiler with structured binding packs: GCC 16, Clang 21 or Apple Clang 21, or newer."
    )
endif()

# The compiler can build Atlas, but an older CMake may not know the flag that puts it in C++26 mode. The probe then ran
# in an older standard, where some compilers accept structured binding packs as an extension, and CMake would stop later
# with its own dialect error. Say what is missing instead.
if(NOT "cxx_std_26" IN_LIST CMAKE_CXX_COMPILE_FEATURES)
    message(
        FATAL_ERROR
            "Atlas requires C++26, but CMake ${CMAKE_VERSION} does not know how to put ${CMAKE_CXX_COMPILER_ID} "
            "${CMAKE_CXX_COMPILER_VERSION} in C++26 mode. Use a newer CMake."
    )
endif()
