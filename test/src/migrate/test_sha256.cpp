// The checksum of up.sql (SPEC-0009, rule 17, and SPEC-0011, rule 10).
#include <boost/ut.hpp>

#include "migrate/sha256.hpp"

#include <string>

namespace ut = boost::ut;

ut::suite<"migrate/sha256"> migrate_sha256_suite = [] {
    using namespace ut;
    using atlas::migrate::detail::sha256_hex;

    "it gives the digests that FIPS 180-4 publishes"_test = [] {
        expect(eq(sha256_hex(""), std::string{"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"}));
        expect(eq(sha256_hex("abc"), std::string{"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"}));
        expect(eq(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
                  std::string{"248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"}));
        expect(eq(sha256_hex(std::string(1'000'000, 'a')),
                  std::string{"cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"}));
    };
};
