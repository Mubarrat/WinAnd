# Licensing and third-party notices

WinAnd contains material under multiple licenses. The notices accompanying each component identify the terms that apply to that material. The repository root lists known sources of terms for bundled and downloaded components.

## Original WinAnd code

Original WinAnd code is licensed under the MIT License below. Third-party material remains subject to its applicable license and notices.

### MIT License

Copyright (c) WinAnd contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

## Bundled components

| Component | License | Copyright and license notice |
| --- | --- | --- |
| CLI11 bundled header | BSD 3-Clause | [CLI11.hpp](winand/winand/include/CLI11.hpp) |
| Imported `memmem` implementation | MIT | [memmem.c](winandsys/libbionic-win/src/libc/string/memmem.c) |
| AOSP Bionic's OpenBSD-derived `gdtoa` conversion sources and Android NaN constants | See per-file notices, including Apache-2.0 for the Android NaN constants | [gdtoa sources](winandsys/libbionic-win/src/libc/stdlib/gdtoa) |

Keep the applicable copyright, permission, disclaimer, and attribution notices with any redistribution as required by the corresponding license. Check notices in the source files and vendored components before redistributing a build.

## Downloaded artifacts and user packages

Optional Android SDK system images, extraction tools, and other build-time downloads are governed by their upstream terms. Local staging or availability through CMake does not grant redistribution rights. WinAnd does not redistribute proprietary Google or third-party application binaries.

Building a Windows executable from an Android package preserves the input package bytes. The output includes that package and remains subject to the package owner's terms.

Send copyright, trademark, or licensing questions to [contact@mubarrat.com](mailto:contact@mubarrat.com).
