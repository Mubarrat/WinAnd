#pragma once

#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int android_get_device_api_level(void);
BIONIC_API int android_get_application_target_sdk_version(void);

#ifdef __cplusplus
}
#endif
