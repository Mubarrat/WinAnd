#include "aosp_symbol_archive.h"

#include "zip_inflate.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

struct InternetHandle {
    HINTERNET value{};
    ~InternetHandle() {
        if (value)
            WinHttpCloseHandle(value);
    }
    InternetHandle(const InternetHandle &) = delete;
    InternetHandle &operator=(const InternetHandle &) = delete;
    explicit InternetHandle(HINTERNET handle) : value(handle) {}
};

struct UrlParts {
    std::wstring host;
    std::wstring request;
    INTERNET_PORT port{};
    DWORD flags{};
};

UrlParts Crack(std::wstring_view value) {
    std::wstring owned(value);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(owned.c_str(), static_cast<DWORD>(owned.size()), 0, &parts))
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "invalid AOSP symbol URL");
    if (parts.nScheme != INTERNET_SCHEME_HTTPS)
        throw std::runtime_error("AOSP symbol downloads require HTTPS");
    UrlParts result;
    result.host.assign(parts.lpszHostName, parts.dwHostNameLength);
    result.request.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength)
        result.request.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    result.port = parts.nPort;
    result.flags = WINHTTP_FLAG_SECURE;
    return result;
}

struct Response {
    DWORD status{};
    std::string content_range;
    std::vector<char> body;
};

Response Request(std::wstring_view url, std::optional<std::wstring_view> range, size_t max_body) {
    const auto parts = Crack(url);
    InternetHandle session(WinHttpOpen(L"WinAnd AOSP native prep/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.value)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "cannot initialize HTTPS for AOSP symbols");
    WinHttpSetTimeouts(session.value, 15000, 15000, 30000, 60000);
    InternetHandle connection(WinHttpConnect(session.value, parts.host.c_str(), parts.port, 0));
    if (!connection.value)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "cannot connect to AOSP symbols");
    InternetHandle request(WinHttpOpenRequest(connection.value, L"GET", parts.request.c_str(), nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, parts.flags));
    if (!request.value)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "cannot create AOSP symbol request");
    if (range) {
        const std::wstring header = L"Range: " + std::wstring(*range) + L"\r\n";
        if (!WinHttpAddRequestHeaders(request.value, header.c_str(), static_cast<DWORD>(header.size()),
                                      WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE))
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                    "cannot set AOSP symbol range");
    }
    if (!WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr))
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "AOSP symbol request failed");
    Response result;
    DWORD status_size = sizeof(result.status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &result.status, &status_size, WINHTTP_NO_HEADER_INDEX))
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "cannot read AOSP symbol response status");
    DWORD range_size = 0;
    WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX, nullptr,
                        &range_size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && range_size >= sizeof(wchar_t)) {
        std::wstring content_range(range_size / sizeof(wchar_t), L'\0');
        if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX,
                                 content_range.data(), &range_size, WINHTTP_NO_HEADER_INDEX))
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                    "cannot read AOSP symbol range response");
        while (!content_range.empty() && content_range.back() == L'\0')
            content_range.pop_back();
        result.content_range.assign(content_range.begin(), content_range.end());
    }
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.value, &available))
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                    "cannot read AOSP symbol response");
        if (!available)
            break;
        if (available > max_body - std::min(max_body, result.body.size()))
            throw std::runtime_error("AOSP symbol response exceeds its size limit");
        const auto start = result.body.size();
        result.body.resize(start + available);
        DWORD read = 0;
        if (!WinHttpReadData(request.value, result.body.data() + start, available, &read))
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                    "cannot read AOSP symbol response");
        result.body.resize(start + read);
    }
    return result;
}

uint64_t Number(std::span<const char> bytes, size_t offset, size_t width) {
    if (offset > bytes.size() || width > bytes.size() - offset || width > 8)
        throw std::runtime_error("truncated AOSP symbols ZIP metadata");
    uint64_t value = 0;
    for (size_t index = 0; index < width; ++index)
        value |= uint64_t(static_cast<unsigned char>(bytes[offset + index])) << (index * 8);
    return value;
}

std::pair<uint64_t, uint64_t> ParseContentRange(std::string_view value) {
    if (!value.starts_with("bytes "))
        throw std::runtime_error("AOSP symbols server returned no byte range");
    value.remove_prefix(6);
    const auto dash = value.find('-');
    const auto slash = value.find('/');
    if (dash == value.npos || slash == value.npos || dash >= slash)
        throw std::runtime_error("AOSP symbols server returned an invalid byte range");
    uint64_t first{}, last{}, total{};
    const auto parse = [](std::string_view text, uint64_t &number) {
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
        return error == std::errc{} && end == text.data() + text.size();
    };
    if (!parse(value.substr(0, dash), first) || !parse(value.substr(dash + 1, slash - dash - 1), last) ||
        !parse(value.substr(slash + 1), total) || first > last || last >= total)
        throw std::runtime_error("AOSP symbols server returned an invalid byte range");
    return {first, total};
}

std::vector<char> GetRange(std::wstring_view url, uint64_t first, uint64_t last, size_t max_size) {
    if (first > last || last - first >= max_size)
        throw std::runtime_error("invalid requested AOSP symbols range");
    const std::wstring header = L"bytes=" + std::to_wstring(first) + L"-" + std::to_wstring(last);
    auto response = Request(url, header, max_size);
    if (response.status != 206 || response.body.size() != last - first + 1)
        throw std::runtime_error("AOSP symbols server did not honor the requested byte range");
    const auto [returned_first, total] = ParseContentRange(response.content_range);
    (void)total;
    if (returned_first != first)
        throw std::runtime_error("AOSP symbols server returned a different byte range");
    return std::move(response.body);
}

std::wstring ArtifactUrl(std::wstring_view viewer_url) {
    const auto viewer = Request(viewer_url, {}, 2 * 1024 * 1024);
    if (viewer.status != 200)
        throw std::runtime_error("AOSP CI did not return the symbols artifact page");
    const std::string_view html(viewer.body.data(), viewer.body.size());
    const size_t key = html.find("\"artifactUrl\"");
    if (key == html.npos)
        throw std::runtime_error("AOSP CI symbols page has no artifact URL");
    size_t cursor = html.find(':', key + 13);
    if (cursor == html.npos)
        throw std::runtime_error("AOSP CI symbols page has an invalid artifact URL");
    ++cursor;
    while (cursor < html.size() && std::isspace(static_cast<unsigned char>(html[cursor])))
        ++cursor;
    if (cursor >= html.size() || html[cursor++] != '\"')
        throw std::runtime_error("AOSP CI symbols page has an invalid artifact URL");
    std::string url;
    while (cursor < html.size() && html[cursor] != '\"') {
        if (html[cursor] != '\\') {
            url.push_back(html[cursor++]);
            continue;
        }
        if (++cursor >= html.size())
            throw std::runtime_error("AOSP CI symbols page has an invalid escaped URL");
        if (html.substr(cursor, 5) == "u0026") {
            url.push_back('&');
            cursor += 5;
        } else {
            const char escaped = html[cursor++];
            if (escaped != '\\' && escaped != '/' && escaped != '\"')
                throw std::runtime_error("AOSP CI symbols page has an unsupported URL escape");
            url.push_back(escaped);
        }
    }
    if (cursor >= html.size() || !url.starts_with("https://storage.googleapis.com/android-build/"))
        throw std::runtime_error("AOSP CI returned an unexpected symbols artifact URL");
    return {url.begin(), url.end()};
}

struct ZipEntry {
    uint64_t local_offset{}, compressed_size{}, size{};
    uint32_t crc{};
    uint16_t flags{}, method{};
};

ZipEntry FindEntry(std::span<const char> tail, std::span<const char> directory, uint64_t archive_size,
                   std::string_view path) {
    constexpr uint32_t eocd_magic = 0x06054b50;
    constexpr uint32_t zip64_locator_magic = 0x07064b50;
    constexpr uint32_t central_magic = 0x02014b50;
    size_t eocd = tail.size();
    if (tail.size() < 22)
        throw std::runtime_error("AOSP symbols archive is truncated");
    for (size_t cursor = tail.size() - 22;; --cursor) {
        if (Number(tail, cursor, 4) == eocd_magic &&
            Number(tail, cursor + 20, 2) == tail.size() - cursor - 22) {
            eocd = cursor;
            break;
        }
        if (!cursor)
            break;
    }
    if (eocd == tail.size() || Number(tail, eocd + 4, 4) || Number(tail, eocd + 6, 2) ||
        Number(tail, eocd + 8, 2) != Number(tail, eocd + 10, 2))
        throw std::runtime_error("AOSP symbols archive has an invalid ZIP directory");
    uint64_t entries = Number(tail, eocd + 10, 2);
    uint64_t directory_size = Number(tail, eocd + 12, 4);
    uint64_t directory_offset = Number(tail, eocd + 16, 4);
    if (entries == 0xffff || directory_size == 0xffffffff || directory_offset == 0xffffffff) {
        if (eocd < 20 || Number(tail, eocd - 20, 4) != zip64_locator_magic)
            throw std::runtime_error("AOSP symbols archive has a missing ZIP64 directory locator");
        const uint64_t record_offset = Number(tail, eocd - 12, 8);
        if (record_offset > archive_size || archive_size - record_offset < 56)
            throw std::runtime_error("AOSP symbols ZIP64 directory offset is invalid");
        throw std::runtime_error("ZIP64 AOSP symbol archives are not supported yet");
    }
    if (entries > 1000000 || directory_size > 64 * 1024 * 1024 || directory_offset > archive_size ||
        directory_size > archive_size - directory_offset || directory.size() != directory_size)
        throw std::runtime_error("AOSP symbols ZIP directory exceeds supported limits");
    std::optional<ZipEntry> found;
    size_t cursor = 0;
    for (uint64_t index = 0; index < entries; ++index) {
        if (cursor > directory.size() || directory.size() - cursor < 46 ||
            Number(directory, cursor, 4) != central_magic)
            throw std::runtime_error("AOSP symbols ZIP central directory is malformed");
        const auto name_size = static_cast<size_t>(Number(directory, cursor + 28, 2));
        const auto extra_size = static_cast<size_t>(Number(directory, cursor + 30, 2));
        const auto comment_size = static_cast<size_t>(Number(directory, cursor + 32, 2));
        const size_t record_size = 46 + name_size + extra_size + comment_size;
        if (record_size > directory.size() - cursor)
            throw std::runtime_error("AOSP symbols ZIP central entry is truncated");
        const std::string_view name(directory.data() + cursor + 46, name_size);
        if (name.size() >= path.size() + 9 && name.ends_with(std::string("symbols/") + std::string(path)) &&
            (name.size() == path.size() + 8 || name[name.size() - path.size() - 9] == '/')) {
            ZipEntry entry;
            entry.flags = static_cast<uint16_t>(Number(directory, cursor + 8, 2));
            entry.method = static_cast<uint16_t>(Number(directory, cursor + 10, 2));
            entry.crc = static_cast<uint32_t>(Number(directory, cursor + 16, 4));
            entry.compressed_size = Number(directory, cursor + 20, 4);
            entry.size = Number(directory, cursor + 24, 4);
            entry.local_offset = Number(directory, cursor + 42, 4);
            if (entry.size == 0xffffffff || entry.compressed_size == 0xffffffff ||
                entry.local_offset == 0xffffffff) {
                const size_t extra_start = cursor + 46 + name_size;
                const size_t extra_end = extra_start + extra_size;
                bool zip64 = false;
                for (size_t extra = extra_start; extra < extra_end;) {
                    if (extra_end - extra < 4)
                        throw std::runtime_error("malformed ZIP64 symbol entry");
                    const auto type = Number(directory, extra, 2);
                    const auto length = static_cast<size_t>(Number(directory, extra + 2, 2));
                    extra += 4;
                    if (length > extra_end - extra)
                        throw std::runtime_error("truncated ZIP64 symbol entry");
                    if (type == 1) {
                        size_t value = extra;
                        if (entry.size == 0xffffffff) {
                            entry.size = Number(directory, value, 8);
                            value += 8;
                        }
                        if (entry.compressed_size == 0xffffffff) {
                            entry.compressed_size = Number(directory, value, 8);
                            value += 8;
                        }
                        if (entry.local_offset == 0xffffffff)
                            entry.local_offset = Number(directory, value, 8);
                        zip64 = true;
                        break;
                    }
                    extra += length;
                }
                if (!zip64)
                    throw std::runtime_error("AOSP symbols ZIP entry has missing ZIP64 sizes");
            }
            if (found)
                throw std::runtime_error("AOSP symbols ZIP has duplicate matching libcrypto entries");
            found = entry;
        }
        cursor += record_size;
    }
    if (cursor != directory.size() || !found)
        throw std::runtime_error("matching unstripped library is missing from the AOSP symbols ZIP");
    if ((found->flags & 1) || (found->method != 0 && found->method != 8) || found->size > 128 * 1024 * 1024 ||
        found->compressed_size > 64 * 1024 * 1024 || found->local_offset >= directory_offset)
        throw std::runtime_error("unsupported or oversized AOSP symbol ZIP entry");
    return *found;
}

uint32_t Crc32(std::span<const char> bytes) {
    uint32_t value = 0xffffffff;
    for (const unsigned char byte : bytes) {
        value ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ (0xedb88320u & (0u - (value & 1u)));
    }
    return ~value;
}

} // namespace

std::vector<char> FetchAospSymbolElf(std::wstring_view viewer_url, std::string_view library_path) {
    if (viewer_url.empty() || library_path.empty() || library_path.front() == '/' ||
        library_path.find("..") != library_path.npos || library_path.find('\\') != library_path.npos)
        throw std::runtime_error("invalid AOSP symbols request");
    const auto artifact_url = ArtifactUrl(viewer_url);
    constexpr size_t tail_limit = 65557;
    auto tail_response = Request(artifact_url, L"bytes=-65557", tail_limit);
    if (tail_response.status != 206)
        throw std::runtime_error("AOSP symbols server does not support byte-range downloads");
    const auto [tail_offset, archive_size] = ParseContentRange(tail_response.content_range);
    if (tail_response.body.size() != archive_size - tail_offset)
        throw std::runtime_error("AOSP symbols ZIP tail is truncated");
    const std::span<const char> tail(tail_response.body);

    constexpr uint32_t eocd_magic = 0x06054b50;
    size_t eocd = tail.size();
    if (tail.size() >= 22) {
        for (size_t cursor = tail.size() - 22;; --cursor) {
            if (Number(tail, cursor, 4) == eocd_magic &&
                Number(tail, cursor + 20, 2) == tail.size() - cursor - 22) {
                eocd = cursor;
                break;
            }
            if (!cursor)
                break;
        }
    }
    if (eocd == tail.size())
        throw std::runtime_error("AOSP symbols ZIP end record is missing");
    const uint64_t entries = Number(tail, eocd + 10, 2);
    const uint64_t directory_size = Number(tail, eocd + 12, 4);
    const uint64_t directory_offset = Number(tail, eocd + 16, 4);
    if (entries == 0xffff || directory_size == 0xffffffff || directory_offset == 0xffffffff)
        throw std::runtime_error("ZIP64 AOSP symbol archives are not supported yet");
    if (directory_offset > archive_size || directory_size > archive_size - directory_offset)
        throw std::runtime_error("AOSP symbols ZIP directory is outside the archive");
    auto directory = GetRange(artifact_url, directory_offset, directory_offset + directory_size - 1,
                              64 * 1024 * 1024);
    const auto entry = FindEntry(tail, directory, archive_size, library_path);
    const auto local = GetRange(artifact_url, entry.local_offset, entry.local_offset + 29, 30);
    if (Number(local, 0, 4) != 0x04034b50 || Number(local, 6, 2) != entry.flags ||
        Number(local, 8, 2) != entry.method)
        throw std::runtime_error("AOSP symbols ZIP local header does not match its directory");
    const uint64_t data_offset = entry.local_offset + 30 + Number(local, 26, 2) + Number(local, 28, 2);
    if (data_offset > archive_size || entry.compressed_size > archive_size - data_offset)
        throw std::runtime_error("AOSP symbol payload is outside the ZIP archive");
    std::vector<char> compressed;
    if (entry.compressed_size) {
        compressed = GetRange(artifact_url, data_offset, data_offset + entry.compressed_size - 1,
                              64 * 1024 * 1024);
    }
    std::vector<char> result;
    if (entry.method == 8)
        result = winand::cli::InflateZipMember(compressed, static_cast<size_t>(entry.size));
    else {
        if (entry.compressed_size != entry.size)
            throw std::runtime_error("invalid stored AOSP symbol ZIP member");
        result = std::move(compressed);
    }
    if (Crc32(result) != entry.crc)
        throw std::runtime_error("AOSP symbol ZIP member failed CRC validation");
    return result;
}
