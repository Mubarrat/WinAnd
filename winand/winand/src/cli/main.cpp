#include <crtdbg.h>

#include "cli/commands/root.h"

int wmain(int argc, wchar_t** argv) {
	_set_error_mode(_OUT_TO_STDERR);
	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
	_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);
#endif
	return winand::cli::RunWide<
		winand::commands::schema::Root,
		winand::commands::schema::Registry>(argc, argv);
}
