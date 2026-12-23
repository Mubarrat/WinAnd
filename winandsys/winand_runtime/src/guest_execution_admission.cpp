#include "guest_execution_admission.h"

#include "prepared_syscall_plan.h"
#include "prepared_tls_plan.h"
#include "elf_bundle.h"
#include "winand/guest_syscall_instruction.h"

#include <algorithm>
#include <stdexcept>

namespace winand::runtime {

winand::elf::GuestExecutionAdmission GuestExecutionAdmissionFactory::Create(
    std::span<const char> tls_plan,
    std::span<const char> syscall_plan,
    std::span<const char> original,
    std::optional<std::span<const char>> translated_syscall_image,
    std::span<const char> executable,
    bool fips_translation_verified) {
    auto tls = TryParsePackedTlsPlan(tls_plan, original, translated_syscall_image);
    if (!tls.IsValid() || !tls.validation.IsExecutionAdmissible()) {
        throw std::runtime_error(tls.diagnostic.empty()
            ? "Guest ELF lacks source-bound WATLS007 executable-coverage admission"
            : tls.diagnostic);
    }

    auto syscalls = ParsePreparedSyscallPlan(
        syscall_plan, original, translated_syscall_image, tls.plan->syscall_sites);
    if (!syscalls.executable_coverage_verified) {
        throw std::runtime_error("Guest ELF lacks verified syscall/system-transition coverage");
    }
    ValidatePreparedSyscallRecords(original, syscalls.sites, syscalls.fused_sites);

    const auto source_digest = winand::elf::BundleSha256(original);
    if (tls.validation.source_sha256 != source_digest ||
        syscalls.source_sha256 != source_digest) {
        throw std::runtime_error("Guest execution admission plans do not share the original ELF identity");
    }
    if (!fips_translation_verified) {
        const bool is_original = executable.size() == original.size() &&
            std::equal(executable.begin(), executable.end(), original.begin());
        const bool is_verified_translation = translated_syscall_image &&
            executable.size() == translated_syscall_image->size() &&
            std::equal(executable.begin(), executable.end(), translated_syscall_image->begin());
        if (!is_original && !is_verified_translation) {
            throw std::runtime_error(
                "Mapped ELF bytes are neither the admitted source nor its verified syscall artifact");
        }
    }

    winand::elf::GuestExecutionAdmission admission;
    admission.policy_version_ = kGuestExecutionAdmissionPolicyVersion;
    admission.tls_format_version_ = tls.validation.format_version;
    admission.syscall_plan_version_ = winand::guest::kPreparedSyscallPlanVersion;
    admission.coverage_flags_ = kGuestExecutionCoverageVerified;
    admission.source_sha256_ = source_digest;
    admission.executable_sha256_ = winand::elf::BundleSha256(executable);
    admission.tls_payload_sha256_ = tls.validation.payload_sha256;
    admission.tls_plan_sha256_ = winand::elf::BundleSha256(tls_plan);
    admission.syscall_plan_sha256_ = winand::elf::BundleSha256(syscall_plan);
    return admission;
}

} // namespace winand::runtime
