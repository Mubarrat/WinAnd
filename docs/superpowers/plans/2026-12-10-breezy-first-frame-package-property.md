# Breezy Weather first-frame investigation

**Goal:** Restore the current Breezy Weather first-frame DevTools gate without losing its last known green software-rendered baseline.

**Completed:** Added strict decoding and an empty AIDL-compatible `ParceledListSlice` response for `IPackageManager.queryProperty` transaction `0xd3`, with direct-service and broker regression checks. Corrected the synthetic Android 17 VSync event payload offsets. Added fixed-record `recvmsg` handling, `MSG_DONTWAIT` support for the imported VSync stream, Linux socket syscall dispatch, and a fragmented-record regression test.

**Current evidence:** The Windows build succeeds. `winandsys.runtime_namespace` and `libbionic-win.all` pass. The full Windows Debug CTest run passes 52/54: `winand_devtools.art_first_frame` times out and `winand_devtools.art_interaction` times out before the first frame. The session reaches a readable VSync descriptor and Bionic `recvfrom`, but does not record `Choreographer.doFrame` or `app.frame.rendered`. The pinned optional ANGLE DLL is absent from the build, and production HWUI GPU presentation remains unimplemented.

## Remaining investigation

1. Trace the Android Looper's event callback after Bionic `recvfrom` through `DisplayEventDispatcher` and Choreographer scheduling.
2. Add a focused regression test at the actual failing boundary before changing event scheduling again.
3. Restore the first-frame and location-search DevTools gates, then run the full Windows CTest suite.
4. Keep the software renderer as fallback. Treat the ANGLE EGL/D3D11 surface and zero-readback gate as separate incomplete Phase 2 work.
