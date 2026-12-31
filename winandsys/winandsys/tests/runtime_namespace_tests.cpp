#include <WinSock2.h>

#include "winand/runtime_namespace.h"
#include "winand/desktop_state.hpp"
#include "winand/desktop_transport.hpp"
#include "winand/binder_transport.h"
#include "winand/binder/services/job_scheduler.hpp"
#include "winand/binder/services/display_manager.hpp"
#include "winand/binder/services/notification_manager.hpp"
#include "winand/binder/services/window_manager.hpp"
#include "winand/binder/services/user_manager.hpp"
#include "winand/binder/services/sensor_server.hpp"
#include "winand/binder/services/activity_manager.hpp"
#include "winand/binder/services/locale_manager.hpp"
#include "winand/binder/services/input_method_manager.hpp"
#include "winand/binder/services/content_service.hpp"
#include "winand/binder/services/activity_task_manager.hpp"
#include "winand/binder/activity_launch.hpp"
#include "winand/binder/services/package_manager.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace winand::ipc {
class DesktopTransportTestPeer {
public:
    static HANDLE Mutex(DesktopTransportClient& client) { return client.mutex_; }
};
} // namespace winand::ipc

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

std::vector<std::byte> service_manager_transaction(uint32_t code,
                                                    std::span<const std::byte> parcel,
                                                    std::span<const uint64_t> offsets,
                                                    uint32_t target_handle = 0,
                                                    uint32_t transaction_flags = 0);
void append_test_u32(std::vector<std::byte>& data, uint32_t value);
void append_test_u64(std::vector<std::byte>& data, uint64_t value);
void append_test_string16(std::vector<std::byte>& data, std::u16string_view value);
void append_test_interface_token(std::vector<std::byte>& data, std::u16string_view value);

bool broker_provides_surface_composer_event_channel(const winand::ipc::BrokerLease& lease) {
    using namespace winand::ipc;
    const auto fail = [](const char* reason) {
        std::cerr << "SurfaceComposer channel: " << reason << '\n';
        return false;
    };
    std::vector<std::byte> lookup;
    append_test_u32(lookup, 0);
    append_test_u32(lookup, UINT32_MAX);
    append_test_interface_token(lookup, u"android.os.IServiceManager");
    append_test_string16(lookup, u"SurfaceFlingerAIDL");
    const auto service_reply = lease.Exchange(service_manager_transaction(4, lookup, {}));
    if (service_reply.size() < sizeof(BinderTransportReply) + 72 + 52)
        return fail("service lookup reply was truncated");

    BinderTransportReply service_header{};
    std::memcpy(&service_header, service_reply.data(), sizeof(service_header));
    if (service_header.status || service_header.payload_bytes < 52)
        return fail("service lookup failed");
    const size_t service_parcel = sizeof(service_header) + service_header.read_bytes;
    uint32_t service_exception{}, service_object_type{}, composer_handle{};
    std::memcpy(&service_exception, service_reply.data() + service_parcel, 4);
    std::memcpy(&service_object_type, service_reply.data() + service_parcel + 20, 4);
    std::memcpy(&composer_handle, service_reply.data() + service_parcel + 28, 4);
    if (service_exception || service_object_type != 0x73682a85 || composer_handle == 0) {
        std::cerr << "SurfaceComposer lookup exception=" << service_exception
                  << " object=0x" << std::hex << service_object_type
                  << " handle=0x" << composer_handle << std::dec
                  << " bytes=" << service_header.payload_bytes << '\n';
        return fail("service handle was not returned");
    }

    std::vector<std::byte> create_connection;
    append_test_u32(create_connection, 0);
    append_test_u32(create_connection, UINT32_MAX);
    append_test_interface_token(create_connection, u"android.gui.ISurfaceComposer");
    append_test_u32(create_connection, 0); // EventRegistration
    append_test_u32(create_connection, 0x73622a85); // Nullable layer Binder
    append_test_u32(create_connection, 0);
    append_test_u64(create_connection, 0);
    append_test_u64(create_connection, 0);
    const uint64_t null_layer_offset = create_connection.size() - 24;
    const std::array<uint64_t, 1> layer_offsets{null_layer_offset};
    const auto connection_reply = lease.Exchange(service_manager_transaction(
        2, create_connection, layer_offsets, composer_handle));
    if (connection_reply.size() < sizeof(BinderTransportReply) + 72 + 28)
        return fail("createDisplayEventConnection reply was truncated");

    BinderTransportReply connection_header{};
    std::memcpy(&connection_header, connection_reply.data(), sizeof(connection_header));
    if (connection_header.status || connection_header.payload_bytes < 28)
        return fail("createDisplayEventConnection failed");
    const size_t connection_parcel = sizeof(connection_header) + connection_header.read_bytes;
    uint32_t connection_exception{}, connection_type{}, connection_handle{};
    std::memcpy(&connection_exception, connection_reply.data() + connection_parcel, 4);
    std::memcpy(&connection_type, connection_reply.data() + connection_parcel + 4, 4);
    std::memcpy(&connection_handle, connection_reply.data() + connection_parcel + 12, 4);
    if (connection_exception || connection_type != 0x73682a85 || connection_handle == 0)
        return fail("display event connection Binder was not returned");

    std::vector<std::byte> composer_client_request;
    append_test_u32(composer_client_request, 0);
    append_test_u32(composer_client_request, UINT32_MAX);
    append_test_interface_token(composer_client_request, u"android.gui.ISurfaceComposer");
    const auto composer_client_reply = lease.Exchange(service_manager_transaction(
        3, composer_client_request, {}, composer_handle));
    if (composer_client_reply.size() < sizeof(BinderTransportReply) + 72 + 28)
        return fail("createConnection reply was truncated");
    BinderTransportReply composer_client_header{};
    std::memcpy(&composer_client_header, composer_client_reply.data(),
                sizeof(composer_client_header));
    const size_t composer_client_parcel = sizeof(composer_client_header) +
        composer_client_header.read_bytes;
    uint32_t composer_client_exception{}, composer_client_type{}, composer_client_handle{};
    std::memcpy(&composer_client_exception,
                composer_client_reply.data() + composer_client_parcel, 4);
    std::memcpy(&composer_client_type,
                composer_client_reply.data() + composer_client_parcel + 4, 4);
    std::memcpy(&composer_client_handle,
                composer_client_reply.data() + composer_client_parcel + 12, 4);
    if (composer_client_header.status || composer_client_header.payload_bytes < 28 ||
        composer_client_exception || composer_client_type != 0x73682a85 ||
        !composer_client_handle) {
        std::cerr << "createConnection status=" << composer_client_header.status
                  << " bytes=" << composer_client_header.payload_bytes
                  << " exception=" << composer_client_exception
                  << " object=0x" << std::hex << composer_client_type
                  << " handle=0x" << composer_client_handle << std::dec << '\n';
        return fail("createConnection did not return an ISurfaceComposerClient Binder");
    }

    const auto client_descriptor_reply = lease.Exchange(service_manager_transaction(
        UINT32_C(0x5f4e5446), {}, {}, composer_client_handle));
    if (client_descriptor_reply.size() < sizeof(BinderTransportReply) + 72 + 4)
        return fail("ISurfaceComposerClient descriptor reply was truncated");
    BinderTransportReply client_descriptor_header{};
    std::memcpy(&client_descriptor_header, client_descriptor_reply.data(),
                sizeof(client_descriptor_header));
    const size_t client_descriptor_parcel = sizeof(client_descriptor_header) +
        client_descriptor_header.read_bytes;
    const auto descriptor_size = client_descriptor_header.payload_bytes;
    if (client_descriptor_header.status || descriptor_size < 4)
        return fail("ISurfaceComposerClient descriptor query failed");
    uint32_t descriptor_characters{};
    std::memcpy(&descriptor_characters,
                client_descriptor_reply.data() + client_descriptor_parcel, 4);
    constexpr std::u16string_view client_descriptor = u"android.gui.ISurfaceComposerClient";
    if (descriptor_characters != client_descriptor.size())
        return fail("createConnection returned a Binder with the wrong interface descriptor");
    std::u16string actual_descriptor(descriptor_characters, u'\0');
    std::memcpy(actual_descriptor.data(),
                client_descriptor_reply.data() + client_descriptor_parcel + 4,
                actual_descriptor.size() * sizeof(char16_t));
    if (actual_descriptor != client_descriptor)
        return fail("createConnection returned a Binder with the wrong interface descriptor");

    std::vector<std::byte> create_surface;
    append_test_u32(create_surface, 0);
    append_test_u32(create_surface, UINT32_MAX);
    append_test_interface_token(create_surface, client_descriptor);
    append_test_string16(create_surface, u"WinAnd root"); // writeUtf8AsUtf16 surface name.
    append_test_u32(create_surface, 0); // Surface flags.
    const uint64_t parent_offset = create_surface.size();
    append_test_u32(create_surface, 0x73622a85); // Nullable parent Binder.
    append_test_u32(create_surface, 0);
    append_test_u64(create_surface, 0);
    append_test_u64(create_surface, 0);
    append_test_u32(create_surface, 0); // Null Binder stability.
    append_test_u32(create_surface, 1); // Non-null LayerMetadata parcelable marker.
    append_test_u32(create_surface, 1); // One LayerMetadata entry.
    append_test_u32(create_surface, 2); // METADATA_WINDOW_TYPE.
    append_test_u32(create_surface, 4); // Byte-vector length.
    append_test_u32(create_surface, 1); // Window type value.
    const std::array<uint64_t, 1> parent_offsets{parent_offset};
    auto truncated_create_surface = create_surface;
    truncated_create_surface.pop_back();
    const auto truncated_create_surface_reply = lease.Exchange(service_manager_transaction(
        1, truncated_create_surface, parent_offsets, composer_client_handle));
    if (truncated_create_surface_reply.size() < sizeof(BinderTransportReply))
        return fail("truncated createSurface request returned no Binder response");
    BinderTransportReply truncated_create_surface_header{};
    std::memcpy(&truncated_create_surface_header, truncated_create_surface_reply.data(),
                sizeof(truncated_create_surface_header));
    if (truncated_create_surface_header.status ||
        truncated_create_surface_header.payload_bytes != 0)
        return fail("truncated createSurface request produced a successful layer reply");
    const auto create_surface_reply = lease.Exchange(service_manager_transaction(
        1, create_surface, parent_offsets, composer_client_handle));
    if (create_surface_reply.size() < sizeof(BinderTransportReply) + 72 + 84)
        return fail("createSurface reply was truncated");
    BinderTransportReply create_surface_header{};
    std::memcpy(&create_surface_header, create_surface_reply.data(),
                sizeof(create_surface_header));
    const size_t create_surface_parcel = sizeof(create_surface_header) +
        create_surface_header.read_bytes;
    if (create_surface_header.status || create_surface_header.payload_bytes < 84)
        return fail("ISurfaceComposerClient.createSurface failed");
    uint32_t create_surface_exception{}, parcelable_present{}, parcelable_size{}, layer_handle_type{},
        layer_handle{}, layer_id{};
    std::memcpy(&create_surface_exception,
                create_surface_reply.data() + create_surface_parcel, 4);
    std::memcpy(&parcelable_present,
                create_surface_reply.data() + create_surface_parcel + 4, 4);
    std::memcpy(&parcelable_size,
                create_surface_reply.data() + create_surface_parcel + 8, 4);
    std::memcpy(&layer_handle_type,
                create_surface_reply.data() + create_surface_parcel + 12, 4);
    std::memcpy(&layer_handle,
                create_surface_reply.data() + create_surface_parcel + 20, 4);
    std::memcpy(&layer_id,
                create_surface_reply.data() + create_surface_parcel + 40, 4);
    if (create_surface_exception || parcelable_present != 1 || parcelable_size != 68 ||
        layer_handle_type != 0x73682a85 || !layer_handle || layer_id == 0) {
        std::cerr << "createSurface parcel exception=" << create_surface_exception
                  << " present=" << parcelable_present
                  << " size=" << parcelable_size
                  << " payload=" << create_surface_header.payload_bytes
                  << " object=0x" << std::hex << layer_handle_type
                  << " handle=0x" << layer_handle << std::dec
                  << " layerId=" << layer_id << '\n';
        return fail("createSurface did not return a valid layer handle and id");
    }
    const auto layer_descriptor_reply = lease.Exchange(service_manager_transaction(
        UINT32_C(0x5f4e5446), {}, {}, layer_handle));
    if (layer_descriptor_reply.size() < sizeof(BinderTransportReply) + 72 + 4)
        return fail("SurfaceFlinger layer-handle descriptor reply was truncated");
    BinderTransportReply layer_descriptor_header{};
    std::memcpy(&layer_descriptor_header, layer_descriptor_reply.data(),
                sizeof(layer_descriptor_header));
    const size_t layer_descriptor_parcel = sizeof(layer_descriptor_header) +
        layer_descriptor_header.read_bytes;
    if (layer_descriptor_header.status || layer_descriptor_header.payload_bytes < 4)
        return fail("SurfaceFlinger layer-handle descriptor query failed");
    uint32_t layer_descriptor_characters{};
    std::memcpy(&layer_descriptor_characters,
                layer_descriptor_reply.data() + layer_descriptor_parcel, 4);
    constexpr std::u16string_view expected_layer_descriptor =
        u"android.Layer.LayerHandle";
    if (layer_descriptor_characters != expected_layer_descriptor.size() ||
        layer_descriptor_header.payload_bytes <
            4 + (expected_layer_descriptor.size() + 1) * sizeof(char16_t))
        return fail("SurfaceFlinger returned the wrong layer-handle descriptor length");
    std::u16string actual_layer_descriptor(layer_descriptor_characters, u'\0');
    std::memcpy(actual_layer_descriptor.data(),
        layer_descriptor_reply.data() + layer_descriptor_parcel + 4,
        actual_layer_descriptor.size() * sizeof(char16_t));
    if (actual_layer_descriptor != expected_layer_descriptor)
        return fail("SurfaceFlinger returned the wrong layer-handle descriptor");
    std::vector<std::byte> steal_channel;
    append_test_u32(steal_channel, 0);
    append_test_u32(steal_channel, UINT32_MAX);
    append_test_interface_token(steal_channel, u"android.gui.IDisplayEventConnection");
    const auto channel_reply = lease.Exchange(service_manager_transaction(
        1, steal_channel, {}, connection_handle));
    if (channel_reply.size() < sizeof(BinderTransportReply) + 72 + 52) {
        BinderTransportReply failure{};
        if (channel_reply.size() >= sizeof(failure))
            std::memcpy(&failure, channel_reply.data(), sizeof(failure));
        std::cerr << "SurfaceComposer steal response size=" << channel_reply.size()
                  << " status=" << failure.status << " read=" << failure.read_bytes
                  << " payload=" << failure.payload_bytes << " ancillary="
                  << failure.ancillary_bytes << '\n';
        return fail("stealReceiveChannel reply was truncated");
    }

    BinderTransportReply channel_header{};
    std::memcpy(&channel_header, channel_reply.data(), sizeof(channel_header));
    if (channel_header.status || channel_header.payload_bytes != 72 ||
        channel_header.ancillary_bytes < sizeof(BinderTransportAncillaryHeader))
        return fail("stealReceiveChannel reply metadata is invalid");
    const size_t channel_parcel = sizeof(channel_header) + channel_header.read_bytes;
    uint32_t no_exception{}, present{}, receive_type{}, send_type{};
    std::memcpy(&no_exception, channel_reply.data() + channel_parcel, 4);
    std::memcpy(&present, channel_reply.data() + channel_parcel + 4, 4);
    std::memcpy(&receive_type, channel_reply.data() + channel_parcel + 8, 4);
    std::memcpy(&send_type, channel_reply.data() + channel_parcel + 32, 4);
    if (no_exception || present != 1 || receive_type != 0x66642a85 ||
        send_type != 0x66642a85)
        return fail("Binder FD objects are missing");
    uint64_t receive_offset{}, send_offset{};
    std::memcpy(&receive_offset, channel_reply.data() + channel_parcel + 56, sizeof(receive_offset));
    std::memcpy(&send_offset, channel_reply.data() + channel_parcel + 64, sizeof(send_offset));
    if (receive_offset != 8 || send_offset != 32)
        return fail("Binder FD object offsets are not aligned or valid");

    const size_t auxiliary_offset = sizeof(channel_header) + channel_header.read_bytes +
        channel_header.payload_bytes;
    if (channel_reply.size() != auxiliary_offset + channel_header.ancillary_bytes)
        return fail("ancillary block length does not match reply");
    const auto* ancillary = channel_reply.data() + auxiliary_offset;
    BinderTransportAncillaryHeader ancillary_header{};
    std::memcpy(&ancillary_header, ancillary, sizeof(ancillary_header));
    if (ancillary_header.fd_count != 2 || ancillary_header.records_bytes !=
        2 * sizeof(BinderTransportFdRecord)) return fail("FD record table is malformed");
    std::array<BinderTransportFdRecord, 2> records{};
    std::memcpy(records.data(), ancillary + sizeof(ancillary_header), sizeof(records));
    const auto* receive_record = &records[0];
    const size_t protocol_info_offset = receive_record->protocol_info_offset;
    if (receive_record->object_offset != 8 ||
        receive_record->protocol_info_size != sizeof(WSAPROTOCOL_INFOW) ||
        protocol_info_offset > channel_header.ancillary_bytes ||
        sizeof(WSAPROTOCOL_INFOW) > channel_header.ancillary_bytes - protocol_info_offset)
        return fail("receiver socket record is malformed");

    WSAPROTOCOL_INFOW protocol_info{};
    std::memcpy(&protocol_info, ancillary + protocol_info_offset, sizeof(protocol_info));
    if (protocol_info.iSocketType != SOCK_STREAM ||
        receive_record->flags != binder_transport_fd_fixed_224_byte_records)
        return fail("received socket is not a flagged fixed-record stream");
    WSADATA winsock_data{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock_data) != 0)
        return fail("Winsock startup failed");
    const SOCKET receiver = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO,
        FROM_PROTOCOL_INFO, &protocol_info, 0,
        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (receiver == INVALID_SOCKET) {
        WSACleanup();
        return fail("WSASocket could not import receiver");
    }
    WSAPOLLFD wait{receiver, POLLRDNORM, 0};
    std::array<std::array<std::byte, 224>, 3> events{};
    if (WSAPoll(&wait, 1, 100) != 0) {
        closesocket(receiver);
        WSACleanup();
        return fail("VSync arrived before requestNextVsync");
    }
    bool received_all = true;
    for (size_t index = 0; index < events.size(); ++index) {
        std::vector<std::byte> request_next_vsync;
        append_test_u32(request_next_vsync, 0);
        append_test_u32(request_next_vsync, UINT32_MAX);
        append_test_interface_token(request_next_vsync,
            u"android.gui.IDisplayEventConnection");
        const auto request_result = lease.Exchange(service_manager_transaction(
            3, request_next_vsync, {}, connection_handle, 1));
        if (request_result.size() < sizeof(BinderTransportReply)) {
            received_all = false;
            break;
        }
        BinderTransportReply request_header{};
        std::memcpy(&request_header, request_result.data(), sizeof(request_header));
        if (request_header.status) {
            received_all = false;
            break;
        }

        auto& event = events[index];
        const int ready = WSAPoll(&wait, 1, 2000);
        size_t received = 0;
        while (ready > 0 && received < event.size()) {
            const int result = recv(receiver,
                reinterpret_cast<char*>(event.data() + received),
                static_cast<int>(event.size() - received), 0);
            if (result <= 0) {
                received_all = false;
                break;
            }
            received += static_cast<size_t>(result);
        }
        if (ready <= 0 || received != event.size()) {
            received_all = false;
            break;
        }
        if (WSAPoll(&wait, 1, 100) != 0) {
            received_all = false;
            break;
        }
    }
    closesocket(receiver);
    WSACleanup();
    if (!received_all) return fail("requestNextVsync did not deliver exactly one VSync event");
    uint32_t previous_sequence{};
    int64_t previous_timestamp{};
    for (size_t index = 0; index < events.size(); ++index) {
        const auto& event = events[index];
        uint32_t event_type{}, sequence{}, preferred_timeline{}, timeline_count{};
        uint32_t queued_buffers{};
        int64_t timestamp{}, frame_interval{}, vsync_id{};
        int64_t deadline{}, expected_present{};
        std::memcpy(&event_type, event.data(), sizeof(event_type));
        std::memcpy(&timestamp, event.data() + 16, sizeof(timestamp));
        std::memcpy(&sequence, event.data() + 24, sizeof(sequence));
        std::memcpy(&frame_interval, event.data() + 32, sizeof(frame_interval));
        std::memcpy(&preferred_timeline, event.data() + 40, sizeof(preferred_timeline));
        std::memcpy(&timeline_count, event.data() + 44, sizeof(timeline_count));
        std::memcpy(&queued_buffers, event.data() + 48, sizeof(queued_buffers));
        std::memcpy(&vsync_id, event.data() + 56, sizeof(vsync_id));
        std::memcpy(&deadline, event.data() + 64, sizeof(deadline));
        std::memcpy(&expected_present, event.data() + 72, sizeof(expected_present));
        if (event_type != UINT32_C(0x7673796e) || frame_interval != 16'666'667 ||
            preferred_timeline != 0 || timeline_count != 1 || vsync_id != sequence ||
            queued_buffers != 0 || deadline <= timestamp || expected_present <= timestamp ||
            (index && (sequence != previous_sequence + 1 || timestamp <= previous_timestamp)))
            return fail("VSync sequence, timestamp, or payload is invalid");
        previous_sequence = sequence;
        previous_timestamp = timestamp;
    }
    return true;
}

void append_test_u32(std::vector<std::byte>& data, uint32_t value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    data.insert(data.end(), bytes, bytes + sizeof(value));
}

void append_test_u64(std::vector<std::byte>& data, uint64_t value) {
    const auto* bytes = reinterpret_cast<const std::byte*>(&value);
    data.insert(data.end(), bytes, bytes + sizeof(value));
}

void append_test_string16(std::vector<std::byte>& data, std::u16string_view value) {
    append_test_u32(data, static_cast<uint32_t>(value.size()));
    const auto* bytes = reinterpret_cast<const std::byte*>(value.data());
    data.insert(data.end(), bytes, bytes + value.size() * sizeof(char16_t));
    const char16_t terminator{};
    const auto* terminator_bytes = reinterpret_cast<const std::byte*>(&terminator);
    data.insert(data.end(), terminator_bytes, terminator_bytes + sizeof(terminator));
    while (data.size() % 4) data.push_back(std::byte{0});
}

void append_test_interface_token(std::vector<std::byte>& data, std::u16string_view value) {
    append_test_u32(data, 0x53595354); // Android kernel-Binder Parcel header: "SYST".
    append_test_string16(data, value);
}

bool typed_service_replies_match_aidl_wire_layout() {
    using namespace winand::ipc::binder;

    const auto start_activity_request = [](std::u16string_view package,
                                           std::u16string_view component) {
        auto request = std::vector<std::byte>{};
        append_test_u32(request, 0);
        append_test_u32(request, UINT32_MAX);
        append_test_interface_token(request, u"android.app.IActivityTaskManager");
        append_test_u32(request, kernel::binder_object_type);
        append_test_u32(request, 0);
        append_test_u64(request, 1);
        append_test_u64(request, 0);
        append_test_u32(request, 12); // Binder stability metadata word.
        append_test_string16(request, package);
        append_test_u32(request, UINT32_MAX); // Null calling feature ID.
        append_test_u32(request, 1); // Non-null Intent.
        append_test_u32(request, UINT32_MAX); // Null action String8.
        append_test_u32(request, 0); // Uri.NULL_TYPE_ID.
        append_test_u32(request, UINT32_MAX); // Null MIME type String8.
        append_test_u32(request, UINT32_MAX); // Null identifier String8.
        append_test_u32(request, 0); // Intent flags.
        append_test_u32(request, 0); // Extended flags.
        append_test_u32(request, UINT32_MAX); // Null Intent package String8.
        append_test_string16(request, package);
        append_test_string16(request, component);
        return request;
    };
    {
        auto request = start_activity_request(u"org.breezyweather",
                                              u".p004ui.search.SearchActivity");
        std::vector<std::byte> reply;
        uint64_t data_size = 0;
        uint64_t offsets_size = 0;
        uint64_t offsets_offset = 0;
        if (!BuiltinActivityTaskManager::ReplyWithController(
                1, request, 0, reply, data_size, offsets_size, offsets_offset) ||
            data_size != reply.size() || offsets_size != 0 ||
            reply.size() < sizeof(winand::ipc::binder::ActivityLaunchReplyHeader) +
                2 * sizeof(uint32_t)) {
            std::cerr << "ActivityTaskManager did not return an explicit launch request\n";
            return false;
        }
        winand::ipc::binder::ActivityLaunchReplyHeader launch{};
        std::memcpy(&launch, reply.data() + 2 * sizeof(uint32_t), sizeof(launch));
        if (launch.magic != winand::ipc::binder::activity_launch_reply_magic ||
            launch.version != winand::ipc::binder::activity_launch_reply_version ||
            launch.package_units != std::u16string_view(u"org.breezyweather").size() ||
            launch.class_units != std::u16string_view(u"org.breezyweather.p004ui.search.SearchActivity").size()) {
            std::cerr << "ActivityTaskManager returned invalid launch metadata\n";
            return false;
        }
    }
    {
        auto request = start_activity_request(u"org.breezyweather", u"org.other.Activity");
        std::vector<std::byte> reply;
        uint64_t data_size = 0;
        uint64_t offsets_size = 0;
        uint64_t offsets_offset = 0;
        if (BuiltinActivityTaskManager::ReplyWithController(
                1, request, 0, reply, data_size, offsets_size, offsets_offset)) {
            std::cerr << "ActivityTaskManager accepted an out-of-package Activity launch\n";
            return false;
        }
    }
    constexpr std::u16string_view jobs_descriptor = u"android.app.job.IJobScheduler";
    const auto request_for = [](std::u16string_view descriptor) {
        std::vector<std::byte> request;
        append_test_u32(request, 0);
        append_test_u32(request, UINT32_MAX);
        append_test_interface_token(request, descriptor);
        return request;
    };
    const auto check_reply = [](uint32_t code, std::vector<std::byte> request,
                                std::initializer_list<uint32_t> expected) {
        std::vector<std::byte> reply;
        if (!BuiltinJobScheduler::Reply(code, request, reply) ||
            reply.size() != expected.size() * sizeof(uint32_t)) {
            std::cerr << "Typed JobScheduler reply failed for transaction " << code
                      << ", bytes=" << reply.size() << '\n';
            return false;
        }
        size_t index = 0;
        for (const uint32_t word : expected) {
            uint32_t actual{};
            std::memcpy(&actual, reply.data() + index++ * sizeof(actual), sizeof(actual));
            if (actual != word) {
                std::cerr << "Typed JobScheduler transaction " << code << " word "
                          << index - 1 << " was " << actual << ", expected " << word << '\n';
                return false;
            }
        }
        return true;
    };

    if (!check_reply(7, request_for(jobs_descriptor), {0, 0})) return false;
    auto namespace_request = request_for(jobs_descriptor);
    ParcelWriter namespace_writer(namespace_request);
    namespace_writer.WriteString16(u"default");
    if (!check_reply(8, namespace_request, {0, 1, 0})) return false;
    for (const uint32_t code : {12u, 13u}) {
        auto request = request_for(jobs_descriptor);
        ParcelWriter writer(request);
        writer.WriteString16(u"default");
        writer.WriteU32(42);
        if (!check_reply(code, std::move(request), {0, 0})) return false;
    }
    if (!check_reply(16, request_for(jobs_descriptor), {0, 0}) ||
        !check_reply(17, request_for(jobs_descriptor), {0, 1, 0})) return false;

    auto property_request = request_for(u"android.content.pm.IPackageManager");
    ParcelWriter property_writer(property_request);
    property_writer.WriteString16(
        u"android.view.PROPERTY_COMPAT_ALLOW_SANDBOXING_VIEW_BOUNDS_APIS");
    property_writer.WriteU32(0); // PackageManager.Property.TYPE_APPLICATION.
    std::vector<std::byte> property_reply;
    if (!BuiltinPackageManager::Reply(0xd3, property_request, property_reply) ||
        property_reply.size() != 3 * sizeof(uint32_t)) {
        std::cerr << "PackageManager queryProperty did not return an empty list slice\n";
        return false;
    }
    uint32_t property_result[3]{};
    std::memcpy(property_result, property_reply.data(), sizeof(property_result));
    if (property_result[0] != 0 || property_result[1] != 1 || property_result[2] != 0) {
        std::cerr << "PackageManager queryProperty returned an invalid empty list slice\n";
        return false;
    }
    auto malformed_property_request = request_for(u"android.content.pm.IPackageManager");
    ParcelWriter malformed_property_writer(malformed_property_request);
    malformed_property_writer.WriteString16(u"example.property");
    if (BuiltinPackageManager::Reply(0xd3, malformed_property_request, property_reply)) {
        std::cerr << "PackageManager queryProperty accepted a truncated component type\n";
        return false;
    }

    auto notification_request = request_for(u"android.app.INotificationManager");
    ParcelWriter notification_writer(notification_request);
    notification_writer.WriteString16(u"example.app");
    notification_writer.WriteString16(u"news");
    std::vector<std::byte> notification_reply;
    if (!BuiltinNotificationManager::Reply(55, notification_request, notification_reply) ||
        notification_reply.size() != sizeof(uint32_t)) return false;
    uint32_t notification_status{};
    std::memcpy(&notification_status, notification_reply.data(), sizeof(notification_status));
    if (notification_status != 0) return false;

    auto window_request = request_for(u"android.view.IWindowManager");
    ParcelWriter window_writer(window_request);
    window_writer.WriteU32(0);
    std::vector<std::byte> window_reply;
    if (!BuiltinWindowManager::Reply(67, window_request, window_reply) || !window_reply.empty() ||
        !BuiltinWindowManager::Reply(68, window_request, window_reply) || !window_reply.empty()) {
        std::cerr << "IWindowManager one-way methods did not match Android 17 transaction codes\n";
        return false;
    }
    if (!BuiltinWindowManager::Reply(71, window_request, window_reply) ||
        window_reply.size() != 2 * sizeof(uint32_t)) {
        std::cerr << "IWindowManager.hasNavigationBar did not reply at the Android 17 transaction code\n";
        return false;
    }
    uint32_t exception_marker{}, has_navigation_bar{};
    std::memcpy(&exception_marker, window_reply.data(), sizeof(exception_marker));
    std::memcpy(&has_navigation_bar, window_reply.data() + sizeof(exception_marker),
                sizeof(has_navigation_bar));
    if (exception_marker != 0 || has_navigation_bar != 0) return false;
    if (BuiltinWindowManager::Reply(74, window_request, window_reply)) {
        std::cerr << "IWindowManager.hasNavigationBar incorrectly replied at transaction 74\n";
        return false;
    }
    uint64_t window_data_size{}, window_offsets_size{}, window_offsets_offset{};
    if (!BuiltinWindowManager::ReplyWithController(71, window_request, 0, window_reply,
            window_data_size, window_offsets_size, window_offsets_offset) ||
        window_data_size != 2 * sizeof(uint32_t) || window_offsets_size != 0 ||
        window_offsets_offset != 0 || window_reply.size() != window_data_size) {
        std::cerr << "IWindowManager.hasNavigationBar did not publish its synchronous reply size\n";
        return false;
    }

    const auto display_request = request_for(u"android.hardware.display.IDisplayManager");
    const auto display_info = BuiltinDisplayManager::GetDisplayInfo(0);
    if (!display_info || display_info->flags != (1u << 10)) {
        std::cerr << "Virtual display did not suppress unsupported touch feedback\n";
        return false;
    }
    for (const uint32_t code : {4u, 5u, 7u}) {
        std::vector<std::byte> display_reply;
        if (!BuiltinDisplayManager::Reply(code, display_request, display_reply) ||
            display_reply.size() != sizeof(uint32_t)) {
            std::cerr << "Display listener registration did not return an AIDL status for transaction "
                      << code << '\n';
            return false;
        }
        uint32_t display_status{};
        std::memcpy(&display_status, display_reply.data(), sizeof(display_status));
        if (display_status != 0) return false;
    }

    auto recents_visibility_request = request_for(u"android.view.IWindowManager");
    ParcelWriter recents_visibility_writer(recents_visibility_request);
    recents_visibility_writer.WriteU32(1);
    std::vector<std::byte> recents_visibility_reply;
    if (!BuiltinWindowManager::Reply(68, recents_visibility_request,
                                     recents_visibility_reply) ||
        !recents_visibility_reply.empty()) {
        std::cerr << "WindowManager.setRecentsVisibility one-way dispatch failed\n";
        return false;
    }

    auto malformed_recents_request = request_for(u"android.view.IWindowManager");
    if (BuiltinWindowManager::Reply(68, malformed_recents_request,
                                    recents_visibility_reply)) {
        std::cerr << "WindowManager accepted a truncated one-way request\n";
        return false;
    }

    auto input_method_request = request_for(
        u"com.android.internal.view.IInputMethodManager");
    ParcelWriter input_method_writer(input_method_request);
    for (uint32_t index = 0; index < 13; ++index)
        input_method_writer.WriteU32(index == 0 ? kernel::binder_object_type : 0);
    std::vector<std::byte> input_method_reply;
    if (!BuiltinInputMethodManager::Reply(1, input_method_request,
                                          input_method_reply) ||
        input_method_reply.size() != sizeof(uint32_t)) {
        std::cerr << "InputMethodManager.addClient reply failed\n";
        return false;
    }
    uint32_t input_method_exception{};
    std::memcpy(&input_method_exception, input_method_reply.data(), sizeof(uint32_t));
    if (input_method_exception != 0) return false;

    auto malformed_input_method_request = request_for(
        u"com.android.internal.view.IInputMethodManager");
    if (BuiltinInputMethodManager::Reply(1, malformed_input_method_request,
                                         input_method_reply)) {
        std::cerr << "InputMethodManager accepted a truncated addClient request\n";
        return false;
    }

    auto content_observer_request = request_for(u"android.content.IContentService");
    ParcelWriter content_observer_writer(content_observer_request);
    content_observer_writer.WriteU32(1); // Non-null typed Uri.
    content_observer_writer.WriteU32(1); // Uri.TYPE_ID_STRING.
    content_observer_writer.WriteString8("content://settings/system");
    content_observer_writer.WriteU32(1); // notifyForDescendants.
    content_observer_writer.WriteU32(kernel::binder_object_type);
    content_observer_writer.WriteU32(kernel::flat_binder_flag_accepts_fds);
    content_observer_writer.WriteU64(0x1234);
    content_observer_writer.WriteU64(0x5678);
    content_observer_writer.WriteU32(0); // userHandle.
    content_observer_writer.WriteU32(35); // targetSdkVersion.
    std::vector<std::byte> content_observer_reply;
    if (!BuiltinContentService::Reply(2, content_observer_request,
                                      content_observer_reply) ||
        content_observer_reply.size() != sizeof(uint32_t)) {
        std::cerr << "ContentService.registerContentObserver reply failed\n";
        return false;
    }
    uint32_t content_observer_exception{};
    std::memcpy(&content_observer_exception, content_observer_reply.data(),
                sizeof(content_observer_exception));
    if (content_observer_exception != 0) return false;

    auto malformed_content_observer_request =
        request_for(u"android.content.IContentService");
    ParcelWriter malformed_content_observer_writer(malformed_content_observer_request);
    malformed_content_observer_writer.WriteU32(1);
    malformed_content_observer_writer.WriteU32(1);
    malformed_content_observer_writer.WriteString8("content://settings/system");
    malformed_content_observer_writer.WriteU32(1);
    if (BuiltinContentService::Reply(2, malformed_content_observer_request,
                                     content_observer_reply)) {
        std::cerr << "ContentService accepted a truncated observer Binder\n";
        return false;
    }

    auto open_session_request = request_for(u"android.view.IWindowManager");
    ParcelWriter open_session_writer(open_session_request);
    open_session_writer.WriteU32(kernel::binder_object_type);
    open_session_writer.WriteU32(kernel::flat_binder_flag_accepts_fds);
    open_session_writer.WriteU64(0x1234);
    open_session_writer.WriteU64(0x5678);
    open_session_writer.WriteU32(12);
    std::vector<std::byte> open_session_reply;
    uint64_t open_session_data_size{}, open_session_offsets_size{}, open_session_offsets_offset{};
    if (!BuiltinWindowManager::ReplyWithController(4, open_session_request, 0x42,
            open_session_reply, open_session_data_size, open_session_offsets_size,
            open_session_offsets_offset)) {
        std::cerr << "WindowManager.openSession reply failed\n";
        return false;
    }
    uint32_t open_session_exception{}, session_object_type{}, session_object_flags{}, session_handle{};
    uint64_t session_target{}, session_cookie{}, session_object_offset{};
    uint32_t session_object_stability{};
    std::memcpy(&open_session_exception, open_session_reply.data(), sizeof(uint32_t));
    std::memcpy(&session_object_type, open_session_reply.data() + 4, sizeof(uint32_t));
    std::memcpy(&session_object_flags, open_session_reply.data() + 8, sizeof(uint32_t));
    std::memcpy(&session_target, open_session_reply.data() + 12, sizeof(uint64_t));
    std::memcpy(&session_handle, &session_target, sizeof(uint32_t));
    std::memcpy(&session_cookie, open_session_reply.data() + 20, sizeof(uint64_t));
    std::memcpy(&session_object_stability, open_session_reply.data() + 28, sizeof(uint32_t));
    std::memcpy(&session_object_offset, open_session_reply.data() + 32, sizeof(uint64_t));
    if (open_session_exception != 0 ||
        session_object_type != kernel::handle_object_type ||
        session_object_flags != 0 || session_handle != 0x42 || session_cookie != 0 ||
        session_object_stability != 12 || open_session_data_size != 32 ||
        open_session_offsets_size != sizeof(uint64_t) ||
        open_session_offsets_offset != 32 || session_object_offset != 4 ||
        open_session_reply.size() != 40) {
        std::cerr << "WindowManager.openSession Binder object has an invalid wire layout\n";
        return false;
    }

    auto add_window_request = request_for(u"android.view.IWindowSession");
    ParcelWriter add_window_writer(add_window_request);
    for (uint32_t index = 0; index < 96; ++index)
        add_window_writer.WriteU32(index == 0 ? kernel::binder_object_type : 0);
    std::vector<std::byte> add_window_reply;
    if (!BuiltinWindowSession::Reply(2, add_window_request, add_window_reply)) {
        std::cerr << "WindowSession.addToDisplayAsUser reply failed\n";
        return false;
    }
    ParcelReader add_window_reader(add_window_reply);
    const auto add_window_exception = add_window_reader.ReadU32();
    const auto add_window_result_present = add_window_reader.ReadU32();
    const auto add_window_parcelable_size = add_window_reader.ReadU32();
    const auto relayout_result_present = add_window_reader.ReadU32();
    std::array<uint32_t, 4> add_window_result_tail{};
    if (add_window_reply.size() >= sizeof(add_window_result_tail)) {
        std::memcpy(add_window_result_tail.data(),
                    add_window_reply.data() + add_window_reply.size() -
                        sizeof(add_window_result_tail),
                    sizeof(add_window_result_tail));
    }
    if (!add_window_exception || *add_window_exception.value != 0 ||
        !add_window_result_present || *add_window_result_present.value != 1 ||
        !add_window_parcelable_size ||
        *add_window_parcelable_size.value != add_window_reply.size() - 8 ||
        !relayout_result_present || *relayout_result_present.value != 1 ||
        add_window_result_tail != std::array<uint32_t, 4>{0, 1, 1, 0}) {
        std::cerr << "WindowSession.addToDisplayAsUser returned an invalid Android 17 "
                     "AddWindowResult parcel\n";
        return false;
    }
    auto malformed_add_window_request = request_for(u"android.view.IWindowSession");
    std::vector<std::byte> malformed_add_window_reply;
    if (BuiltinWindowSession::Reply(2, malformed_add_window_request, malformed_add_window_reply)) {
        std::cerr << "WindowSession accepted a truncated addToDisplayAsUser request\n";
        return false;
    }

    auto relayout_request = request_for(u"android.view.IWindowSession");
    ParcelWriter relayout_request_writer(relayout_request);
    for (uint32_t index = 0; index < 96; ++index)
        relayout_request_writer.WriteU32(index == 0 ? kernel::binder_object_type : 0);
    std::vector<std::byte> relayout_reply;
    if (!BuiltinWindowSession::Reply(4, relayout_request, relayout_reply) ||
        relayout_reply.size() + 24 != add_window_reply.size()) {
        std::cerr << "WindowSession.relayout returned an invalid Android 17 "
                     "out-parameter layout\n";
        return false;
    }
    uint32_t relayout_exception{}, relayout_flags{}, frame_left{}, frame_top{};
    std::memcpy(&relayout_exception, relayout_reply.data(), sizeof(uint32_t));
    std::memcpy(&relayout_flags, relayout_reply.data() + 4, sizeof(uint32_t));
    std::memcpy(&frame_left, relayout_reply.data() + 8, sizeof(uint32_t));
    std::memcpy(&frame_top, relayout_reply.data() + 12, sizeof(uint32_t));
    if (relayout_exception != 0 || relayout_flags != 0 ||
        frame_left != 0 || frame_top != 0) {
        std::cerr << "WindowSession.relayout returned an invalid result header/frame\n";
        return false;
    }

    std::vector<std::byte> relayout_async_reply;
    if (!BuiltinWindowSession::Reply(5, relayout_request, relayout_async_reply) ||
        !relayout_async_reply.empty()) {
        std::cerr << "WindowSession.relayoutAsync emitted a reply for an oneway call\n";
        return false;
    }

    auto back_callback_request = request_for(u"android.view.IWindowSession");
    ParcelWriter back_callback_writer(back_callback_request);
    for (uint32_t index = 0; index < 8; ++index)
        back_callback_writer.WriteU32(index == 0 ? kernel::binder_object_type : 0);
    std::vector<std::byte> back_callback_reply;
    if (!BuiltinWindowSession::Reply(37, back_callback_request, back_callback_reply) ||
        !back_callback_reply.empty()) {
        std::cerr << "WindowSession.setOnBackInvokedCallbackInfo one-way dispatch failed\n";
        return false;
    }
    auto malformed_back_callback_request = request_for(u"android.view.IWindowSession");
    ParcelWriter malformed_back_callback_writer(malformed_back_callback_request);
    malformed_back_callback_writer.WriteU32(kernel::binder_object_type);
    if (BuiltinWindowSession::Reply(37, malformed_back_callback_request,
                                    back_callback_reply)) {
        std::cerr << "WindowSession accepted a truncated back callback update\n";
        return false;
    }

    auto user_request = request_for(u"android.os.IUserManager");
    ParcelWriter user_writer(user_request);
    user_writer.WriteU32(0);
    std::vector<std::byte> user_reply;
    if (!BuiltinUserManager::Reply(90, user_request, user_reply) ||
        user_reply.size() != 2 * sizeof(uint32_t)) return false;
    uint32_t user_exception_marker{}, user_unlocked{};
    std::memcpy(&user_exception_marker, user_reply.data(), sizeof(user_exception_marker));
    std::memcpy(&user_unlocked, user_reply.data() + sizeof(user_exception_marker),
                sizeof(user_unlocked));
    if (user_exception_marker != 0 || user_unlocked != 1) return false;

    auto headless_request = request_for(u"android.os.IUserManager");
    std::vector<std::byte> headless_reply;
    if (!BuiltinUserManager::Reply(34, headless_request, headless_reply) ||
        headless_reply.size() != 2 * sizeof(uint32_t)) {
        std::cerr << "UserManager headless-mode reply failed\n";
        return false;
    }
    uint32_t headless_exception_marker{}, headless_mode{};
    std::memcpy(&headless_exception_marker, headless_reply.data(), sizeof(uint32_t));
    std::memcpy(&headless_mode, headless_reply.data() + sizeof(uint32_t), sizeof(uint32_t));
    if (headless_exception_marker != 0 || headless_mode != 0) {
        std::cerr << "UserManager headless-mode reply fields are invalid\n";
        return false;
    }

    auto profile_request = request_for(u"android.os.IUserManager");
    ParcelWriter profile_writer(profile_request);
    profile_writer.WriteU32(0);
    std::vector<std::byte> profile_reply;
    if (!BuiltinUserManager::Reply(74, profile_request, profile_reply) ||
        profile_reply.size() != 12) {
        std::cerr << "UserManager profile-type reply failed: bytes=" << profile_reply.size() << '\n';
        return false;
    }
    uint32_t profile_exception_marker{}, profile_length{};
    std::memcpy(&profile_exception_marker, profile_reply.data(), sizeof(uint32_t));
    std::memcpy(&profile_length, profile_reply.data() + sizeof(uint32_t), sizeof(uint32_t));
    if (profile_exception_marker != 0 || profile_length != 0) {
        std::cerr << "UserManager profile-type reply fields are invalid\n";
        return false;
    }

    auto app_locales_request = request_for(u"android.app.ILocaleManager");
    ParcelWriter app_locales_writer(app_locales_request);
    app_locales_writer.WriteString16(u"org.breezyweather");
    app_locales_writer.WriteU32(0);
    std::vector<std::byte> app_locales_reply;
    if (!BuiltinLocaleManager::Reply(2, app_locales_request, app_locales_reply)) {
        std::cerr << "LocaleManager getApplicationLocales reply failed\n";
        return false;
    }
    ParcelReader app_locales_reader(app_locales_reply);
    const auto app_locales_exception = app_locales_reader.ReadU32();
    const auto app_locales_present = app_locales_reader.ReadU32();
    const auto app_locales_tags = app_locales_reader.ReadString8();
    if (!app_locales_exception || *app_locales_exception.value != 0 ||
        !app_locales_present || *app_locales_present.value != 1 ||
        !app_locales_tags || !app_locales_tags.value->empty()) {
        std::cerr << "LocaleManager app locale Parcelable has an invalid wire layout\n";
        return false;
    }

    const auto system_locales_request = request_for(u"android.app.ILocaleManager");
    std::vector<std::byte> system_locales_reply;
    if (!BuiltinLocaleManager::Reply(3, system_locales_request, system_locales_reply)) {
        std::cerr << "LocaleManager getSystemLocales reply failed\n";
        return false;
    }
    ParcelReader system_locales_reader(system_locales_reply);
    const auto system_locales_exception = system_locales_reader.ReadU32();
    const auto system_locales_present = system_locales_reader.ReadU32();
    const auto system_locales_tags = system_locales_reader.ReadString8();
    if (!system_locales_exception || *system_locales_exception.value != 0 ||
        !system_locales_present || *system_locales_present.value != 1 ||
        !system_locales_tags || system_locales_tags.value->empty()) {
        std::cerr << "LocaleManager system locale Parcelable has an invalid wire layout\n";
        return false;
    }

    auto sensor_request = request_for(u"android.gui.SensorServer");
    ParcelWriter sensor_request_writer(sensor_request);
    sensor_request_writer.WriteString16(u"org.breezyweather");
    std::vector<std::byte> sensor_reply;
    if (!BuiltinSensorServer::Reply(1, sensor_request, sensor_reply) ||
        sensor_reply.size() != sizeof(uint32_t)) {
        std::cerr << "SensorServer empty sensor-list reply failed\n";
        return false;
    }
    uint32_t sensor_count = UINT32_MAX;
    std::memcpy(&sensor_count, sensor_reply.data(), sizeof(sensor_count));
    if (sensor_count != 0) {
        std::cerr << "SensorServer reported a nonempty sensor list\n";
        return false;
    }

    auto runtime_sensor_request = request_for(u"android.gui.SensorServer");
    ParcelWriter runtime_sensor_writer(runtime_sensor_request);
    runtime_sensor_writer.WriteString16(u"org.breezyweather");
    runtime_sensor_writer.WriteU32(0);
    std::vector<std::byte> runtime_sensor_reply;
    if (!BuiltinSensorServer::Reply(7, runtime_sensor_request, runtime_sensor_reply) ||
        runtime_sensor_reply.size() != sizeof(uint32_t)) {
        std::cerr << "SensorServer runtime sensor-list reply failed\n";
        return false;
    }
    std::memcpy(&sensor_count, runtime_sensor_reply.data(), sizeof(sensor_count));
    if (sensor_count != 0) {
        std::cerr << "SensorServer reported a runtime sensor\n";
        return false;
    }

    auto malformed_sensor_request = request_for(u"android.gui.NotSensorServer");
    if (BuiltinSensorServer::Reply(1, malformed_sensor_request, sensor_reply)) {
        std::cerr << "SensorServer accepted a mismatched descriptor\n";
        return false;
    }

    auto content_provider_request = request_for(u"android.app.IActivityManager");
    append_test_u32(content_provider_request, 0x73622a85); // IApplicationThread Binder.
    append_test_u32(content_provider_request, 0);
    append_test_u64(content_provider_request, 0);
    append_test_u64(content_provider_request, 0);
    append_test_u32(content_provider_request, 12); // Binder SYSTEM stability.
    append_test_string16(content_provider_request, u"org.breezyweather");
    append_test_string16(content_provider_request, u"androidx.startup.InitializationProvider");
    append_test_u32(content_provider_request, 0);
    append_test_u32(content_provider_request, 1);
    std::vector<std::byte> content_provider_reply;
    uint64_t data_size{}, offsets_size{}, offsets_offset{};
    if (!BuiltinActivityManager::ReplyWithController(35, content_provider_request, 0,
            content_provider_reply, data_size, offsets_size, offsets_offset) ||
        data_size != 8 || offsets_size != 0 || content_provider_reply.size() != 8) {
        std::cerr << "ActivityManager getContentProvider wire reply failed: data="
                  << data_size << " offsets=" << offsets_size << " bytes="
                  << content_provider_reply.size() << '\n';
        return false;
    }
    uint32_t provider_exception{}, provider_present{};
    std::memcpy(&provider_exception, content_provider_reply.data(), sizeof(uint32_t));
    std::memcpy(&provider_present, content_provider_reply.data() + sizeof(uint32_t), sizeof(uint32_t));
    if (provider_exception != 0 || provider_present != 0) {
        std::cerr << "ActivityManager null provider markers are invalid\n";
        return false;
    }

    auto sticky_intent_request = request_for(u"android.app.IActivityManager");
    append_test_u32(sticky_intent_request, 0x73622a85); // IApplicationThread Binder.
    append_test_u32(sticky_intent_request, 0);
    append_test_u64(sticky_intent_request, 0);
    append_test_u64(sticky_intent_request, 0);
    append_test_string16(sticky_intent_request, u"org.breezyweather");
    append_test_u32(sticky_intent_request, UINT32_MAX); // Nullable calling feature ID.
    append_test_string16(sticky_intent_request, u"null"); // Sticky query receiver ID.
    append_test_u32(sticky_intent_request, 0x73622a85); // Null IIntentReceiver Binder.
    append_test_u32(sticky_intent_request, 0);
    append_test_u64(sticky_intent_request, 0);
    append_test_u64(sticky_intent_request, 0);
    append_test_u32(sticky_intent_request, 1); // IntentFilter present.
    append_test_u32(sticky_intent_request, 0); // Opaque filter payload.
    append_test_u32(sticky_intent_request, UINT32_MAX); // No broadcast permission.
    append_test_u32(sticky_intent_request, 0); // User 0.
    append_test_u32(sticky_intent_request, 0); // No receiver flags.
    std::vector<std::byte> sticky_intent_reply;
    if (BuiltinActivityManager::ReplyWithController(2, sticky_intent_request, 0,
            sticky_intent_reply, data_size, offsets_size, offsets_offset)) {
        std::cerr << "ActivityManager accepted a non-AOSP registerReceiverWithFeature code\n";
        return false;
    }
    if (!BuiltinActivityManager::ReplyWithController(22, sticky_intent_request, 0,
            sticky_intent_reply, data_size, offsets_size, offsets_offset) ||
        data_size != 8 || offsets_size != 0 || sticky_intent_reply.size() != 8) {
        std::cerr << "ActivityManager sticky Intent query reply failed\n";
        return false;
    }
    uint32_t sticky_exception{}, sticky_intent_present{};
    std::memcpy(&sticky_exception, sticky_intent_reply.data(), sizeof(uint32_t));
    std::memcpy(&sticky_intent_present,
                sticky_intent_reply.data() + sizeof(uint32_t), sizeof(uint32_t));
    if (sticky_exception != 0 || sticky_intent_present != 0) {
        std::cerr << "ActivityManager returned an invalid null sticky Intent\n";
        return false;
    }

    auto intent_sender_request = request_for(u"android.app.IActivityManager");
    std::vector<std::byte> intent_sender_reply;
    if (!BuiltinActivityManager::ReplyWithController(71, intent_sender_request, 0,
            intent_sender_reply, data_size, offsets_size, offsets_offset) ||
        data_size != 32 || offsets_size != sizeof(uint64_t) ||
        offsets_offset != data_size || intent_sender_reply.size() != data_size + offsets_size) {
        std::cerr << "ActivityManager null IntentSender wire reply failed: data="
                  << data_size << " offsets=" << offsets_size << " offset="
                  << offsets_offset << " bytes=" << intent_sender_reply.size() << '\n';
        return false;
    }
    uint32_t binder_type{}, binder_stability{};
    std::memcpy(&binder_type, intent_sender_reply.data() + 4, sizeof(uint32_t));
    std::memcpy(&binder_stability, intent_sender_reply.data() + 28, sizeof(uint32_t));
    if (binder_type != 0x73622a85 || binder_stability != 0) {
        std::cerr << "ActivityManager null IntentSender object is invalid\n";
        return false;
    }

    auto permission_request = request_for(u"android.app.IActivityManager");
    ParcelWriter permission_writer(permission_request);
    permission_writer.WriteString16(u"android.permission.CAMERA");
    permission_writer.WriteU32(1234);
    permission_writer.WriteU32(10123);
    permission_writer.WriteU32(0);
    std::vector<std::byte> permission_reply;
    if (!BuiltinActivityManager::ReplyWithController(264, permission_request, 0,
            permission_reply, data_size, offsets_size, offsets_offset) ||
        data_size != 8 || offsets_size != 0 || permission_reply.size() != 8)
        return false;
    uint32_t permission_exception{}, permission_result{};
    std::memcpy(&permission_exception, permission_reply.data(), sizeof(uint32_t));
    std::memcpy(&permission_result, permission_reply.data() + sizeof(uint32_t), sizeof(uint32_t));
    auto exit_reasons_request = request_for(u"android.app.IActivityManager");
    append_test_u32(exit_reasons_request, UINT32_MAX); // nullable package filter
    append_test_u32(exit_reasons_request, 0);
    append_test_u32(exit_reasons_request, 16);
    append_test_u32(exit_reasons_request, 0);
    std::vector<std::byte> exit_reasons_reply;
    if (!BuiltinActivityManager::ReplyWithController(235, exit_reasons_request, 0,
            exit_reasons_reply, data_size, offsets_size, offsets_offset) ||
        data_size != 8 || offsets_size != 0 || exit_reasons_reply.size() != 8) {
        std::cerr << "ActivityManager empty historical-exit reply failed\n";
        return false;
    }
    uint32_t exit_reasons_exception{}, exit_reasons_count{};
    std::memcpy(&exit_reasons_exception, exit_reasons_reply.data(), sizeof(uint32_t));
    std::memcpy(&exit_reasons_count, exit_reasons_reply.data() + sizeof(uint32_t),
                sizeof(uint32_t));
    if (exit_reasons_exception != 0 || exit_reasons_count != 0) return false;
    return permission_exception == 0 && permission_result == UINT32_MAX;
}

bool desktop_state_creates_independent_tasks() {
    using namespace winand::ipc;
    DesktopState state;
    DesktopTaskSpec spec{};
    spec.client_id = 41;
    spec.display_id = 0;
    spec.package_name = "org.example.weather";
    spec.task_affinity = "org.example.weather";
    spec.activity_component = "org.example.weather/.MainActivity";

    const auto first = state.CreateTask(spec);
    const auto second = state.CreateTask(spec);
    const auto tasks = state.Snapshot(0);
    return first && second && first->task_id != second->task_id &&
        first->client_id == second->client_id && first->activity_stack.size() == 1 &&
        first->activity_stack.front() == spec.activity_component && tasks.size() == 2;
}

bool desktop_state_applies_window_transitions() {
    using namespace winand::ipc;
    DesktopState state;
    DesktopTaskSpec spec{};
    spec.client_id = 42;
    spec.package_name = "org.example.editor";
    spec.task_affinity = spec.package_name;
    spec.activity_component = "org.example.editor/.MainActivity";
    const auto first = state.CreateTask(spec);
    const auto second = state.CreateTask(spec);
    if (!first || !second) return false;

    const auto current_first = state.FindTask(first->task_id);
    if (!current_first) return false;
    const DesktopBounds bounds{64, 48, 864, 648};
    if (!state.UpdateWindow(first->task_id, current_first->generation,
            DesktopWindowingMode::Freeform, bounds)) return false;
    const auto resized = state.FindTask(first->task_id);
    if (!resized || resized->windowing_mode != DesktopWindowingMode::Freeform ||
        resized->bounds != bounds || resized->generation <= current_first->generation ||
        !resized->visible) return false;
    if (!state.SetFocusedTask(resized->task_id, resized->generation)) return false;

    const auto focused = state.FindTask(first->task_id);
    const auto background = state.FindTask(second->task_id);
    if (!focused || !background || !focused->focused || background->focused ||
        focused->z_order <= background->z_order ||
        !state.SetVisible(focused->task_id, focused->generation, false)) return false;
    const auto minimized = state.FindTask(focused->task_id);
    const auto foreground = state.FindTask(background->task_id);
    return minimized && foreground && !minimized->visible && !minimized->focused &&
        foreground->visible && foreground->focused;
}

bool desktop_state_rejects_stale_generation() {
    using namespace winand::ipc;
    DesktopState state;
    DesktopTaskSpec spec{};
    spec.client_id = 43;
    spec.package_name = "org.example.reader";
    spec.task_affinity = spec.package_name;
    spec.activity_component = "org.example.reader/.MainActivity";
    const auto task = state.CreateTask(spec);
    if (!task || task->generation == 0 ||
        state.UpdateWindow(task->task_id, task->generation - 1,
            DesktopWindowingMode::Freeform, {20, 20, 620, 820})) return false;
    const auto unchanged = state.FindTask(task->task_id);
    return unchanged && unchanged->generation == task->generation &&
        unchanged->windowing_mode == task->windowing_mode &&
        unchanged->bounds == task->bounds;
}

bool desktop_state_honors_multi_instance_policy() {
    using namespace winand::ipc;
    DesktopState state;
    DesktopTaskSpec spec{};
    spec.client_id = 44;
    spec.package_name = "org.example.notes";
    spec.task_affinity = spec.package_name;
    spec.activity_component = "org.example.notes/.MainActivity";
    spec.supports_multiple_instances = false;
    const auto first = state.CreateTask(spec);
    spec.task_affinity = "org.example.notes.secondary";
    const auto reused = state.CreateTask(spec);
    const auto tasks = state.Snapshot(0);
    if (!first || !reused || first->task_id != reused->task_id ||
        tasks.size() != 1 || !tasks.front().focused) return false;

    DesktopState launch_mode_state;
    spec.supports_multiple_instances = true;
    spec.launch_mode = DesktopLaunchMode::SingleTask;
    const auto single_task = launch_mode_state.CreateTask(spec);
    const auto single_task_reuse = launch_mode_state.CreateTask(spec);
    return single_task && single_task_reuse &&
        single_task->task_id == single_task_reuse->task_id &&
        launch_mode_state.Snapshot(0).size() == 1;
}

bool desktop_state_rejects_invalid_task_identity_and_bounds() {
    using namespace winand::ipc;
    DesktopState state;
    DesktopTaskSpec spec{};
    spec.client_id = 47;
    spec.package_name = "org.example.clock";
    spec.task_affinity = spec.package_name;
    spec.activity_component = "org.example.clock/.MainActivity";
    if (!state.CreateTask(spec)) return false;

    auto invalid = spec;
    invalid.client_id = 0;
    if (state.CreateTask(invalid)) return false;
    invalid = spec;
    invalid.display_id = 1;
    if (state.CreateTask(invalid)) return false;
    invalid = spec;
    invalid.bounds = {100, 100, 50, 200};
    if (state.CreateTask(invalid)) return false;
    invalid = spec;
    invalid.activity_component.clear();
    if (state.CreateTask(invalid)) return false;
    return state.Snapshot().size() == 1;
}

bool desktop_state_removes_tasks_when_client_exits() {
    using namespace winand::ipc;
    DesktopState state;
    DesktopTaskSpec owned{};
    owned.client_id = 45;
    owned.package_name = "org.example.mail";
    owned.task_affinity = owned.package_name;
    owned.activity_component = "org.example.mail/.InboxActivity";
    const auto owned_first = state.CreateTask(owned);
    const auto owned_second = state.CreateTask(owned);
    DesktopTaskSpec other = owned;
    other.client_id = 46;
    other.package_name = "org.example.calendar";
    other.task_affinity = other.package_name;
    other.activity_component = "org.example.calendar/.AgendaActivity";
    const auto other_task = state.CreateTask(other);
    if (!owned_first || !owned_second || !other_task) return false;

    state.RemoveClient(45);
    const auto tasks = state.Snapshot(0);
    return tasks.size() == 1 && tasks.front().task_id == other_task->task_id &&
        tasks.front().client_id == 46;
}

std::wstring desktop_test_event_name(std::wstring_view alias, std::wstring_view suffix) {
    return std::wstring(alias) + L"\\DesktopTransportTest_" + std::wstring(suffix);
}

class DesktopTestEvents {
public:
    explicit DesktopTestEvents(std::wstring_view alias) {
        ready_name = desktop_test_event_name(alias, L"Ready");
        proceed_name = desktop_test_event_name(alias, L"Proceed");
        done_name = desktop_test_event_name(alias, L"Done");
        release_name = desktop_test_event_name(alias, L"Release");
        ready = CreateEventW(nullptr, TRUE, FALSE, ready_name.c_str());
        proceed = CreateEventW(nullptr, TRUE, FALSE, proceed_name.c_str());
        done = CreateEventW(nullptr, TRUE, FALSE, done_name.c_str());
        release = CreateEventW(nullptr, TRUE, FALSE, release_name.c_str());
    }
    ~DesktopTestEvents() {
        if (ready) CloseHandle(ready);
        if (proceed) CloseHandle(proceed);
        if (done) CloseHandle(done);
        if (release) CloseHandle(release);
    }
    bool valid() const noexcept { return ready && proceed && done && release; }

    std::wstring ready_name;
    std::wstring proceed_name;
    std::wstring done_name;
    std::wstring release_name;
    HANDLE ready{};
    HANDLE proceed{};
    HANDLE done{};
    HANDLE release{};
};

int run_desktop_channel_child(int argc, wchar_t** argv) {
    if (argc != 10) return 2;
    const std::filesystem::path runtime(argv[2]);
    const std::wstring_view mode(argv[3]);
    const auto slot = static_cast<uint32_t>(std::wcstoul(argv[4], nullptr, 10));
    const auto generation = static_cast<uint32_t>(std::wcstoul(argv[5], nullptr, 10));
    const auto identity = winand::ipc::ResolveRuntimeIdentity(runtime);
    auto name_space = winand::ipc::PrivateNamespace::OpenOrCreate(identity);
    if (!name_space.native_handle()) return 3;
    HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, argv[6]);
    HANDLE proceed = OpenEventW(SYNCHRONIZE, FALSE, argv[7]);
    HANDLE done = OpenEventW(EVENT_MODIFY_STATE, FALSE, argv[8]);
    HANDLE release = OpenEventW(SYNCHRONIZE, FALSE, argv[9]);
    if (!ready || !proceed || !done || !release) return 4;
    auto channel = winand::ipc::DesktopTransportClient::Create(identity.alias_prefix,
        slot, generation, GetCurrentProcessId());
    if (!SetEvent(ready) || WaitForSingleObject(proceed, 5000) != WAIT_OBJECT_0) return 5;

    using winand::ipc::DesktopInputKind;
    using winand::ipc::DesktopRequestKind;
    using winand::ipc::DesktopRequestRecord;
    using winand::ipc::DesktopTransportResult;
    if (mode == L"hold-mutex") {
        const HANDLE mutex = winand::ipc::DesktopTransportTestPeer::Mutex(channel);
        const DWORD wait = WaitForSingleObject(mutex, 5000);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return 6;
        SetEvent(done);
        Sleep(INFINITE);
        return 7;
    }

    const auto send_input = [&](DesktopInputKind kind, uint32_t code, int32_t x = 0,
                                DWORD timeout = 1000) {
        DesktopRequestRecord record{};
        record.kind = DesktopRequestKind::Input;
        record.input_kind = kind;
        record.code = code;
        record.value_x = x;
        return channel.SendRequest(record, timeout);
    };

    bool success = true;
    if (mode == L"ordered") {
        success = send_input(DesktopInputKind::Key, 10) == DesktopTransportResult::Success &&
            send_input(DesktopInputKind::PointerButton, 1) == DesktopTransportResult::Success &&
            send_input(DesktopInputKind::PointerMove, 0, 10) == DesktopTransportResult::Success &&
            send_input(DesktopInputKind::PointerMove, 0, 20) == DesktopTransportResult::Coalesced &&
            send_input(DesktopInputKind::Key, 11) == DesktopTransportResult::Success;
    } else if (mode == L"concurrent") {
        std::array<std::thread, 4> senders;
        std::array<bool, 4> results{};
        for (uint32_t worker = 0; worker < senders.size(); ++worker) {
            senders[worker] = std::thread([&, worker] {
                results[worker] = true;
                for (uint32_t index = 0; index < 8; ++index) {
                    const auto result = send_input(DesktopInputKind::Key,
                        worker * 100 + index);
                    if (result != DesktopTransportResult::Success) results[worker] = false;
                }
            });
        }
        for (auto& sender : senders) sender.join();
        success = std::all_of(results.begin(), results.end(), [](bool result) { return result; });
    } else if (mode == L"queue-full" || mode == L"wait-space") {
        for (uint32_t index = 0; index < winand::ipc::desktop_transport_queue_capacity; ++index) {
            if (send_input(DesktopInputKind::Key, index) != DesktopTransportResult::Success) {
                success = false;
                break;
            }
        }
        SetEvent(done);
        DesktopRequestRecord extra{};
        extra.kind = DesktopRequestKind::Input;
        extra.input_kind = DesktopInputKind::Key;
        extra.code = 999;
        if (mode == L"queue-full") {
            success = success && channel.SendRequest(extra, 150) == DesktopTransportResult::QueueFull;
        } else {
            static_cast<void>(channel.SendRequest(extra, INFINITE));
            return 8;
        }
    } else {
        return 9;
    }

    if (!success || !SetEvent(done) || WaitForSingleObject(release, 10000) != WAIT_OBJECT_0)
        return 10;
    CloseHandle(ready);
    CloseHandle(proceed);
    CloseHandle(done);
    CloseHandle(release);
    return 0;
}

bool run_desktop_channel_process(std::wstring_view mode,
    const std::filesystem::path& runtime, DesktopTestEvents& events,
    PROCESS_INFORMATION& process) {
    wchar_t executable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (!length || length >= MAX_PATH || !events.valid()) return false;
    std::wstring command = quote_argument(executable) + L" --desktop-channel " +
        quote_argument(runtime.wstring()) + L" " + quote_argument(mode) +
        L" 1 1 " + quote_argument(events.ready_name) + L" " +
        quote_argument(events.proceed_name) + L" " + quote_argument(events.done_name) +
        L" " + quote_argument(events.release_name);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    return CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != FALSE;
}

bool desktop_transport_moves_ordered_records_across_processes() {
    using namespace winand::ipc;
    TemporaryInstallations installs;
    if (!installs.valid()) return false;
    const auto identity = ResolveRuntimeIdentity(installs.first());
    auto name_space = PrivateNamespace::OpenOrCreate(identity);
    DesktopTestEvents events(identity.alias_prefix);
    PROCESS_INFORMATION process{};
    if (!events.valid() || !run_desktop_channel_process(L"ordered", installs.first(), events, process))
        return false;
    CloseHandle(process.hThread);
    bool valid = WaitForSingleObject(events.ready, 5000) == WAIT_OBJECT_0;
    DesktopTransportServer server;
    if (valid) {
        try { server = DesktopTransportServer::Open(identity.alias_prefix, 1, 1, process.dwProcessId); }
        catch (...) { valid = false; }
    }
    if (valid) SetEvent(events.proceed);
    valid = valid && WaitForSingleObject(events.done, 5000) == WAIT_OBJECT_0;

    const std::array<DesktopInputKind, 4> expected_kind{
        DesktopInputKind::Key, DesktopInputKind::PointerButton,
        DesktopInputKind::PointerMove, DesktopInputKind::Key};
    const std::array<uint32_t, 4> expected_code{10, 1, 0, 11};
    uint64_t previous_sequence = 0;
    for (size_t index = 0; valid && index < expected_kind.size(); ++index) {
        DesktopRequestRecord record{};
        valid = server.ReceiveRequest(record, 1000) == DesktopTransportResult::Success &&
            record.kind == DesktopRequestKind::Input && record.input_kind == expected_kind[index] &&
            record.code == expected_code[index] && record.sequence > previous_sequence;
        if (index == 2) valid = valid && record.value_x == 20;
        previous_sequence = record.sequence;
    }
    DesktopRequestRecord empty{};
    valid = valid && server.ReceiveRequest(empty) == DesktopTransportResult::Empty;
    SetEvent(events.release);
    const DWORD waited = WaitForSingleObject(process.hProcess, 5000);
    DWORD exit_code = 1;
    if (waited == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &exit_code);
    else TerminateProcess(process.hProcess, ERROR_TIMEOUT);
    CloseHandle(process.hProcess);
    return valid && waited == WAIT_OBJECT_0 && exit_code == 0;
}

bool desktop_transport_serializes_concurrent_cross_process_senders() {
    using namespace winand::ipc;
    TemporaryInstallations installs;
    if (!installs.valid()) return false;
    const auto identity = ResolveRuntimeIdentity(installs.first());
    auto name_space = PrivateNamespace::OpenOrCreate(identity);
    DesktopTestEvents events(identity.alias_prefix);
    PROCESS_INFORMATION process{};
    if (!events.valid() || !run_desktop_channel_process(L"concurrent", installs.first(), events, process))
        return false;
    CloseHandle(process.hThread);
    bool valid = WaitForSingleObject(events.ready, 5000) == WAIT_OBJECT_0;
    DesktopTransportServer server;
    if (valid) {
        try { server = DesktopTransportServer::Open(identity.alias_prefix, 1, 1, process.dwProcessId); }
        catch (...) { valid = false; }
    }
    if (valid) SetEvent(events.proceed);
    valid = valid && WaitForSingleObject(events.done, 5000) == WAIT_OBJECT_0;
    std::array<bool, 400> seen{};
    uint64_t previous_sequence = 0;
    for (size_t index = 0; valid && index < 32; ++index) {
        DesktopRequestRecord record{};
        valid = server.ReceiveRequest(record, 1000) == DesktopTransportResult::Success &&
            record.sequence > previous_sequence && record.code < seen.size() && !seen[record.code];
        if (valid) {
            seen[record.code] = true;
            previous_sequence = record.sequence;
        }
    }
    for (uint32_t worker = 0; valid && worker < 4; ++worker)
        for (uint32_t index = 0; index < 8; ++index)
            valid = valid && seen[worker * 100 + index];
    SetEvent(events.release);
    const DWORD waited = WaitForSingleObject(process.hProcess, 5000);
    DWORD exit_code = 1;
    if (waited == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &exit_code);
    else TerminateProcess(process.hProcess, ERROR_TIMEOUT);
    CloseHandle(process.hProcess);
    return valid && waited == WAIT_OBJECT_0 && exit_code == 0;
}

bool desktop_transport_applies_backpressure_and_survives_client_exit() {
    using namespace winand::ipc;
    const auto run = [](std::wstring_view mode, bool terminate_child) {
        TemporaryInstallations installs;
        if (!installs.valid()) return false;
        const auto identity = ResolveRuntimeIdentity(installs.first());
        auto name_space = PrivateNamespace::OpenOrCreate(identity);
        DesktopTestEvents events(identity.alias_prefix);
        PROCESS_INFORMATION process{};
        if (!events.valid() || !run_desktop_channel_process(mode, installs.first(), events, process))
            return false;
        CloseHandle(process.hThread);
        bool valid = WaitForSingleObject(events.ready, 5000) == WAIT_OBJECT_0;
        DesktopTransportServer server;
        if (valid) {
            try { server = DesktopTransportServer::Open(identity.alias_prefix, 1, 1, process.dwProcessId); }
            catch (...) { valid = false; }
        }
        if (valid) SetEvent(events.proceed);
        valid = valid && WaitForSingleObject(events.done, 5000) == WAIT_OBJECT_0;
        DWORD exit_code = 1;
        DWORD waited = WAIT_TIMEOUT;
        if (terminate_child) {
            const auto start = GetTickCount64();
            const BOOL terminated = TerminateProcess(process.hProcess, ERROR_CANCELLED);
            waited = WaitForSingleObject(process.hProcess, 2000);
            valid = valid && terminated && waited == WAIT_OBJECT_0 && GetTickCount64() - start < 2000;
        } else {
            SetEvent(events.release);
            waited = WaitForSingleObject(process.hProcess, 5000);
            if (waited == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &exit_code);
            valid = valid && waited == WAIT_OBJECT_0 && exit_code == 0;
        }
        if (mode == L"hold-mutex" && valid) {
            DesktopRequestRecord record{};
            const auto result = server.ReceiveRequest(record);
            valid = result == DesktopTransportResult::Empty;
        }
        if (mode == L"wait-space" && valid) {
            for (size_t index = 0; valid && index < desktop_transport_queue_capacity; ++index) {
                DesktopRequestRecord record{};
                valid = server.ReceiveRequest(record, 1000) == DesktopTransportResult::Success;
            }
        }
        CloseHandle(process.hProcess);
        return valid;
    };

    const bool queue_full = run(L"queue-full", false);
    const bool abandoned_mutex = run(L"hold-mutex", true);
    const bool client_exit = run(L"wait-space", true);
    if (!queue_full) std::cerr << "Desktop queue-full timeout assertion failed\n";
    if (!abandoned_mutex) std::cerr << "Desktop abandoned-mutex recovery assertion failed\n";
    if (!client_exit) std::cerr << "Desktop blocked-client exit assertion failed\n";
    return queue_full && abandoned_mutex && client_exit;
}

bool desktop_transport_rejects_malformed_and_stale_records() {
    using namespace winand::ipc;
    DesktopRequestRecord request{};
    request.sequence = 1;
    request.client_id = 1;
    if (!ValidateDesktopRequestRecord(request)) return false;
    request.size -= 1;
    if (ValidateDesktopRequestRecord(request)) return false;
    request.size = sizeof(request);
    request.sequence = 5;
    return !ValidateDesktopRequestRecord(request, 5);
}

bool desktop_transport_tests_pass() {
    const bool ordered = desktop_transport_moves_ordered_records_across_processes();
    const bool concurrent = desktop_transport_serializes_concurrent_cross_process_senders();
    const bool backpressure = desktop_transport_applies_backpressure_and_survives_client_exit();
    const bool validation = desktop_transport_rejects_malformed_and_stale_records();
    if (!ordered) std::cerr << "Desktop transport ordering/coalescing assertion failed\n";
    if (!concurrent) std::cerr << "Desktop transport concurrent sender assertion failed\n";
    if (!backpressure) std::cerr << "Desktop transport backpressure/client-exit assertion failed\n";
    if (!validation) std::cerr << "Desktop transport malformed/stale record assertion failed\n";
    return ordered && concurrent && backpressure && validation;
}

bool broker_routes_desktop_request(winand::ipc::BrokerLease& lease) {
    using namespace winand::ipc;
    DesktopRequestRecord request{};
    request.kind = DesktopRequestKind::UpdateWindow;
    request.task_id = UINT64_C(0xabc123);
    request.expected_generation = 1;
    request.windowing_mode = DesktopWindowingMode::Freeform;
    request.bounds = {80, 80, 880, 680};
    const auto submitted = lease.desktop_transport().SendRequest(request, 1000);
    if (submitted != DesktopTransportResult::Success) return false;
    DesktopEventRecord response{};
    if (lease.desktop_transport().ReceiveEvent(response, 5000) !=
        DesktopTransportResult::Success) return false;
    if (!(response.kind == DesktopEventKind::Rejected &&
        response.status == ERROR_NOT_FOUND && response.task_id == request.task_id &&
        response.client_id == GetCurrentProcessId() && response.sequence > 0))
        return false;

    DesktopRequestRecord registration{};
    registration.kind = DesktopRequestKind::RegisterRunningTask;
    constexpr std::u16string_view package = u"org.winand.preboot.fixture";
    registration.text_length = static_cast<uint32_t>(package.size());
    std::copy(package.begin(), package.end(), registration.text.begin());
    if (lease.desktop_transport().SendRequest(registration, 1000) != DesktopTransportResult::Success ||
        lease.desktop_transport().ReceiveEvent(response, 5000) != DesktopTransportResult::Success ||
        response.status != ERROR_SUCCESS || !response.task_id)
        return false;
    const auto task = response.task_id;
    DesktopRequestRecord query{};
    query.kind = DesktopRequestKind::QueryRunningTask;
    query.text_length = registration.text_length;
    query.text = registration.text;
    return lease.desktop_transport().SendRequest(query, 1000) == DesktopTransportResult::Success &&
        lease.desktop_transport().ReceiveEvent(response, 5000) == DesktopTransportResult::Success &&
        response.kind == DesktopEventKind::TaskState && response.status == ERROR_SUCCESS &&
        response.task_id == task && response.code == GetCurrentProcessId();
}

std::vector<std::byte> service_manager_transaction(uint32_t code,
                                                    std::span<const std::byte> parcel,
                                                    std::span<const uint64_t> offsets,
                                                    uint32_t target_handle,
                                                    uint32_t transaction_flags) {
    using namespace winand::ipc;
    constexpr uint32_t bc_transaction = 0x40406300;
    BinderTransportRequest header{binder_transport_magic, binder_transport_version,
        binder_transport_write_read, 68, 512};
    std::vector<std::byte> request(sizeof(header) + header.write_bytes);
    std::memcpy(request.data(), &header, sizeof(header));
    std::memcpy(request.data() + sizeof(header), &bc_transaction, sizeof(bc_transaction));
    auto* transaction = request.data() + sizeof(header) + sizeof(bc_transaction);
    std::memcpy(transaction, &target_handle, sizeof(target_handle));
    std::memcpy(transaction + 16, &code, sizeof(code));
    std::memcpy(transaction + 20, &transaction_flags, sizeof(transaction_flags));
    const uint64_t data_size = parcel.size();
    const uint64_t offsets_size = offsets.size_bytes();
    const uint64_t data_offset = parcel.empty() ? 0 : request.size();
    const uint64_t offsets_offset = offsets_size ? data_offset + data_size : 0;
    std::memcpy(transaction + 32, &data_size, sizeof(data_size));
    std::memcpy(transaction + 40, &offsets_size, sizeof(offsets_size));
    std::memcpy(transaction + 48, &data_offset, sizeof(data_offset));
    std::memcpy(transaction + 56, &offsets_offset, sizeof(offsets_offset));
    request.insert(request.end(), parcel.begin(), parcel.end());
    const auto* offset_bytes = reinterpret_cast<const std::byte*>(offsets.data());
    request.insert(request.end(), offset_bytes, offset_bytes + offsets_size);
    return request;
}

bool broker_registers_and_finds_a_local_service(const winand::ipc::BrokerLease& lease) {
    using namespace winand::ipc;
    constexpr std::u16string_view service_manager_descriptor = u"android.os.IServiceManager";
    constexpr std::u16string_view service_name = u"test.winand.echo";
    constexpr uint64_t local_binder = 0x12345678;
    constexpr uint64_t local_cookie = 0x87654321;

    std::vector<std::byte> notification;
    append_test_u32(notification, 0);
    append_test_u32(notification, UINT32_MAX);
    append_test_interface_token(notification, service_manager_descriptor);
    append_test_string16(notification, service_name);
    const uint64_t callback_offset = notification.size();
    append_test_u32(notification, 0x73622a85); // BINDER_TYPE_BINDER
    append_test_u32(notification, 0);
    append_test_u64(notification, 0x11112222);
    append_test_u64(notification, 0x33334444);
    append_test_u32(notification, 12);
    const std::array<uint64_t, 1> notification_offsets{callback_offset};
    const auto registered = lease.Exchange(service_manager_transaction(
        7, notification, notification_offsets));
    if (registered.size() != sizeof(BinderTransportReply) + 72 + sizeof(uint32_t)) {
        std::cerr << "ServiceManager registerForNotifications response size="
                  << registered.size() << '\n';
        return false;
    }
    BinderTransportReply notification_reply{};
    std::memcpy(&notification_reply, registered.data(), sizeof(notification_reply));
    uint32_t notification_exception{};
    std::memcpy(&notification_exception,
                registered.data() + sizeof(notification_reply) + notification_reply.read_bytes,
                sizeof(notification_exception));
    if (notification_reply.status || notification_reply.read_bytes != 72 ||
        notification_reply.payload_bytes != sizeof(uint32_t) || notification_exception != 0) {
        std::cerr << "ServiceManager registerForNotifications status=" << notification_reply.status
                  << " read=" << notification_reply.read_bytes
                  << " payload=" << notification_reply.payload_bytes
                  << " exception=" << notification_exception << '\n';
        return false;
    }

    std::vector<std::byte> registration;
    append_test_u32(registration, 0); // strict-mode policy
    append_test_u32(registration, UINT32_MAX); // work-source UID
    append_test_interface_token(registration, service_manager_descriptor);
    append_test_string16(registration, service_name);
    const uint64_t binder_offset = registration.size();
    append_test_u32(registration, 0x73622a85); // BINDER_TYPE_BINDER
    append_test_u32(registration, 0); // flags
    append_test_u64(registration, local_binder);
    append_test_u64(registration, local_cookie);
    append_test_u32(registration, 12); // SYSTEM Binder stability
    append_test_u32(registration, 0); // allowIsolated
    append_test_u32(registration, 8); // dump priority
    const std::array<uint64_t, 1> registration_offsets{binder_offset};
    const auto added = lease.Exchange(service_manager_transaction(5, registration,
                                                                   registration_offsets));
    if (added.size() != sizeof(BinderTransportReply) + 72 + 4) {
        std::cerr << "ServiceManager add response size=" << added.size() << '\n';
        return false;
    }
    BinderTransportReply add_reply{};
    std::memcpy(&add_reply, added.data(), sizeof(add_reply));
    uint32_t add_status = UINT32_MAX;
    std::memcpy(&add_status, added.data() + sizeof(add_reply) + add_reply.read_bytes,
                sizeof(add_status));
    if (add_reply.status || add_reply.read_bytes != 72 || add_reply.payload_bytes != 4 ||
        add_status != 0) {
        std::cerr << "ServiceManager add status=" << add_reply.status << " read=" << add_reply.read_bytes
                  << " payload=" << add_reply.payload_bytes << " result=" << add_status << '\n';
        return false;
    }

    std::vector<std::byte> declared_request;
    append_test_u32(declared_request, 0);
    append_test_u32(declared_request, UINT32_MAX);
    append_test_interface_token(declared_request, service_manager_descriptor);
    append_test_string16(declared_request, service_name);
    const auto declared = lease.Exchange(service_manager_transaction(9, declared_request, {}));
    if (declared.size() != sizeof(BinderTransportReply) + 72 + 2 * sizeof(uint32_t))
        return false;
    BinderTransportReply declared_reply{};
    std::memcpy(&declared_reply, declared.data(), sizeof(declared_reply));
    uint32_t declaration_value{};
    std::memcpy(&declaration_value,
        declared.data() + sizeof(declared_reply) + declared_reply.read_bytes + sizeof(uint32_t),
        sizeof(declaration_value));
    if (declared_reply.status || declared_reply.read_bytes != 72 ||
        declared_reply.payload_bytes != 2 * sizeof(uint32_t) || declaration_value != 1)
        return false;

    BinderTransportRequest callback_request{binder_transport_magic, binder_transport_version,
        binder_transport_write_read, 0, 512};
    const auto* callback_request_bytes = reinterpret_cast<const std::byte*>(&callback_request);
    const auto callback = lease.Exchange({callback_request_bytes, sizeof(callback_request)});
    if (callback.size() < sizeof(BinderTransportReply) + 68 + 4 + 8) {
        std::cerr << "ServiceManager notification callback response size=" << callback.size() << '\n';
        return false;
    }
    BinderTransportReply callback_reply{};
    std::memcpy(&callback_reply, callback.data(), sizeof(callback_reply));
    uint32_t callback_command{}, callback_code{};
    std::memcpy(&callback_command, callback.data() + sizeof(callback_reply), sizeof(callback_command));
    std::memcpy(&callback_code, callback.data() + sizeof(callback_reply) + 4 + 16,
                sizeof(callback_code));
    if (callback_reply.status || callback_reply.read_bytes != 68 ||
        callback_command != 0x80407202 || callback_code != 1) {
        std::cerr << "ServiceManager notification callback status=" << callback_reply.status
                  << " read=" << callback_reply.read_bytes << " command=0x" << std::hex
                  << callback_command << " code=" << callback_code << std::dec << '\n';
        return false;
    }

    std::vector<std::byte> unregistration;
    append_test_u32(unregistration, 0);
    append_test_u32(unregistration, UINT32_MAX);
    append_test_interface_token(unregistration, service_manager_descriptor);
    append_test_string16(unregistration, service_name);
    const uint64_t unregistration_callback_offset = unregistration.size();
    append_test_u32(unregistration, 0x73622a85);
    append_test_u32(unregistration, 0);
    append_test_u64(unregistration, 0x11112222);
    append_test_u64(unregistration, 0x33334444);
    append_test_u32(unregistration, 12);
    const std::array<uint64_t, 1> unregistration_offsets{unregistration_callback_offset};
    const auto unregistered = lease.Exchange(service_manager_transaction(
        8, unregistration, unregistration_offsets));
    if (unregistered.size() != sizeof(BinderTransportReply) + 72 + sizeof(uint32_t))
        return false;
    BinderTransportReply unregistration_reply{};
    std::memcpy(&unregistration_reply, unregistered.data(), sizeof(unregistration_reply));
    uint32_t unregistration_exception{};
    std::memcpy(&unregistration_exception,
        unregistered.data() + sizeof(unregistration_reply) + unregistration_reply.read_bytes,
        sizeof(unregistration_exception));
    if (unregistration_reply.status || unregistration_reply.read_bytes != 72 ||
        unregistration_reply.payload_bytes != sizeof(uint32_t) || unregistration_exception != 0)
        return false;

    std::vector<std::byte> list_request;
    append_test_u32(list_request, 0);
    append_test_u32(list_request, UINT32_MAX);
    append_test_interface_token(list_request, service_manager_descriptor);
    append_test_u32(list_request, 15); // DUMP_FLAG_PRIORITY_ALL
    const auto listed = lease.Exchange(service_manager_transaction(6, list_request, {}));
    if (listed.size() < sizeof(BinderTransportReply) + 72 + 12) {
        std::cerr << "ServiceManager list response size=" << listed.size() << '\n';
        return false;
    }
    BinderTransportReply list_reply{};
    std::memcpy(&list_reply, listed.data(), sizeof(list_reply));
    if (list_reply.status || list_reply.read_bytes != 72) return false;
    const size_t list_offset = sizeof(list_reply) + list_reply.read_bytes;
    uint32_t listed_count{}, listed_name_length{};
    std::memcpy(&listed_count, listed.data() + list_offset + 4, sizeof(listed_count));
    std::memcpy(&listed_name_length, listed.data() + list_offset + 8, sizeof(listed_name_length));
    if (listed_count != 1 || listed_name_length != service_name.size() ||
        std::memcmp(listed.data() + list_offset + 12, service_name.data(),
                    service_name.size() * sizeof(char16_t)) != 0) return false;

    std::vector<std::byte> lookup;
    append_test_u32(lookup, 0);
    append_test_u32(lookup, UINT32_MAX);
    append_test_interface_token(lookup, service_manager_descriptor);
    append_test_string16(lookup, service_name);
    const auto found = lease.Exchange(service_manager_transaction(4, lookup, {}));
    if (found.size() != sizeof(BinderTransportReply) + 72 + 60) {
        BinderTransportReply failure{};
        if (found.size() >= sizeof(failure)) std::memcpy(&failure, found.data(), sizeof(failure));
        std::cerr << "ServiceManager lookup response size=" << found.size()
                  << " status=" << failure.status << " consumed=" << failure.write_consumed << '\n';
        return false;
    }
    BinderTransportReply find_reply{};
    std::memcpy(&find_reply, found.data(), sizeof(find_reply));
    if (find_reply.status || find_reply.read_bytes != 72 || find_reply.payload_bytes != 60) {
        std::cerr << "ServiceManager lookup status=" << find_reply.status << " read=" << find_reply.read_bytes
                  << " payload=" << find_reply.payload_bytes << '\n';
        return false;
    }
    const size_t parcel_offset = sizeof(find_reply) + find_reply.read_bytes;
    const auto parcel_u32 = [&](size_t offset) {
        uint32_t value{};
        std::memcpy(&value, found.data() + parcel_offset + offset, sizeof(value));
        return value;
    };
    if (parcel_u32(0) != 0 || parcel_u32(4) != 1 || parcel_u32(8) != 0 ||
        parcel_u32(12) != 1 || parcel_u32(16) != 36 ||
        parcel_u32(44) != 12 || parcel_u32(48) != 0) {
        std::cerr << "ServiceManager getService2 returned an invalid AIDL envelope\n";
        return false;
    }
    uint32_t object_type = 0;
    uint64_t found_binder = 0;
    uint64_t found_cookie = 0;
    std::memcpy(&object_type, found.data() + parcel_offset + 20, sizeof(object_type));
    std::memcpy(&found_binder, found.data() + parcel_offset + 28, sizeof(found_binder));
    std::memcpy(&found_cookie, found.data() + parcel_offset + 36, sizeof(found_cookie));
    const bool found_object = object_type == 0x73622a85 && found_binder == local_binder &&
        found_cookie == local_cookie;
    if (!found_object)
        std::cerr << "ServiceManager object type=" << std::hex << object_type << " binder=" << found_binder
                  << " cookie=" << found_cookie << std::dec << '\n';
    if (!found_object) return false;

    std::vector<std::byte> missing_lookup;
    append_test_u32(missing_lookup, 0);
    append_test_u32(missing_lookup, UINT32_MAX);
    append_test_interface_token(missing_lookup, service_manager_descriptor);
    append_test_string16(missing_lookup, u"missing.winand");
    const auto missing = lease.Exchange(service_manager_transaction(4, missing_lookup, {}));
    if (missing.size() != sizeof(BinderTransportReply) + 72 + 60) {
        std::cerr << "ServiceManager missing-service response size=" << missing.size() << '\n';
        return false;
    }
    BinderTransportReply missing_reply{};
    std::memcpy(&missing_reply, missing.data(), sizeof(missing_reply));
    if (missing_reply.status || missing_reply.read_bytes != 72 || missing_reply.payload_bytes != 60) {
        std::cerr << "ServiceManager missing-service status=" << missing_reply.status
                  << " read=" << missing_reply.read_bytes
                  << " payload=" << missing_reply.payload_bytes << '\n';
        return false;
    }
    const size_t missing_offset = sizeof(missing_reply) + missing_reply.read_bytes;
    uint32_t missing_words[5]{};
    for (size_t i = 0; i < std::size(missing_words); ++i) {
        std::memcpy(&missing_words[i], missing.data() + missing_offset + i * sizeof(uint32_t),
                    sizeof(uint32_t));
    }
    uint64_t missing_binder{}, missing_cookie{};
    uint32_t missing_stability{}, missing_lazy{};
    std::memcpy(&missing_binder, missing.data() + missing_offset + 28, sizeof(missing_binder));
    std::memcpy(&missing_cookie, missing.data() + missing_offset + 36, sizeof(missing_cookie));
    std::memcpy(&missing_stability, missing.data() + missing_offset + 44, sizeof(missing_stability));
    std::memcpy(&missing_lazy, missing.data() + missing_offset + 48, sizeof(missing_lazy));
    uint64_t missing_object_offset{}, missing_offsets_size{};
    std::memcpy(&missing_object_offset, missing.data() + missing_offset + 52, sizeof(missing_object_offset));
    std::memcpy(&missing_offsets_size, missing.data() + sizeof(missing_reply) + 8 + 40,
                sizeof(missing_offsets_size));
    if (missing_words[0] != 0 || missing_words[1] != 1 || missing_words[2] != 0 ||
        missing_words[3] != 1 || missing_words[4] != 36 || missing_binder || missing_cookie ||
        missing_stability || missing_lazy ||
        missing_offsets_size != sizeof(uint64_t) || missing_object_offset != 20) {
        std::cerr << "ServiceManager missing-service words=" << missing_words[0] << ','
                  << missing_words[1] << ',' << missing_words[2] << ',' << missing_words[3]
                  << ',' << missing_words[4] << " binder=" << missing_binder
                  << " cookie=" << missing_cookie << " stability=" << missing_stability
                  << " lazy=" << missing_lazy << " offset=" << missing_object_offset
                  << " offsets=" << missing_offsets_size << '\n';
        return false;
    }
    return true;
}

bool broker_exposes_job_scheduler(const winand::ipc::BrokerLease& lease) {
    using namespace winand::ipc;
    std::vector<std::byte> lookup;
    append_test_u32(lookup, 0);
    append_test_u32(lookup, UINT32_MAX);
    append_test_interface_token(lookup, u"android.os.IServiceManager");
    append_test_string16(lookup, u"jobscheduler");
    const auto found = lease.Exchange(service_manager_transaction(4, lookup, {}));
    if (found.size() < sizeof(BinderTransportReply) + 72 + 60) return false;
    BinderTransportReply found_reply{};
    std::memcpy(&found_reply, found.data(), sizeof(found_reply));
    if (found_reply.status || found_reply.read_bytes != 72 || found_reply.payload_bytes != 60)
        return false;
    const auto* found_parcel = found.data() + sizeof(found_reply) + found_reply.read_bytes;
    uint32_t object_type{};
    uint32_t handle{};
    std::memcpy(&object_type, found_parcel + 20, sizeof(object_type));
    std::memcpy(&handle, found_parcel + 28, sizeof(handle));
    uint32_t stability{};
    std::memcpy(&stability, found_parcel + 44, sizeof(stability));
    if (object_type != 0x73682a85 || !handle || stability != 12) return false;

    constexpr std::u16string_view descriptor = u"android.app.job.IJobScheduler";
    const auto queried = lease.Exchange(service_manager_transaction(0x5f4e5446, {}, {}, handle));
    if (queried.size() < sizeof(BinderTransportReply) + 72 + 4 + descriptor.size() * 2)
        return false;
    BinderTransportReply query_reply{};
    std::memcpy(&query_reply, queried.data(), sizeof(query_reply));
    const auto* query_parcel = queried.data() + sizeof(query_reply) + query_reply.read_bytes;
    uint32_t descriptor_length{};
    std::memcpy(&descriptor_length, query_parcel, sizeof(descriptor_length));
    if (query_reply.status || query_reply.read_bytes != 72 ||
        descriptor_length != descriptor.size() ||
        std::memcmp(query_parcel + 4, descriptor.data(), descriptor.size() * 2))
        return false;

    std::vector<std::byte> request;
    append_test_u32(request, 0);
    append_test_u32(request, UINT32_MAX);
    append_test_interface_token(request, descriptor);
    const auto scheduled = lease.Exchange(service_manager_transaction(1, request, {}, handle));
    if (scheduled.size() != sizeof(BinderTransportReply) + 72 + 8) return false;
    BinderTransportReply schedule_reply{};
    std::memcpy(&schedule_reply, scheduled.data(), sizeof(schedule_reply));
    const auto* schedule_parcel = scheduled.data() + sizeof(schedule_reply) + schedule_reply.read_bytes;
    uint32_t result[2]{};
    std::memcpy(result, schedule_parcel, sizeof(result));
    if (schedule_reply.status || schedule_reply.read_bytes != 72 ||
        schedule_reply.payload_bytes != 8 || result[0] != 0 || result[1] != 0)
        return false;

    std::vector<std::byte> pending_request;
    append_test_u32(pending_request, 0);
    append_test_u32(pending_request, UINT32_MAX);
    append_test_interface_token(pending_request, descriptor);
    append_test_string16(pending_request, u"default");
    const auto pending = lease.Exchange(
        service_manager_transaction(8, pending_request, {}, handle));
    if (pending.size() != sizeof(BinderTransportReply) + 72 + 12) {
        std::cerr << "JobScheduler namespace pending reply size=" << pending.size() << '\n';
        return false;
    }
    BinderTransportReply pending_reply{};
    std::memcpy(&pending_reply, pending.data(), sizeof(pending_reply));
    const auto* pending_parcel = pending.data() + sizeof(pending_reply) + pending_reply.read_bytes;
    uint32_t pending_result[3]{};
    std::memcpy(pending_result, pending_parcel, sizeof(pending_result));
    if (pending_reply.status != 0 || pending_reply.read_bytes != 72 ||
        pending_reply.payload_bytes != 12 || pending_result[0] != 0 ||
        pending_result[1] != 1 || pending_result[2] != 0) {
        std::cerr << "JobScheduler namespace pending status=" << pending_reply.status
                  << " read=" << pending_reply.read_bytes << " payload=" << pending_reply.payload_bytes
                  << " result=" << pending_result[0] << ',' << pending_result[1] << ','
                  << pending_result[2] << '\n';
        return false;
    }

    std::vector<std::byte> empty_list_request;
    append_test_u32(empty_list_request, 0);
    append_test_u32(empty_list_request, UINT32_MAX);
    append_test_interface_token(empty_list_request, descriptor);
    append_test_string16(empty_list_request, u"default");
    append_test_u32(empty_list_request, 42);
    for (const uint32_t code : {12u, 13u}) {
        const auto response = lease.Exchange(
            service_manager_transaction(code, empty_list_request, {}, handle));
        if (response.size() != sizeof(BinderTransportReply) + 72 + 8) {
            std::cerr << "JobScheduler empty result code " << code
                      << " response size=" << response.size() << '\n';
            return false;
        }
        BinderTransportReply reply{};
        std::memcpy(&reply, response.data(), sizeof(reply));
        uint32_t body[2]{};
        std::memcpy(body, response.data() + sizeof(reply) + reply.read_bytes, sizeof(body));
        if (reply.status || reply.read_bytes != 72 || reply.payload_bytes != 8 ||
            body[0] != 0 || body[1] != 0) {
            std::cerr << "JobScheduler empty result code " << code << " status=" << reply.status
                      << " read=" << reply.read_bytes << " payload=" << reply.payload_bytes
                      << " body=" << body[0] << ',' << body[1] << '\n';
            return false;
        }
    }

    const auto all_pending = lease.Exchange(
        service_manager_transaction(7, request, {}, handle));
    if (all_pending.size() != sizeof(BinderTransportReply) + 72 + 8) {
        std::cerr << "JobScheduler all-pending response size=" << all_pending.size() << '\n';
        return false;
    }
    BinderTransportReply map_reply{};
    std::memcpy(&map_reply, all_pending.data(), sizeof(map_reply));
    uint32_t empty_map[2]{};
    std::memcpy(empty_map, all_pending.data() + sizeof(map_reply) + map_reply.read_bytes,
                sizeof(empty_map));
    if (map_reply.status || map_reply.payload_bytes != 8 || empty_map[0] || empty_map[1])
    {
        std::cerr << "JobScheduler all-pending status=" << map_reply.status
                  << " read=" << map_reply.read_bytes << " payload=" << map_reply.payload_bytes
                  << " body=" << empty_map[0] << ',' << empty_map[1] << '\n';
        return false;
    }

    for (const uint32_t code : {16u, 17u}) {
        const auto response = lease.Exchange(service_manager_transaction(code, request, {}, handle));
        const size_t expected_payload = code == 17 ? 12 : 8;
        if (response.size() != sizeof(BinderTransportReply) + 72 + expected_payload) {
            std::cerr << "JobScheduler empty no-arg code " << code
                      << " response size=" << response.size();
            if (response.size() >= sizeof(BinderTransportReply)) {
                BinderTransportReply failure{};
                std::memcpy(&failure, response.data(), sizeof(failure));
                std::cerr << " status=" << failure.status << " read=" << failure.read_bytes
                          << " payload=" << failure.payload_bytes;
            }
            std::cerr << '\n';
            return false;
        }
        BinderTransportReply reply{};
        std::memcpy(&reply, response.data(), sizeof(reply));
        uint32_t body[3]{};
        std::memcpy(body, response.data() + sizeof(reply) + reply.read_bytes, sizeof(body));
        const bool body_valid = code == 16
            ? body[0] == 0 && body[1] == 0
            : body[0] == 0 && body[1] == 1 && body[2] == 0;
        if (reply.status || reply.payload_bytes != expected_payload || !body_valid) {
            std::cerr << "JobScheduler empty no-arg code " << code << " status=" << reply.status
                      << " read=" << reply.read_bytes << " payload=" << reply.payload_bytes
                      << " body=" << body[0] << ',' << body[1] << '\n';
            return false;
        }
    }

    return pending_reply.status == 0 && pending_reply.read_bytes == 72 &&
        pending_reply.payload_bytes == 12 && pending_result[0] == 0 &&
        pending_result[1] == 1 && pending_result[2] == 0;
}

bool broker_exposes_connectivity(const winand::ipc::BrokerLease& lease) {
    using namespace winand::ipc;
    std::vector<std::byte> lookup;
    append_test_u32(lookup, 0);
    append_test_u32(lookup, UINT32_MAX);
    append_test_interface_token(lookup, u"android.os.IServiceManager");
    append_test_string16(lookup, u"connectivity");
    const auto found = lease.Exchange(service_manager_transaction(4, lookup, {}));
    if (found.size() != sizeof(BinderTransportReply) + 72 + 60) return false;
    BinderTransportReply found_reply{};
    std::memcpy(&found_reply, found.data(), sizeof(found_reply));
    if (found_reply.status || found_reply.read_bytes != 72 || found_reply.payload_bytes != 60)
        return false;
    const auto* found_parcel = found.data() + sizeof(found_reply) + found_reply.read_bytes;
    uint32_t object_type{}, handle{}, stability{};
    std::memcpy(&object_type, found_parcel + 20, sizeof(object_type));
    std::memcpy(&handle, found_parcel + 28, sizeof(handle));
    std::memcpy(&stability, found_parcel + 44, sizeof(stability));
    if (object_type != 0x73682a85 || !handle || stability != 12) return false;

    constexpr std::u16string_view descriptor = u"android.net.IConnectivityManager";
    const auto queried = lease.Exchange(service_manager_transaction(0x5f4e5446, {}, {}, handle));
    if (queried.size() < sizeof(BinderTransportReply) + 72 + 4 + descriptor.size() * 2)
        return false;
    BinderTransportReply query_reply{};
    std::memcpy(&query_reply, queried.data(), sizeof(query_reply));
    const auto* query_parcel = queried.data() + sizeof(query_reply) + query_reply.read_bytes;
    uint32_t descriptor_length{};
    std::memcpy(&descriptor_length, query_parcel, sizeof(descriptor_length));
    return query_reply.status == 0 && query_reply.read_bytes == 72 &&
        descriptor_length == descriptor.size() &&
        std::memcmp(query_parcel + 4, descriptor.data(), descriptor.size() * 2) == 0;
}

bool broker_exposes_package_manager(const winand::ipc::BrokerLease& lease) {
    using namespace winand::ipc;
    std::vector<std::byte> lookup;
    append_test_u32(lookup, 0);
    append_test_u32(lookup, UINT32_MAX);
    append_test_interface_token(lookup, u"android.os.IServiceManager");
    append_test_string16(lookup, u"package");
    const auto found = lease.Exchange(service_manager_transaction(4, lookup, {}));
    if (found.size() != sizeof(BinderTransportReply) + 72 + 60) return false;
    BinderTransportReply found_reply{};
    std::memcpy(&found_reply, found.data(), sizeof(found_reply));
    if (found_reply.status || found_reply.read_bytes != 72 || found_reply.payload_bytes != 60)
        return false;
    const auto* found_parcel = found.data() + sizeof(found_reply) + found_reply.read_bytes;
    uint32_t object_type{}, handle{}, stability{};
    std::memcpy(&object_type, found_parcel + 20, sizeof(object_type));
    std::memcpy(&handle, found_parcel + 28, sizeof(handle));
    std::memcpy(&stability, found_parcel + 44, sizeof(stability));
    if (object_type != 0x73682a85 || !handle || stability != 12) return false;

    constexpr std::u16string_view descriptor = u"android.content.pm.IPackageManager";
    const auto queried = lease.Exchange(service_manager_transaction(0x5f4e5446, {}, {}, handle));
    if (queried.size() < sizeof(BinderTransportReply) + 72 + 4 + descriptor.size() * 2)
        return false;
    BinderTransportReply query_reply{};
    std::memcpy(&query_reply, queried.data(), sizeof(query_reply));
    const auto* query_parcel = queried.data() + sizeof(query_reply) + query_reply.read_bytes;
    uint32_t descriptor_length{};
    std::memcpy(&descriptor_length, query_parcel, sizeof(descriptor_length));
    if (query_reply.status || query_reply.read_bytes != 72 ||
        descriptor_length != descriptor.size() ||
        std::memcmp(query_parcel + 4, descriptor.data(), descriptor.size() * 2))
        return false;

    const auto component_arguments = [&](uint32_t code) {
        std::vector<std::byte> request;
        append_test_u32(request, 0);
        append_test_u32(request, UINT32_MAX);
        append_test_interface_token(request, descriptor);
        append_test_u32(request, 1); // ComponentName parcelable present.
        append_test_string16(request, u"org.breezyweather");
        append_test_string16(request, u"org.breezyweather.MainActivity");
        append_test_u64(request, 0); // PackageManager flags.
        append_test_u32(request, 0); // userId.
        return lease.Exchange(service_manager_transaction(code, request, {}, handle));
    };
    const auto activity_info = component_arguments(11);
    if (activity_info.size() != sizeof(BinderTransportReply) + 72 + 8) return false;
    BinderTransportReply activity_reply{};
    std::memcpy(&activity_reply, activity_info.data(), sizeof(activity_reply));
    uint32_t activity_result[2]{};
    std::memcpy(activity_result, activity_info.data() + sizeof(activity_reply) +
        activity_reply.read_bytes, sizeof(activity_result));
    if (activity_reply.status || activity_reply.read_bytes != 72 ||
        activity_reply.payload_bytes != 8 || activity_result[0] != 0 || activity_result[1] != 0)
        return false;

    std::vector<std::byte> package_info_request;
    append_test_u32(package_info_request, 0);
    append_test_u32(package_info_request, UINT32_MAX);
    append_test_interface_token(package_info_request, descriptor);
    append_test_string16(package_info_request, u"org.breezyweather");
    append_test_u64(package_info_request, 0); // PackageManager flags.
    append_test_u32(package_info_request, 0); // userId.
    const auto package_info = lease.Exchange(
        service_manager_transaction(3, package_info_request, {}, handle));
    if (package_info.size() != sizeof(BinderTransportReply) + 72 + 8) return false;
    BinderTransportReply package_reply{};
    std::memcpy(&package_reply, package_info.data(), sizeof(package_reply));
    uint32_t package_result[2]{};
    std::memcpy(package_result, package_info.data() + sizeof(package_reply) +
        package_reply.read_bytes, sizeof(package_result));
    if (package_reply.status || package_reply.read_bytes != 72 ||
        package_reply.payload_bytes != 8 || package_result[0] != 0 || package_result[1] != 0)
        return false;

    std::vector<std::byte> property_request;
    append_test_u32(property_request, 0);
    append_test_u32(property_request, UINT32_MAX);
    append_test_interface_token(property_request, descriptor);
    append_test_string16(property_request,
        u"android.view.PROPERTY_COMPAT_ALLOW_SANDBOXING_VIEW_BOUNDS_APIS");
    append_test_u32(property_request, 0); // Application properties.
    const auto property_query = lease.Exchange(
        service_manager_transaction(0xd3, property_request, {}, handle));
    if (property_query.size() != sizeof(BinderTransportReply) + 72 + 12) return false;
    BinderTransportReply property_query_reply{};
    std::memcpy(&property_query_reply, property_query.data(), sizeof(property_query_reply));
    uint32_t property_result[3]{};
    std::memcpy(property_result, property_query.data() + sizeof(property_query_reply) +
        property_query_reply.read_bytes, sizeof(property_result));
    if (property_query_reply.status || property_query_reply.read_bytes != 72 ||
        property_query_reply.payload_bytes != sizeof(property_result) ||
        property_result[0] != 0 || property_result[1] != 1 || property_result[2] != 0)
        return false;

    const auto service_info = component_arguments(14);
    if (service_info.size() != sizeof(BinderTransportReply) + 72 + 8) return false;
    BinderTransportReply info_reply{};
    std::memcpy(&info_reply, service_info.data(), sizeof(info_reply));
    const auto* info_parcel = service_info.data() + sizeof(info_reply) + info_reply.read_bytes;
    uint32_t result[2]{};
    std::memcpy(result, info_parcel, sizeof(result));
    if (info_reply.status != 0 || info_reply.read_bytes != 72 ||
        info_reply.payload_bytes != 8 || result[0] != 0 || result[1] != 0)
        return false;

    std::vector<std::byte> component_update;
    append_test_u32(component_update, 0);
    append_test_u32(component_update, UINT32_MAX);
    append_test_interface_token(component_update, descriptor);
    append_test_u32(component_update, 0); // Empty component enabled-state update list.
    const auto update = lease.Exchange(
        service_manager_transaction(90, component_update, {}, handle));
    if (update.size() != sizeof(BinderTransportReply) + 72 + 4) return false;
    BinderTransportReply update_reply{};
    std::memcpy(&update_reply, update.data(), sizeof(update_reply));
    uint32_t update_exception{};
    std::memcpy(&update_exception,
        update.data() + sizeof(update_reply) + update_reply.read_bytes, sizeof(update_exception));
    if (update_reply.status || update_reply.read_bytes != 72 || update_reply.payload_bytes != 4 ||
        update_exception != 0) return false;

    std::vector<std::byte> component_request;
    append_test_u32(component_request, 0);
    append_test_u32(component_request, UINT32_MAX);
    append_test_interface_token(component_request, descriptor);
    append_test_u32(component_request, 1); // ComponentName parcelable present.
    append_test_string16(component_request, u"org.breezyweather");
    append_test_string16(component_request, u"org.breezyweather.MainActivity");
    append_test_u32(component_request, 0); // userId
    const auto component_state = lease.Exchange(
        service_manager_transaction(92, component_request, {}, handle));
    if (component_state.size() != sizeof(BinderTransportReply) + 72 + 8) return false;
    BinderTransportReply component_reply{};
    std::memcpy(&component_reply, component_state.data(), sizeof(component_reply));
    const auto* component_parcel = component_state.data() + sizeof(component_reply) +
        component_reply.read_bytes;
    uint32_t component_result[2]{};
    std::memcpy(component_result, component_parcel, sizeof(component_result));
    return component_reply.status == 0 && component_reply.read_bytes == 72 &&
        component_reply.payload_bytes == 8 && component_result[0] == 0 &&
        component_result[1] == 0;
}

bool broker_exposes_sensor_server(const winand::ipc::BrokerLease& lease) {
    using namespace winand::ipc;
    std::vector<std::byte> lookup;
    append_test_u32(lookup, 0);
    append_test_u32(lookup, UINT32_MAX);
    append_test_interface_token(lookup, u"android.os.IServiceManager");
    append_test_string16(lookup, u"sensorservice");
    const auto found = lease.Exchange(service_manager_transaction(4, lookup, {}));
    if (found.size() != sizeof(BinderTransportReply) + 72 + 60) return false;

    BinderTransportReply found_reply{};
    std::memcpy(&found_reply, found.data(), sizeof(found_reply));
    const auto* found_parcel = found.data() + sizeof(found_reply) + found_reply.read_bytes;
    uint32_t object_type{}, handle{};
    std::memcpy(&object_type, found_parcel + 20, sizeof(object_type));
    std::memcpy(&handle, found_parcel + 28, sizeof(handle));
    if (found_reply.status || found_reply.read_bytes != 72 || !handle ||
        object_type != 0x73682a85) return false;

    const auto descriptor = lease.Exchange(
        service_manager_transaction(0x5f4e5446, {}, {}, handle));
    if (descriptor.size() < sizeof(BinderTransportReply) + 72 + 4) return false;
    BinderTransportReply descriptor_reply{};
    std::memcpy(&descriptor_reply, descriptor.data(), sizeof(descriptor_reply));
    const auto* descriptor_parcel = descriptor.data() + sizeof(descriptor_reply) +
        descriptor_reply.read_bytes;
    constexpr std::u16string_view expected_descriptor = u"android.gui.SensorServer";
    uint32_t descriptor_length{};
    std::memcpy(&descriptor_length, descriptor_parcel, sizeof(descriptor_length));
    if (descriptor_reply.status || descriptor_length != expected_descriptor.size() ||
        std::memcmp(descriptor_parcel + 4, expected_descriptor.data(),
                    expected_descriptor.size() * sizeof(char16_t)) != 0) return false;

    std::vector<std::byte> sensor_request;
    append_test_u32(sensor_request, 0);
    append_test_u32(sensor_request, UINT32_MAX);
    append_test_interface_token(sensor_request, expected_descriptor);
    append_test_string16(sensor_request, u"org.breezyweather");
    const auto sensors = lease.Exchange(
        service_manager_transaction(1, sensor_request, {}, handle));
    if (sensors.size() != sizeof(BinderTransportReply) + 72 + sizeof(uint32_t))
        return false;
    BinderTransportReply sensor_reply{};
    std::memcpy(&sensor_reply, sensors.data(), sizeof(sensor_reply));
    uint32_t sensor_count = UINT32_MAX;
    std::memcpy(&sensor_count, sensors.data() + sizeof(sensor_reply) + sensor_reply.read_bytes,
                sizeof(sensor_count));
    return sensor_reply.status == 0 && sensor_reply.read_bytes == 72 &&
        sensor_reply.payload_bytes == sizeof(uint32_t) && sensor_count == 0;
}

bool broker_exposes_activity_client_controller(const winand::ipc::BrokerLease& lease) {
    using namespace winand::ipc;
    std::vector<std::byte> lookup;
    append_test_u32(lookup, 0);
    append_test_u32(lookup, UINT32_MAX);
    append_test_interface_token(lookup, u"android.os.IServiceManager");
    append_test_string16(lookup, u"activity_task");
    const auto found = lease.Exchange(service_manager_transaction(4, lookup, {}));
    if (found.size() != sizeof(BinderTransportReply) + 72 + 60) return false;
    BinderTransportReply found_reply{};
    std::memcpy(&found_reply, found.data(), sizeof(found_reply));
    if (found_reply.status || found_reply.read_bytes != 72 || found_reply.payload_bytes != 60)
        return false;
    const auto* found_parcel = found.data() + sizeof(found_reply) + found_reply.read_bytes;
    uint32_t manager_handle{};
    std::memcpy(&manager_handle, found_parcel + 28, sizeof(manager_handle));
    if (!manager_handle) return false;

    std::vector<std::byte> get_controller;
    append_test_u32(get_controller, 0);
    append_test_u32(get_controller, UINT32_MAX);
    append_test_interface_token(get_controller, u"android.app.IActivityTaskManager");
    const auto controller = lease.Exchange(
        service_manager_transaction(16, get_controller, {}, manager_handle));
    if (controller.size() != sizeof(BinderTransportReply) + 72 + 32 + 8) return false;
    BinderTransportReply controller_reply{};
    std::memcpy(&controller_reply, controller.data(), sizeof(controller_reply));
    if (controller_reply.status || controller_reply.read_bytes != 72 ||
        controller_reply.payload_bytes != 40) return false;
    const auto* controller_parcel = controller.data() + sizeof(controller_reply) +
        controller_reply.read_bytes;
    uint32_t controller_result{}, object_type{}, controller_handle{}, stability{};
    std::memcpy(&controller_result, controller_parcel, sizeof(controller_result));
    std::memcpy(&object_type, controller_parcel + 4, sizeof(object_type));
    std::memcpy(&controller_handle, controller_parcel + 12, sizeof(controller_handle));
    std::memcpy(&stability, controller_parcel + 28, sizeof(stability));
    uint64_t object_offset{};
    std::memcpy(&object_offset, controller_parcel + 32, sizeof(object_offset));
    if (controller_result || object_type != 0x73682a85 || !controller_handle ||
        stability != 12 || object_offset != sizeof(uint32_t)) return false;

    const auto descriptor = lease.Exchange(service_manager_transaction(
        0x5f4e5446, {}, {}, controller_handle));
    if (descriptor.size() < sizeof(BinderTransportReply) + 72 + 4) return false;
    BinderTransportReply descriptor_reply{};
    std::memcpy(&descriptor_reply, descriptor.data(), sizeof(descriptor_reply));
    const auto* descriptor_parcel = descriptor.data() + sizeof(descriptor_reply) +
        descriptor_reply.read_bytes;
    uint32_t descriptor_length{};
    std::memcpy(&descriptor_length, descriptor_parcel, sizeof(descriptor_length));
    constexpr std::u16string_view expected = u"android.app.IActivityClientController";
    if (!(descriptor_reply.status == 0 && descriptor_reply.read_bytes == 72 &&
        descriptor_length == expected.size() && descriptor_reply.payload_bytes >=
            4 + expected.size() * sizeof(char16_t) &&
        std::memcmp(descriptor_parcel + 4, expected.data(), expected.size() * sizeof(char16_t)) == 0))
        return false;

    std::vector<std::byte> set_task_description;
    append_test_u32(set_task_description, 0);
    append_test_u32(set_task_description, UINT32_MAX);
    append_test_interface_token(set_task_description, expected);
    const auto set_description = lease.Exchange(service_manager_transaction(
        48, set_task_description, {}, controller_handle));
    if (set_description.size() != sizeof(BinderTransportReply) + 72 + 4) return false;
    BinderTransportReply set_description_reply{};
    std::memcpy(&set_description_reply, set_description.data(), sizeof(set_description_reply));
    uint32_t set_description_exception{};
    std::memcpy(&set_description_exception, set_description.data() + sizeof(set_description_reply) +
        set_description_reply.read_bytes, sizeof(set_description_exception));
    if (set_description_reply.status != 0 || set_description_reply.read_bytes != 72 ||
        set_description_reply.payload_bytes != 4 || set_description_exception != 0)
        return false;

    const auto one_way = lease.Exchange(service_manager_transaction(
        48, set_task_description, {}, controller_handle, 1));
    if (one_way.size() != sizeof(BinderTransportReply) + 4) {
        BinderTransportReply debug{};
        if (one_way.size() >= sizeof(debug)) std::memcpy(&debug, one_way.data(), sizeof(debug));
        uint32_t first{}, second{};
        if (one_way.size() >= sizeof(debug) + 4)
            std::memcpy(&first, one_way.data() + sizeof(debug), sizeof(first));
        if (one_way.size() >= sizeof(debug) + 8)
            std::memcpy(&second, one_way.data() + sizeof(debug) + 4, sizeof(second));
        std::wcerr << L"One-way Binder response size=" << one_way.size()
                   << L" read=" << debug.read_bytes << L" payload=" << debug.payload_bytes
                   << L" commands=0x" << std::hex << first << L",0x" << second << std::dec << L"\n";
        return false;
    }
    BinderTransportReply one_way_reply{};
    std::memcpy(&one_way_reply, one_way.data(), sizeof(one_way_reply));
    uint32_t command{};
    std::memcpy(&command, one_way.data() + sizeof(one_way_reply), sizeof(command));
    const bool one_way_ok = one_way_reply.status == 0 && one_way_reply.read_bytes == 4 &&
        one_way_reply.payload_bytes == 0 && command == 0x7206;
    if (!one_way_ok)
        std::wcerr << L"One-way Binder reply status=" << one_way_reply.status
                   << L" read=" << one_way_reply.read_bytes
                   << L" payload=" << one_way_reply.payload_bytes
                   << L" command=0x" << std::hex << command << std::dec << L"\n";
    return one_way_ok;
}

int run_remote_binder_service(const wchar_t* runtime, const wchar_t* broker,
                              const wchar_t* ready_name, const wchar_t* stop_name) {
    using namespace winand::ipc;
    HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, ready_name);
    HANDLE stop = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, stop_name);
    if (!ready || !stop) return 2;
    const auto lease = BrokerLease::Connect(runtime, broker);
    std::vector<std::byte> registration;
    append_test_u32(registration, 0);
    append_test_u32(registration, UINT32_MAX);
    append_test_interface_token(registration, u"android.os.IServiceManager");
    append_test_string16(registration, u"test.winand.remote");
    const uint64_t binder_offset = registration.size();
    append_test_u32(registration, 0x73622a85);
    append_test_u32(registration, 0);
    append_test_u64(registration, 0x11223344);
    append_test_u64(registration, 0x55667788);
    append_test_u32(registration, 12); // SYSTEM Binder stability
    append_test_u32(registration, 0); // allowIsolated
    append_test_u32(registration, 8); // dump priority
    const std::array<uint64_t, 1> offsets{binder_offset};
    const auto added = lease.Exchange(service_manager_transaction(5, registration, offsets));
    if (added.size() != sizeof(BinderTransportReply) + 76) return 3;
    SetEvent(ready);

    BinderTransportRequest read_header{binder_transport_magic, binder_transport_version,
        binder_transport_write_read, 0, 512};
    std::vector<std::byte> read_request(sizeof(read_header));
    std::memcpy(read_request.data(), &read_header, sizeof(read_header));
    const ULONGLONG deadline = GetTickCount64() + 10000;
    while (GetTickCount64() < deadline && WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
        const auto incoming = lease.Exchange(read_request);
        if (incoming.size() < sizeof(BinderTransportReply)) return 4;
        BinderTransportReply response{};
        std::memcpy(&response, incoming.data(), sizeof(response));
        if (response.status) return 5;
        if (response.read_bytes < 4) {
            Sleep(10);
            continue;
        }
        uint32_t command{};
        std::memcpy(&command, incoming.data() + sizeof(response), sizeof(command));
        if (command == 0x720c) {
            Sleep(10);
            continue;
        }
        if (command != 0x80407202 || response.read_bytes < 68)
            return 6;
        uint32_t code{};
        uint64_t data_size{}, offsets_size{};
        std::memcpy(&code, incoming.data() + sizeof(response) + 4 + 16, sizeof(code));
        std::memcpy(&data_size, incoming.data() + sizeof(response) + 4 + 32, sizeof(data_size));
        std::memcpy(&offsets_size, incoming.data() + sizeof(response) + 4 + 40, sizeof(offsets_size));
        const size_t payload_offset = sizeof(response) + response.read_bytes;
        uint32_t message{};
        uint32_t object_type{}, object_handle{};
        if (code == 0x46 && data_size == sizeof(uint32_t) && offsets_size == 0 &&
            response.payload_bytes == sizeof(uint32_t)) {
            SetEvent(stop);
            return 0;
        }
        if (code != 0x45 || data_size != 32 || offsets_size != 8 || response.payload_bytes != 40)
            return 7;
        std::memcpy(&message, incoming.data() + payload_offset, sizeof(message));
        std::memcpy(&object_type, incoming.data() + payload_offset + 4, sizeof(object_type));
        std::memcpy(&object_handle, incoming.data() + payload_offset + 12, sizeof(object_handle));
        if (message != 0x50494e47 || object_type != 0x73682a85 || object_handle == 0) return 8;

        const uint32_t bc_reply = 0x40406301;
        const uint32_t reply_message = 0x504f4e47;
        BinderTransportRequest reply_header{binder_transport_magic, binder_transport_version,
            binder_transport_write_read, 68, 512};
        std::vector<std::byte> reply_data;
        append_test_u32(reply_data, reply_message);
        append_test_u32(reply_data, 0x73622a85);
        append_test_u32(reply_data, 0);
        append_test_u64(reply_data, 0xaabbccdd);
        append_test_u64(reply_data, 0xddeeffaa);
        append_test_u32(reply_data, 0); // Binder stability.
        const uint64_t reply_object_offset = sizeof(reply_message);
        const uint64_t reply_offsets_offset = sizeof(reply_header) + reply_header.write_bytes + reply_data.size();
        std::vector<std::byte> reply_request(sizeof(reply_header) + reply_header.write_bytes +
            reply_data.size() + sizeof(reply_object_offset));
        std::memcpy(reply_request.data(), &reply_header, sizeof(reply_header));
        auto* transaction = reply_request.data() + sizeof(reply_header) + sizeof(bc_reply);
        std::memcpy(reply_request.data() + sizeof(reply_header), &bc_reply, sizeof(bc_reply));
        std::memcpy(transaction + 16, &code, sizeof(code));
        const uint64_t reply_size = reply_data.size();
        const uint64_t reply_offsets_size = sizeof(reply_object_offset);
        const uint64_t reply_offset = sizeof(reply_header) + reply_header.write_bytes;
        std::memcpy(transaction + 32, &reply_size, sizeof(reply_size));
        std::memcpy(transaction + 40, &reply_offsets_size, sizeof(reply_offsets_size));
        std::memcpy(transaction + 48, &reply_offset, sizeof(reply_offset));
        std::memcpy(transaction + 56, &reply_offsets_offset, sizeof(reply_offsets_offset));
        std::memcpy(reply_request.data() + reply_offset, reply_data.data(), reply_data.size());
        std::memcpy(reply_request.data() + reply_offsets_offset, &reply_object_offset,
                    sizeof(reply_object_offset));
        const auto replied = lease.Exchange(reply_request);
        if (replied.size() < sizeof(BinderTransportReply)) return 9;
    }
    return 10;
}

bool broker_routes_a_sync_transaction_to_a_remote_service(
    const std::filesystem::path& runtime, const std::filesystem::path& broker,
    const winand::ipc::BrokerLease& lease) {
    using namespace winand::ipc;
    const std::wstring stem = L"Local\\WinAndBinderPeer_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
    const std::wstring ready_name = stem + L"_Ready";
    const std::wstring stop_name = stem + L"_Stop";
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, ready_name.c_str());
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, stop_name.c_str());
    if (!ready || !stop) return false;
    wchar_t executable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (!length || length >= MAX_PATH) return false;
    std::wstring command = quote_argument(executable) + L" --binder-service " +
        quote_argument(runtime.wstring()) + L" " + quote_argument(broker.wstring()) + L" " +
        quote_argument(ready_name) + L" " + quote_argument(stop_name);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return false;
    CloseHandle(process.hThread);
    HANDLE startup_waits[]{ready, process.hProcess};
    const DWORD startup_wait = WaitForMultipleObjects(2, startup_waits, FALSE, 10000);
    const bool ready_signaled = startup_wait == WAIT_OBJECT_0;
    if (startup_wait == WAIT_OBJECT_0 + 1) {
        DWORD early_exit{};
        GetExitCodeProcess(process.hProcess, &early_exit);
        std::cerr << "Binder peer child exited during registration: " << early_exit << '\n';
    }
    if (!ready_signaled) std::cerr << "Binder peer did not register before timeout\n";
    bool routed = false;
    bool death_registered = false;
    bool death_notified = false;
    uint32_t remote_handle{};
    if (ready_signaled) {
        std::vector<std::byte> lookup;
        append_test_u32(lookup, 0);
        append_test_u32(lookup, UINT32_MAX);
        append_test_interface_token(lookup, u"android.os.IServiceManager");
        append_test_string16(lookup, u"test.winand.remote");
        const auto found = lease.Exchange(service_manager_transaction(4, lookup, {}));
        if (found.size() >= sizeof(BinderTransportReply) + 128) {
            BinderTransportReply manager_reply{};
            std::memcpy(&manager_reply, found.data(), sizeof(manager_reply));
            const size_t parcel_offset = sizeof(manager_reply) + manager_reply.read_bytes;
            uint32_t object_type{}, handle{};
            std::memcpy(&object_type, found.data() + parcel_offset + 20, sizeof(object_type));
            std::memcpy(&handle, found.data() + parcel_offset + 28, sizeof(handle));
            remote_handle = handle;
            if (!manager_reply.status && object_type == 0x73682a85 && handle != 0) {
                const uint32_t ping = 0x50494e47;
                std::vector<std::byte> message_with_object;
                append_test_u32(message_with_object, ping);
                append_test_u32(message_with_object, 0x73622a85);
                append_test_u32(message_with_object, 0);
                append_test_u64(message_with_object, 0x12344321);
                append_test_u64(message_with_object, 0x98761234);
                append_test_u32(message_with_object, 0); // Binder stability.
                const std::array<uint64_t, 1> object_offsets{sizeof(uint32_t)};
                auto request = service_manager_transaction(0x45, message_with_object, object_offsets);
                auto* transaction = request.data() + sizeof(BinderTransportRequest) + 4;
                std::memcpy(transaction, &handle, sizeof(handle));
                const auto sent = lease.Exchange(request);
                BinderTransportReply sent_reply{};
                if (sent.size() >= sizeof(sent_reply))
                    std::memcpy(&sent_reply, sent.data(), sizeof(sent_reply));
                if (!sent_reply.status && sent_reply.read_bytes == 4) {
                    BinderTransportRequest read_header{binder_transport_magic,
                        binder_transport_version, binder_transport_write_read, 0, 512};
                    std::vector<std::byte> read_request(sizeof(read_header));
                    std::memcpy(read_request.data(), &read_header, sizeof(read_header));
                    const ULONGLONG deadline = GetTickCount64() + 10000;
                    while (GetTickCount64() < deadline) {
                        const auto reply = lease.Exchange(read_request);
                        if (reply.size() < sizeof(BinderTransportReply)) break;
                        BinderTransportReply transaction_reply{};
                        std::memcpy(&transaction_reply, reply.data(), sizeof(transaction_reply));
                        if (transaction_reply.status) break;
                        if (transaction_reply.read_bytes >= 68) {
                            uint32_t reply_command{}, reply_code{}, data_size{};
                            std::memcpy(&reply_command, reply.data() + sizeof(transaction_reply), 4);
                            std::memcpy(&reply_code, reply.data() + sizeof(transaction_reply) + 4 + 16, 4);
                            std::memcpy(&data_size, reply.data() + sizeof(transaction_reply) + 4 + 32, 4);
                            uint64_t reply_offsets_size{};
                            std::memcpy(&reply_offsets_size, reply.data() + sizeof(transaction_reply) +
                                4 + 40, sizeof(reply_offsets_size));
                            if (reply_command == 0x80407203 && reply_code == 0x45 && data_size == 32 &&
                                reply_offsets_size == sizeof(uint64_t) && transaction_reply.payload_bytes == 40) {
                                uint32_t pong{};
                                uint32_t object_type{}, reply_handle{};
                                std::memcpy(&pong, reply.data() + sizeof(transaction_reply) +
                                    transaction_reply.read_bytes, sizeof(pong));
                                const size_t payload = sizeof(transaction_reply) + transaction_reply.read_bytes;
                                std::memcpy(&object_type, reply.data() + payload + 4, sizeof(object_type));
                                std::memcpy(&reply_handle, reply.data() + payload + 12, sizeof(reply_handle));
                                routed = pong == 0x504f4e47 && object_type == 0x73682a85 && reply_handle != 0;
                                break;
                            }
                        }
                    }
                } else {
                    uint32_t first_command{}, second_command{};
                    if (sent_reply.read_bytes >= 4)
                        std::memcpy(&first_command, sent.data() + sizeof(sent_reply), 4);
                    if (sent_reply.read_bytes >= 8)
                        std::memcpy(&second_command, sent.data() + sizeof(sent_reply) + 4, 4);
                    std::cerr << "Binder peer send status=" << sent_reply.status
                              << " read=" << sent_reply.read_bytes << " bytes=" << sent.size()
                              << " commands=0x" << std::hex << first_command << ",0x" << second_command
                              << std::dec << '\n';
                }
                if (routed) {
                    constexpr uint32_t request_death_notification = 0x400c630e;
                    constexpr uint64_t death_cookie = 0xdecafbad12345678;
                    BinderTransportRequest death_header{binder_transport_magic,
                        binder_transport_version, binder_transport_write_read, 16, 512};
                    std::vector<std::byte> death_request(sizeof(death_header));
                    std::memcpy(death_request.data(), &death_header, sizeof(death_header));
                    append_test_u32(death_request, request_death_notification);
                    append_test_u32(death_request, handle);
                    append_test_u64(death_request, death_cookie);
                    const auto registered = lease.Exchange(death_request);
                    BinderTransportReply death_reply{};
                    if (registered.size() >= sizeof(death_reply))
                        std::memcpy(&death_reply, registered.data(), sizeof(death_reply));
                    death_registered = death_reply.status == 0;
                }
            } else {
                std::cerr << "Binder peer lookup status=" << manager_reply.status
                          << " type=0x" << std::hex << object_type << " handle=" << handle << std::dec << '\n';
            }
        } else {
            std::cerr << "Binder peer lookup response bytes=" << found.size() << '\n';
        }
    }
    bool pending_call_sent = false;
    if (death_registered) {
        std::vector<std::byte> pending_payload;
        append_test_u32(pending_payload, 0x12345678);
        auto pending_request = service_manager_transaction(0x46, pending_payload, {});
        auto* pending_transaction = pending_request.data() + sizeof(BinderTransportRequest) + 4;
        std::memcpy(pending_transaction, &remote_handle, sizeof(remote_handle));
        const auto sent_pending = lease.Exchange(pending_request);
        if (sent_pending.size() >= sizeof(BinderTransportReply)) {
            BinderTransportReply response{};
            std::memcpy(&response, sent_pending.data(), sizeof(response));
            pending_call_sent = response.status == 0 && response.read_bytes == 4;
        }
    } else {
        SetEvent(stop);
    }
    const DWORD waited = WaitForSingleObject(process.hProcess, 12000);
    DWORD exit_code = 1;
    if (waited == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &exit_code);
    else TerminateProcess(process.hProcess, ERROR_TIMEOUT);
    bool service_removed = false;
    if (death_registered && pending_call_sent && waited == WAIT_OBJECT_0) {
        const ULONGLONG removal_deadline = GetTickCount64() + 5000;
        while (GetTickCount64() < removal_deadline && !service_removed) {
            std::vector<std::byte> lookup_after_exit;
            append_test_u32(lookup_after_exit, 0);
            append_test_u32(lookup_after_exit, UINT32_MAX);
            append_test_interface_token(lookup_after_exit, u"android.os.IServiceManager");
            append_test_string16(lookup_after_exit, u"test.winand.remote");
            const auto removed = lease.Exchange(service_manager_transaction(4, lookup_after_exit, {}));
            if (removed.size() >= sizeof(BinderTransportReply) + 48) {
                BinderTransportReply response{};
                std::memcpy(&response, removed.data(), sizeof(response));
                const size_t parcel = sizeof(response) + response.read_bytes;
                uint32_t object_type{};
                uint64_t binder{};
                std::memcpy(&object_type, removed.data() + parcel + 20, sizeof(object_type));
                std::memcpy(&binder, removed.data() + parcel + 28, sizeof(binder));
                service_removed = response.status == 0 && object_type == 0x73622a85 && binder == 0;
            }
            if (!service_removed) Sleep(25);
        }
    }
    bool pending_call_failed = false;
    if (death_registered && service_removed && waited == WAIT_OBJECT_0) {
        BinderTransportRequest read_header{binder_transport_magic,
            binder_transport_version, binder_transport_write_read, 12, 512};
        std::vector<std::byte> read_request(sizeof(read_header));
        std::memcpy(read_request.data(), &read_header, sizeof(read_header));
        append_test_u32(read_request, 0x40086303); // BC_FREE_BUFFER is a nonblocking poll here.
        append_test_u64(read_request, 0);
        const ULONGLONG death_deadline = GetTickCount64() + 5000;
        while (GetTickCount64() < death_deadline) {
            const auto reply = lease.Exchange(read_request);
            if (reply.size() < sizeof(BinderTransportReply)) break;
            BinderTransportReply response{};
            std::memcpy(&response, reply.data(), sizeof(response));
            if (response.status) break;
            if (response.read_bytes >= 12) {
                uint32_t command{};
                uint64_t cookie{};
                std::memcpy(&command, reply.data() + sizeof(response), sizeof(command));
                std::memcpy(&cookie, reply.data() + sizeof(response) + sizeof(command), sizeof(cookie));
                death_notified = command == 0x8008720f && cookie == 0xdecafbad12345678;
            }
            if (response.read_bytes == 4) {
                uint32_t command{};
                std::memcpy(&command, reply.data() + sizeof(response), sizeof(command));
                pending_call_failed = command == 0x7205;
            }
            if (death_notified && pending_call_failed) break;
            Sleep(10);
        }
    }
    CloseHandle(process.hProcess);
    CloseHandle(ready);
    CloseHandle(stop);
    if (!routed || !death_registered || !pending_call_sent || !service_removed ||
        !death_notified || !pending_call_failed ||
        waited != WAIT_OBJECT_0 || exit_code != 0)
        std::cerr << "Binder peer result routed=" << routed << " wait=" << waited
                  << " child_exit=" << exit_code << " death_registered=" << death_registered
                  << " pending_call_sent=" << pending_call_sent << " service_removed=" << service_removed
                  << " death_notified=" << death_notified << " pending_call_failed=" << pending_call_failed << '\n';
    return routed && death_registered && pending_call_sent && service_removed && death_notified &&
        pending_call_failed &&
        waited == WAIT_OBJECT_0 && exit_code == 0;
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
    const bool service_registry = broker_registers_and_finds_a_local_service(first);
    const bool job_scheduler = broker_exposes_job_scheduler(first);
    const bool connectivity = broker_exposes_connectivity(first);
    const bool package_manager = broker_exposes_package_manager(first);
    const bool sensor_server = broker_exposes_sensor_server(first);
    const bool activity_client_controller = broker_exposes_activity_client_controller(first);
    const bool surface_composer = broker_provides_surface_composer_event_channel(first);
    const bool desktop_request = broker_routes_desktop_request(first);
    const bool peer_transaction = broker_routes_a_sync_transaction_to_a_remote_service(
        installs.first(), broker, first);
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
    if (!service_registry) std::wcerr << L"Binder ServiceManager registration assertion failed\n";
    if (!job_scheduler) std::wcerr << L"Built-in JobScheduler Binder assertion failed\n";
    if (!connectivity) std::wcerr << L"Built-in Connectivity Binder assertion failed\n";
    if (!package_manager) std::wcerr << L"Built-in PackageManager Binder assertion failed\n";
    if (!sensor_server) std::wcerr << L"Built-in SensorServer Binder assertion failed\n";
    if (!activity_client_controller)
        std::wcerr << L"Built-in ActivityClientController Binder assertion failed\n";
    if (!surface_composer)
        std::wcerr << L"SurfaceComposer Binder event-channel assertion failed\n";
    if (!desktop_request)
        std::wcerr << L"Desktop broker request routing assertion failed\n";
    if (!peer_transaction) std::wcerr << L"Binder cross-process transaction assertion failed\n";
    if (!idle_shutdown) std::wcerr << L"Idle broker shutdown assertion failed\n";
    if (!broker_restarted) std::wcerr << L"Broker restart after idle shutdown assertion failed\n";
    return isolated && shared && child_attached && first_exchange && second_exchange && binder_commands &&
        service_registry && job_scheduler && connectivity && package_manager && sensor_server &&
        activity_client_controller && surface_composer && desktop_request && peer_transaction &&
        idle_shutdown && broker_restarted;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 2 && std::wstring_view(argv[1]) == L"--binder-unit") {
            const bool service_replies = typed_service_replies_match_aidl_wire_layout();
            const bool independent_tasks = desktop_state_creates_independent_tasks();
            const bool window_transitions = desktop_state_applies_window_transitions();
            const bool stale_generation = desktop_state_rejects_stale_generation();
            const bool instance_policy = desktop_state_honors_multi_instance_policy();
            const bool invalid_identity =
                desktop_state_rejects_invalid_task_identity_and_bounds();
            const bool client_cleanup = desktop_state_removes_tasks_when_client_exits();
            if (!service_replies) std::cerr << "Typed Binder service reply assertions failed\n";
            if (!independent_tasks) std::cerr << "DesktopState independent task assertion failed\n";
            if (!window_transitions) std::cerr << "DesktopState window transition assertion failed\n";
            if (!stale_generation) std::cerr << "DesktopState stale generation assertion failed\n";
            if (!instance_policy) std::cerr << "DesktopState multi-instance assertion failed\n";
            if (!invalid_identity) std::cerr << "DesktopState invalid identity/bounds assertion failed\n";
            if (!client_cleanup) std::cerr << "DesktopState client cleanup assertion failed\n";
            return service_replies && independent_tasks && window_transitions &&
                stale_generation && instance_policy && invalid_identity && client_cleanup ? 0 : 1;
        }
        if (argc == 10 && std::wstring_view(argv[1]) == L"--desktop-channel")
            return run_desktop_channel_child(argc, argv);
        if (argc == 2 && std::wstring_view(argv[1]) == L"--desktop-transport-unit")
            return desktop_transport_tests_pass() ? 0 : 1;
        if (argc == 4 && std::wstring_view(argv[1]) == L"--join-broker") {
            const auto lease = winand::ipc::BrokerLease::Connect(argv[2], argv[3]);
            return lease.process_id() && transport_echoes_across_processes(lease) ? 0 : 1;
        }
        if (argc == 6 && std::wstring_view(argv[1]) == L"--binder-service")
            return run_remote_binder_service(argv[2], argv[3], argv[4], argv[5]);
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
