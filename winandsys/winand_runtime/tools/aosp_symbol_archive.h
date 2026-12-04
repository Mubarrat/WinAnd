#pragma once

#include <string_view>
#include <vector>

std::vector<char> FetchAospSymbolElf(std::wstring_view viewer_url, std::string_view library_path);
