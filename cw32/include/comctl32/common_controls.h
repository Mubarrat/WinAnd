#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "comctl32.lib")

namespace cw32
{
	struct INITCOMMONCONTROLSEX
	{
		DWORD size;
		DWORD classes;
	};

	class CommonControls : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(BOOL, InitCommonControlsEx, InitCommonControlsEx, 4, (const INITCOMMONCONTROLSEX* controls))
	};

	DECLARE_HANDLE_WRAPPER(ImageList,
		DECLARE_METHOD(BOOL, ImageList_Destroy, ImageList_Destroy, 4, ())
		DECLARE_METHOD(INT, ImageList_GetImageCount, ImageList_GetImageCount, 4, ())
		DECLARE_METHOD(BOOL, ImageList_SetImageCount, ImageList_SetImageCount, 8, (UINT count))
	)
}
