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

struct CancelJob : AidlMethod<
    "android.app.job.IJobScheduler", 4, void, std::u16string_view, int32_t> {};
struct CancelAllJobs : AidlMethod<
    "android.app.job.IJobScheduler", 5, void> {};
struct CancelAllJobsInNamespace : AidlMethod<
    "android.app.job.IJobScheduler", 6, void, std::u16string_view> {};
struct GetAllPendingJobs : AidlMethod<
    "android.app.job.IJobScheduler", 7, EmptyBinderMap> {};
struct GetAllPendingJobsInNamespace : AidlMethod<
    "android.app.job.IJobScheduler", 8, EmptyParceledListSlice,
    std::u16string_view> {};
struct GetPendingJob : AidlMethod<
    "android.app.job.IJobScheduler", 9, NullObj, std::u16string_view, int32_t> {};
struct GetPendingJobReason : AidlMethod<
    "android.app.job.IJobScheduler", 10, int32_t, std::u16string_view, int32_t> {};
struct GetPendingJobReasons : AidlMethod<
    "android.app.job.IJobScheduler", 11, std::vector<int32_t>, std::u16string_view, int32_t> {};
struct GetPendingJobReasonsHistory : AidlMethod<
    "android.app.job.IJobScheduler", 12, EmptyBinderList,
    std::u16string_view, int32_t> {};
struct GetPendingJobReasonStats : AidlMethod<
    "android.app.job.IJobScheduler", 13, EmptyBinderMap,
    std::u16string_view, int32_t> {};
struct CanRunUserInitiatedJobs : AidlMethod<
    "android.app.job.IJobScheduler", 14, bool, std::u16string_view> {};
struct HasRunUserInitiatedJobsPermission : AidlMethod<
    "android.app.job.IJobScheduler", 15, bool, std::u16string_view, int32_t> {};
struct GetStartedJobs : AidlMethod<
    "android.app.job.IJobScheduler", 16, EmptyBinderList> {};
struct GetAllJobSnapshots : AidlMethod<
    "android.app.job.IJobScheduler", 17, EmptyParceledListSlice> {};
struct NotePendingUserRequestedAppStop : AidlMethod<
    "android.app.job.IJobScheduler", 20, void,
    std::u16string_view, int32_t, std::u16string_view> {};

class BuiltinJobScheduler final : public AidlService<
    BuiltinJobScheduler,
    "android.app.job.IJobScheduler",
    CancelJob,
    CancelAllJobs,
    CancelAllJobsInNamespace,
    GetAllPendingJobs,
    GetAllPendingJobsInNamespace,
    GetPendingJob,
    GetPendingJobReason,
    GetPendingJobReasons,
    GetPendingJobReasonsHistory,
    GetPendingJobReasonStats,
    CanRunUserInitiatedJobs,
    HasRunUserInitiatedJobsPermission,
    GetStartedJobs,
    GetAllJobSnapshots,
    NotePendingUserRequestedAppStop> {
public:
    static void Handle(CancelJob, std::u16string_view name_space, int32_t job_id);
    static void Handle(CancelAllJobs);
    static void Handle(CancelAllJobsInNamespace, std::u16string_view name_space);
    static EmptyBinderMap Handle(GetAllPendingJobs);
    static EmptyParceledListSlice Handle(GetAllPendingJobsInNamespace,
                                         std::u16string_view name_space);
    static NullObj Handle(GetPendingJob, std::u16string_view name_space, int32_t job_id);
    static int32_t Handle(GetPendingJobReason, std::u16string_view name_space,
                          int32_t job_id);
    static std::vector<int32_t> Handle(GetPendingJobReasons,
                                       std::u16string_view name_space, int32_t job_id);
    static EmptyBinderList Handle(GetPendingJobReasonsHistory,
                                  std::u16string_view name_space, int32_t job_id);
    static EmptyBinderMap Handle(GetPendingJobReasonStats,
                                 std::u16string_view name_space, int32_t job_id);
    static bool Handle(CanRunUserInitiatedJobs, std::u16string_view package_name);
    static bool Handle(HasRunUserInitiatedJobsPermission,
                       std::u16string_view package_name, int32_t user_id);
    static EmptyBinderList Handle(GetStartedJobs);
    static EmptyParceledListSlice Handle(GetAllJobSnapshots);
    static void Handle(NotePendingUserRequestedAppStop, std::u16string_view package_name,
                       int32_t user_id, std::u16string_view debug_reason);
    static bool HandleRaw(uint32_t code, ParcelReader& reader, ParcelWriter& writer);
};

} // namespace winand::ipc::binder
