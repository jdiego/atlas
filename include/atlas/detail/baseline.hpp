#pragma once
//
// SPEC-0008: Atlas needs C++26 structured binding packs. A program that uses an
// installed Atlas never runs Atlas's configure check, so this header stops a
// compiler without them on the first Atlas header it includes.
//
// Every public header that includes no other Atlas header must include this one.

#if !defined(__cpp_structured_bindings) || __cpp_structured_bindings < 202411L
#error "Atlas requires a C++26 compiler with structured binding packs: GCC 16, Clang 21 or Apple Clang 21, or newer."
#endif
