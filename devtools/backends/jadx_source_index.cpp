#include "jadx_source_index.h"
#include "encoding.h"

#include <charconv>
#include <fstream>
#include <stdexcept>
#include <string_view>

namespace winand::devtools {
namespace {
unsigned Number(std::string_view text) {
    unsigned value = 0;
    const auto result = std::from_chars(text.data(),text.data()+text.size(),value);
    if (result.ec != std::errc{} || result.ptr != text.data()+text.size() || !value)
        throw std::runtime_error("Invalid JADX source mapping line");
    return value;
}
std::string ReadFile(const std::filesystem::path& path,uintmax_t limit) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path,ec);
    if (ec || size > limit || !std::filesystem::is_regular_file(path,ec)) throw std::runtime_error("Invalid JADX source or index file");
    std::ifstream file(path,std::ios::binary);
    std::string text(static_cast<size_t>(size),'\0');
    if (!file || (size && !file.read(text.data(),static_cast<std::streamsize>(size))) || file.peek()!=std::char_traits<char>::eof())
        throw std::runtime_error("Cannot read JADX source or index file");
    return text;
}
}
JadxSourceIndex JadxSourceIndex::Read(const std::filesystem::path& path) {
    if (!path.is_absolute()) throw std::runtime_error("JADX index path must be absolute");
    auto bytes=ReadFile(path,64*1024*1024);
    std::string_view records(bytes);
    const auto read_record = [&]() {
        const auto end = records.find('\n');
        if (end == records.npos || end > 8192)
            throw std::runtime_error("Invalid JADX source index record");
        auto record = records.substr(0, end);
        records.remove_prefix(end + 1);
        if (record.ends_with('\r')) record.remove_suffix(1);
        return record;
    };
    if (read_record() != "WINAND_JADX_SOURCE_V1") throw std::runtime_error("Unsupported JADX source index");
    const auto root=std::filesystem::canonical(path).parent_path();
    JadxSourceIndex result;
    size_t count=0;
    std::map<std::string,std::filesystem::path,std::less<>> files;
    while (!records.empty()) {
        if (++count>1000000) throw std::runtime_error("JADX source index exceeds record limit");
        auto record = read_record();
        const auto field=[&]() {
            const auto split=record.find('\t');
            if (split==record.npos) throw std::runtime_error("Invalid JADX source index fields");
            const auto value=record.substr(0,split);record.remove_prefix(split+1);return value;
        };
        const auto signature=field(),filename=field(),original=field();
        if (!signature.starts_with('L') || !signature.ends_with(';') || signature.find('\0')!=signature.npos ||
            !filename.starts_with("class-") || !filename.ends_with(".java")) throw std::runtime_error("Invalid JADX source identity");
        Number(filename.substr(6,filename.size()-11)); // Restrict filenames to class-N.java.
        auto file=files.find(filename);
        if (file==files.end()) {
            if (files.size()>=50000) throw std::runtime_error("Too many JADX source files");
            const auto canonical=std::filesystem::canonical(root/std::filesystem::path(std::string(filename)));
            // Canonical file must remain directly inside the index directory.
            if (canonical.parent_path()!=root || !std::filesystem::is_regular_file(canonical)) throw std::runtime_error("JADX source escaped index directory");
            file=files.emplace(std::string(filename),canonical).first;
        }
        const auto key=std::make_pair(winand::decode_text(signature),Number(original));
        Location location{file->second,Number(record)};
        auto [entry,inserted]=result.entries_.try_emplace(key,location);
        if (!inserted && entry->second && (entry->second->path!=location.path || entry->second->line!=location.line)) entry->second.reset();
    }
    return result;
}
std::optional<JadxSourceIndex::Location> JadxSourceIndex::Find(const std::wstring& signature,unsigned original) const {
    if (const auto it=entries_.find({signature,original});it!=entries_.end()) return it->second;
    return {};
}
std::wstring JadxSourceIndex::Source(const std::filesystem::path& path) {
    return winand::decode_text(ReadFile(path,2*1024*1024));
}
} // namespace winand::devtools
