#include "winand/binder/services/job_scheduler.hpp"

namespace winand::ipc::binder {

void BuiltinJobScheduler::Handle(CancelJob, std::u16string_view name_space, int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
}

void BuiltinJobScheduler::Handle(CancelAllJobs) {}

void BuiltinJobScheduler::Handle(CancelAllJobsInNamespace,
                                 std::u16string_view name_space) {
    static_cast<void>(name_space);
}

EmptyBinderMap BuiltinJobScheduler::Handle(GetAllPendingJobs) {
    return {};
}

EmptyParceledListSlice BuiltinJobScheduler::Handle(
    GetAllPendingJobsInNamespace, std::u16string_view name_space) {
    static_cast<void>(name_space);
    return {};
}

NullObj BuiltinJobScheduler::Handle(GetPendingJob, std::u16string_view name_space,
                                    int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
    return {};
}

int32_t BuiltinJobScheduler::Handle(GetPendingJobReason, std::u16string_view name_space,
                                    int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
    return 0; // JOB_PENDING_REASON_UNDEFINED.
}

std::vector<int32_t> BuiltinJobScheduler::Handle(GetPendingJobReasons,
                                                 std::u16string_view name_space,
                                                 int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
    return {0}; // The only available reason is JOB_PENDING_REASON_UNDEFINED.
}

EmptyBinderList BuiltinJobScheduler::Handle(GetPendingJobReasonsHistory,
                                             std::u16string_view name_space,
                                             int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
    return {};
}

EmptyBinderMap BuiltinJobScheduler::Handle(GetPendingJobReasonStats,
                                            std::u16string_view name_space,
                                            int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
    return {};
}

bool BuiltinJobScheduler::Handle(CanRunUserInitiatedJobs,
                                 std::u16string_view package_name) {
    static_cast<void>(package_name);
    return false;
}

bool BuiltinJobScheduler::Handle(HasRunUserInitiatedJobsPermission,
                                 std::u16string_view package_name, int32_t user_id) {
    static_cast<void>(package_name);
    static_cast<void>(user_id);
    return false;
}

EmptyBinderList BuiltinJobScheduler::Handle(GetStartedJobs) {
    return {};
}

EmptyParceledListSlice BuiltinJobScheduler::Handle(GetAllJobSnapshots) {
    return {};
}

void BuiltinJobScheduler::Handle(NotePendingUserRequestedAppStop,
                                 std::u16string_view package_name, int32_t user_id,
                                 std::u16string_view debug_reason) {
    static_cast<void>(package_name);
    static_cast<void>(user_id);
    static_cast<void>(debug_reason);
}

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
    case 18: // registerUserVisibleJobObserver
    case 19: // unregisterUserVisibleJobObserver
        return true;
    default:
        return false;
    }
}

} // namespace winand::ipc::binder
