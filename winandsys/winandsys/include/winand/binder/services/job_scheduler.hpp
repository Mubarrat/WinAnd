#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace winand::ipc::binder {

struct EmptyBinderMap {
    void WriteTo(ParcelWriter& writer) const { writer.WriteU32(0); }
};

struct EmptyBinderList {
    void WriteTo(ParcelWriter& writer) const { writer.WriteU32(0); }
};

struct EmptyParceledListSlice {
    void WriteTo(ParcelWriter& writer) const {
        writer.WriteU32(1); // Non-null Parcelable.
        writer.WriteU32(0); // Empty list.
    }
};

class BuiltinJobScheduler final
    : public AidlService<BuiltinJobScheduler, "android.app.job.IJobScheduler"> {
public:
    static void CancelJob(std::u16string_view name_space, int32_t job_id);
    static void CancelAllJobs();
    static void CancelAllJobsInNamespace(std::u16string_view name_space);
    static EmptyBinderMap GetAllPendingJobs();
    static EmptyParceledListSlice GetAllPendingJobsInNamespace(
        std::u16string_view name_space);
    static NullObj GetPendingJob(std::u16string_view name_space, int32_t job_id);
    static int32_t GetPendingJobReason(std::u16string_view name_space, int32_t job_id);
    static std::vector<int32_t> GetPendingJobReasons(
        std::u16string_view name_space, int32_t job_id);
    static EmptyBinderList GetPendingJobReasonsHistory(
        std::u16string_view name_space, int32_t job_id);
    static EmptyBinderMap GetPendingJobReasonStats(
        std::u16string_view name_space, int32_t job_id);
    static bool CanRunUserInitiatedJobs(std::u16string_view package_name);
    static bool HasRunUserInitiatedJobsPermission(
        std::u16string_view package_name, int32_t user_id);
    static EmptyBinderList GetStartedJobs();
    static EmptyParceledListSlice GetAllJobSnapshots();
    static void NotePendingUserRequestedAppStop(
        std::u16string_view package_name, int32_t user_id,
        std::u16string_view debug_reason);

    static constexpr auto methods = std::tuple<
        method<4, &BuiltinJobScheduler::CancelJob>,
        method<5, &BuiltinJobScheduler::CancelAllJobs>,
        method<6, &BuiltinJobScheduler::CancelAllJobsInNamespace>,
        method<7, &BuiltinJobScheduler::GetAllPendingJobs>,
        method<8, &BuiltinJobScheduler::GetAllPendingJobsInNamespace>,
        method<9, &BuiltinJobScheduler::GetPendingJob>,
        method<10, &BuiltinJobScheduler::GetPendingJobReason>,
        method<11, &BuiltinJobScheduler::GetPendingJobReasons>,
        method<12, &BuiltinJobScheduler::GetPendingJobReasonsHistory>,
        method<13, &BuiltinJobScheduler::GetPendingJobReasonStats>,
        method<14, &BuiltinJobScheduler::CanRunUserInitiatedJobs>,
        method<15, &BuiltinJobScheduler::HasRunUserInitiatedJobsPermission>,
        method<16, &BuiltinJobScheduler::GetStartedJobs>,
        method<17, &BuiltinJobScheduler::GetAllJobSnapshots>,
        method<20, &BuiltinJobScheduler::NotePendingUserRequestedAppStop>>{};

    static bool ScheduleJob(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool SetUserVisibleJobObserver(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);

    static constexpr auto raw_methods = std::tuple<
        raw_method<1, &BuiltinJobScheduler::ScheduleJob>,
        raw_method<2, &BuiltinJobScheduler::ScheduleJob>,
        raw_method<3, &BuiltinJobScheduler::ScheduleJob>,
        raw_method<18, &BuiltinJobScheduler::SetUserVisibleJobObserver>,
        raw_method<19, &BuiltinJobScheduler::SetUserVisibleJobObserver>>{};
};

} // namespace winand::ipc::binder
