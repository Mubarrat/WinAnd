#include "winand/stats_stubs.h"

// These virtual libraries discard telemetry. The token carries no per-event state.
struct AStatsEvent {};

AStatsEvent* AStatsEvent_obtain() {
    static AStatsEvent token;
    return &token;
}

void AStatsEvent_release(AStatsEvent*) {}
void AStatsEvent_setAtomId(AStatsEvent*, uint32_t) {}
void AStatsEvent_writeBool(AStatsEvent*, bool) {}
void AStatsEvent_writeFloat(AStatsEvent*, float) {}
void AStatsEvent_writeInt32(AStatsEvent*, int32_t) {}
void AStatsEvent_writeInt64(AStatsEvent*, int64_t) {}
void AStatsEvent_writeString(AStatsEvent*, const char*) {}
void AStatsEvent_addBoolAnnotation(AStatsEvent*, uint8_t, bool) {}
void AStatsEvent_build(AStatsEvent*) {}
int AStatsEvent_write(AStatsEvent*) { return 0; }
void AStatsEventList_addStatsEvent(AStatsEventList*, AStatsEvent*) {}
void AStatsManager_setPullAtomCallback(int32_t, AStatsManager_PullAtomMetadata*,
                                     AStatsManager_PullAtomCallback, void*) {}

int write_buffer_to_statsd(void* log_msg, size_t size) {
    (void)log_msg;
    (void)size;
    return 0; // >= 0 indicates success (bytes written); telemetry discarded
}
