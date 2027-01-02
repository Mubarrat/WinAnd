#pragma once

// Keep this adapter narrow: include only the cw32 facades used by the native
// host. Graphics and specialized pointer/IME APIs remain direct SDK boundaries.
#include <handles.h>
#include <com.h>
#include <cw32/wnd.h>
#include <cw32/wnd_impl.h>
#include <kernel32/system.h>
#include <ole32/com.h>
#include <shell32/shell.h>
#include <user32/input.h>
#include <user32/cursor.h>
#include <version/version.h>
#include <winmm/multimedia.h>
