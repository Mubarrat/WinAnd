#include "encoding.h"
#include "json.h"
#include "package_file.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {

void Require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void JsonAndEncodingRoundTrip() {
    // Arrange
    const auto json = LR"({"app": {"label":"\ud83d\ude00",}, /* comment */ })";
    const auto encoding = winand::Encoding::Utf16BE;

    // Act
    const auto value = winand::JsoncDeserializer::Deserialize(json);
    const auto encoded = winand::encode_text(value.serialize(), encoding, true);
    const auto roundtrip = winand::JsonDeserializer::Deserialize(winand::decode_text(encoded));

    // Assert
    Require(winand::detect_encoding(encoded) == encoding, "UTF-16BE BOM was not retained");
    Require(roundtrip.string({L"app", L"label"}) == L"\U0001f600", "JSON lost a supplementary character");
}

void RejectTruncatedOverlay() {
    // Arrange
    constexpr char invalid[] = "WINANDPK\x01\0\0\0\x01\0\0\0\0\0\0\0\0\0\0\0";

    // Act
    bool rejected = false;
    try {
        winand::embedded_packages(std::span(invalid, sizeof(invalid) - 1));
    } catch (const std::runtime_error&) {
        rejected = true;
    }

    // Assert
    Require(rejected, "Overlay accepted an entry missing its header");
}

void JsonIndentationControlsWhitespace() {
    // Arrange
    const auto value = winand::Value::deserializeJson(LR"({"list":[{},[],{"text":"a b"}]})");
    const std::filesystem::path file = "json-formatting-test.json";

    // Act
    const auto compact = value.serialize(0);
    const auto pretty = value.serialize();
    const auto tabs = winand::JsonSerializer::Serialize(value, 255);
    const auto wide = winand::JsonSerializer::Serialize(winand::Value::deserializeJson(L"[1]"), 254);
    const auto saved = winand::JsonSerializer::Save(file, value, winand::Encoding::Utf8, 255);
    std::ifstream input(file, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    input.close();
    std::filesystem::remove(file);

    // Assert
    Require(compact == LR"({"list":[{},[],{"text":"a b"}]})", "Compact JSON changed string contents or added whitespace");
    Require(pretty.starts_with(L"{\n  \"list\": [\n    {},\n") && pretty.ends_with(L"}\n"),
        "Default JSON did not retain two-space indentation");
    Require(tabs == L"{\n\t\"list\": [\n\t\t{},\n\t\t[],\n\t\t{\n\t\t\t\"text\": \"a b\"\n\t\t}\n\t]\n}\n",
        "Tab indentation did not match nesting");
    Require(wide == L"[\n" + std::wstring(254, L' ') + L"1\n]\n", "254 did not produce spaces");
    Require(saved && winand::decode_text(bytes, winand::Encoding::Utf8) == tabs, "Save did not honor tab indentation");
}

void LocateOverlayBeforeCertificateTable() {
    // Arrange
    std::vector<char> image(320);
    const auto put = [&](size_t offset, unsigned value, unsigned width) {
        for (unsigned index = 0; index < width; ++index) {
            image[offset + index] = static_cast<char>(value & 0xff);
            value >>= 8;
        }
    };
    put(0, 0x5a4d, 2);
    put(60, 64, 4);
    put(64, 0x4550, 4);
    put(84, 232, 2);
    put(88, 0x20b, 2);
    put(196, 16, 4);
    constexpr char overlay[] =
        "\x08\0\0\0\x05\0\0\0\0\0\0\0"
        "base.apkhelloWINANDPK\x01\0\0\0\x01\0\0\0\x40\x01\0\0\0\0\0\0";
    image.insert(image.end(), overlay, overlay + sizeof(overlay) - 1);
    while (image.size() % 8)
        image.push_back(0);
    put(232, static_cast<unsigned>(image.size()), 4);
    put(236, 16, 4);
    image.resize(image.size() + 16);

    // Act
    const auto files = winand::embedded_packages(image);

    // Assert
    Require(winand::has_pe_certificate(image), "PE certificate directory was not recognized");
    Require(files.size() == 1 && files.front().name == L"base.apk", "Package before certificate was not found");
    const auto payload = files.front().bytes;
    Require(std::string_view(payload.data(), payload.size()) == "hello", "Certificate alignment changed payload bytes");
}

} // namespace

int main() {
    try {
        JsonAndEncodingRoundTrip();
        RejectTruncatedOverlay();
        JsonIndentationControlsWhitespace();
        LocateOverlayBeforeCertificateTable();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
