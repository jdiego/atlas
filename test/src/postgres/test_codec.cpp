#include <boost/ut.hpp>

#include "atlas/postgres/codec.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ut = boost::ut;

namespace codec_fixture {

enum class Status : std::int16_t { pending = 1, done = 2 };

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

    "enums round trip through their underlying integer"_test = [] {
        const auto encoded = atlas::encode_parameter(codec_fixture::Status::done);
        expect(encoded.has_value() >> fatal);
        expect(**encoded == "2");

        const auto decoded = atlas::decode_value<codec_fixture::Status>("1");
        expect(decoded.has_value() >> fatal);
        expect(*decoded == codec_fixture::Status::pending);
        expect(!atlas::decode_value<codec_fixture::Status>("pending").has_value());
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
