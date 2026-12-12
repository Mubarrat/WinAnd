#include "winand/binder/services/content_service.hpp"

namespace winand::ipc::binder {

void BuiltinContentService::UnregisterContentObserver(ContentObserverBinder observer) {
    static_cast<void>(observer);
}

void BuiltinContentService::RegisterContentObserver(ContentUri uri,
                                                     bool notify_for_descendants,
                                                     ContentObserverBinder observer,
                                                     int32_t user_handle,
                                                     int32_t target_sdk_version) {
    static_cast<void>(uri);
    static_cast<void>(notify_for_descendants);
    static_cast<void>(observer);
    static_cast<void>(user_handle);
    static_cast<void>(target_sdk_version);
}

} // namespace winand::ipc::binder
