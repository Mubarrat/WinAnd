#if defined(_WIN32)
    #if defined(__clang__) || defined(__GNUC__)
        #define BIONIC_CALL __attribute__((sysv_abi))
    #else
        #error "libbionic-win requires clang-cl or GCC for __attribute__((sysv_abi))"
    #endif

    #if defined(LIBBIONIC_WIN_BUILDING_DLL)
        #define BIONIC_API __declspec(dllexport) BIONIC_CALL
        #define BIONIC_MS_ABI_API __declspec(dllexport) __attribute__((ms_abi))
    #else
        #define BIONIC_API __declspec(dllimport) BIONIC_CALL
        #define BIONIC_MS_ABI_API __declspec(dllimport) __attribute__((ms_abi))
    #endif
#else
    #define BIONIC_CALL
    #define BIONIC_API
    #define BIONIC_MS_ABI_API
#endif
