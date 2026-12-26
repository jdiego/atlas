#include <boost/ut.hpp>

#include "atlas/postgres/codec.hpp"

#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ut = boost::ut;

namespace codec_fixture {

enum class Status : std::int16_t { pending = 1, done = 2 };
enum Priority : unsigned int { low = 1, high = 4000000000 };

struct Email {
    std::string value;
};

} // namespace codec_fixture

template<>
struct atlas::postgres_codec<codec_fixture::Email> {
    static auto encode(const codec_fixture::Email &email) -> std::expected<std::optional<std::string>, pg::error> {
        return email.value;
    }

    static auto decode(std::optional<std::string_view> input) -> std::expected<codec_fixture::Email, pg::error> {
        auto text = postgres_codec<std::string>::decode(input);
        if (!text) {
            return std::unexpected(text.error());
        }
        if (!text->contains('@')) {
            return std::unexpected(pg::error{"invalid email", pg::errc::decoding_failure});
        }
        return codec_fixture::Email{std::move(*text)};
    }
};

ut::suite<"postgres/codec"> codec_suite = [] {
    using namespace ut;

    "primitive values use owning text encodings"_test = [] {
        const auto integer = atlas::encode_parameter(std::int64_t{42});
        const auto boolean = atlas::encode_parameter(true);
        const auto text = atlas::encode_parameter(std::string{"Diego"});

        expect(integer.has_value());
        expect(integer->has_value());
        expect(**integer == "42");
        expect(**boolean == "t");
        expect(**text == "Diego");
    };

    "optional null is encoded as a PostgreSQL null parameter"_test = [] {
        const auto value = atlas::encode_parameter(std::optional<std::string>{});

        expect(value.has_value());
        expect(!value->has_value());
    };

    "optional null decodes without manufacturing a value"_test = [] {
        const auto value = atlas::decode_value<std::optional<std::string>>(std::nullopt);

        expect(value.has_value());
        expect(!value->has_value());
    };

    "null for a required value is a decoding error"_test = [] {
        const auto value = atlas::decode_value<std::int64_t>(std::nullopt);

        expect(!value.has_value());
        expect(value.error().code == atlas::pg::errc::decoding_failure);
    };

    "malformed integer is a decoding error"_test = [] {
        const auto value = atlas::decode_value<std::int64_t>("forty-two");

        expect(!value.has_value());
        expect(value.error().code == atlas::pg::errc::decoding_failure);
    };

    "timestamps round trip through the PostgreSQL text codec"_test = [] {
        using namespace std::chrono;
        const auto original = sys_days{year{2026} / September / day{9}} + 15h + 42min + 7s + 123456us;
        const auto encoded = atlas::encode_parameter(system_clock::time_point{original.time_since_epoch()});
        expect(encoded.has_value() >> fatal);
        expect(**encoded == "2026-09-09T15:42:07.123456Z");

        const auto decoded = atlas::decode_value<system_clock::time_point>(**encoded);
        expect(decoded.has_value());
        expect(*decoded == system_clock::time_point{original.time_since_epoch()});
    };

    "a timestamp beyond the nanosecond range is exact or rejected, never wrapped"_test = [] {
        using namespace std::chrono;
        const auto expected = sys_days{year{9999} / December / day{31}} + 23h + 59min + 59s + 999999us;
        // system_clock counts nanoseconds on libstdc++, which ends in 2262.
        const bool representable = expected <= floor<microseconds>(system_clock::time_point::max());

        const auto decoded = atlas::decode_value<system_clock::time_point>("9999-12-31 23:59:59.999999+00");

        expect(decoded.has_value() == representable >> fatal);
        if (decoded) {
            expect(floor<microseconds>(*decoded) == expected);
        } else {
            expect(decoded.error().code == atlas::pg::errc::decoding_failure);
        }
    };

    "a timestamp outside the years 1 to 9999 is refused, not written"_test = [] {
        using namespace std::chrono;
        const sys_time<microseconds> first = sys_days{year{1} / January / day{1}};
        const sys_time<microseconds> end = sys_days{year{10000} / January / day{1}};
        // year holds 16 bits, so this one, 65536 years after 2026, would be written as 2026.
        const sys_time<microseconds> wrapping = sys_days{year{2026} / July / day{1}} + days{23'936'533};
        const std::pair<sys_time<microseconds>, bool> cases[] = {
            {first, true}, {end - 1us, true}, {first - 1us, false}, {end, false}, {wrapping, false},
        };

        for (const auto &[input, is_written] : cases) {
            // system_clock counts nanoseconds on libstdc++, which cannot hold any of these.
            if (input < ceil<microseconds>(system_clock::time_point::min()) ||
                input > floor<microseconds>(system_clock::time_point::max())) {
                continue;
            }
            const auto count = input.time_since_epoch().count();
            const auto encoded = atlas::encode_parameter(
                system_clock::time_point{duration_cast<system_clock::duration>(input.time_since_epoch())});
            expect(encoded.has_value() == is_written >> fatal) << count;
            if (encoded) {
                const auto decoded = atlas::decode_value<system_clock::time_point>(**encoded);
                expect(decoded.has_value() >> fatal) << **encoded;
                expect(floor<microseconds>(*decoded) == input) << **encoded;
            } else {
                expect(encoded.error().code == atlas::pg::errc::invalid_argument) << count;
            }
        }
    };

    "a timestamp is read with every form of offset"_test = [] {
        using namespace std::chrono;
        const auto local = sys_days{year{1900} / January / day{1}};
        const std::pair<std::string_view, sys_time<microseconds>> cases[] = {
            {"1900-01-01 00:00:00", local},
            {"1900-01-01T00:00:00Z", local},
            {"1900-01-01 00:00:00+00", local},
            {"1900-01-01 00:00:00-03", local + 3h},
            {"1900-01-01 00:00:00+05:30", local - 5h - 30min},
            {"1900-01-01 00:00:00-03:06:28", local + 3h + 6min + 28s},
            {"1900-01-01 00:00:00.5+00:19:32", local - 19min - 32s + 500ms},
            {"1900-01-01 00:00:00.123456789-03:59:59", local + 3h + 59min + 59s + 123456us},
        };

        for (const auto &[text, expected] : cases) {
            const auto decoded = atlas::decode_value<system_clock::time_point>(text);
            expect(decoded.has_value() >> fatal) << text;
            expect(floor<microseconds>(*decoded) == expected) << text;
        }
    };

    "a timestamp with a malformed offset is a decoding error"_test = [] {
        for (const std::string_view offset : {"-03:60", "-03:06:60", "-03:99:00", "-03:06:", "-03:06:2", "-03:06:28:00",
                                              "-03:06:-8", "-03:-6", "+-3", "-03:06:28.5", "-03:06:28Z", "-24:00:00"}) {
            const auto text = "1900-01-01 00:00:00" + std::string{offset};
            const auto decoded = atlas::decode_value<std::chrono::system_clock::time_point>(text);
            expect(!decoded.has_value() >> fatal) << text;
            expect(decoded.error().code == atlas::pg::errc::decoding_failure) << text;
        }
    };

    "a timestamp whose numbers are not all digits is a decoding error"_test = [] {
        for (const std::string_view text :
             {"-024-01-01 05:00:00+00", "2024--1-01 05:00:00+00", "2024-01--1 05:00:00+00", "2024-01-01 -5:00:00+00",
              "2024-01-01 05:-1:00+00", "2024-01-01 05:00:-1+00", "2024-01-01 05:00:00.", "2024-01-01 05:00:00.+00",
              "2024-01-01 05:00:00.Z", "2024-01-01 05:00:00.-5+00"}) {
            const auto decoded = atlas::decode_value<std::chrono::system_clock::time_point>(text);
            expect(!decoded.has_value() >> fatal) << text;
            expect(decoded.error().code == atlas::pg::errc::decoding_failure) << text;
        }
    };

    "a timestamp that a time_point cannot hold is an error that gives the reason"_test = [] {
        const std::pair<std::string_view, std::string_view> cases[] = {
            {"infinity", "infinite"},
            {"-infinity", "infinite"},
            {"10000-01-01 00:00:00+00", "years 1 to 9999"},
            {"294276-12-31 23:59:59.999999", "years 1 to 9999"},
            {"0044-03-15 12:00:00+00 BC", "years 1 to 9999"},
            {"4713-11-24 00:00:00 BC", "years 1 to 9999"},
        };
        for (const auto &[text, reason] : cases) {
            const auto decoded = atlas::decode_value<std::chrono::system_clock::time_point>(text);
            expect(!decoded.has_value() >> fatal) << text;
            expect(decoded.error().code == atlas::pg::errc::decoding_failure) << text;
            expect(decoded.error().message.contains(reason)) << decoded.error().message;
            expect(decoded.error().message.contains(text)) << decoded.error().message;
        }
    };

    "floating-point values round trip exactly, including the special ones"_test = [] {
        using limits = std::numeric_limits<double>;
        for (const double original : {0.1, -1.5, 1e300, limits::max(), limits::denorm_min(), limits::infinity(),
                                      -limits::infinity()}) {
            const auto encoded = atlas::encode_parameter(original);
            expect(encoded.has_value() >> fatal);
            const auto decoded = atlas::decode_value<double>(**encoded);
            expect(decoded.has_value() >> fatal) << **encoded;
            expect(*decoded == original) << **encoded;
        }
        const auto single = atlas::decode_value<float>("0.1");
        expect(single.has_value() >> fatal);
        expect(*single == 0.1F);
        const auto not_a_number = atlas::decode_value<double>("NaN");
        expect(not_a_number.has_value() >> fatal);
        expect(std::isnan(*not_a_number));
    };

    "malformed or overflowing floating-point text is a decoding error"_test = [] {
        for (const std::string_view text : {"", "abc", "1.5x", " 1.5", "+1.5", "0x10", "1,5", "1e999", "-1e999"}) {
            const auto decoded = atlas::decode_value<double>(text);
            expect(!decoded.has_value() >> fatal) << text;
            expect(decoded.error().code == atlas::pg::errc::decoding_failure);
        }
        expect(!atlas::decode_value<float>("1e39").has_value());
    };

    "floating-point decoding ignores the process locale"_test = [] {
        const std::string previous{std::setlocale(LC_NUMERIC, nullptr)};
        if (std::setlocale(LC_NUMERIC, "de_DE.UTF-8") == nullptr) {
            return; // The locale is not installed on this machine.
        }
        const auto decoded = atlas::decode_value<double>("1.5");
        std::setlocale(LC_NUMERIC, previous.c_str());

        expect(decoded.has_value() >> fatal);
        expect(*decoded == 1.5);
    };

    "enums round trip through their underlying integer"_test = [] {
        const auto encoded = atlas::encode_parameter(codec_fixture::Status::done);
        expect(encoded.has_value() >> fatal);
        expect(**encoded == "2");

        const auto decoded = atlas::decode_value<codec_fixture::Status>("1");
        expect(decoded.has_value() >> fatal);
        expect(*decoded == codec_fixture::Status::pending);
        expect(!atlas::decode_value<codec_fixture::Status>("pending").has_value());
    };

    "an unscoped enum with a fixed type round trips over its whole range"_test = [] {
        const auto encoded = atlas::encode_parameter(codec_fixture::high);
        expect(encoded.has_value() >> fatal);
        expect(**encoded == "4000000000");

        const auto decoded = atlas::decode_value<codec_fixture::Priority>("77");
        expect(decoded.has_value() >> fatal);
        expect(static_cast<unsigned int>(*decoded) == 77_u);
        expect(!atlas::decode_value<codec_fixture::Priority>("-1").has_value());
    };

    "a user codec also serves the optional form of its type"_test = [] {
        using codec_fixture::Email;
        const auto encoded = atlas::encode_parameter(std::optional{Email{"diego@example.com"}});
        expect(encoded.has_value() >> fatal);
        expect(**encoded == "diego@example.com");

        const auto missing = atlas::decode_value<std::optional<Email>>(std::nullopt);
        expect(missing.has_value() >> fatal);
        expect(!missing->has_value());
        expect(!atlas::decode_value<std::optional<Email>>("invalid").has_value());
    };
};
