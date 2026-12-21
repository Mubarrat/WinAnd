#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "dwmapi.lib")

namespace cw32
{
	struct MARGINS { INT left, right, top, bottom; };

	class Dwm : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(HRESULT, DwmIsCompositionEnabled, DwmIsCompositionEnabled, 4, (BOOL* enabled))
		DECLARE_STATIC_METHOD(HRESULT, DwmFlush, DwmFlush, 0, ())
		DECLARE_STATIC_METHOD(HRESULT, DwmGetColorizationColor, DwmGetColorizationColor, 8, (DWORD* color, BOOL* opaqueBlend))
	};

	DECLARE_HANDLE_WRAPPER(Thumbnail,
		DECLARE_METHOD(HRESULT, DwmUnregisterThumbnail, DwmUnregisterThumbnail, 4, ())
		DECLARE_METHOD(HRESULT, DwmUpdateThumbnailProperties, DwmUpdateThumbnailProperties, 8, (const void* properties))
		DECLARE_METHOD(HRESULT, DwmQueryThumbnailSourceSize, DwmQueryThumbnailSourceSize, 8, (SIZE* size))
	)
}
