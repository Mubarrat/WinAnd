#include "winand/binder/services/job_scheduler.hpp"

namespace winand::ipc::binder {

bool BuiltinJobScheduler::HandleRaw(uint32_t code, ParcelReader& reader,
                                    ParcelWriter& writer) {
    static_cast<void>(reader);
    writer.WriteU32(0); // AIDL no-exception marker.
    switch (code) {
    case 1: // schedule
    case 2: // enqueue
    case 3: // scheduleAsPackage
        writer.WriteU32(0); // RESULT_FAILURE: jobs are not accepted yet.
        return true;
    case 4: // cancel
    case 5: // cancelAll
    case 6: // cancelAllInNamespace
    case 18: // registerUserVisibleJobObserver
    case 19: // unregisterUserVisibleJobObserver
    case 20: // notePendingUserRequestedAppStop
        return true;
    case 7: // getAllPendingJobs: empty Map
    case 13: // getPendingJobReasonStats: empty Map
    case 12: // getPendingJobReasonsHistory: empty List
    case 16: // getStartedJobs: empty List
        writer.WriteU32(0);
        return true;
    case 8: // getAllPendingJobsInNamespace: empty ParceledListSlice
    case 17: // getAllJobSnapshots: empty ParceledListSlice
        writer.WriteU32(1); // Parcelable present.
        writer.WriteU32(0); // Empty list.
        return true;
    case 9: // getPendingJob: null JobInfo
    case 14: // canRunUserInitiatedJobs: false
    case 15: // hasRunUserInitiatedJobsPermission: false
    case 10: // getPendingJobReason: undefined
        writer.WriteU32(0);
        return true;
    case 11: // getPendingJobReasons: one undefined reason
        writer.WriteU32(1);
        writer.WriteU32(0);
        return true;
    default:
        return false;
    }
}

} // namespace winand::ipc::binder
