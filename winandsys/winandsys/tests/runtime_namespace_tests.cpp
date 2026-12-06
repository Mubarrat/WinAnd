#include "winand/runtime_namespace.h"
#include "winand/binder_transport.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

class TemporaryInstallations {
public:
    TemporaryInstallations() {
        wchar_t temp[MAX_PATH]{};
        const DWORD length = GetTempPathW(MAX_PATH, temp);
        if (!length || length >= MAX_PATH) return;
        wchar_t unique[MAX_PATH]{};
        if (!GetTempFileNameW(temp, L"wip", 0, unique)) return;
        if (!DeleteFileW(unique) || !CreateDirectoryW(unique, nullptr)) return;
        root_ = unique;
        first_ = root_ / L"runtime-one";
        second_ = root_ / L"runtime-two";
        if (!CreateDirectoryW(first_.c_str(), nullptr) ||
            !CreateDirectoryW(second_.c_str(), nullptr)) {
            RemoveDirectoryW(first_.c_str());
            RemoveDirectoryW(second_.c_str());
            RemoveDirectoryW(root_.c_str());
            root_.clear();
            first_.clear();
            second_.clear();
        }
    }

    ~TemporaryInstallations() {
        if (!first_.empty()) RemoveDirectoryW(first_.c_str());
        if (!second_.empty()) RemoveDirectoryW(second_.c_str());
        if (!root_.empty()) RemoveDirectoryW(root_.c_str());
    }

    bool valid() const noexcept { return !root_.empty(); }
    const std::filesystem::path& first() const noexcept { return first_; }
    const std::filesystem::path& second() const noexcept { return second_; }

private:
    std::filesystem::path root_;
    std::filesystem::path first_;
    std::filesystem::path second_;
};

bool identity_is_stable_and_installation_scoped() {
    TemporaryInstallations installs;
    if (!installs.valid()) return false;

    const auto first = winand::ipc::ResolveRuntimeIdentity(installs.first());
    const auto first_again = winand::ipc::ResolveRuntimeIdentity(installs.first() / L".");
    const auto second = winand::ipc::ResolveRuntimeIdentity(installs.second());
    return !first.canonical_path.empty() && first.alias_prefix.starts_with(L"WinAndSys_") &&
        first.alias_prefix.size() == 74 && first.alias_prefix == first_again.alias_prefix &&
        first.canonical_path == first_again.canonical_path &&
        first.alias_prefix != second.alias_prefix;
}

std::wstring quote_argument(std::wstring_view value) {
    std::wstring quoted = L"\"";
    size_t slashes = 0;
    for (const wchar_t character : value) {
        if (character == L'\\') {
            ++slashes;
            continue;
        }
        if (character == L'\"') {
            quoted.append(slashes * 2 + 1, L'\\');
            quoted.push_back(character);
            slashes = 0;
            continue;
        }
        quoted.append(slashes, L'\\');
        slashes = 0;
        quoted.push_back(character);
    }
    quoted.append(slashes * 2, L'\\');
    quoted.push_back(L'\"');
    return quoted;
}

bool child_process_can_open_runtime(const std::filesystem::path& runtime) {
    wchar_t executable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (!length || length >= MAX_PATH) return false;
    std::wstring command = quote_argument(executable) + L" --join " +
        quote_argument(runtime.wstring());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return false;
    CloseHandle(process.hThread);
    const DWORD waited = WaitForSingleObject(process.hProcess, 10000);
    DWORD exit_code = 1;
    if (waited == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &exit_code);
    else TerminateProcess(process.hProcess, ERROR_TIMEOUT);
    CloseHandle(process.hProcess);
    return waited == WAIT_OBJECT_0 && exit_code == 0;
}

bool child_process_can_attach_broker(const std::filesystem::path& runtime,
                                    const std::filesystem::path& broker) {
    wchar_t executable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (!length || length >= MAX_PATH) return false;
    std::wstring command = quote_argument(executable) + L" --join-broker " +
        quote_argument(runtime.wstring()) + L" " + quote_argument(broker.wstring());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return false;
    CloseHandle(process.hThread);
    const DWORD waited = WaitForSingleObject(process.hProcess, 15000);
    DWORD exit_code = 1;
    if (waited == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &exit_code);
    else TerminateProcess(process.hProcess, ERROR_TIMEOUT);
    CloseHandle(process.hProcess);
    return waited == WAIT_OBJECT_0 && exit_code == 0;
}

bool transport_echoes_across_processes(const winand::ipc::BrokerLease& lease) {
    const std::array<std::byte, 9> request{
        std::byte{0}, std::byte{'W'}, std::byte{'i'}, std::byte{'n'}, std::byte{'A'},
        std::byte{'n'}, std::byte{'d'}, std::byte{'I'}, std::byte{'P'}};
    try {
        return lease.Exchange(request) == std::vector<std::byte>(request.begin(), request.end());
    } catch (const std::exception& error) {
        std::cerr << "Broker transport exchange failed: " << error.what() << '\n';
        return false;
    }
}

bool broker_decodes_binder_commands(const winand::ipc::BrokerLease& lease) {
    using namespace winand::ipc;
    constexpr uint32_t bc_transaction = 0x40406300;
    constexpr uint32_t br_transaction_complete = 0x7206;
    constexpr uint32_t br_dead_reply = 0x7205;
    BinderTransportRequest request_header{binder_transport_magic, binder_transport_version,
        binder_transport_write_read, 68, 16};
    std::vector<std::byte> request(sizeof(request_header) + request_header.write_bytes);
    std::memcpy(request.data(), &request_header, sizeof(request_header));
    std::memcpy(request.data() + sizeof(request_header), &bc_transaction, sizeof(bc_transaction));
    const auto response = lease.Exchange(request);
    if (response.size() != sizeof(BinderTransportReply) + 2 * sizeof(uint32_t)) return false;
    BinderTransportReply reply{};
    std::memcpy(&reply, response.data(), sizeof(reply));
    uint32_t commands[2]{};
    std::memcpy(commands, response.data() + sizeof(reply), sizeof(commands));
    const bool transaction_reply = reply.magic == binder_transport_magic && reply.version == binder_transport_version &&
        reply.operation == binder_transport_write_read && reply.status == 0 &&
        reply.write_consumed == request_header.write_bytes && reply.read_bytes == sizeof(commands) &&
        commands[0] == br_transaction_complete && commands[1] == br_dead_reply;

    request_header.read_capacity = 128;
    std::memcpy(request.data(), &request_header, sizeof(request_header));
    const uint32_t ping_transaction = 0x5f504e47;
    std::memcpy(request.data() + sizeof(request_header) + sizeof(bc_transaction) + 16,
                &ping_transaction, sizeof(ping_transaction));
    const auto ping_response = lease.Exchange(request);
    if (ping_response.size() != sizeof(BinderTransportReply) + 72) return false;
    BinderTransportReply ping_reply{};
    std::memcpy(&ping_reply, ping_response.data(), sizeof(ping_reply));
    uint32_t ping_commands[2]{};
    std::memcpy(ping_commands, ping_response.data() + sizeof(ping_reply), sizeof(ping_commands));
    const bool ping_succeeded = ping_reply.status == 0 && ping_reply.write_consumed == 68 &&
        ping_reply.read_bytes == 72 && ping_reply.payload_bytes == 0 &&
        ping_commands[0] == br_transaction_complete && ping_commands[1] == 0x80407203;

    const uint32_t interface_transaction = 0x5f4e5446;
    std::memcpy(request.data() + sizeof(request_header) + sizeof(bc_transaction) + 16,
                &interface_transaction, sizeof(interface_transaction));
    const auto descriptor_reply = lease.Exchange(request);
    constexpr size_t descriptor_offset = sizeof(BinderTransportReply) + 72;
    constexpr char16_t descriptor[] = u"android.os.IServiceManager";
    uint32_t descriptor_length{};
    if (descriptor_reply.size() < descriptor_offset + sizeof(descriptor_length) + sizeof(descriptor))
        return false;
    std::memcpy(&descriptor_length, descriptor_reply.data() + descriptor_offset, sizeof(descriptor_length));
    if (descriptor_length != std::size(descriptor) - 1 ||
        std::memcmp(descriptor_reply.data() + descriptor_offset + sizeof(descriptor_length),
                    descriptor, sizeof(descriptor)) != 0) return false;

    const size_t transaction = sizeof(request_header) + sizeof(bc_transaction);
    const uint64_t parcel_size = 4;
    uint64_t parcel_offset = request.size();
    std::memcpy(request.data() + transaction + 32, &parcel_size, sizeof(parcel_size));
    std::memcpy(request.data() + transaction + 48, &parcel_offset, sizeof(parcel_offset));
    request.resize(request.size() + parcel_size);
    if (lease.Exchange(request) != descriptor_reply) return false;
    --parcel_offset; // A Parcel must never overlap the command stream.
    std::memcpy(request.data() + transaction + 48, &parcel_offset, sizeof(parcel_offset));
    const auto invalid_parcel = lease.Exchange(request);
    if (invalid_parcel.size() != sizeof(BinderTransportReply)) return false;
    BinderTransportReply invalid_parcel_reply{};
    std::memcpy(&invalid_parcel_reply, invalid_parcel.data(), sizeof(invalid_parcel_reply));
    if (invalid_parcel_reply.status != 22 || invalid_parcel_reply.write_consumed != 0)
        return false;

    ++parcel_offset;
    const uint64_t offsets_offset = request.size();
    const uint64_t offsets_size = sizeof(uint64_t);
    const uint64_t invalid_object_position = parcel_size;
    std::memcpy(request.data() + transaction + 40, &offsets_size, sizeof(offsets_size));
    std::memcpy(request.data() + transaction + 48, &parcel_offset, sizeof(parcel_offset));
    std::memcpy(request.data() + transaction + 56, &offsets_offset, sizeof(offsets_offset));
    request.resize(request.size() + offsets_size);
    std::memcpy(request.data() + offsets_offset, &invalid_object_position,
                sizeof(invalid_object_position));
    const auto invalid_object = lease.Exchange(request);
    if (invalid_object.size() != sizeof(BinderTransportReply)) return false;
    BinderTransportReply invalid_object_reply{};
    std::memcpy(&invalid_object_reply, invalid_object.data(), sizeof(invalid_object_reply));
    if (invalid_object_reply.status != 22 || invalid_object_reply.write_consumed != 0)
        return false;

    request_header.write_bytes = 1;
    request_header.read_capacity = 16;
    std::vector<std::byte> malformed(sizeof(request_header) + 1);
    std::memcpy(malformed.data(), &request_header, sizeof(request_header));
    malformed.back() = std::byte{0x7f};
    const auto malformed_response = lease.Exchange(malformed);
    if (malformed_response.size() != sizeof(BinderTransportReply)) return false;
    BinderTransportReply malformed_reply{};
    std::memcpy(&malformed_reply, malformed_response.data(), sizeof(malformed_reply));
    return transaction_reply && ping_succeeded && malformed_reply.magic == binder_transport_magic &&
        malformed_reply.version == binder_transport_version && malformed_reply.status == 22 &&
        malformed_reply.read_bytes == 0;
}

bool namespace_and_runtime_info_are_shared_by_same_runtime() {
    TemporaryInstallations installs;
    if (!installs.valid()) return false;

    const auto identity = winand::ipc::ResolveRuntimeIdentity(installs.first());
    auto name_space = winand::ipc::PrivateNamespace::OpenOrCreate(identity);
    if (!name_space.native_handle()) return false;
    const auto info = winand::ipc::RuntimeInfo::OpenOrCreate(name_space, identity);
    if (info.canonical_path() != identity.canonical_path ||
        !child_process_can_open_runtime(installs.first())) return false;

    const auto other_identity = winand::ipc::ResolveRuntimeIdentity(installs.second());
    auto other_namespace = winand::ipc::PrivateNamespace::OpenOrCreate(other_identity);
    const auto other_info = winand::ipc::RuntimeInfo::OpenOrCreate(other_namespace, other_identity);
    if (other_info.canonical_path() != other_identity.canonical_path ||
        other_identity.alias_prefix == identity.alias_prefix) return false;

    auto collision = identity;
    collision.canonical_path = other_identity.canonical_path;
    try {
        static_cast<void>(winand::ipc::RuntimeInfo::OpenOrCreate(name_space, collision));
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

bool binder_need_starts_one_broker_per_runtime(const std::filesystem::path& broker) {
    TemporaryInstallations installs;
    if (!installs.valid()) return false;

    auto first = winand::ipc::BrokerLease::Connect(installs.first(), broker);
    auto second = winand::ipc::BrokerLease::Connect(installs.first(), broker);
    const bool child_attached = child_process_can_attach_broker(installs.first(), broker);
    auto other = winand::ipc::BrokerLease::Connect(installs.second(), broker);
    const bool isolated = first.process_id() != other.process_id();
    const bool shared = first.process_id() == second.process_id();
    const DWORD first_pid = first.process_id();
    const DWORD other_pid = other.process_id();
    HANDLE first_process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, first_pid);
    HANDLE other_process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, other_pid);
    const bool first_exchange = transport_echoes_across_processes(first);
    const bool second_exchange = transport_echoes_across_processes(second);
    const bool binder_commands = broker_decodes_binder_commands(first);
    first = {};
    second = {};
    other = {};
    HANDLE idle_brokers[] = {first_process, other_process};
    const bool idle_shutdown = first_process && other_process &&
        WaitForMultipleObjects(2, idle_brokers, TRUE, 15000) == WAIT_OBJECT_0;
    if (!idle_shutdown) {
        if (first_process && WaitForSingleObject(first_process, 0) == WAIT_TIMEOUT)
            TerminateProcess(first_process, 0);
        if (other_process && WaitForSingleObject(other_process, 0) == WAIT_TIMEOUT)
            TerminateProcess(other_process, 0);
    }
    if (first_process) CloseHandle(first_process);
    if (other_process) CloseHandle(other_process);

    bool broker_restarted = false;
    if (idle_shutdown) {
        auto restarted = winand::ipc::BrokerLease::Connect(installs.first(), broker);
        broker_restarted = restarted.process_id() != 0 && transport_echoes_across_processes(restarted);
        const DWORD restarted_pid = restarted.process_id();
        restarted = {};
        HANDLE restarted_process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, restarted_pid);
        if (restarted_process) {
            if (WaitForSingleObject(restarted_process, 0) == WAIT_TIMEOUT)
                TerminateProcess(restarted_process, 0);
            CloseHandle(restarted_process);
        }
    }
    if (!isolated) std::wcerr << L"Broker runtime isolation assertion failed\n";
    if (!shared) std::wcerr << L"Same-runtime broker reuse assertion failed\n";
    if (!child_attached) std::wcerr << L"Child broker attachment or exchange failed\n";
    if (!first_exchange) std::wcerr << L"First client exchange failed\n";
    if (!second_exchange) std::wcerr << L"Second client exchange failed\n";
    if (!binder_commands) std::wcerr << L"Binder command decoding assertion failed\n";
    if (!idle_shutdown) std::wcerr << L"Idle broker shutdown assertion failed\n";
    if (!broker_restarted) std::wcerr << L"Broker restart after idle shutdown assertion failed\n";
    return isolated && shared && child_attached && first_exchange && second_exchange && binder_commands &&
        idle_shutdown && broker_restarted;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 4 && std::wstring_view(argv[1]) == L"--join-broker") {
            const auto lease = winand::ipc::BrokerLease::Connect(argv[2], argv[3]);
            return lease.process_id() && transport_echoes_across_processes(lease) ? 0 : 1;
        }
        if (argc == 3 && std::wstring_view(argv[1]) == L"--join") {
            const auto identity = winand::ipc::ResolveRuntimeIdentity(argv[2]);
            auto name_space = winand::ipc::PrivateNamespace::OpenOrCreate(identity);
            const auto info = winand::ipc::RuntimeInfo::OpenOrCreate(name_space, identity);
            return info.canonical_path() == identity.canonical_path ? 0 : 1;
        }
        if (!identity_is_stable_and_installation_scoped()) {
            std::wcerr << L"Runtime identity assertions failed\n";
            return 1;
        }
        if (!namespace_and_runtime_info_are_shared_by_same_runtime()) {
            std::wcerr << L"Private namespace assertions failed\n";
            return 1;
        }
        if (argc != 2 || !binder_need_starts_one_broker_per_runtime(argv[1])) {
            std::wcerr << L"Lazy broker assertions failed\n";
            return 1;
        }
    } catch (const std::exception& error) {
        std::cerr << "Namespace tests threw: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
