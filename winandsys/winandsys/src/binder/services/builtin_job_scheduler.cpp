#include "winand/binder/services/job_scheduler.hpp"

namespace winand::ipc::binder {

void BuiltinJobScheduler::CancelJob(std::u16string_view name_space, int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
}

void BuiltinJobScheduler::CancelAllJobs() {}

void BuiltinJobScheduler::CancelAllJobsInNamespace(std::u16string_view name_space) {
    static_cast<void>(name_space);
}

EmptyBinderMap BuiltinJobScheduler::GetAllPendingJobs() {
    return {};
}

EmptyParceledListSlice BuiltinJobScheduler::GetAllPendingJobsInNamespace(
    std::u16string_view name_space) {
    static_cast<void>(name_space);
    return {};
}

NullObj BuiltinJobScheduler::GetPendingJob(std::u16string_view name_space, int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
    return {};
}

int32_t BuiltinJobScheduler::GetPendingJobReason(std::u16string_view name_space,
                                                 int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
    return 0; // JOB_PENDING_REASON_UNDEFINED.
}

std::vector<int32_t> BuiltinJobScheduler::GetPendingJobReasons(
    std::u16string_view name_space, int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
    return {0}; // The only available reason is JOB_PENDING_REASON_UNDEFINED.
}

EmptyBinderList BuiltinJobScheduler::GetPendingJobReasonsHistory(
    std::u16string_view name_space, int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
    return {};
}

EmptyBinderMap BuiltinJobScheduler::GetPendingJobReasonStats(
    std::u16string_view name_space, int32_t job_id) {
    static_cast<void>(name_space);
    static_cast<void>(job_id);
    return {};
}

bool BuiltinJobScheduler::CanRunUserInitiatedJobs(std::u16string_view package_name) {
    static_cast<void>(package_name);
    return false;
}

bool BuiltinJobScheduler::HasRunUserInitiatedJobsPermission(
    std::u16string_view package_name, int32_t user_id) {
    static_cast<void>(package_name);
    static_cast<void>(user_id);
    return false;
}

EmptyBinderList BuiltinJobScheduler::GetStartedJobs() {
    return {};
}

EmptyParceledListSlice BuiltinJobScheduler::GetAllJobSnapshots() {
    return {};
}

void BuiltinJobScheduler::NotePendingUserRequestedAppStop(
    std::u16string_view package_name, int32_t user_id,
    std::u16string_view debug_reason) {
    static_cast<void>(package_name);
    static_cast<void>(user_id);
    static_cast<void>(debug_reason);
}

bool BuiltinJobScheduler::ScheduleJob(ParcelReader& reader, ParcelWriter& writer,
                                      std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(reader);
    static_cast<void>(binder_offsets);
    writer.WriteU32(0); // AIDL no-exception marker.
    writer.WriteU32(0); // RESULT_FAILURE: jobs are not accepted yet.
    return true;
}

bool BuiltinJobScheduler::SetUserVisibleJobObserver(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(reader);
    static_cast<void>(binder_offsets);
    writer.WriteU32(0); // AIDL no-exception marker.
    return true;
}

} // namespace winand::ipc::binder
