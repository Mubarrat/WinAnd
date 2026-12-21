# Windows API documentation map

The Microsoft Windows API index organizes the documented application API into
these broad areas. This list is used as the top-level coverage taxonomy for
`cw32`; each area must be expanded into SDK-header and declaration-level
coverage for a concrete SDK version.

| Area | Technology families to account for |
|---|---|
| User interface | Accessibility, DWM, globalization, high DPI, MUI, NLS, controls, common dialogs, menus, cursors, icons, animation manager, Ribbon |
| Windows environment and Shell | Shell namespace, known folders, file operations, notifications, associations, taskbar and desktop integration |
| User input and messaging | Keyboard, mouse, pointer, touch, raw input, hooks, messages, hotkeys, clipboard, IME |
| Data access and storage | Files, backup, BITS, cloud filters, data exchange, structured storage, virtual storage |
| Diagnostics | Debugging, error handling, event logging, ETW, performance counters, WER, process snapshots, wait-chain traversal |
| Graphics and multimedia | GDI, GDI+, Direct2D, Direct3D, DXGI, DirectComposition, DirectWrite, DirectShow, Media Foundation, Core Audio, WIC, OpenGL, Windows Multimedia |
| Devices | SetupAPI, Configuration Manager, PnP, HID, sensors, printing, WIA, WPD, Function Discovery, device access |
| System services | Processes, threads, memory, synchronization, filesystems, DLLs, COM, COM+, RPC, pipes, mailslots, registry, time, power, services |
| Security and identity | Authentication, authorization, tokens, ACLs, certificates, CryptoAPI, CNG, directory services, EAP, TPM, biometrics |
| Application installation and servicing | Windows Installer, deployment, packaging, side-by-side activation, Restart Manager |
| System administration and management | WMI, WinRM, Task Scheduler, Group Policy, MMC, failover clusters, system restore, update and servicing interfaces |
| Networking and Internet | Winsock, DNS, DHCP, IP Helper, HTTP Server API, WinHTTP, WinINet, WNet, RPC, RAS, SNMP, QoS, Bluetooth, Native Wi-Fi, WFP, firewall |
| Deprecated and legacy | Legacy APIs documented by Microsoft; retained only when present in the selected SDK baseline and explicitly classified |

The official index is the source for the category taxonomy:
<https://learn.microsoft.com/windows/win32/apiindex/windows-api-list>.
The complete reference navigation is at
<https://learn.microsoft.com/windows/win32/api>.

The taxonomy is not itself an API inventory. The actual inventory must be
produced from the selected SDK's declarations and metadata. Optional SDK
packages and platform-specific headers must be identified separately so that
an omitted optional component is not silently reported as covered.
