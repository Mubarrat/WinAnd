typedef void* EGLDisplay;
typedef unsigned int EGLBoolean;
typedef int EGLint;
typedef long EGLAttrib;

static int HasExtension(const char* extensions, const char* wanted) {
    if (!extensions || !wanted) return 0;
    unsigned int wanted_length = 0;
    while (wanted[wanted_length]) ++wanted_length;
    for (const char* current = extensions; *current;) {
        while (*current == ' ') ++current;
        const char* end = current;
        while (*end && *end != ' ') ++end;
        unsigned int length = (unsigned int)(end - current);
        if (length == wanted_length) {
            unsigned int index = 0;
            while (index < length && current[index] == wanted[index]) ++index;
            if (index == length) return 1;
        }
        current = end;
    }
    return 0;
}

extern EGLDisplay eglGetDisplay(void* native_display);
extern EGLBoolean eglInitialize(EGLDisplay display, EGLint* major, EGLint* minor);
extern const char* eglQueryString(EGLDisplay display, EGLint name);
extern void* eglGetProcAddress(const char* name);
extern EGLint eglGetError(void);
extern EGLBoolean eglChooseConfig(EGLDisplay display, const EGLint* attributes,
                                  void** configs, EGLint size, EGLint* count);
extern EGLBoolean eglBindAPI(unsigned int api);
extern EGLBoolean eglMakeCurrent(EGLDisplay display, void* draw, void* read, void* context);
extern void* eglCreateWindowSurface(EGLDisplay display, void* config, void* window,
                                    const EGLint* attributes);
extern void* eglCreatePbufferSurface(EGLDisplay display, void* config, const EGLint* attributes);
extern void* eglCreateContext(EGLDisplay display, void* config, void* share, const EGLint* attributes);
extern EGLBoolean eglSwapBuffers(EGLDisplay display, void* surface);
extern EGLBoolean eglQueryContext(EGLDisplay display, void* context,
                                  EGLint attribute, EGLint* value);
extern void* eglGetCurrentDisplay(void);
extern void* eglGetCurrentContext(void);
extern EGLBoolean eglGetConfigAttrib(EGLDisplay display, void* config,
                                     EGLint attribute, EGLint* value);
extern EGLBoolean eglDestroyContext(EGLDisplay display, void* context);
extern EGLBoolean eglDestroySurface(EGLDisplay display, void* surface);
extern EGLBoolean eglTerminate(EGLDisplay display);
extern EGLBoolean eglReleaseThread(void);
extern EGLBoolean eglSwapInterval(EGLDisplay display, EGLint interval);
extern EGLBoolean eglQuerySurface(EGLDisplay display, void* surface,
                                  EGLint attribute, EGLint* value);
extern EGLBoolean eglSurfaceAttrib(EGLDisplay display, void* surface,
                                   EGLint attribute, EGLint value);
extern void* eglCreateSyncKHR(EGLDisplay display, unsigned int type,
                              const EGLint* attributes);
extern EGLint eglClientWaitSyncKHR(EGLDisplay display, void* sync,
                                   EGLint flags, unsigned long timeout);
extern EGLBoolean eglWaitSyncKHR(EGLDisplay display, void* sync, EGLint flags);
extern EGLBoolean eglDestroySyncKHR(EGLDisplay display, void* sync);
extern EGLBoolean eglQuerySurfacePointerANGLE(EGLDisplay display, void* surface,
                                              EGLint attribute, void** value);
extern void glClearColor(float red, float green, float blue, float alpha);
extern void glClear(unsigned int mask);
extern void glFinish(void);
typedef void* (*CreatePbufferFromClientBufferFn)(EGLDisplay, unsigned int, void*, void*, const EGLint*);
typedef EGLBoolean (*QueryDisplayAttribFn)(EGLDisplay, EGLint, EGLAttrib*);
typedef EGLBoolean (*QueryDeviceAttribFn)(void*, EGLint, EGLAttrib*);
typedef void (*GlFlushFn)(void);

__attribute__((visibility("default")))
int guest_angle_egl_fixture(void) {
    if (eglGetDisplay((void*)1)) return -5;
    if (eglGetError() != 0x3008) return -6; // EGL_BAD_DISPLAY
    if (eglGetError() != 0x3000) return -7; // EGL_SUCCESS after error consumption
    EGLDisplay display = eglGetDisplay((void*)0);
    if (!display) return -1;
    EGLint major = 0;
    EGLint minor = 0;
    if (!eglInitialize(display, &major, &minor)) return -2;
    if (!eglQueryString(display, 0x3054)) return -3; // EGL_VERSION
    if (!eglGetProcAddress("eglInitialize")) return -4;
    return major * 100 + minor;
}

__attribute__((visibility("default")))
int guest_angle_egl_core_entry_points(void) {
    static const char* names[] = {
        "eglQueryContext", "eglGetCurrentDisplay", "eglGetCurrentContext",
        "eglGetConfigAttrib", "eglDestroyContext", "eglDestroySurface",
        "eglTerminate", "eglReleaseThread", "eglSwapInterval",
        "eglQuerySurface", "eglSurfaceAttrib"};
    for (unsigned int index = 0; index < sizeof(names) / sizeof(names[0]); ++index) {
        if (!eglGetProcAddress(names[index])) return (int)index + 1;
    }
    return 0;
}

__attribute__((visibility("default")))
int guest_angle_egl_sync_image_entry_points(void) {
    EGLDisplay display = eglGetDisplay((void*)0);
    EGLint major = 0;
    EGLint minor = 0;
    if (!display || !eglInitialize(display, &major, &minor)) return 1;
    const char* extensions = eglQueryString(display, 0x3055);
    static const struct {
        const char* name;
        const char* extension;
    } entry_points[] = {
        {"eglCreateImageKHR", "EGL_KHR_image_base"},
        {"eglDestroyImageKHR", "EGL_KHR_image_base"},
        {"eglCreateSyncKHR", "EGL_KHR_fence_sync"},
        {"eglDestroySyncKHR", "EGL_KHR_fence_sync"},
        {"eglClientWaitSyncKHR", "EGL_KHR_fence_sync"},
        {"eglWaitSyncKHR", "EGL_KHR_wait_sync"},
        {"eglSetDamageRegionKHR", "EGL_KHR_partial_update"},
        {"eglSwapBuffersWithDamageKHR", "EGL_KHR_swap_buffers_with_damage"}};
    for (unsigned int index = 0; index < sizeof(entry_points) / sizeof(entry_points[0]); ++index) {
        int supported = HasExtension(extensions, entry_points[index].extension);
        int exposed = eglGetProcAddress(entry_points[index].name) != (void*)0;
        if (supported != exposed) return (int)index + 2;
    }
    return 0;
}

__attribute__((visibility("default")))
unsigned int guest_angle_host_device_entry_points(void) {
    if (!eglGetProcAddress("eglCreatePbufferFromClientBuffer")) return 1;
    if (!eglGetProcAddress("eglQueryDisplayAttribEXT")) return 2;
    if (!eglGetProcAddress("eglQueryDeviceAttribEXT")) return 3;
    return 0;
}

__attribute__((visibility("default")))
int guest_angle_render_host_texture(void* host_device, void* texture, int width) {
    EGLDisplay display = eglGetDisplay((void*)0);
    EGLint major = 0;
    EGLint minor = 0;
    if (!display || !eglInitialize(display, &major, &minor)) return -1;
    QueryDisplayAttribFn query_display = (QueryDisplayAttribFn)
        eglGetProcAddress("eglQueryDisplayAttribEXT");
    QueryDeviceAttribFn query_device = (QueryDeviceAttribFn)
        eglGetProcAddress("eglQueryDeviceAttribEXT");
    CreatePbufferFromClientBufferFn create_surface = (CreatePbufferFromClientBufferFn)
        eglGetProcAddress("eglCreatePbufferFromClientBuffer");
    GlFlushFn flush = (GlFlushFn)eglGetProcAddress("glFlush");
    if (!query_display || !query_device || !create_surface || !flush) return -2;
    EGLAttrib egl_device = 0;
    EGLAttrib d3d_device = 0;
    if (!query_display(display, 0x322C, &egl_device)) return -3; // EGL_DEVICE_EXT
    if (!query_device((void*)egl_device, 0x33A1, &d3d_device)) return -4; // EGL_D3D11_DEVICE_ANGLE
    if ((void*)d3d_device != host_device) return -5;
    EGLint config_attributes[] = {
        0x3033, 1, 0x3040, 4, 0x3024, 8, 0x3023, 8,
        0x3022, 8, 0x3021, 8, 0x3038};
    void* config = (void*)0;
    EGLint count = 0;
    if (!eglChooseConfig(display, config_attributes, &config, 1, &count) || count != 1)
        return -6;
    EGLint surface_attributes[] = {0x3038};
    void* surface = create_surface(display, 0x33A3, texture, config, surface_attributes);
    if (!surface) return -7;
    if (!eglBindAPI(0x30A0)) return -8;
    EGLint context_attributes[] = {0x3098, 2, 0x3038};
    void* context = eglCreateContext(display, config, (void*)0, context_attributes);
    if (!context || !eglMakeCurrent(display, surface, surface, context)) return -9;
    EGLint value = 0;
    if (eglGetCurrentDisplay() != display || eglGetCurrentContext() != context) return -10;
    if (!eglQueryContext(display, context, 0x3097, &value) || value != 0x30A0) return -11;
    if (!eglGetConfigAttrib(display, config, 0x3024, &value) || value != 8) return -12;
    if (!eglQuerySurface(display, surface, 0x3057, &value) || value != width) return -13;
    if (!eglSwapInterval(display, 0)) return -14;
    if (eglSurfaceAttrib(display, surface, 0x3093, 0x3084)) return -15;
    if (eglGetError() == 0x3000) return -18;
    glClearColor(0.75f, 0.25f, 0.125f, 1.0f);
    glClear(0x00004000);
    flush();
    const char* extensions = eglQueryString(display, 0x3055);
    if (HasExtension(extensions, "EGL_KHR_fence_sync")) {
        EGLint sync_attributes[] = {0x3038};
        void* sync = eglCreateSyncKHR(display, 0x30F9, sync_attributes);
        if (!sync) return -19;
        EGLint wait_result = eglClientWaitSyncKHR(display, sync, 1, 0);
        if (wait_result != 0x30F5 && wait_result != 0x30F6) return -20;
        if (!eglWaitSyncKHR(display, sync, 0) || !eglDestroySyncKHR(display, sync)) return -21;
    }
    if (!eglSwapBuffers(display, surface)) return -10;
    if (!eglMakeCurrent(display, (void*)0, (void*)0, (void*)0)) return -16;
    if (!eglDestroySurface(display, surface) || !eglDestroyContext(display, context)) return -17;
    return 0;
}

__attribute__((visibility("default")))
void* guest_angle_render_fixture(void) {
    EGLDisplay display = eglGetDisplay((void*)0);
    EGLint config_attributes[] = {
        0x3033, 1, 0x3040, 4, 0x3024, 8, 0x3023, 8,
        0x3022, 8, 0x3021, 8, 0x3038};
    void* config = (void*)0;
    EGLint count = 0;
    if (!eglChooseConfig(display, config_attributes, &config, 1, &count) || count != 1)
        return (void*)0;
    if (!eglBindAPI(0x30A0)) return (void*)0; // EGL_OPENGL_ES_API
    EGLint context_attributes[] = {0x3098, 2, 0x3038}; // EGL_CONTEXT_CLIENT_VERSION
    void* context = eglCreateContext(display, config, (void*)0, context_attributes);
    if (!context) return (void*)0;
    EGLint surface_attributes[] = {0x3057, 32, 0x3056, 32, 0x3038};
    void* surface = eglCreatePbufferSurface(display, config, surface_attributes);
    if (!surface || !eglMakeCurrent(display, surface, surface, context)) return (void*)0;
    glClearColor(0.75f, 0.25f, 0.125f, 1.0f);
    glClear(0x00004000); // GL_COLOR_BUFFER_BIT
    glFinish();
    if (!eglSwapBuffers(display, surface)) return (void*)0;
    void* handle = (void*)0;
    if (!eglQuerySurfacePointerANGLE(display, surface, 0x3200, &handle)) return (void*)0;
    return handle;
}

__attribute__((visibility("default")))
int guest_angle_swap_host_window_surface(void) {
    EGLDisplay display = eglGetDisplay((void*)0);
    EGLint config_attributes[] = {
        0x3033, 1, 0x3040, 4, 0x3024, 8, 0x3023, 8,
        0x3022, 8, 0x3021, 8, 0x3038};
    void* config = (void*)0;
    EGLint count = 0;
    if (!eglChooseConfig(display, config_attributes, &config, 1, &count) || count != 1)
        return -1;
    if (!eglBindAPI(0x30A0)) return -2;
    EGLint context_attributes[] = {0x3098, 2, 0x3038};
    void* context = eglCreateContext(display, config, (void*)0, context_attributes);
    if (!context) return -3;
    EGLint surface_attributes[] = {0x3038};
    void* surface = eglCreateWindowSurface(display, config, (void*)1, surface_attributes);
    if (!surface) return -4;
    if (!eglMakeCurrent(display, surface, surface, context)) return -5;
    glClearColor(0.2f, 0.4f, 0.8f, 1.0f);
    glClear(0x00004000);
    if (!eglSwapBuffers(display, surface)) return -6;
    return 0;
}

__attribute__((visibility("default")))
int guest_angle_shutdown(void) {
    EGLDisplay display = eglGetDisplay((void*)0);
    if (!eglTerminate(display)) return -1;
    return eglReleaseThread() ? 0 : -2;
}
