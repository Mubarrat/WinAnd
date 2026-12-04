#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AStatsEvent AStatsEvent;
typedef struct AStatsEventList AStatsEventList;
typedef struct AStatsManager_PullAtomMetadata AStatsManager_PullAtomMetadata;
typedef int (BIONIC_CALL *AStatsManager_PullAtomCallback)(int32_t, AStatsEventList*, void*);

BIONIC_API AStatsEvent* AStatsEvent_obtain(void);
BIONIC_API void AStatsEvent_release(AStatsEvent* event);
BIONIC_API void AStatsEvent_setAtomId(AStatsEvent* event, uint32_t atom);
BIONIC_API void AStatsEvent_writeBool(AStatsEvent* event, bool value);
BIONIC_API void AStatsEvent_writeFloat(AStatsEvent* event, float value);
BIONIC_API void AStatsEvent_writeInt32(AStatsEvent* event, int32_t value);
BIONIC_API void AStatsEvent_writeInt64(AStatsEvent* event, int64_t value);
BIONIC_API void AStatsEvent_writeString(AStatsEvent* event, const char* value);
BIONIC_API void AStatsEvent_addBoolAnnotation(AStatsEvent* event, uint8_t id, bool value);
BIONIC_API void AStatsEvent_build(AStatsEvent* event);
BIONIC_API int AStatsEvent_write(AStatsEvent* event);
BIONIC_API void AStatsEventList_addStatsEvent(AStatsEventList* list, AStatsEvent* event);
BIONIC_API void AStatsManager_setPullAtomCallback(int32_t atom,
    AStatsManager_PullAtomMetadata* metadata, AStatsManager_PullAtomCallback callback, void* cookie);

BIONIC_API int write_buffer_to_statsd(void* buffer, size_t size, uint32_t atom_id);

#ifdef __cplusplus
}
#endif
