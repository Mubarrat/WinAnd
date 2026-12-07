#include "android_manifest.h"

#include "encoding.h"

#include <windows.h>
#include <shlwapi.h>
#include <xmllite.h>
#include <wrl/client.h>

#include <algorithm>
#include <bit>
#include <optional>
#include <stdexcept>

namespace winand::cli {
namespace {

using Bytes = std::span<const char>;
using Attributes = std::map<std::wstring, std::wstring, std::less<>>;

struct Chunk {
    std::uint32_t type;
    size_t header;
    Bytes bytes;
};

std::uint32_t Number(Bytes bytes, size_t offset, size_t width) {
    if (offset > bytes.size() || width > bytes.size() - offset)
        throw std::runtime_error("Truncated Android resource data");
    std::uint32_t value = 0;
    for (size_t index = 0; index < width; ++index)
        value |= std::uint32_t(static_cast<unsigned char>(bytes[offset + index])) << (index * 8);
    return value;
}

Chunk ReadChunk(Bytes& parent) {
    const auto type = Number(parent, 0, 2);
    const auto header = Number(parent, 2, 2);
    const auto size = Number(parent, 4, 4);
    if (header < 8 || size < header || size > parent.size())
        throw std::runtime_error("Invalid Android resource chunk");
    const Chunk chunk{type, header, parent.first(size)};
    parent = parent.subspan(size);
    return chunk;
}

class Strings {
public:
    explicit Strings(Chunk chunk) : chunk_(chunk) {}

    std::wstring Get(std::uint32_t index) const {
        if (index >= Number(chunk_.bytes, 8, 4))
            return {};
        const size_t start = Number(chunk_.bytes, 20, 4);
        size_t offset = start + Number(chunk_.bytes, chunk_.header + size_t(index) * 4, 4);
        if (Number(chunk_.bytes, 16, 4) & 0x100) {
            ReadUtf8Length(offset);
            const auto bytes = ReadUtf8Length(offset);
            if (offset > chunk_.bytes.size() || bytes > chunk_.bytes.size() - offset)
                throw std::runtime_error("Invalid Android UTF-8 string");
            return utf16(std::string_view(chunk_.bytes.data() + offset, bytes));
        }
        auto length = Number(chunk_.bytes, offset, 2);
        offset += 2;
        if (length & 0x8000) {
            length = ((length & 0x7fff) << 16) | Number(chunk_.bytes, offset, 2);
            offset += 2;
        }
        if (length > (chunk_.bytes.size() - offset) / 2)
            throw std::runtime_error("Invalid Android UTF-16 string");
        return decode_text(std::string_view(chunk_.bytes.data() + offset, size_t(length) * 2), Encoding::Utf16LE);
    }

private:
    size_t ReadUtf8Length(size_t& offset) const {
        const auto high = Number(chunk_.bytes, offset++, 1);
        if (high & 0x80)
            return ((high & 0x7f) << 8) | Number(chunk_.bytes, offset++, 1);
        return high;
    }

    Chunk chunk_;
};

std::wstring Attribute(const Attributes& values, std::wstring_view name) {
    const auto found = values.find(name);
    return found == values.end() ? std::wstring{} : found->second;
}

std::uint32_t Unsigned(std::wstring_view value, unsigned base = 10) {
    if (value.empty()) return 0;
    std::uint32_t result = 0;
    for (const wchar_t character : value) {
        const unsigned digit = character >= L'0' && character <= L'9' ? character - L'0' :
            character >= L'a' && character <= L'f' ? character - L'a' + 10 :
            character >= L'A' && character <= L'F' ? character - L'A' + 10 : base;
        if (digit >= base || result > (UINT32_MAX - digit) / base) return 0;
        result = result * base + digit;
    }
    return result;
}

std::uint32_t ResourceId(std::wstring_view value) {
    if (value.starts_with(L"@0x")) return Unsigned(value.substr(3), 16);
    if (value.starts_with(L"@")) value.remove_prefix(1);
    return Unsigned(value);
}

std::wstring ComponentName(std::wstring_view package, std::wstring value) {
    if (value.empty()) return {};
    if (value.front() == L'.') return std::wstring(package) + value;
    if (value.find(L'.') == value.npos) return std::wstring(package) + L"." + value;
    return value;
}

class Manifest {
public:
    void Start(std::wstring_view name, const Attributes& attributes) {
        if (name == L"manifest") {
            result.package = Attribute(attributes, L"package");
            result.version_name = Attribute(attributes, L"versionName");
            const auto code = Attribute(attributes, L"versionCode");
            if (!code.empty() && code.size() < 11 && code.find_first_not_of(L"0123456789") == code.npos)
                result.version_code = static_cast<std::uint32_t>(std::stoull(code));
        } else if (name == L"uses-sdk") {
            result.target_sdk_version = Unsigned(Attribute(attributes, L"targetSdkVersion"));
        } else if (name == L"application") {
            result.label = Attribute(attributes, L"label");
            result.application_class = ComponentName(result.package, Attribute(attributes, L"name"));
            result.application_theme = ResourceId(Attribute(attributes, L"theme$id"));
            if (!result.application_theme)
                result.application_theme = ResourceId(Attribute(attributes, L"theme"));
            result.icon = Attribute(attributes, L"icon");
            result.round_icon = Attribute(attributes, L"roundIcon");
            result.icon_id = Attribute(attributes, L"icon$id");
            result.round_icon_id = Attribute(attributes, L"roundIcon$id");
        } else if (name == L"provider") {
            provider_enabled_ = Attribute(attributes, L"enabled") != L"false";
            provider_name_ = provider_enabled_
                ? ComponentName(result.package, Attribute(attributes, L"name")) : std::wstring{};
        } else if (name == L"foreground") {
            result.foreground = Attribute(attributes, L"drawable");
        } else if (name == L"background") {
            result.background = Attribute(attributes, L"drawable");
        } else if (name == L"vector") {
            vector_ = true;
            result.viewport_width = Attribute(attributes, L"viewportWidth");
            result.viewport_height = Attribute(attributes, L"viewportHeight");
            result.unsupported_vector = !Attribute(attributes, L"tint").empty();
        } else if (vector_ && name == L"path") {
            result.paths.push_back({Attribute(attributes, L"pathData"), Attribute(attributes, L"fillColor"),
                Attribute(attributes, L"fillAlpha"), Attribute(attributes, L"fillType") == L"evenOdd" ||
                Attribute(attributes, L"fillType") == L"1"});
            if (!Attribute(attributes, L"strokeColor").empty() || !Attribute(attributes, L"trimPathStart").empty() ||
                !Attribute(attributes, L"trimPathEnd").empty())
                result.unsupported_vector = true;
        } else if (vector_) {
            result.unsupported_vector = true;
        } else if (name == L"meta-data") {
            const auto key = Attribute(attributes, L"name");
            if (!provider_name_.empty() && Attribute(attributes, L"value") == L"androidx.startup" &&
                !key.empty()) {
                const auto initializer = ComponentName(result.package, key);
                if (std::ranges::find(result.startup_initializers, initializer) ==
                    result.startup_initializers.end())
                    result.startup_initializers.push_back(initializer);
            } else if (key == L"companyName" || key == L"publisher" || key == L"developer") {
                result.publisher = Attribute(attributes, L"value");
            }
        } else if (name == L"activity" || name == L"activity-alias") {
            if (Attribute(attributes, L"enabled") != L"false") {
                is_alias_ = name == L"activity-alias";
                declared_activity_ = ComponentName(result.package, Attribute(attributes, L"name"));
                activity_ = is_alias_ ? ComponentName(result.package,
                    Attribute(attributes, L"targetActivity")) : declared_activity_;
                activity_theme_ = ResourceId(Attribute(attributes, L"theme$id"));
                if (!activity_theme_)
                    activity_theme_ = ResourceId(Attribute(attributes, L"theme"));
                if (is_alias_ && !activity_theme_) {
                    const auto found = activity_themes_.find(activity_);
                    if (found != activity_themes_.end()) activity_theme_ = found->second;
                }
            }
        } else if (name == L"intent-filter") {
            main_ = false;
            launcher_ = false;
            extensions_.clear();
            view_ = false;
            in_filter_ = true;
        } else if (in_filter_ && name == L"action") {
            const auto action = Attribute(attributes, L"name");
            view_ = view_ || action == L"android.intent.action.VIEW";
            main_ = main_ || action == L"android.intent.action.MAIN";
        } else if (in_filter_ && name == L"category") {
            launcher_ = launcher_ || Attribute(attributes, L"name") == L"android.intent.category.LAUNCHER";
        } else if (in_filter_ && name == L"data") {
            AddExtension(Attribute(attributes, L"pathSuffix"));
            const auto pattern = Attribute(attributes, L"pathPattern");
            const auto dot = pattern.rfind(L"\\.");
            if (dot != pattern.npos)
                AddExtension(pattern.substr(dot + 1));
        }
    }

    void End(std::wstring_view name) {
        if (name == L"vector")
            vector_ = false;
        if (name == L"provider") {
            provider_name_.clear();
            provider_enabled_ = true;
        }
        if (name == L"activity" || name == L"activity-alias") {
            if (!is_alias_ && !activity_.empty() && activity_theme_)
                activity_themes_.insert_or_assign(activity_, activity_theme_);
            activity_.clear();
            declared_activity_.clear();
            activity_theme_ = 0;
            is_alias_ = false;
        }
        if (name != L"intent-filter")
            return;
        if (main_ && launcher_ && !activity_.empty() && result.launcher_activity.empty()) {
            result.launcher_activity = activity_;
            result.activity_theme = activity_theme_;
        }
        if (view_)
            for (const auto& extension : extensions_)
                if (std::ranges::find(result.extensions, extension) == result.extensions.end())
                    result.extensions.push_back(extension);
        in_filter_ = false;
    }

    AndroidManifest result;

private:
    void AddExtension(std::wstring extension) {
        if (extension.size() > 1 && extension.size() <= 32 && extension.front() == L'.' &&
            extension.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-+", 1)
                == extension.npos)
            extensions_.push_back(std::move(extension));
    }

    bool vector_ = false;
    bool in_filter_ = false;
    bool view_ = false;
    bool main_ = false;
    bool launcher_ = false;
    std::wstring activity_;
    std::wstring declared_activity_;
    std::map<std::wstring, std::uint32_t, std::less<>> activity_themes_;
    std::uint32_t activity_theme_ = 0;
    bool is_alias_ = false;
    bool provider_enabled_ = true;
    std::wstring provider_name_;
    std::vector<std::wstring> extensions_;
};

void ParseBinary(Bytes bytes, const std::map<std::uint32_t, std::wstring>& resources, Manifest& manifest) {
    const auto root = ReadChunk(bytes);
    auto nodes = root.bytes.subspan(root.header);
    std::optional<Strings> strings;
    while (!nodes.empty()) {
        const auto chunk = ReadChunk(nodes);
        if (chunk.type == 1) {
            strings.emplace(chunk);
        } else if (strings && (chunk.type == 0x102 || chunk.type == 0x103)) {
            const auto node = chunk.bytes.subspan(chunk.header);
            const auto name = strings->Get(Number(node, 4, 4));
            if (chunk.type == 0x103) {
                manifest.End(name);
                continue;
            }
            const size_t offset = Number(node, 8, 2);
            const size_t width = Number(node, 10, 2);
            const auto count = Number(node, 12, 2);
            if (width < 20 || offset > node.size() || count > (node.size() - offset) / width)
                throw std::runtime_error("Invalid Android manifest attributes");
            Attributes attributes;
            for (size_t index = 0; index < count; ++index) {
                const auto attr = node.subspan(offset + index * width, width);
                const auto key = strings->Get(Number(attr, 4, 4));
                const auto raw = Number(attr, 8, 4);
                const auto kind = Number(attr, 15, 1);
                const auto data = Number(attr, 16, 4);
                std::wstring value;
                if (kind == 1) {
                    if (const auto found = resources.find(data); found != resources.end())
                        value = found->second;
                    wchar_t reference[12]{};
                    swprintf_s(reference, L"@0x%08x", data);
                    if (value.empty())
                        value = reference;
                    if (key == L"icon" || key == L"roundIcon" || key == L"theme")
                        attributes.emplace(key + L"$id", reference);
                } else if (kind >= 0x1c && kind <= 0x1f) {
                    wchar_t color[10]{};
                    swprintf_s(color, L"#%08x", data);
                    value = color;
                } else if (raw != UINT32_MAX || kind == 3) {
                    value = strings->Get(raw != UINT32_MAX ? raw : data);
                } else if (kind == 4) {
                    value = std::to_wstring(std::bit_cast<float>(data));
                } else if (kind == 16 || kind == 17) {
                    value = std::to_wstring(data);
                }
                attributes.emplace(key, std::move(value));
            }
            manifest.Start(name, attributes);
        }
    }
}

void ParseXml(Bytes bytes, Manifest& manifest) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IStream> input;
    input.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(bytes.data()), static_cast<UINT>(bytes.size())));
    ComPtr<IXmlReader> reader;
    if (!input || FAILED(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(reader.GetAddressOf()), nullptr)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetInput(input.Get())))
        return;
    XmlNodeType type{};
    while (reader->Read(&type) == S_OK) {
        if (type != XmlNodeType_Element && type != XmlNodeType_EndElement)
            continue;
        const wchar_t* value = nullptr;
        if (FAILED(reader->GetLocalName(&value, nullptr)))
            continue;
        const std::wstring name(value);
        if (type == XmlNodeType_EndElement) {
            manifest.End(name);
            continue;
        }
        const bool empty = reader->IsEmptyElement() != FALSE;
        Attributes attributes;
        for (auto status = reader->MoveToFirstAttribute(); status == S_OK; status = reader->MoveToNextAttribute()) {
            const wchar_t* field = nullptr;
            if (SUCCEEDED(reader->GetLocalName(&field, nullptr)) && SUCCEEDED(reader->GetValue(&value, nullptr)))
                attributes.emplace(field, value);
        }
        reader->MoveToElement();
        manifest.Start(name, attributes);
        if (empty)
            manifest.End(name);
    }
}

std::uint64_t Varint(Bytes& bytes) {
    std::uint64_t value = 0;
    for (unsigned shift = 0; shift < 64 && !bytes.empty(); shift += 7) {
        const auto byte = static_cast<unsigned char>(bytes.front());
        bytes = bytes.subspan(1);
        value |= std::uint64_t(byte & 0x7f) << shift;
        if (!(byte & 0x80))
            return value;
    }
    throw std::runtime_error("Invalid Android protobuf integer");
}

template<class F, class N>
void WalkFields(Bytes bytes, F field, N number) {
    while (!bytes.empty()) {
        const auto tag = Varint(bytes);
        size_t size = 0;
        switch (tag & 7) {
        case 0: number(tag >> 3, Varint(bytes)); continue;
        case 1: size = 8; break;
        case 2: {
            const auto length = Varint(bytes);
            if (length > bytes.size())
                throw std::runtime_error("Truncated Android protobuf field");
            size = static_cast<size_t>(length);
            break;
        }
        case 5: size = 4; break;
        default: throw std::runtime_error("Invalid Android protobuf field");
        }
        if (size > bytes.size())
            throw std::runtime_error("Truncated Android protobuf field");
        if ((tag & 7) == 2)
            field(tag >> 3, bytes.first(size));
        bytes = bytes.subspan(size);
    }
}

template<class F>
void Fields(Bytes bytes, F field) {
    WalkFields(bytes, field, [](std::uint64_t, std::uint64_t) {});
}

std::vector<Bytes> Messages(Bytes bytes, unsigned wanted) {
    std::vector<Bytes> result;
    Fields(bytes, [&](std::uint64_t id, Bytes value) {
        if (id == wanted)
            result.push_back(value);
    });
    return result;
}

Bytes Message(Bytes bytes, unsigned wanted) {
    Bytes result;
    Fields(bytes, [&](std::uint64_t id, Bytes value) {
        if (id == wanted)
            result = value;
    });
    return result;
}

std::uint32_t NumericField(Bytes bytes, unsigned wanted) {
    std::uint32_t result = 0;
    WalkFields(bytes, [](std::uint64_t, Bytes) {}, [&](std::uint64_t id, std::uint64_t value) {
        if (id == wanted)
            result = static_cast<std::uint32_t>(value);
    });
    return result;
}

std::wstring String(Bytes bytes) {
    return bytes.empty() ? std::wstring{} : utf16(std::string_view(bytes.data(), bytes.size()));
}

std::wstring ProtoItem(Bytes item, const std::map<std::uint32_t, std::wstring>& resources) {
    if (const auto ref = Message(item, 1); !ref.empty()) {
        if (const auto found = resources.find(NumericField(ref, 2)); found != resources.end())
            return found->second;
    }
    for (const unsigned kind : {2U, 3U, 4U, 5U}) {
        if (const auto value = Message(Message(item, kind), 1); !value.empty())
            return String(value);
    }
    if (const auto primitive = Message(item, 7); !primitive.empty()) {
        const auto decimal = NumericField(primitive, 6);
        const auto hex = NumericField(primitive, 7);
        if (decimal || hex)
            return std::to_wstring(decimal ? decimal : hex);
    }
    return {};
}

void ParseProto(Bytes bytes, Manifest& manifest,
                const std::map<std::uint32_t, std::wstring>& resources, unsigned depth) {
    if (depth > 128)
        throw std::runtime_error("Android manifest is nested too deeply");
    Fields(bytes, [&](std::uint64_t type, Bytes element) {
        if (type != 1)
            return;
        std::wstring name;
        Attributes attributes;
        std::vector<Bytes> children;
        Fields(element, [&](std::uint64_t id, Bytes value) {
            if (id == 3)
                name = String(value);
            if (id == 4) {
                std::wstring key;
                std::wstring text;
                Fields(value, [&](std::uint64_t attr, Bytes raw) {
                    if (attr == 2) key = String(raw);
                    if (attr == 3) text = String(raw);
                });
                if (auto compiled = ProtoItem(Message(value, 6), resources); !compiled.empty())
                    text = std::move(compiled);
                attributes.emplace(std::move(key), std::move(text));
            }
            if (id == 5)
                children.push_back(value);
        });
        manifest.Start(name, attributes);
        for (const auto child : children)
            ParseProto(child, manifest, resources, depth + 1);
        manifest.End(name);
    });
}

} // namespace

AndroidManifest ReadAndroidManifest(Bytes bytes, bool protobuf,
                                   const std::map<std::uint32_t, std::wstring>& resources) {
    Manifest manifest;
    if (!bytes.empty()) {
        if (protobuf)
            ParseProto(bytes, manifest, resources, 0);
        else if (bytes.size() >= 8 && Number(bytes, 0, 2) == 3)
            ParseBinary(bytes, resources, manifest);
        else
            ParseXml(bytes, manifest);
    }
    return std::move(manifest.result);
}

std::map<std::uint32_t, std::wstring> ReadAndroidProtoResources(Bytes bytes) {
    std::map<std::uint32_t, std::wstring> resources;
    for (const auto package : Messages(bytes, 2)) {
        const auto package_id = NumericField(Message(package, 1), 1);
        for (const auto type : Messages(package, 3)) {
            const auto type_id = NumericField(Message(type, 1), 1);
            for (const auto entry : Messages(type, 3)) {
                const auto entry_id = NumericField(Message(entry, 1), 1);
                const auto id = (package_id << 24) | (type_id << 16) | entry_id;
                for (const auto option : Messages(entry, 6)) {
                    auto value = ProtoItem(Message(Message(option, 2), 4), resources);
                    if (value.empty())
                        continue;
                    if (Message(option, 1).empty()) {
                        resources.insert_or_assign(id, std::move(value));
                        break;
                    }
                    resources.try_emplace(id, std::move(value));
                }
            }
        }
    }
    return resources;
}

std::map<std::uint32_t, std::wstring> ReadAndroidResources(Bytes bytes) {
    std::map<std::uint32_t, std::wstring> resources;
    if (bytes.empty())
        return resources;
    const auto table = ReadChunk(bytes);
    if (table.type != 2)
        return resources;
    auto chunks = table.bytes.subspan(table.header);
    std::optional<Strings> strings;
    std::map<std::uint32_t, unsigned> priorities;
    while (!chunks.empty()) {
        const auto chunk = ReadChunk(chunks);
        if (chunk.type == 1 && !strings) {
            strings.emplace(chunk);
            continue;
        }
        if (chunk.type != 0x200 || !strings)
            continue;
        const auto package = Number(chunk.bytes, 8, 4);
        const auto type_offset = chunk.header >= 288 ? Number(chunk.bytes, 284, 4) : 0;
        auto types = chunk.bytes.subspan(chunk.header);
        while (!types.empty()) {
            const auto type = ReadChunk(types);
            if (type.type != 0x201 || type.header < 36)
                continue;
            const auto id = Number(type.bytes, 8, 1) + type_offset;
            const auto flags = Number(type.bytes, 9, 1);
            const auto count = Number(type.bytes, 12, 4);
            const auto entries = Number(type.bytes, 16, 4);
            const auto width = flags & 2 ? 2U : 4U;
            if (entries < type.header || entries > type.bytes.size() || count > (entries - type.header) / width)
                continue;
            const auto locale = Number(type.bytes, 28, 4);
            const auto density = Number(type.bytes, 34, 2);
            const unsigned rank = (locale ? 0U : 65536U) + (density <= 640 ? density : 0);
            for (std::uint32_t index = 0; index < count; ++index) {
                const auto offset = Number(type.bytes, type.header + size_t(index) * width, width);
                const auto entry_id = flags & 1 ? offset & 0xffff : index;
                const auto relative = flags & 1 ? (offset >> 16) * 4 : flags & 2 ? offset * 4 : offset;
                if (offset == (width == 2 ? UINT16_MAX : UINT32_MAX) || relative > type.bytes.size() - entries)
                    continue;
                const auto entry = type.bytes.subspan(entries + relative);
                if (entry.size() < 8)
                    continue;
                const auto entry_flags = Number(entry, 2, 2);
                const auto key = (package << 24) | (id << 16) | entry_id;
                if (priorities.contains(key) && priorities.at(key) >= rank)
                    continue;
                std::uint32_t kind{};
                std::uint32_t data{};
                if (entry_flags & 8) {
                    kind = entry_flags >> 8;
                    data = Number(entry, 4, 4);
                } else {
                    const auto start = Number(entry, 0, 2);
                    if ((entry_flags & 1) || start > entry.size() || entry.size() - start < 8)
                        continue;
                    kind = Number(entry, start + 3, 1);
                    data = Number(entry, start + 4, 4);
                }
                if (kind == 3 || (kind >= 0x1c && kind <= 0x1f)) {
                    std::wstring value;
                    if (kind == 3) {
                        value = strings->Get(data);
                    } else {
                        wchar_t color[10]{};
                        swprintf_s(color, L"#%08x", data);
                        value = color;
                    }
                    resources.insert_or_assign(key, std::move(value));
                    priorities.insert_or_assign(key, rank);
                }
            }
        }
    }
    return resources;
}

} // namespace winand::cli
