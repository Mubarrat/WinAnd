#if defined(_M_IX86)
	#define WIN32_SYM(name, bytes) asm("_" #name "@" #bytes)
#elif defined(__clang__) || defined(__GNUC__)
	#define WIN32_SYM(name, bytes) asm(#name)
#else
	#define WIN32_SYM(name, bytes)
#endif

class WndProbe
{
public:
	__declspec(dllimport) int __stdcall Show(int command) noexcept WIN32_SYM(ShowWindow, 8);
};

int invoke(WndProbe* window) noexcept
{
	return window->Show(5);
}
