#include "libc/iconv.h"

#include <cstring>
#include <new>
#include <string_view>
#include "libc/errno.h"

struct bionic_iconv {
    bool input_ascii;
    bool output_ascii;
};

namespace {

int Encoding(const char* name) {
    const std::string_view value = name ? name : "";
    if (value == "UTF-8" || value == "UTF8" || value == "utf-8" || value == "utf8") return 1;
    if (value == "ASCII" || value == "US-ASCII" || value == "ANSI_X3.4-1968") return 0;
    return -1;
}

size_t Failure(int error) {
    errno = error;
    return static_cast<size_t>(-1);
}

} // namespace

bionic_iconv_t iconv_open(const char* to, const char* from) {
    const int input = Encoding(from);
    const int output = Encoding(to);
    if (input < 0 || output < 0) {
        errno = 22;
        return reinterpret_cast<bionic_iconv_t>(-1);
    }
    auto* converter = new (std::nothrow) bionic_iconv{input == 0, output == 0};
    if (converter) return converter;
    errno = 12;
    return reinterpret_cast<bionic_iconv_t>(-1);
}

size_t iconv(bionic_iconv_t converter, char** input, size_t* input_left,
             char** output, size_t* output_left) {
    if (!converter || converter == reinterpret_cast<bionic_iconv_t>(-1)) return Failure(9);
    if (!input || !*input) return 0;
    if (!input_left || !output || !*output || !output_left) return Failure(22);

    while (*input_left) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(*input);
        const unsigned lead = bytes[0];
        size_t length = 1;
        if (lead >= 0x80) {
            if (converter->input_ascii || converter->output_ascii || lead < 0xc2 || lead > 0xf4)
                return Failure(84);
            length = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
            for (size_t i = 1; i < length; ++i) {
                if (i >= *input_left) return Failure(22);
                const auto byte = bytes[i];
                if (byte < 0x80 || byte > 0xbf || (i == 1 &&
                    ((lead == 0xe0 && byte < 0xa0) || (lead == 0xed && byte >= 0xa0) ||
                     (lead == 0xf0 && byte < 0x90) || (lead == 0xf4 && byte >= 0x90))))
                    return Failure(84);
            }
        }
        if (*output_left < length) return Failure(7);
        std::memmove(*output, *input, length);
        *input += length;
        *input_left -= length;
        *output += length;
        *output_left -= length;
    }
    return 0;
}

int iconv_close(bionic_iconv_t converter) {
    if (!converter || converter == reinterpret_cast<bionic_iconv_t>(-1)) {
        errno = 9;
        return -1;
    }
    delete converter;
    return 0;
}
