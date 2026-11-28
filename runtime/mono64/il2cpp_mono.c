// il2cpp_mono.c - the il2cpp_* API of Unity's IL2CPP players, implemented on Unity's Mono.
//
// Unity's 64-bit ARM Android players exist only for IL2CPP: their libunity.so dlopens libil2cpp.so
// and looks up the il2cpp_* functions (175 in 2017.4, 234 in 6000.0) by name. This library is
// that libil2cpp.so for a Mono game: its own managed assemblies (the desktop build's Managed
// folder, with the IL2CPP player's UnityEngine modules) run on Unity's own Mono runtime built for
// aarch64 Linux (libmonobdwgc-2.0.so, from the Unity-Technologies/mono branch of the game's Unity
// line), and every il2cpp_* call becomes the Mono call Unity's Mono players make for it. No IL2CPP
// conversion, no C++ compile: the game's IL is JIT-compiled at run time as on the desktop.
//
// What makes this work (docs/mono-arm64.md has the evidence):
//   - libunity treats IL2CPP's handles as opaque: Il2CppClass*, MethodInfo*, FieldInfo*,
//     Il2CppType*, Il2CppImage*... are only passed back to il2cpp_* functions. So here they are
//     MonoClass*, MonoMethod*, MonoClassField*, MonoType*, MonoImage*.... The one field libunity
//     reads itself is the class "user data" word at il2cpp_class_get_userdata_offset(), which
//     Unity's Mono has too (MonoClass.unity_user_data, mono_class_get_userdata_offset).
//   - Objects are read in place: the header is 16 bytes (Il2CppObject {klass, monitor}, MonoObject
//     {vtable, synchronisation}), instance fields at il2cpp_field_get_offset (header included in
//     both), arrays {header, bounds, max_length, data at 32} and strings {header, length, UTF-16
//     chars at 20} have the same layouts.
//   - libunity registers its internal calls with the managed names Mono uses
//     ("UnityEngine.Transform::get_position_Injected"), before il2cpp_init: they are queued and
//     handed to mono_add_internal_call once Mono runs. Their C signatures are the ones Mono's JIT
//     calls (AAPCS64 for both).
//   - Managed code is entered only through il2cpp_runtime_invoke (mono_runtime_invoke); libunity
//     never catches IL2CPP's C++ exceptions, so il2cpp_raise_exception is mono_raise_exception, as
//     in Unity's Mono players.
// Semantics follow IL2CPP's where they differ from the obvious Mono call (method lookup by name
// searches the parents, image names keep ".dll", ...).
//
// Loaded by ua_host (runtime/host/mono64.c) as a host library: libunity's dlopen("libil2cpp.so")
// is mapped to it (so_map_library), and ua_host hands it the loader's dlopen/dlsym first
// (ua_mono_setup), for the game's P/Invokes into Android libraries.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <dirent.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "il2cpp_mono.h"

#define API __attribute__((visibility("default")))
typedef int gboolean;
typedef struct _MonoDomain MonoDomain;
typedef struct _MonoAssembly MonoAssembly;
typedef struct _MonoImage MonoImage;
typedef struct _MonoClass MonoClass;
typedef struct _MonoType MonoType;
typedef struct _MonoMethod MonoMethod;
typedef struct _MonoMethodSignature MonoMethodSignature;
typedef struct _MonoClassField MonoClassField;
typedef struct _MonoProperty MonoProperty;
typedef struct _MonoEvent MonoEvent;
typedef struct _MonoObject MonoObject;
typedef struct _MonoString MonoString;
typedef struct _MonoArray MonoArray;
typedef struct _MonoThread MonoThread;
typedef struct _MonoVTable MonoVTable;
typedef struct _MonoCustomAttrInfo MonoCustomAttrInfo;
typedef struct _MonoReflectionType MonoReflectionType;
typedef MonoObject MonoException;
typedef uint16_t Il2CppChar;
typedef void (*fnptr)(void);
typedef gboolean (*MonoStackWalk)(MonoMethod *method, int32_t native_offset, int32_t il_offset, gboolean managed, void *data);

// ---------------------------------------------------------------------------------------------
// Mono's functions, bound with dlsym (one bridge for every Unity line's Mono: what a line lacks
// stays NULL and the il2cpp_* function using it falls back)
#define MONO_FUNCS(X) \
    X(MonoDomain *, mono_jit_init_version, (const char *, const char *)) \
    X(void, mono_domain_set_config, (MonoDomain *, const char *, const char *)) \
    X(void, mono_install_assembly_load_hook, (void (*)(MonoAssembly *, void *), void *)) \
    X(void, mono_set_dirs, (const char *, const char *)) \
    X(void, mono_set_assemblies_path, (const char *)) \
    X(void, mono_set_config_dir, (const char *)) \
    X(void, mono_config_parse, (const char *)) \
    X(void, mono_set_signal_chaining, (gboolean)) \
    X(void, mono_jit_parse_options, (int, char **)) \
    X(void, mono_add_internal_call, (const char *, const void *)) \
    X(MonoDomain *, mono_get_root_domain, (void)) \
    X(MonoDomain *, mono_domain_get, (void)) \
    X(MonoAssembly *, mono_domain_assembly_open, (MonoDomain *, const char *)) \
    X(MonoImage *, mono_assembly_get_image, (MonoAssembly *)) \
    X(MonoImage *, mono_get_corlib, (void)) \
    X(const char *, mono_image_get_name, (MonoImage *)) \
    X(const char *, mono_image_get_filename, (MonoImage *)) \
    X(MonoAssembly *, mono_image_get_assembly, (MonoImage *)) \
    X(uint32_t, mono_image_get_entry_point, (MonoImage *)) \
    X(int, mono_image_get_table_rows, (MonoImage *, int)) \
    X(MonoMethod *, mono_get_method, (MonoImage *, uint32_t, MonoClass *)) \
    X(MonoClass *, mono_unity_class_get, (MonoImage *, uint32_t)) \
    X(MonoClass *, mono_class_get, (MonoImage *, uint32_t)) \
    X(MonoClass *, mono_class_from_name, (MonoImage *, const char *, const char *)) \
    X(MonoClass *, mono_class_from_mono_type, (MonoType *)) \
    X(MonoType *, mono_reflection_type_get_type, (MonoReflectionType *)) \
    X(MonoType *, mono_class_get_type, (MonoClass *)) \
    X(const char *, mono_class_get_name, (MonoClass *)) \
    X(const char *, mono_class_get_namespace, (MonoClass *)) \
    X(MonoClass *, mono_class_get_parent, (MonoClass *)) \
    X(MonoClass *, mono_class_get_nesting_type, (MonoClass *)) \
    X(MonoClass *, mono_class_get_element_class, (MonoClass *)) \
    X(MonoImage *, mono_class_get_image, (MonoClass *)) \
    X(int, mono_image_is_dynamic, (MonoImage *)) \
    X(uint32_t, mono_class_get_flags, (MonoClass *)) \
    X(int, mono_class_get_rank, (MonoClass *)) \
    X(uint32_t, mono_class_get_type_token, (MonoClass *)) \
    X(int32_t, mono_class_instance_size, (MonoClass *)) \
    X(int32_t, mono_class_value_size, (MonoClass *, uint32_t *)) \
    X(int, mono_class_num_fields, (MonoClass *)) \
    X(gboolean, mono_class_is_valuetype, (MonoClass *)) \
    X(gboolean, mono_class_is_enum, (MonoClass *)) \
    X(MonoType *, mono_class_enum_basetype, (MonoClass *)) \
    X(gboolean, mono_class_is_subclass_of, (MonoClass *, MonoClass *, gboolean)) \
    X(gboolean, mono_class_is_assignable_from, (MonoClass *, MonoClass *)) \
    X(int32_t, mono_class_array_element_size, (MonoClass *)) \
    X(int32_t, mono_array_element_size, (MonoClass *)) \
    X(MonoClassField *, mono_class_get_fields, (MonoClass *, void **)) \
    X(MonoMethod *, mono_class_get_methods, (MonoClass *, void **)) \
    X(MonoProperty *, mono_class_get_properties, (MonoClass *, void **)) \
    X(MonoEvent *, mono_class_get_events, (MonoClass *, void **)) \
    X(MonoClass *, mono_class_get_nested_types, (MonoClass *, void **)) \
    X(MonoClass *, mono_class_get_interfaces, (MonoClass *, void **)) \
    X(MonoClassField *, mono_class_get_field_from_name, (MonoClass *, const char *)) \
    X(MonoMethod *, mono_class_get_method_from_name, (MonoClass *, const char *, int)) \
    X(MonoProperty *, mono_class_get_property_from_name, (MonoClass *, const char *)) \
    X(gboolean, mono_class_is_generic, (MonoClass *)) \
    X(gboolean, mono_class_is_inflated, (MonoClass *)) \
    X(gboolean, mono_class_is_blittable, (MonoClass *)) \
    X(int, mono_class_get_userdata_offset, (void)) \
    X(void, mono_class_set_userdata, (MonoClass *, void *)) \
    X(gboolean, mono_unity_class_is_abstract, (MonoClass *)) \
    X(gboolean, mono_unity_class_is_interface, (MonoClass *)) \
    X(uint32_t, mono_unity_class_get_data_size, (MonoClass *)) \
    X(void, mono_unity_class_for_each, (void (*)(MonoClass *, void *), void *)) \
    X(MonoVTable *, mono_class_vtable, (MonoDomain *, MonoClass *)) \
    X(MonoVTable *, mono_unity_class_try_get_vtable, (MonoDomain *, MonoClass *)) \
    X(void *, mono_vtable_get_static_field_data, (MonoVTable *)) \
    X(void, mono_runtime_class_init, (MonoVTable *)) \
    X(MonoObject *, mono_object_new, (MonoDomain *, MonoClass *)) \
    X(MonoClass *, mono_object_get_class, (MonoObject *)) \
    X(uint32_t, mono_object_get_size, (MonoObject *)) \
    X(MonoMethod *, mono_object_get_virtual_method, (MonoObject *, MonoMethod *)) \
    X(void *, mono_object_unbox, (MonoObject *)) \
    X(MonoObject *, mono_value_box, (MonoDomain *, MonoClass *, void *)) \
    X(MonoArray *, mono_array_new, (MonoDomain *, MonoClass *, uintptr_t)) \
    X(MonoArray *, mono_array_new_specific, (MonoVTable *, uintptr_t)) \
    X(MonoArray *, mono_array_new_full, (MonoDomain *, MonoClass *, uintptr_t *, intptr_t *)) \
    X(MonoClass *, mono_array_class_get, (MonoClass *, uint32_t)) \
    X(MonoClass *, mono_bounded_array_class_get, (MonoClass *, uint32_t, gboolean)) \
    X(uintptr_t, mono_array_length, (MonoArray *)) \
    X(MonoString *, mono_string_new, (MonoDomain *, const char *)) \
    X(MonoString *, mono_string_new_len, (MonoDomain *, const char *, uint32_t)) \
    X(MonoString *, mono_string_new_utf16, (MonoDomain *, const Il2CppChar *, int32_t)) \
    X(MonoString *, mono_string_new_wrapper, (const char *)) \
    X(MonoString *, mono_string_intern, (MonoString *)) \
    X(MonoString *, mono_string_empty, (MonoDomain *)) \
    X(MonoString *, mono_string_is_interned, (MonoString *)) \
    X(char *, mono_string_to_utf8, (MonoString *)) \
    X(uint32_t, mono_field_get_flags, (MonoClassField *)) \
    X(const char *, mono_field_get_name, (MonoClassField *)) \
    X(MonoClass *, mono_field_get_parent, (MonoClassField *)) \
    X(uint32_t, mono_field_get_offset, (MonoClassField *)) \
    X(MonoType *, mono_field_get_type, (MonoClassField *)) \
    X(void, mono_field_get_value, (MonoObject *, MonoClassField *, void *)) \
    X(MonoObject *, mono_field_get_value_object, (MonoDomain *, MonoClassField *, MonoObject *)) \
    X(void, mono_field_set_value, (MonoObject *, MonoClassField *, void *)) \
    X(void, mono_field_static_get_value, (MonoVTable *, MonoClassField *, void *)) \
    X(void, mono_field_static_set_value, (MonoVTable *, MonoClassField *, void *)) \
    X(MonoObject *, mono_field_get_object, (MonoDomain *, MonoClass *, MonoClassField *)) \
    X(gboolean, mono_unity_class_field_is_literal, (MonoClassField *)) \
    X(const char *, mono_method_get_name, (MonoMethod *)) \
    X(MonoClass *, mono_method_get_class, (MonoMethod *)) \
    X(MonoMethodSignature *, mono_method_signature, (MonoMethod *)) \
    X(uint32_t, mono_signature_get_param_count, (MonoMethodSignature *)) \
    X(MonoType *, mono_signature_get_params, (MonoMethodSignature *, void **)) \
    X(MonoType *, mono_signature_get_return_type, (MonoMethodSignature *)) \
    X(uint32_t, mono_method_get_flags, (MonoMethod *, uint32_t *)) \
    X(uint32_t, mono_method_get_token, (MonoMethod *)) \
    X(void, mono_method_get_param_names, (MonoMethod *, const char **)) \
    X(MonoObject *, mono_method_get_object, (MonoDomain *, MonoMethod *, MonoClass *)) \
    X(gboolean, unity_mono_method_is_generic, (MonoMethod *)) \
    X(gboolean, unity_mono_method_is_inflated, (MonoMethod *)) \
    X(const char *, mono_property_get_name, (MonoProperty *)) \
    X(MonoMethod *, mono_property_get_get_method, (MonoProperty *)) \
    X(MonoMethod *, mono_property_get_set_method, (MonoProperty *)) \
    X(MonoClass *, mono_property_get_parent, (MonoProperty *)) \
    X(uint32_t, mono_property_get_flags, (MonoProperty *)) \
    X(MonoCustomAttrInfo *, mono_custom_attrs_from_class, (MonoClass *)) \
    X(MonoCustomAttrInfo *, mono_custom_attrs_from_method, (MonoMethod *)) \
    X(MonoCustomAttrInfo *, mono_custom_attrs_from_field, (MonoClass *, MonoClassField *)) \
    X(gboolean, mono_custom_attrs_has_attr, (MonoCustomAttrInfo *, MonoClass *)) \
    X(MonoObject *, mono_custom_attrs_get_attr, (MonoCustomAttrInfo *, MonoClass *)) \
    X(MonoArray *, mono_custom_attrs_construct, (MonoCustomAttrInfo *)) \
    X(void, mono_custom_attrs_free, (MonoCustomAttrInfo *)) \
    X(MonoObject *, mono_runtime_invoke, (MonoMethod *, void *, void **, MonoObject **)) \
    X(MonoObject *, mono_runtime_invoke_array, (MonoMethod *, void *, MonoArray *, MonoObject **)) \
    X(void, mono_runtime_object_init, (MonoObject *)) \
    X(void, mono_runtime_unhandled_exception_policy_set, (int)) \
    X(int, mono_runtime_set_main_args, (int, char **)) \
    X(void, mono_raise_exception, (MonoException *)) \
    X(MonoException *, mono_exception_from_name_msg, (MonoImage *, const char *, const char *, const char *)) \
    X(MonoException *, mono_get_exception_argument_null, (const char *)) \
    X(void, mono_unhandled_exception, (MonoObject *)) \
    X(uint32_t, mono_gchandle_new, (MonoObject *, gboolean)) \
    X(uint32_t, mono_gchandle_new_weakref, (MonoObject *, gboolean)) \
    X(MonoObject *, mono_gchandle_get_target, (uint32_t)) \
    X(void, mono_gchandle_free, (uint32_t)) \
    X(void *, mono_gchandle_new_v2, (MonoObject *, gboolean)) \
    X(void *, mono_gchandle_new_weakref_v2, (MonoObject *, gboolean)) \
    X(MonoObject *, mono_gchandle_get_target_v2, (void *)) \
    X(void, mono_gchandle_free_v2, (void *)) \
    X(void, mono_unity_gc_handles_foreach_get_target, (void (*)(void *, void *), void *)) \
    X(void, mono_gc_collect, (int)) \
    X(int, mono_gc_collect_a_little, (void)) \
    X(void, mono_unity_gc_enable, (void)) \
    X(void, mono_unity_gc_disable, (void)) \
    X(int, mono_unity_gc_is_disabled, (void)) \
    X(void, mono_unity_gc_set_mode, (int)) \
    X(int64_t, mono_gc_get_used_size, (void)) \
    X(int64_t, mono_gc_get_heap_size, (void)) \
    X(gboolean, mono_gc_is_incremental, (void)) \
    X(int64_t, mono_gc_get_max_time_slice_ns, (void)) \
    X(void, mono_gc_set_max_time_slice_ns, (int64_t)) \
    X(void, mono_gc_wbarrier_generic_nostore, (void *)) \
    X(void, mono_unity_gc_heap_foreach, (void (*)(void *, void *), void *)) \
    X(void, mono_unity_stop_gc_world, (void)) \
    X(void, mono_unity_start_gc_world, (void)) \
    X(int, mono_gc_register_root, (char *, size_t, void *, int, void *, const char *)) \
    X(void, mono_gc_deregister_root, (char *)) \
    X(uint32_t, mono_unity_object_header_size, (void)) \
    X(uint32_t, mono_unity_array_object_header_size, (void)) \
    X(uint32_t, mono_unity_offset_of_array_length_in_array_object_header, (void)) \
    X(uint32_t, mono_unity_offset_of_array_bounds_in_array_object_header, (void)) \
    X(uint32_t, mono_unity_allocation_granularity, (void)) \
    X(void *, mono_unity_liveness_calculation_begin, (MonoClass *, uint32_t, void *, void *, void *, void *)) \
    X(void, mono_unity_liveness_calculation_end, (void *)) \
    X(void *, mono_unity_liveness_allocate_struct, (MonoClass *, uint32_t, void *, void *, void *)) \
    X(void, mono_unity_liveness_finalize, (void *)) \
    X(void, mono_unity_liveness_free_struct, (void *)) \
    X(void, mono_unity_liveness_calculation_from_root, (MonoObject *, void *)) \
    X(void, mono_unity_liveness_calculation_from_statics, (void *)) \
    X(MonoThread *, mono_thread_current, (void)) \
    X(MonoThread *, mono_thread_attach, (MonoDomain *)) \
    X(void, mono_thread_detach, (MonoThread *)) \
    X(void, mono_stack_walk, (MonoStackWalk, void *)) \
    X(MonoObject *, mono_type_get_object, (MonoDomain *, MonoType *)) \
    X(int, mono_type_get_type, (MonoType *)) \
    X(char *, mono_type_get_name_full, (MonoType *, int)) \
    X(gboolean, mono_type_is_byref, (MonoType *)) \
    X(uint32_t, mono_type_get_attrs, (MonoType *)) \
    X(gboolean, mono_metadata_type_equal, (MonoType *, MonoType *)) \
    X(gboolean, mono_unity_type_is_static, (MonoType *)) \
    X(gboolean, mono_unity_type_is_pointer_type, (MonoType *)) \
    X(void, mono_unity_type_get_name_full_chunked, (MonoType *, void (*)(void *, void *), void *)) \
    X(MonoClass *, mono_type_get_class, (MonoType *)) \
    X(MonoType *, mono_type_get_ptr_type, (MonoType *)) \
    X(MonoClass *, mono_type_get_array_type_eclass, (MonoType *)) \
    X(void, mono_monitor_enter, (MonoObject *)) \
    X(gboolean, mono_monitor_try_enter, (MonoObject *, uint32_t)) \
    X(void, mono_monitor_exit, (MonoObject *)) \
    X(void *, mono_unity_capture_memory_snapshot, (void)) \
    X(void, mono_unity_free_captured_memory_snapshot, (void *)) \
    X(void, mono_set_find_plugin_callback, (const char *(*)(const char *))) \
    X(void, mono_unity_install_unitytls_interface, (const void *)) \
    X(void *, mono_dl_fallback_register, (void *, void *, void *, void *)) \
    X(void, mono_dllmap_insert, (MonoImage *, const char *, const char *, const char *, const char *)) \
    X(void, mono_trace_set_log_handler, (void (*)(const char *, const char *, const char *, int, void *), void *)) \
    X(void, mono_free, (void *))

#define DECL(r, n, a) static r (*m_##n) a;
MONO_FUNCS(DECL)
#undef DECL

// ---------------------------------------------------------------------------------------------
// state
static void *g_mono;                     // libmonobdwgc-2.0.so
static MonoDomain *g_domain;             // the root domain (IL2CPP has one)
static struct ua_mono_host g_host;
static int g_unity_major, g_unity_minor; // the player's Unity line: some IL2CPP structs grew with it
static int g_trace;                      // UA_MONO64_TRACE: log unusual calls
static int g_incremental;                // the collector is incremental (then stores need its barrier)
static int g_gc_slice_ms;                // boot.config's gc-max-time-slice (ua_host), 0: not incremental
static char g_data_dir[PATH_MAX], g_config_dir[PATH_MAX], g_managed[PATH_MAX], g_temp_dir[PATH_MAX];
static int g_argc;
static char **g_argv;
static const char *(*g_find_plugin)(const char *);
static void (*g_log_cb)(const char *);
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct { char *name; const void *fn; } icall;
static icall *g_icalls;
static int g_nicalls, g_capicalls;

static MonoAssembly **g_asm;             // what il2cpp_domain_get_assemblies returns
static size_t g_nasm, g_capasm;

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[mono64] %s\n", b);
}
#define TRACE(...) do { if (g_trace) logf_(__VA_ARGS__); } while (0)

static void unity_version(const char *v)
{
    if (v && *v) { g_unity_major = atoi(v); const char *d = strchr(v, '.'); g_unity_minor = d ? atoi(d + 1) : 0; }
}
static int unity_at_least(int major, int minor)
{
    return g_unity_major > major || (g_unity_major == major && g_unity_minor >= minor);
}

static char g_runtime_dir[PATH_MAX];   // the folder of libmonobdwgc-2.0.so
static int runtime_dir_file(const char *name, char *out, size_t n)
{
    struct stat st;
    snprintf(out, n, "%s/%s", g_runtime_dir, name);
    return stat(out, &st) == 0;
}

static void bind_mono(void)
{
    if (g_mono) return;
    char path[PATH_MAX];
    const char *e = getenv("UA_MONO64_RUNTIME");
    if (e && *e) snprintf(path, sizeof path, "%s", e);
    else {
        // libmonobdwgc-2.0.so next to this library
        Dl_info di;
        if (dladdr((void *)bind_mono, &di) && di.dli_fname) {
            snprintf(path, sizeof path, "%s", di.dli_fname);
            char *s = strrchr(path, '/');
            if (s) snprintf(s + 1, sizeof path - (size_t)(s + 1 - path), "libmonobdwgc-2.0.so");
            else snprintf(path, sizeof path, "libmonobdwgc-2.0.so");
        } else snprintf(path, sizeof path, "libmonobdwgc-2.0.so");
    }
    g_mono = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    if (!g_mono) { logf_("cannot load Mono (%s): %s", path, dlerror()); abort(); }
    snprintf(g_runtime_dir, sizeof g_runtime_dir, "%s", path);
    char *slash = strrchr(g_runtime_dir, '/');
    if (slash) *slash = 0; else snprintf(g_runtime_dir, sizeof g_runtime_dir, ".");
#define BIND(r, n, a) m_##n = (r (*) a)dlsym(g_mono, #n);
    MONO_FUNCS(BIND)
#undef BIND
    if (!m_mono_jit_init_version || !m_mono_runtime_invoke || !m_mono_add_internal_call)
    { logf_("%s is not a Mono runtime", path); abort(); }
    // the collector's calls every line's runtime has and libunity uses without asking: a runtime
    // built without them (a broken build of the collector) would run until the first collection
    // and stop there in a call through a null pointer
    if (!m_mono_gc_collect || !m_mono_gc_get_used_size || !m_mono_gc_get_heap_size)
    { logf_("%s lacks mono_gc_collect / mono_gc_get_used_size / mono_gc_get_heap_size: not a complete build of the runtime", path); abort(); }
    logf_("Mono runtime %s", path);
}

__attribute__((constructor)) static void il2cpp_mono_load(void)
{
    g_trace = getenv("UA_MONO64_TRACE") != NULL;
    unity_version(getenv("UA_UNITY_VERSION"));
    bind_mono();
}

API int ua_mono_setup(const struct ua_mono_host *host)
{
    if (!host || host->size < UA_MONO_HOST_MIN_SIZE) return -1;
    memset(&g_host, 0, sizeof g_host);           // (an older ua_host's struct: the fields it lacks stay NULL)
    memcpy(&g_host, host, host->size < (int)sizeof g_host ? (size_t)host->size : sizeof g_host);
    unity_version(host->unity_version);
    if (host->managed_dir && *host->managed_dir) snprintf(g_managed, sizeof g_managed, "%s", host->managed_dir);
    g_gc_slice_ms = host->gc_time_slice_ms;
    return 0;
}

// ---------------------------------------------------------------------------------------------
// threads: Mono needs a thread attached before it allocates or runs managed code; IL2CPP is
// lenient there, and Unity's own threads may call in first
static MonoDomain *dom(void) { return g_domain; }
static inline void attached(void)
{
    if (g_domain && m_mono_domain_get && !m_mono_domain_get()) {
        m_mono_thread_attach(g_domain);
        TRACE("thread %ld attached on its first managed call", (long)gettid());
    }
}

// ---------------------------------------------------------------------------------------------
// the game's P/Invokes: Android libraries (plugins) and libunity itself ("__Internal") through
// ---------------------------------------------------------------------------------------------
// UA_ALLOC_CENSUS=<s> (a measurement): Mono's legacy profiler API counts every managed allocation by class
// (objects, bytes) and, for one allocation in UA_ALLOC_CENSUS_SAMPLE (default 64), the managed method that made it
// (the first frame outside mscorlib, System*, Mono.* and UnityEngine*: the game's own call site), bytes scaled back
// up; every <s> seconds the top 30 of each as "[alloc] ..." lines on stderr, rates per second over that period,
// then the counts start again. A touch of the file alloccensus.req in the game's folder restarts the counts (the
// fight's own period). Installed before Mono starts (allocation events need it): Mono then allocates through its
// slow path (no managed allocator), so the game runs slower while it is on. Nothing else changes.
typedef struct _MonoProfiler MonoProfiler;
struct ac_ent { const void *key; uint64_t n, b; };
#define AC_SLOTS 8192
static struct ac_ent g_ac_cls[AC_SLOTS], g_ac_site[AC_SLOTS];
static volatile int g_ac_lock;
static unsigned g_ac_sample = 64, g_ac_tick;
static double g_ac_t0;
static const char *(*ac_class_name)(MonoClass *), *(*ac_class_ns)(MonoClass *);
static char *(*ac_method_full_name)(MonoMethod *, gboolean);
static MonoClass *(*ac_method_class)(MonoMethod *);
static MonoImage *(*ac_class_image)(MonoClass *);
static const char *(*ac_image_name)(MonoImage *);
static unsigned (*ac_object_size)(MonoObject *);
static void (*ac_stack_walk)(MonoStackWalk, void *);
static double ac_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void ac_add(struct ac_ent *tab, const void *key, uint64_t n, uint64_t b)
{
    size_t h = ((uintptr_t)key >> 4) * 2654435761u % AC_SLOTS;
    for (int i = 0; i < AC_SLOTS; i++, h = (h + 1) % AC_SLOTS) {
        if (tab[h].key == key) { tab[h].n += n; tab[h].b += b; return; }
        if (!tab[h].key) { tab[h].key = key; tab[h].n = n; tab[h].b = b; return; }
    }
}
static gboolean ac_frame(MonoMethod *m, int32_t no, int32_t io, gboolean managed, void *data)
{
    (void)no; (void)io;
    if (!managed || !m) return 0;
    MonoClass *c = ac_method_class(m);
    const char *img = c ? ac_image_name(ac_class_image(c)) : "";
    if (img && (!strcmp(img, "mscorlib") || !strncmp(img, "System", 6) || !strncmp(img, "Mono.", 5) || !strncmp(img, "UnityEngine", 11)))
        return 0;
    *(MonoMethod **)data = m;
    return 1;
}
static void ac_alloc(MonoProfiler *p, MonoObject *o, MonoClass *c)
{
    (void)p;
    unsigned sz = ac_object_size ? ac_object_size(o) : 0;
    MonoMethod *site = NULL;
    int sample = __sync_add_and_fetch(&g_ac_tick, 1) % g_ac_sample == 0;
    if (sample && ac_stack_walk) ac_stack_walk(ac_frame, &site);
    while (__sync_lock_test_and_set(&g_ac_lock, 1)) ;
    ac_add(g_ac_cls, c, 1, sz);
    if (sample) ac_add(g_ac_site, site, g_ac_sample, (uint64_t)sz * g_ac_sample);
    __sync_lock_release(&g_ac_lock);
}
static int ac_cmp(const void *a, const void *b) { const struct ac_ent *x = a, *y = b; return x->b < y->b ? 1 : x->b > y->b ? -1 : 0; }
static void *ac_main(void *arg)
{
    int secs = (int)(intptr_t)arg;
    static struct ac_ent cls[AC_SLOTS], site[AC_SLOTS];
    for (;;) {
        for (int i = 0; i < secs * 4; i++) {
            usleep(250000);
            if (access("alloccensus.req", F_OK) == 0) {
                unlink("alloccensus.req");
                while (__sync_lock_test_and_set(&g_ac_lock, 1)) ;
                memset(g_ac_cls, 0, sizeof g_ac_cls); memset(g_ac_site, 0, sizeof g_ac_site); g_ac_t0 = ac_now();
                __sync_lock_release(&g_ac_lock);
                logf_("[alloc] counts started again (alloccensus.req)");
                i = 0;
            }
        }
        while (__sync_lock_test_and_set(&g_ac_lock, 1)) ;
        memcpy(cls, g_ac_cls, sizeof cls); memcpy(site, g_ac_site, sizeof site);
        memset(g_ac_cls, 0, sizeof g_ac_cls); memset(g_ac_site, 0, sizeof g_ac_site);
        double t = ac_now(), dt = t - g_ac_t0; g_ac_t0 = t;
        __sync_lock_release(&g_ac_lock);
        if (dt <= 0) continue;
        uint64_t tn = 0, tb = 0;
        for (int i = 0; i < AC_SLOTS; i++) { tn += cls[i].n; tb += cls[i].b; }
        qsort(cls, AC_SLOTS, sizeof cls[0], ac_cmp); qsort(site, AC_SLOTS, sizeof site[0], ac_cmp);
        logf_("[alloc] %.0f s: %.0f objects/s, %.2f MB/s", dt, tn / dt, tb / dt / 1048576);
        for (int i = 0; i < 30 && cls[i].key; i++)
            logf_("[alloc]   class %.3f MB/s %.0f/s %s.%s", cls[i].b / dt / 1048576, cls[i].n / dt,
                  ac_class_ns((MonoClass *)cls[i].key), ac_class_name((MonoClass *)cls[i].key));
        for (int i = 0; i < 30 && site[i].b; i++) {
            char *nm = site[i].key && ac_method_full_name ? ac_method_full_name((MonoMethod *)site[i].key, 1) : NULL;
            logf_("[alloc]   site  %.3f MB/s %.0f/s %s", site[i].b / dt / 1048576, site[i].n / dt, nm ? nm : "(no game frame)");
            free(nm);
        }
    }
    return NULL;
}
static void alloc_census_install(void)
{
    const char *e = getenv("UA_ALLOC_CENSUS");
    if (!e || !*e || atoi(e) <= 0) return;
    const char *sm = getenv("UA_ALLOC_CENSUS_SAMPLE");
    if (sm && atoi(sm) > 0) g_ac_sample = (unsigned)atoi(sm);
    void (*install)(MonoProfiler *, void (*)(MonoProfiler *)) = dlsym(g_mono, "mono_profiler_install");
    void (*install_alloc)(void (*)(MonoProfiler *, MonoObject *, MonoClass *)) = dlsym(g_mono, "mono_profiler_install_allocation");
    void (*set_events)(int) = dlsym(g_mono, "mono_profiler_set_events");
    ac_class_name = dlsym(g_mono, "mono_class_get_name"); ac_class_ns = dlsym(g_mono, "mono_class_get_namespace");
    ac_method_full_name = dlsym(g_mono, "mono_method_full_name"); ac_method_class = dlsym(g_mono, "mono_method_get_class");
    ac_class_image = dlsym(g_mono, "mono_class_get_image"); ac_image_name = dlsym(g_mono, "mono_image_get_name");
    ac_object_size = dlsym(g_mono, "mono_object_get_size"); ac_stack_walk = dlsym(g_mono, "mono_stack_walk");
    if (!install || !install_alloc || !set_events || !ac_class_name || !ac_class_ns || !ac_method_class || !ac_class_image || !ac_image_name) {
        logf_("[alloc] this Mono lacks the profiler calls: off"); return;
    }
    static char prof_dummy[64];
    install((MonoProfiler *)prof_dummy, NULL);
    install_alloc(ac_alloc);
    set_events(1 << 7 /* MONO_PROFILE_ALLOCATIONS */);
    g_ac_t0 = ac_now();
    pthread_t t;
    if (pthread_create(&t, NULL, ac_main, (void *)(intptr_t)atoi(e)) == 0) pthread_detach(t);
    logf_("[alloc] on: every %s s, call sites sampled 1 in %u", e, g_ac_sample);
}

// UA_MONO_COUNTERS=<file> (a measurement): each time <file> appears (checked once a second; it is deleted) Mono's own
// counters go to the log (mono_counters_dump: metadata sizes - MonoClass, MonoMethod, signatures, inflated generics -,
// the JIT's code space and counts, the collector's), then glibc's malloc totals (mallinfo: every library's) and Boehm's
// heap: where the Mono runtime's memory is, next to the census's per-library mappings
#include <malloc.h>
static void *mc_main(void *arg)
{
    const char *f = arg;
    void (*enable)(int) = dlsym(g_mono, "mono_counters_enable");
    void (*dump)(int, FILE *) = dlsym(g_mono, "mono_counters_dump");
    size_t (*heap)(void) = dlsym(g_mono, "GC_get_heap_size");
    size_t (*freeb)(void) = dlsym(g_mono, "GC_get_free_bytes");
    for (;;) {
        sleep(1);
        if (access(f, F_OK) != 0) continue;
        unlink(f);
        logf_("[counters] Mono's counters:");
        if (enable && dump) { enable(-1); dump(0x00ffff00 /* MONO_COUNTER_SECTION_MASK */, stderr); fflush(stderr); }
        struct mallinfo mi = mallinfo();
        logf_("[counters] malloc: in use %.1f MB (main arena %.1f MB, mmapped %.1f MB, free in arenas %.1f MB); Boehm heap %.1f MB, free %.1f MB",
              ((unsigned)mi.uordblks + (unsigned)mi.hblkhd) / 1048576.0, (unsigned)mi.arena / 1048576.0, (unsigned)mi.hblkhd / 1048576.0,
              (unsigned)mi.fordblks / 1048576.0, heap ? heap() / 1048576.0 : 0, freeb ? freeb() / 1048576.0 : 0);
    }
    return NULL;
}
static void fi_toggle_install(void);
static void mono_counters_install(void)
{
    fi_toggle_install();
    const char *f = getenv("UA_MONO_COUNTERS");
    if (!f || !*f) return;
    pthread_t t;
    if (pthread_create(&t, NULL, mc_main, (void *)strdup(f)) == 0) pthread_detach(t);
    logf_("[counters] on: %s", f);
}

// the loader, when glibc's dlopen cannot load them
// Mono's ahead-of-time images (<assembly>.dll.so) from UA_MONO64_AOT=<dir> instead of beside the
// assemblies (a measurement, not a port setting: docs/mono-arm64.md, "Mono's LLVM back end, measured
// in the game"). glibc libraries, so their symbols are looked up with glibc's dlsym; Mono takes an
// image only if it was compiled from the same assembly (its GUID) by the same runtime version, and
// JITs the assembly otherwise.
static char g_aot_dir[PATH_MAX];
static void *g_aot_handles[64];
static int g_aot_count;
static void *aot_image(const char *name)
{
    if (!g_aot_dir[0]) return NULL;
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    char p[PATH_MAX];
    if (snprintf(p, sizeof p, "%s/%s", g_aot_dir, base) >= (int)sizeof p) return NULL;
    void *h = dlopen(p, RTLD_LAZY);
    int n = h ? __atomic_fetch_add(&g_aot_count, 1, __ATOMIC_SEQ_CST) : 0;
    if (h && n >= (int)(sizeof g_aot_handles / sizeof g_aot_handles[0])) { dlclose(h); h = NULL; }
    else if (h) __atomic_store_n(&g_aot_handles[n], h, __ATOMIC_RELEASE);
    TRACE("AOT image %s -> %p", p, h);
    return h;
}
static int is_aot_handle(void *h)
{
    int n = __atomic_load_n(&g_aot_count, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n && i < (int)(sizeof g_aot_handles / sizeof g_aot_handles[0]); i++)
        if (__atomic_load_n(&g_aot_handles[i], __ATOMIC_ACQUIRE) == h) return 1;
    return 0;
}

static void *dl_load(const char *name, int flags, char **err, void *ud)
{
    (void)flags; (void)err; (void)ud;
    size_t nl = name ? strlen(name) : 0;
    if (nl > 7 && (!strcmp(name + nl - 7, ".dll.so") || !strcmp(name + nl - 7, ".exe.so")))
        return aot_image(name);                                         // Mono's probe for AOT images
    if (!g_host.dlopen) return NULL;
    if (!name || !strcmp(name, "__Internal") || !strcmp(name, "libunity.so")) return g_host.dlopen("libunity.so", 0);
    void *h = g_host.dlopen(name, 0);
    if (!h && !strchr(name, '/') && g_host.libdir) {
        char p[PATH_MAX];
        const char *base = name;
        if (!strncmp(base, "lib", 3)) snprintf(p, sizeof p, "%s/%s%s", g_host.libdir, base, strstr(base, ".so") ? "" : ".so");
        else snprintf(p, sizeof p, "%s/lib%s%s", g_host.libdir, base, strstr(base, ".so") ? "" : ".so");
        h = g_host.dlopen(p, 0);
    }
    TRACE("P/Invoke library %s -> %p", name, h);
    return h;
}
static void *dl_symbol(void *h, const char *name, char **err, void *ud)
{
    (void)err; (void)ud;
    if (h && is_aot_handle(h)) return dlsym(h, name);
    return g_host.dlsym ? g_host.dlsym(h, name) : NULL;
}
static void *dl_close(void *h, void *ud) { (void)h; (void)ud; return NULL; }

static void mono_log(const char *domain, const char *level, const char *message, int fatal, void *ud)
{
    (void)ud;
    fprintf(stderr, "[mono] %s%s%s: %s\n", domain ? domain : "", domain ? " " : "", level ? level : "", message);
    if (g_log_cb) g_log_cb(message);
    if (fatal) abort();
}

// ---------------------------------------------------------------------------------------------
// runtime setup
API void il2cpp_set_config_dir(const char *p) { snprintf(g_config_dir, sizeof g_config_dir, "%s", p ? p : ""); TRACE("config dir %s", g_config_dir); }
API void il2cpp_set_data_dir(const char *p) { snprintf(g_data_dir, sizeof g_data_dir, "%s", p ? p : ""); TRACE("data dir %s", g_data_dir); }
API void il2cpp_set_temp_dir(const char *p) { snprintf(g_temp_dir, sizeof g_temp_dir, "%s", p ? p : ""); }
API void il2cpp_set_commandline_arguments(int argc, const char *const argv[], const char *basedir)
{
    (void)basedir;
    g_argc = argc;
    g_argv = calloc((size_t)argc + 1, sizeof *g_argv);
    for (int i = 0; i < argc; i++) g_argv[i] = strdup(argv[i]);
    if (g_domain && m_mono_runtime_set_main_args) m_mono_runtime_set_main_args(g_argc, g_argv);
}
static char *utf16_to_utf8(const Il2CppChar *s)
{
    size_t n = 0;
    while (s && s[n]) n++;
    char *o = malloc(n * 3 + 1), *d = o;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = s[i];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < n && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000)
        { c = 0x10000 + ((c - 0xd800) << 10) + (s[i + 1] - 0xdc00); i++; }
        if (c < 0x80) *d++ = (char)c;
        else if (c < 0x800) { *d++ = (char)(0xc0 | c >> 6); *d++ = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { *d++ = (char)(0xe0 | c >> 12); *d++ = (char)(0x80 | (c >> 6 & 63)); *d++ = (char)(0x80 | (c & 63)); }
        else { *d++ = (char)(0xf0 | c >> 18); *d++ = (char)(0x80 | (c >> 12 & 63)); *d++ = (char)(0x80 | (c >> 6 & 63)); *d++ = (char)(0x80 | (c & 63)); }
    }
    *d = 0;
    return o;
}
API void il2cpp_set_commandline_arguments_utf16(int argc, const Il2CppChar *const argv[], const char *basedir)
{
    char **a = calloc((size_t)argc + 1, sizeof *a);
    for (int i = 0; i < argc; i++) a[i] = utf16_to_utf8(argv[i]);
    il2cpp_set_commandline_arguments(argc, (const char *const *)a, basedir);
}
API void il2cpp_set_config(const char *exe) { (void)exe; }
API void il2cpp_set_config_utf16(const Il2CppChar *exe) { (void)exe; }
API void il2cpp_set_memory_callbacks(void *callbacks) { (void)callbacks; }   // Mono keeps malloc
API void il2cpp_set_default_thread_affinity(int64_t mask) { (void)mask; }
API void il2cpp_memory_pool_set_region_size(size_t size) { (void)size; }
API size_t il2cpp_memory_pool_get_region_size(void) { return 0; }

// UA_PROPERTY_ID=1|check (off by default): Shader.PropertyToID(string), which scripts that do not keep the number call
// every frame, answered from the number Unity's own call gave the same characters before. Unity 2017.4's internal
// call (`UnityEngine.Shader::PropertyToID`, a string argument) converts the name to UTF-8 and looks it up in its map of
// shader property names (a std::map of C strings: a dozen strcmp of nodes that miss the cache), adding it the first
// time; a name's number is never changed or reused while the player runs. Each thread keeps its own table of the
// numbers its calls got (UTF-16 characters, at most 64, compared whole); a null or empty string, a longer name, a full
// table and each name's first call on a thread go to Unity's call. `check`: Unity's call every time as well, its
// number returned, a kept number that differs counted (`[mono64] [propid]` every 2,000 kept answers). Unity 6000's
// call takes a span (`PropertyToID_Injected`) and is left alone. MonoString (64-bit): the length at +16, the
// characters at +20 (checked against mono_string_length / mono_string_chars at the first call; else off).
typedef int32_t (*ptid_fn)(MonoString *);
static ptid_fn g_ptid_orig;
static int g_ptid_check, g_ptid_ok = -1;
static unsigned long g_ptid_kept, g_ptid_wrong;
struct ptid_ent { uint32_t hash; int32_t id; uint16_t len; uint16_t chars[64]; };
#define PTID_N 512
static __thread struct ptid_ent *t_ptid;
static __thread unsigned t_ptid_n;
static int32_t ptid_hook(MonoString *str)
{
    if (!str) return g_ptid_orig(str);
    if (g_ptid_ok < 0) {                                  // (any thread first: the same answer on each)
        int (*slen)(MonoString *) = dlsym(g_mono, "mono_string_length");
        uint16_t *(*schars)(MonoString *) = dlsym(g_mono, "mono_string_chars");
        int ok = slen && schars && (char *)schars(str) == (char *)str + 20 && slen(str) == *(const int32_t *)((char *)str + 16);
        __atomic_store_n(&g_ptid_ok, ok, __ATOMIC_RELAXED);
        logf_("[propid] Shader.PropertyToID's numbers %s", ok ? (g_ptid_check ? "kept per thread, CHECKED against Unity's call (UA_PROPERTY_ID=check)"
                                                               : "kept per thread (UA_PROPERTY_ID=1)") : "not kept: the string's layout is not as read");
    }
    int32_t len = *(const int32_t *)((const char *)str + 16);
    if (!g_ptid_ok || len <= 0 || len > 64) return g_ptid_orig(str);
    const uint16_t *c = (const uint16_t *)((const char *)str + 20);
    if (!t_ptid && !(t_ptid = calloc(PTID_N, sizeof *t_ptid))) return g_ptid_orig(str);
    uint32_t h = 2166136261u;
    for (int32_t i = 0; i < len; i++) { h ^= c[i]; h *= 16777619u; }
    for (unsigned k = 0, i0 = (h ^ (h >> 16)) & (PTID_N - 1); k < PTID_N; k++) {
        struct ptid_ent *e = &t_ptid[(i0 + k) & (PTID_N - 1)];
        if (!e->len) {
            int32_t id = g_ptid_orig(str);
            if (t_ptid_n < PTID_N * 3 / 4) {
                e->hash = h; e->id = id; memcpy(e->chars, c, (size_t)len * 2); e->len = (uint16_t)len;
                t_ptid_n++;
            }
            return id;
        }
        if (e->hash == h && e->len == len && !memcmp(e->chars, c, (size_t)len * 2)) {
            if (!g_ptid_check) return e->id;
            int32_t id = g_ptid_orig(str);
            unsigned long n = __atomic_add_fetch(&g_ptid_kept, 1, __ATOMIC_RELAXED);
            if (id != e->id) __atomic_add_fetch(&g_ptid_wrong, 1, __ATOMIC_RELAXED);
            if (n % 2000 == 0) logf_("[propid] check: %lu kept answers compared with Unity's call, %lu differ", n, g_ptid_wrong);
            return id;
        }
    }
    return g_ptid_orig(str);
}
static fnptr ptid_wrap(const char *name, fnptr fn)
{
    if (!fn || g_ptid_orig || strcmp(name, "UnityEngine.Shader::PropertyToID")) return fn;
    const char *e = getenv("UA_PROPERTY_ID");
    if (!e || (strcmp(e, "1") && strcmp(e, "check"))) return fn;
    g_ptid_check = !strcmp(e, "check");
    g_ptid_orig = (ptid_fn)fn;
    return (fnptr)ptid_hook;
}

API void il2cpp_add_internal_call(const char *name, fnptr fn)
{
    fn = ptid_wrap(name, fn);                           // UA_PROPERTY_ID
    pthread_mutex_lock(&g_lock);
    if (g_nicalls == g_capicalls) {
        g_capicalls = g_capicalls ? g_capicalls * 2 : 4096;
        g_icalls = realloc(g_icalls, (size_t)g_capicalls * sizeof *g_icalls);
    }
    g_icalls[g_nicalls].name = strdup(name);
    g_icalls[g_nicalls].fn = (const void *)fn;
    g_nicalls++;
    pthread_mutex_unlock(&g_lock);
    if (g_domain) m_mono_add_internal_call(name, (const void *)fn);
}
API fnptr il2cpp_resolve_icall(const char *name)
{
    for (int i = g_nicalls - 1; i >= 0; i--)
        if (!strcmp(g_icalls[i].name, name)) return (fnptr)g_icalls[i].fn;
    return NULL;
}

static int is_dir_with(const char *dir, const char *file)
{
    char p[PATH_MAX];
    struct stat st;
    snprintf(p, sizeof p, "%s/%s", dir, file);
    return stat(p, &st) == 0;
}

// the folder with the assemblies: ua_host's (UA_MONO64_MANAGED), else what libunity copied out of
// the APK's assets/bin/Data/Managed (the data dir it gives IL2CPP), else its parent's Managed
static void find_managed(void)
{
    if (g_managed[0] && is_dir_with(g_managed, "mscorlib.dll")) return;
    const char *e = getenv("UA_MONO64_MANAGED");
    if (e && *e) { snprintf(g_managed, sizeof g_managed, "%s", e); return; }
    if (g_data_dir[0] && is_dir_with(g_data_dir, "mscorlib.dll")) { snprintf(g_managed, sizeof g_managed, "%s", g_data_dir); return; }
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/Managed", g_data_dir);
    if (is_dir_with(p, "mscorlib.dll")) { snprintf(g_managed, sizeof g_managed, "%s", p); return; }
    snprintf(g_managed, sizeof g_managed, "%s", g_data_dir);
}

static pthread_mutex_t g_asm_lock = PTHREAD_MUTEX_INITIALIZER;
static void add_assembly(MonoAssembly *a)
{
    if (!a) return;
    pthread_mutex_lock(&g_asm_lock);
    size_t i = 0;
    while (i < g_nasm && g_asm[i] != a) i++;
    if (i == g_nasm) {
        // (the array is not moved once libunity may hold it: 4096 slots from the start)
        if (!g_asm) { g_capasm = 4096; g_asm = calloc(g_capasm, sizeof *g_asm); }
        if (g_asm && g_nasm < g_capasm) g_asm[g_nasm++] = a;
    }
    pthread_mutex_unlock(&g_asm_lock);
}
// an assembly Mono loads later (a class library the game's code reaches): listed too, as IL2CPP lists every one
static void on_assembly_load(MonoAssembly *a, void *ud) { (void)ud; add_assembly(a); }

// the names in the player's ScriptingAssemblies.json ("names": [...]): the assemblies a Mono player loads at its start
static char **scripting_assemblies(size_t *n)
{
    *n = 0;
    if (!g_host.read_asset) return NULL;
    size_t len = 0;
    char *js = g_host.read_asset("bin/Data/ScriptingAssemblies.json", &len);
    if (!js) return NULL;
    char *end = js + len, *p = strstr(js, "\"names\"");
    char **names = NULL;
    size_t cap = 0;
    if (p && (p = memchr(p, '[', (size_t)(end - p)))) {
        for (p++; p < end && *p != ']'; p++) {
            if (*p != '"') continue;
            char *q = memchr(p + 1, '"', (size_t)(end - p - 1));
            if (!q) break;
            if (*n == cap) { cap = cap ? cap * 2 : 128; names = realloc(names, cap * sizeof *names); }
            names[(*n)++] = strndup(p + 1, (size_t)(q - p - 1));
            p = q;
        }
    }
    free(js);
    return names;
}

static int dll_name_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

// IL2CPP has every assembly of the build loaded once it runs (il2cpp_domain_get_assemblies lists
// them): load each one in the Managed folder, mscorlib first
static void load_all_assemblies(void)
{
    // UA_MONO64_ASSEMBLIES=scripting: only the assemblies of ScriptingAssemblies.json (the game's and the engine
    // modules, what a Mono player loads at its start) and mscorlib; the class libraries when Mono needs them (the
    // game's code references them, or libunity opens one by name), each then listed as it loads
    const char *mode = getenv("UA_MONO64_ASSEMBLIES");
    if (m_mono_install_assembly_load_hook) m_mono_install_assembly_load_hook(on_assembly_load, NULL);
    size_t ns = 0;
    char **sn = mode && !strcmp(mode, "scripting") ? scripting_assemblies(&ns) : NULL;
    if (sn) {
        add_assembly(m_mono_image_get_assembly(m_mono_get_corlib()));
        int failed = 0;
        for (size_t i = 0; i < ns; i++) {
            char p[PATH_MAX];
            snprintf(p, sizeof p, "%s/%s", g_managed, sn[i]);
            MonoAssembly *a = access(p, R_OK) == 0 ? m_mono_domain_assembly_open(g_domain, p) : NULL;
            if (a) add_assembly(a); else failed++;
            free(sn[i]);
        }
        free(sn);
        logf_("%zu assemblies loaded from %s: ScriptingAssemblies.json's (%d not there), the class libraries when used "
              "(UA_MONO64_ASSEMBLIES=scripting)", g_nasm, g_managed, failed);
        return;
    }
    if (mode && !strcmp(mode, "scripting")) logf_("UA_MONO64_ASSEMBLIES=scripting: no ScriptingAssemblies.json from the host: all of them");
    DIR *d = opendir(g_managed);
    if (!d) { logf_("no Managed folder %s", g_managed); return; }
    char **names = NULL;
    size_t n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 5 || strcasecmp(e->d_name + l - 4, ".dll")) continue;
        if (n == cap) { cap = cap ? cap * 2 : 128; names = realloc(names, cap * sizeof *names); }
        names[n++] = strdup(e->d_name);
    }
    closedir(d);
    qsort(names, n, sizeof *names, dll_name_cmp);
    add_assembly(m_mono_image_get_assembly(m_mono_get_corlib()));
    int failed = 0;
    for (size_t i = 0; i < n; i++) {
        char p[PATH_MAX];
        snprintf(p, sizeof p, "%s/%s", g_managed, names[i]);
        MonoAssembly *a = m_mono_domain_assembly_open(g_domain, p);
        if (a) add_assembly(a); else { failed++; TRACE("assembly %s did not load", names[i]); }
        free(names[i]);
    }
    free(names);
    logf_("%zu assemblies loaded from %s%s", g_nasm, g_managed, failed ? " (some did not load)" : "");
}

static void init_mono(const char *domain_name)
{
    find_managed();
    char etc[PATH_MAX];
    snprintf(etc, sizeof etc, "%s", g_config_dir[0] ? g_config_dir : g_managed);
    // Mono's config dir is the folder holding mono/config (dllmaps): IL2CPP builds name
    // <data>/etc as the config dir; a Mono build's assets/bin/Data/Managed/etc too
    char cfg[PATH_MAX + 16];
    snprintf(cfg, sizeof cfg, "%s/mono/config", etc);
    struct stat st;
    if (stat(cfg, &st) != 0) {
        snprintf(cfg, sizeof cfg, "%s/etc", g_managed);
        snprintf(etc, sizeof etc, "%s", stat(cfg, &st) == 0 ? cfg : g_managed);
    }
    m_mono_set_dirs(g_managed, etc);
    m_mono_set_assemblies_path(g_managed);
    if (m_mono_set_config_dir) m_mono_set_config_dir(etc);
    m_mono_config_parse(NULL);
    // the class libraries' native helpers are this runtime's, next to it (the desktop config
    // names them in $mono_libdir, the Managed folder here); later entries win
    static const char *const helpers[][2] = {
        { "MonoPosixHelper", "libMonoPosixHelper.so" }, { "System.Native", "libmono-native.so" },
        { "System.Net.Security.Native", "libmono-native.so" }, { "System.Globalization.Native", "libmono-native.so" },
    };
    for (size_t i = 0; i < sizeof helpers / sizeof helpers[0] && m_mono_dllmap_insert; i++) {
        char p[PATH_MAX];
        if (runtime_dir_file(helpers[i][1], p, sizeof p)) m_mono_dllmap_insert(NULL, helpers[i][0], NULL, p, NULL);
    }
    if (m_mono_set_signal_chaining) m_mono_set_signal_chaining(1);
    if (m_mono_trace_set_log_handler) m_mono_trace_set_log_handler(mono_log, NULL);
    const char *aot = getenv("UA_MONO64_AOT");
    if (aot && *aot) { snprintf(g_aot_dir, sizeof g_aot_dir, "%s", aot); TRACE("AOT images from %s", g_aot_dir); }
    if (m_mono_dl_fallback_register) m_mono_dl_fallback_register((void *)dl_load, (void *)dl_symbol, (void *)dl_close, NULL);
    if (m_mono_set_find_plugin_callback && g_find_plugin) m_mono_set_find_plugin_callback(g_find_plugin);
    const char *opts = getenv("UA_MONO64_OPTIONS");      // e.g. "--optimize=..."
    if (opts && *opts && m_mono_jit_parse_options) {
        char *copy = strdup(opts), *v[16];
        int n = 0;
        for (char *t = strtok(copy, " "); t && n < 16; t = strtok(NULL, " ")) v[n++] = t;
        m_mono_jit_parse_options(n, v);
    }
    // the incremental collector with the game's time slice, as its desktop player starts Mono with
    // boot.config's gc-max-time-slice (Boehm's incremental mode with that limit; MONO_GC_PARAMS is
    // read once, by the collector's start in mono_jit_init)
    const char *slice = getenv("UA_MONO64_GC_SLICE");
    if (slice && *slice) g_gc_slice_ms = atoi(slice);
    if (g_gc_slice_ms > 0) {
        const char *old = getenv("MONO_GC_PARAMS");
        char p[512];
        snprintf(p, sizeof p, "incremental=%d%s%s", g_gc_slice_ms, old && *old ? "," : "", old && *old ? old : "");
        setenv("MONO_GC_PARAMS", p, 1);
    }
    alloc_census_install();
    mono_counters_install();
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    g_domain = m_mono_jit_init_version(domain_name && *domain_name ? domain_name : "IL2CPP Root Domain", "v4.0.30319");
    if (!g_domain) { logf_("mono_jit_init_version failed"); abort(); }
    // the domain's application base and configuration file, as Unity's MonoBleedingEdge players
    // set them: without a configuration file, System.Configuration fails ("The 'ExeConfigFilename'
    // argument cannot be null"), e.g. under XmlSerializer's constructor (its diagnostics switch)
    // on Mono 5's 4.x class libraries. The file need not exist (an empty configuration then)
    if (m_mono_domain_set_config) {
        char cf[PATH_MAX + 16];
        snprintf(cf, sizeof cf, "%s/app.config", g_managed);
        m_mono_domain_set_config(g_domain, g_managed, cf);
    }
    for (int i = 0; i < g_nicalls; i++) m_mono_add_internal_call(g_icalls[i].name, g_icalls[i].fn);
    if (g_argc && m_mono_runtime_set_main_args) m_mono_runtime_set_main_args(g_argc, g_argv);
    g_incremental = m_mono_gc_is_incremental && m_mono_gc_is_incremental();
    load_all_assemblies();
    clock_gettime(CLOCK_MONOTONIC, &t1);
    logf_("Mono up: %d internal calls, managed %s, config %s, %s collector, %.0f ms", g_nicalls, g_managed, etc,
          g_incremental ? "incremental" : "stop-the-world",
          (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
}

// Mono turns faults in JIT code into NullReferenceExceptions with its SIGSEGV handler (and chains
// to the one before it for other faults): one installed later by libunity takes them over
static void *g_mono_segv;
static void *signal_watch(void *arg)
{
    (void)arg;
    for (int i = 0; i < 60; i++) {
        sleep(1);
        struct sigaction sa;
        sigaction(SIGSEGV, NULL, &sa);
        if ((void *)sa.sa_sigaction != g_mono_segv) {
            Dl_info di;
            logf_("SIGSEGV's handler is no longer Mono's after %d s: %p (%s)", i + 1, (void *)sa.sa_sigaction,
                  dladdr((void *)sa.sa_sigaction, &di) && di.dli_fname ? di.dli_fname : "?");
            return NULL;
        }
    }
    logf_("SIGSEGV's handler is Mono's 60 s after il2cpp_init");
    return NULL;
}

API int il2cpp_init(const char *domain_name)
{
    init_mono(domain_name);
    struct sigaction sa;
    sigaction(SIGSEGV, NULL, &sa);
    g_mono_segv = (void *)sa.sa_sigaction;
    if (g_trace) { pthread_t t; pthread_create(&t, NULL, signal_watch, NULL); pthread_detach(t); }
    return 1;
}
API int il2cpp_init_utf16(const Il2CppChar *domain_name)
{
    char *n = utf16_to_utf8(domain_name);
    int r = il2cpp_init(n);
    free(n);
    return r;
}
API void il2cpp_shutdown(void) { }      // the process ends right after (ua_host); Mono's cleanup can block

API void *il2cpp_alloc(size_t size) { return malloc(size); }
API void il2cpp_free(void *p) { free(p); }   // Mono's strings come from eglib's g_malloc = malloc

// ---------------------------------------------------------------------------------------------
// domain, assemblies, images
API MonoDomain *il2cpp_domain_get(void) { return dom(); }
API MonoImage *il2cpp_get_corlib(void) { return m_mono_get_corlib(); }
API MonoImage *il2cpp_assembly_get_image(MonoAssembly *a) { return a ? m_mono_assembly_get_image(a) : NULL; }
API MonoAssembly **il2cpp_domain_get_assemblies(MonoDomain *d, size_t *size)
{
    (void)d;
    if (size) *size = g_nasm;
    return g_asm;
}
static const char *image_file_name(MonoImage *img)
{
    // IL2CPP's image names are the assemblies' file names ("UnityEngine.CoreModule.dll")
    const char *f = m_mono_image_get_filename(img);
    const char *s = f ? strrchr(f, '/') : NULL;
    return s ? s + 1 : f ? f : m_mono_image_get_name(img);
}
API MonoAssembly *il2cpp_domain_assembly_open(MonoDomain *d, const char *name)
{
    (void)d;
    if (!name) return NULL;
    char want[512];
    snprintf(want, sizeof want, "%s", name);
    size_t l = strlen(want);
    if (l > 4 && !strcasecmp(want + l - 4, ".dll")) want[l - 4] = 0;
    for (size_t i = 0; i < g_nasm; i++) {
        MonoImage *img = m_mono_assembly_get_image(g_asm[i]);
        if (!strcmp(m_mono_image_get_name(img), want)) return g_asm[i];
    }
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/%s.dll", g_managed, want);
    MonoAssembly *a = m_mono_domain_assembly_open(g_domain, p);
    if (a) add_assembly(a);
    TRACE("assembly_open(%s) -> %p", name, (void *)a);
    return a;
}
API MonoAssembly *il2cpp_image_get_assembly(MonoImage *img) { return m_mono_image_get_assembly(img); }
API const char *il2cpp_image_get_name(MonoImage *img) { return image_file_name(img); }
API const char *il2cpp_image_get_filename(MonoImage *img) { return image_file_name(img); }
API MonoMethod *il2cpp_image_get_entry_point(MonoImage *img)
{
    uint32_t t = m_mono_image_get_entry_point(img);
    return t ? m_mono_get_method(img, t, NULL) : NULL;
}
API size_t il2cpp_image_get_class_count(MonoImage *img) { return (size_t)m_mono_image_get_table_rows(img, 2 /* TYPEDEF */); }
API MonoClass *il2cpp_image_get_class(MonoImage *img, size_t index)
{
    uint32_t tok = 0x02000000u | (uint32_t)(index + 1);
    return m_mono_unity_class_get ? m_mono_unity_class_get(img, tok) : m_mono_class_get(img, tok);
}

// ---------------------------------------------------------------------------------------------
// classes
API MonoClass *il2cpp_class_from_name(MonoImage *img, const char *ns, const char *name) { return img ? m_mono_class_from_name(img, ns, name) : NULL; }
API MonoClass *il2cpp_class_from_type(MonoType *t) { return t ? m_mono_class_from_mono_type(t) : NULL; }
API MonoClass *il2cpp_class_from_il2cpp_type(MonoType *t) { return il2cpp_class_from_type(t); }
API MonoClass *il2cpp_class_from_system_type(MonoReflectionType *rt) { return rt ? m_mono_class_from_mono_type(m_mono_reflection_type_get_type(rt)) : NULL; }
API MonoType *il2cpp_class_get_type(MonoClass *k) { return m_mono_class_get_type(k); }
API const char *il2cpp_class_get_name(MonoClass *k) { return m_mono_class_get_name(k); }
API const char *il2cpp_class_get_namespace(MonoClass *k) { return m_mono_class_get_namespace(k); }
API MonoClass *il2cpp_class_get_parent(MonoClass *k) { return m_mono_class_get_parent(k); }
API MonoClass *il2cpp_class_get_declaring_type(MonoClass *k) { return m_mono_class_get_nesting_type(k); }
API MonoClass *il2cpp_class_get_element_class(MonoClass *k) { return m_mono_class_get_element_class(k); }
API MonoImage *il2cpp_class_get_image(MonoClass *k) { return m_mono_class_get_image(k); }
API const char *il2cpp_class_get_assemblyname(MonoClass *k) { return m_mono_image_get_name(m_mono_class_get_image(k)); }
API int il2cpp_class_get_flags(MonoClass *k) { return (int)m_mono_class_get_flags(k); }
API int il2cpp_class_get_rank(MonoClass *k) { return m_mono_class_get_rank(k); }
API uint32_t il2cpp_class_get_type_token(MonoClass *k) { return m_mono_class_get_type_token(k); }
API int32_t il2cpp_class_instance_size(MonoClass *k) { return m_mono_class_instance_size(k); }
API int32_t il2cpp_class_value_size(MonoClass *k, uint32_t *align) { return m_mono_class_value_size(k, align); }
API size_t il2cpp_class_num_fields(MonoClass *k) { return (size_t)m_mono_class_num_fields(k); }
API int il2cpp_class_is_valuetype(MonoClass *k) { return m_mono_class_is_valuetype(k) != 0; }
API int il2cpp_class_is_enum(MonoClass *k) { return m_mono_class_is_enum(k) != 0; }
API MonoType *il2cpp_class_enum_basetype(MonoClass *k) { return m_mono_class_enum_basetype(k); }
API int il2cpp_class_is_blittable(MonoClass *k) { return m_mono_class_is_blittable ? m_mono_class_is_blittable(k) != 0 : 0; }
API int il2cpp_class_is_generic(MonoClass *k) { return m_mono_class_is_generic ? m_mono_class_is_generic(k) != 0 : 0; }
API int il2cpp_class_is_inflated(MonoClass *k) { return m_mono_class_is_inflated ? m_mono_class_is_inflated(k) != 0 : 0; }
API int il2cpp_class_is_abstract(MonoClass *k) { return m_mono_unity_class_is_abstract ? m_mono_unity_class_is_abstract(k) != 0 : (m_mono_class_get_flags(k) & 0x80) != 0; }
API int il2cpp_class_is_interface(MonoClass *k) { return m_mono_unity_class_is_interface ? m_mono_unity_class_is_interface(k) != 0 : (m_mono_class_get_flags(k) & 0x20) != 0; }
API int il2cpp_class_is_subclass_of(MonoClass *k, MonoClass *c, int check_interfaces) { return m_mono_class_is_subclass_of(k, c, check_interfaces) != 0; }
// IL2CPP: klass is parent or derives from it (no interfaces)
API int il2cpp_class_has_parent(MonoClass *k, MonoClass *parent)
{
    for (MonoClass *c = k; c; c = m_mono_class_get_parent(c)) if (c == parent) return 1;
    return 0;
}
API int il2cpp_class_is_assignable_from(MonoClass *k, MonoClass *o) { return m_mono_class_is_assignable_from(k, o) != 0; }
API int il2cpp_class_array_element_size(MonoClass *k) { return m_mono_class_array_element_size(k); }
API int il2cpp_array_element_size(MonoClass *ac) { return m_mono_array_element_size(ac); }
API MonoClassField *il2cpp_class_get_fields(MonoClass *k, void **it) { return m_mono_class_get_fields(k, it); }
API MonoMethod *il2cpp_class_get_methods(MonoClass *k, void **it) { return m_mono_class_get_methods(k, it); }
API MonoProperty *il2cpp_class_get_properties(MonoClass *k, void **it) { return m_mono_class_get_properties(k, it); }
API MonoEvent *il2cpp_class_get_events(MonoClass *k, void **it) { return m_mono_class_get_events(k, it); }
API MonoClass *il2cpp_class_get_nested_types(MonoClass *k, void **it) { return m_mono_class_get_nested_types(k, it); }
API MonoClass *il2cpp_class_get_interfaces(MonoClass *k, void **it) { return m_mono_class_get_interfaces(k, it); }
API MonoClassField *il2cpp_class_get_field_from_name(MonoClass *k, const char *n) { return m_mono_class_get_field_from_name(k, n); }
API MonoProperty *il2cpp_class_get_property_from_name(MonoClass *k, const char *n) { return m_mono_class_get_property_from_name(k, n); }
// IL2CPP searches the class, then its parents (Mono's lookup stays in the class)
API MonoMethod *il2cpp_class_get_method_from_name(MonoClass *k, const char *n, int argc)
{
    for (MonoClass *c = k; c; c = m_mono_class_get_parent(c)) {
        MonoMethod *m = m_mono_class_get_method_from_name(c, n, argc);
        if (m) return m;
    }
    return NULL;
}
API int il2cpp_class_get_userdata_offset(void) { return m_mono_class_get_userdata_offset(); }
API void il2cpp_class_set_userdata(MonoClass *k, void *ud) { m_mono_class_set_userdata(k, ud); }
API uint32_t il2cpp_class_get_data_size(MonoClass *k) { return m_mono_unity_class_get_data_size ? m_mono_unity_class_get_data_size(k) : 0; }
API void *il2cpp_class_get_static_field_data(MonoClass *k)
{
    MonoVTable *vt = m_mono_class_vtable(g_domain, k);
    return vt ? m_mono_vtable_get_static_field_data(vt) : NULL;
}
API void il2cpp_class_for_each(void (*fn)(MonoClass *, void *), void *ud) { if (m_mono_unity_class_for_each) m_mono_unity_class_for_each(fn, ud); }
API int il2cpp_class_is_inited(MonoClass *k)
{
    // the static constructor has run: Mono's vtable exists once the class was initialized
    return m_mono_unity_class_try_get_vtable ? m_mono_unity_class_try_get_vtable(g_domain, k) != NULL : 1;
}
static int custom_has(MonoCustomAttrInfo *ci, MonoClass *attr)
{
    if (!ci) return 0;
    int r = m_mono_custom_attrs_has_attr(ci, attr) != 0;
    m_mono_custom_attrs_free(ci);
    return r;
}
API int il2cpp_class_has_attribute(MonoClass *k, MonoClass *attr) { return custom_has(m_mono_custom_attrs_from_class(k), attr); }

// MONO_TYPE_* = IL2CPP_TYPE_* (both are ECMA-335's element types)
enum { T_VOID = 1, T_BOOLEAN, T_CHAR, T_I1, T_U1, T_I2, T_U2, T_I4, T_U4, T_I8, T_U8, T_R4, T_R8, T_STRING, T_PTR,
       T_BYREF, T_VALUETYPE, T_CLASS, T_VAR, T_ARRAY, T_GENERICINST, T_TYPEDBYREF, T_I = 0x18, T_U, T_FNPTR = 0x1b,
       T_OBJECT, T_SZARRAY, T_MVAR };
static int type_is_ref(MonoType *t)
{
    if (m_mono_type_is_byref(t)) return 0;
    switch (m_mono_type_get_type(t)) {
    case T_STRING: case T_CLASS: case T_OBJECT: case T_SZARRAY: case T_ARRAY: return 1;
    case T_GENERICINST: return !m_mono_class_is_valuetype(m_mono_class_from_mono_type(t));
    default: return 0;
    }
}
static int class_has_refs(MonoClass *k, int depth)
{
    if (depth > 16) return 1;
    for (MonoClass *c = k; c; c = m_mono_class_get_parent(c)) {
        void *it = NULL;
        MonoClassField *f;
        while ((f = m_mono_class_get_fields(c, &it))) {
            if (m_mono_field_get_flags(f) & 0x10) continue;     // static
            MonoType *t = m_mono_field_get_type(f);
            if (type_is_ref(t)) return 1;
            int tt = m_mono_type_get_type(t);
            if ((tt == T_VALUETYPE || tt == T_GENERICINST) && !m_mono_type_is_byref(t)) {
                MonoClass *fc = m_mono_class_from_mono_type(t);
                if (fc != k && !m_mono_class_is_enum(fc) && class_has_refs(fc, depth + 1)) return 1;
            }
        }
        if (m_mono_class_is_valuetype(k)) break;
    }
    return 0;
}
API int il2cpp_class_has_references(MonoClass *k) { return class_has_refs(k, 0); }
// the instance's GC bitmap: one bit per pointer-sized word, set where a reference is
API size_t il2cpp_class_get_bitmap_size(MonoClass *k)
{
    size_t words = ((size_t)m_mono_class_instance_size(k) + sizeof(void *) - 1) / sizeof(void *);
    return (words + 8 * sizeof(size_t) - 1) / (8 * sizeof(size_t));
}
API void il2cpp_class_get_bitmap(MonoClass *k, size_t *bitmap)
{
    size_t n = il2cpp_class_get_bitmap_size(k);
    memset(bitmap, 0, n * sizeof *bitmap);
    for (MonoClass *c = k; c; c = m_mono_class_get_parent(c)) {
        void *it = NULL;
        MonoClassField *f;
        while ((f = m_mono_class_get_fields(c, &it))) {
            if (m_mono_field_get_flags(f) & 0x10) continue;
            if (!type_is_ref(m_mono_field_get_type(f))) continue;
            size_t w = m_mono_field_get_offset(f) / sizeof(void *);
            if (w / (8 * sizeof(size_t)) < n) bitmap[w / (8 * sizeof(size_t))] |= (size_t)1 << (w % (8 * sizeof(size_t)));
        }
    }
}

// ---------------------------------------------------------------------------------------------
// types
API int il2cpp_type_get_type(MonoType *t) { return m_mono_type_get_type(t); }
API MonoObject *il2cpp_type_get_object(MonoType *t) { attached(); return m_mono_type_get_object(g_domain, t); }
// IL2CPP: the element class for arrays, else the type's class
API MonoClass *il2cpp_type_get_class_or_element_class(MonoType *t)
{
    int tt = m_mono_type_get_type(t);
    if ((tt == T_ARRAY || tt == T_SZARRAY) && !m_mono_type_is_byref(t)) return m_mono_class_get_element_class(m_mono_class_from_mono_type(t));
    return m_mono_class_from_mono_type(t);
}
API char *il2cpp_type_get_name(MonoType *t) { return m_mono_type_get_name_full(t, 0 /* IL */); }
API char *il2cpp_type_get_reflection_name(MonoType *t) { return m_mono_type_get_name_full(t, 1 /* REFLECTION */); }
API char *il2cpp_type_get_assembly_qualified_name(MonoType *t) { return m_mono_type_get_name_full(t, 3 /* ASSEMBLY_QUALIFIED */); }
API void il2cpp_type_get_name_chunked(MonoType *t, void (*fn)(void *, void *), void *ud)
{
    if (m_mono_unity_type_get_name_full_chunked) { m_mono_unity_type_get_name_full_chunked(t, fn, ud); return; }
    char *n = il2cpp_type_get_name(t);
    fn(n, ud);
    free(n);
}
API int il2cpp_type_is_byref(MonoType *t) { return m_mono_type_is_byref(t) != 0; }
API uint32_t il2cpp_type_get_attrs(MonoType *t) { return m_mono_type_get_attrs(t); }
API int il2cpp_type_equals(MonoType *a, MonoType *b) { return m_mono_metadata_type_equal(a, b) != 0; }
API int il2cpp_type_is_static(MonoType *t) { return (m_mono_type_get_attrs(t) & 0x10) != 0; }
API int il2cpp_type_is_pointer_type(MonoType *t) { return m_mono_type_get_type(t) == T_PTR; }

// ---------------------------------------------------------------------------------------------
// fields
API int il2cpp_field_get_flags(MonoClassField *f) { return (int)m_mono_field_get_flags(f); }
API const char *il2cpp_field_get_name(MonoClassField *f) { return m_mono_field_get_name(f); }
API MonoClass *il2cpp_field_get_parent(MonoClassField *f) { return m_mono_field_get_parent(f); }
API size_t il2cpp_field_get_offset(MonoClassField *f) { return m_mono_field_get_offset(f); }
API MonoType *il2cpp_field_get_type(MonoClassField *f) { return m_mono_field_get_type(f); }
API void il2cpp_field_get_value(MonoObject *o, MonoClassField *f, void *v) { m_mono_field_get_value(o, f, v); }
API MonoObject *il2cpp_field_get_value_object(MonoClassField *f, MonoObject *o) { attached(); return m_mono_field_get_value_object(g_domain, f, o); }
API void il2cpp_field_set_value(MonoObject *o, MonoClassField *f, void *v) { m_mono_field_set_value(o, f, v); }
API void il2cpp_field_set_value_object(MonoObject *o, MonoClassField *f, MonoObject *v)
{
    if (type_is_ref(m_mono_field_get_type(f))) m_mono_field_set_value(o, f, v);
    else if (v) m_mono_field_set_value(o, f, m_mono_object_unbox(v));
}
static MonoVTable *field_vtable(MonoClassField *f) { attached(); return m_mono_class_vtable(g_domain, m_mono_field_get_parent(f)); }
API void il2cpp_field_static_get_value(MonoClassField *f, void *v) { m_mono_field_static_get_value(field_vtable(f), f, v); }
API void il2cpp_field_static_set_value(MonoClassField *f, void *v) { m_mono_field_static_set_value(field_vtable(f), f, v); }
API int il2cpp_field_is_literal(MonoClassField *f) { return (m_mono_field_get_flags(f) & 0x40) != 0; }
API int il2cpp_field_has_attribute(MonoClassField *f, MonoClass *attr) { return custom_has(m_mono_custom_attrs_from_field(m_mono_field_get_parent(f), f), attr); }
API MonoObject *il2cpp_field_get_object(MonoClassField *f, MonoClass *refclass)
{
    attached();
    return m_mono_field_get_object(g_domain, refclass ? refclass : m_mono_field_get_parent(f), f);
}
// MonoReflectionField { MonoObject object; MonoClass *klass; MonoClassField *field; ... }
API MonoClassField *il2cpp_field_get_from_reflection(MonoObject *rf) { return rf ? *(MonoClassField **)((char *)rf + 24) : NULL; }

// ---------------------------------------------------------------------------------------------
// methods, properties
API const char *il2cpp_method_get_name(MonoMethod *m) { return m_mono_method_get_name(m); }
API MonoClass *il2cpp_method_get_class(MonoMethod *m) { return m_mono_method_get_class(m); }
API MonoClass *il2cpp_method_get_declaring_type(MonoMethod *m) { return m_mono_method_get_class(m); }
API MonoType *il2cpp_method_get_return_type(MonoMethod *m) { return m_mono_signature_get_return_type(m_mono_method_signature(m)); }
// libunity's IL2CPP scripting layer asks for a method's parameter count before each invoke (Hollow Knight, King's
// Pass: 712 a frame, every il2cpp_runtime_invoke; the Mono player's libunity asks nothing there), and Mono's
// mono_method_signature takes its GC-unsafe transition and checks each time (0.07 ms a frame on the RG34XX-SP).
// A method's signature is fixed for its life, so the count is remembered: for methods of a loaded assembly's
// metadata (a MethodDef token, an image that is not dynamic), which live in their image's memory for as long as
// the domain, never freed, so their address is never another method's. A dynamic method (token 0) is asked of
// Mono every time. The table: open addressing, filled under a lock, read without it (a slot is published by its
// method pointer, release; never changed after).
#define PC_SLOTS 16384
#define PC_PROBES 32
static struct { MonoMethod *m; uint32_t n; } g_pc[PC_SLOTS];
static pthread_mutex_t g_pc_lock = PTHREAD_MUTEX_INITIALIZER;
static inline unsigned pc_slot(const void *m)
{
    uint64_t x = (uint64_t)(uintptr_t)m >> 3;
    x ^= x >> 17; x *= 0xed5ad4bbu; x ^= x >> 11;
    return (unsigned)x & (PC_SLOTS - 1);
}
API uint32_t il2cpp_method_get_param_count(MonoMethod *m)
{
    unsigned i = pc_slot(m), n = 0;
    for (; n < PC_PROBES; i = (i + 1) & (PC_SLOTS - 1), n++) {
        MonoMethod *x = __atomic_load_n(&g_pc[i].m, __ATOMIC_ACQUIRE);
        if (x == m) return g_pc[i].n;
        if (!x) break;
    }
    uint32_t count = m_mono_signature_get_param_count(m_mono_method_signature(m));
    uint32_t tok = m ? m_mono_method_get_token(m) : 0;
    MonoClass *k = (tok >> 24) == 0x06 && (tok & 0xffffff) ? m_mono_method_get_class(m) : NULL;
    MonoImage *img = k ? m_mono_class_get_image(k) : NULL;
    if (img && !(m_mono_image_is_dynamic && m_mono_image_is_dynamic(img))) {
        pthread_mutex_lock(&g_pc_lock);
        for (i = pc_slot(m), n = 0; n < PC_PROBES; i = (i + 1) & (PC_SLOTS - 1), n++) {
            MonoMethod *x = g_pc[i].m;
            if (x == m) break;
            if (!x) { g_pc[i].n = count; __atomic_store_n(&g_pc[i].m, m, __ATOMIC_RELEASE); break; }
        }
        pthread_mutex_unlock(&g_pc_lock);
    }
    return count;
}
API MonoType *il2cpp_method_get_param(MonoMethod *m, uint32_t index)
{
    void *it = NULL;
    MonoType *t;
    uint32_t i = 0;
    while ((t = m_mono_signature_get_params(m_mono_method_signature(m), &it))) if (i++ == index) return t;
    return NULL;
}
API const char *il2cpp_method_get_param_name(MonoMethod *m, uint32_t index)
{
    uint32_t n = il2cpp_method_get_param_count(m);
    if (index >= n) return NULL;
    const char **names = calloc(n, sizeof *names);
    m_mono_method_get_param_names(m, names);     // strings in the image's metadata: they outlive this
    const char *r = names[index];
    free(names);
    return r;
}
API uint32_t il2cpp_method_get_flags(MonoMethod *m, uint32_t *iflags) { return m_mono_method_get_flags(m, iflags); }
API uint32_t il2cpp_method_get_token(MonoMethod *m) { return m_mono_method_get_token(m); }
API int il2cpp_method_is_instance(MonoMethod *m) { return !(m_mono_method_get_flags(m, NULL) & 0x10 /* STATIC */); }
API int il2cpp_method_is_generic(MonoMethod *m) { return m_unity_mono_method_is_generic ? m_unity_mono_method_is_generic(m) != 0 : 0; }
API int il2cpp_method_is_inflated(MonoMethod *m) { return m_unity_mono_method_is_inflated ? m_unity_mono_method_is_inflated(m) != 0 : 0; }
API int il2cpp_method_has_attribute(MonoMethod *m, MonoClass *attr) { return custom_has(m_mono_custom_attrs_from_method(m), attr); }
API MonoObject *il2cpp_method_get_object(MonoMethod *m, MonoClass *refclass) { attached(); return m_mono_method_get_object(g_domain, m, refclass); }
// MonoReflectionMethod { MonoObject object; MonoMethod *method; ... }
API MonoMethod *il2cpp_method_get_from_reflection(MonoObject *rm) { return rm ? *(MonoMethod **)((char *)rm + 16) : NULL; }
API int il2cpp_debug_get_method_info(MonoMethod *m, void *info) { (void)m; (void)info; return 0; }
API void il2cpp_debug_foreach_method(void (*fn)(MonoMethod *, void *, void *), void *ud) { (void)fn; (void)ud; }

API uint32_t il2cpp_property_get_flags(MonoProperty *p) { return m_mono_property_get_flags(p); }
API MonoMethod *il2cpp_property_get_get_method(MonoProperty *p) { return m_mono_property_get_get_method(p); }
API MonoMethod *il2cpp_property_get_set_method(MonoProperty *p) { return m_mono_property_get_set_method(p); }
API const char *il2cpp_property_get_name(MonoProperty *p) { return m_mono_property_get_name(p); }
API MonoClass *il2cpp_property_get_parent(MonoProperty *p) { return m_mono_property_get_parent(p); }

// ---------------------------------------------------------------------------------------------
// custom attributes
API MonoCustomAttrInfo *il2cpp_custom_attrs_from_class(MonoClass *k) { return m_mono_custom_attrs_from_class(k); }
API MonoCustomAttrInfo *il2cpp_custom_attrs_from_method(MonoMethod *m) { return m_mono_custom_attrs_from_method(m); }
API MonoCustomAttrInfo *il2cpp_custom_attrs_from_field(MonoClassField *f) { return m_mono_custom_attrs_from_field(m_mono_field_get_parent(f), f); }
API int il2cpp_custom_attrs_has_attr(MonoCustomAttrInfo *ci, MonoClass *k) { return ci && m_mono_custom_attrs_has_attr(ci, k); }
API MonoObject *il2cpp_custom_attrs_get_attr(MonoCustomAttrInfo *ci, MonoClass *k) { attached(); return ci ? m_mono_custom_attrs_get_attr(ci, k) : NULL; }
API MonoArray *il2cpp_custom_attrs_construct(MonoCustomAttrInfo *ci) { attached(); return ci ? m_mono_custom_attrs_construct(ci) : NULL; }
API void il2cpp_custom_attrs_free(MonoCustomAttrInfo *ci) { if (ci) m_mono_custom_attrs_free(ci); }

// ---------------------------------------------------------------------------------------------
// objects, strings, arrays
API MonoClass *il2cpp_object_get_class(MonoObject *o) { return m_mono_object_get_class(o); }
API uint32_t il2cpp_object_get_size(MonoObject *o) { return m_mono_object_get_size(o); }
API MonoMethod *il2cpp_object_get_virtual_method(MonoObject *o, MonoMethod *m) { return m_mono_object_get_virtual_method(o, m); }
API MonoObject *il2cpp_object_new(MonoClass *k) { attached(); return m_mono_object_new(g_domain, k); }
API void *il2cpp_object_unbox(MonoObject *o) { return m_mono_object_unbox(o); }
API MonoObject *il2cpp_value_box(MonoClass *k, void *data) { attached(); return m_mono_value_box(g_domain, k, data); }
API uint32_t il2cpp_object_header_size(void) { return m_mono_unity_object_header_size ? m_mono_unity_object_header_size() : 2 * sizeof(void *); }
API uint32_t il2cpp_array_object_header_size(void) { return m_mono_unity_array_object_header_size ? m_mono_unity_array_object_header_size() : 4 * sizeof(void *); }
API uint32_t il2cpp_offset_of_array_length_in_array_object_header(void) { return m_mono_unity_offset_of_array_length_in_array_object_header ? m_mono_unity_offset_of_array_length_in_array_object_header() : 3 * sizeof(void *); }
API uint32_t il2cpp_offset_of_array_bounds_in_array_object_header(void) { return m_mono_unity_offset_of_array_bounds_in_array_object_header ? m_mono_unity_offset_of_array_bounds_in_array_object_header() : 2 * sizeof(void *); }
API uint32_t il2cpp_allocation_granularity(void) { return m_mono_unity_allocation_granularity ? m_mono_unity_allocation_granularity() : 2 * sizeof(void *); }

API int32_t il2cpp_string_length(MonoString *s) { return *(int32_t *)((char *)s + 2 * sizeof(void *)); }
API Il2CppChar *il2cpp_string_chars(MonoString *s) { return (Il2CppChar *)((char *)s + 2 * sizeof(void *) + 4); }
// An empty string is String.Empty, as both real players answer it: IL2CPP's String::NewSize(0) returns
// String.Empty, and libunity's Mono backend makes its empty strings with mono_unity_string_empty_wrapper.
// Mono's mono_string_new* allocate a new empty string each time instead: Hollow Knight's serialized
// PlayMaker data then kept 197,566 of them alive (6 MB of the 64-bit heap; the 32-bit Mono player: none).
// UA_MONO64_EMPTY_STRING=0: a new one each time (a measurement).
static int g_empty_new = -1;
static inline MonoString *empty_string(void)
{
    if (g_empty_new < 0) { const char *e = getenv("UA_MONO64_EMPTY_STRING"); g_empty_new = e && !strcmp(e, "0"); }
    return !g_empty_new && m_mono_string_empty ? m_mono_string_empty(g_domain) : NULL;
}
API MonoString *il2cpp_string_new(const char *s)
{
    attached();
    MonoString *e = s && !*s ? empty_string() : NULL;
    return e ? e : m_mono_string_new(g_domain, s);
}
API MonoString *il2cpp_string_new_len(const char *s, uint32_t len)
{
    attached();
    MonoString *e = !len ? empty_string() : NULL;
    return e ? e : m_mono_string_new_len(g_domain, s, len);
}
API MonoString *il2cpp_string_new_utf16(const Il2CppChar *s, int32_t len)
{
    attached();
    MonoString *e = !len ? empty_string() : NULL;
    return e ? e : m_mono_string_new_utf16(g_domain, s, len);
}
API MonoString *il2cpp_string_new_wrapper(const char *s) { return il2cpp_string_new(s); }
API MonoString *il2cpp_string_intern(MonoString *s) { attached(); return m_mono_string_intern(s); }
API MonoString *il2cpp_string_is_interned(MonoString *s) { return m_mono_string_is_interned(s); }

API MonoClass *il2cpp_array_class_get(MonoClass *e, uint32_t rank) { return m_mono_array_class_get(e, rank); }
API MonoClass *il2cpp_bounded_array_class_get(MonoClass *e, uint32_t rank, int bounded) { return m_mono_bounded_array_class_get(e, rank, bounded); }
API uint32_t il2cpp_array_length(MonoArray *a) { return (uint32_t)m_mono_array_length(a); }
API uint32_t il2cpp_array_get_byte_length(MonoArray *a)
{
    return (uint32_t)(m_mono_array_length(a) * (uintptr_t)m_mono_array_element_size(m_mono_object_get_class((MonoObject *)a)));
}
API MonoArray *il2cpp_array_new(MonoClass *e, uintptr_t n) { attached(); return m_mono_array_new(g_domain, e, n); }
API MonoArray *il2cpp_array_new_specific(MonoClass *ac, uintptr_t n) { attached(); return m_mono_array_new_specific(m_mono_class_vtable(g_domain, ac), n); }
API MonoArray *il2cpp_array_new_full(MonoClass *ac, uintptr_t *lengths, uintptr_t *lower)
{
    attached();
    return m_mono_array_new_full(g_domain, ac, lengths, (intptr_t *)lower);
}

// ---------------------------------------------------------------------------------------------
// invoking managed code, exceptions
// UA_MONO64_FAST_INVOKE (default 1): libunity calls every script message (Update, LateUpdate, OnEnable, coroutine
// steps ...) through il2cpp_runtime_invoke, ~700 times a frame in an Enter the Gungeon fight, and mono_runtime_invoke's
// path (its error object, the profiler's checks, mono_jit_runtime_invoke's domain, its lookup of the method's
// RuntimeInvokeInfo in a hazard-pointer hash table, the class's initialisation check) costs ~2.5 us a call on the
// BattleXP G350's A35 before the runtime-invoke wrapper runs. Our runtime (tools/mono64/patches/invoke-info) exports
// mono_unity_runtime_invoke_info: the wrapper and the compiled code that lookup finds, once the method's first call
// has made them and its class is initialised (it never goes back). They are kept per method here, and a call does
// what mono_runtime_invoke does with them, nothing else: *exc = NULL, then the same wrapper with the same object,
// arguments, exception pointer and code. So the same method runs (no virtual dispatch, as before), its exceptions are
// caught by the same wrapper with the same stack trace (Unity logs them alike), a return value is boxed alike.
// The general path stays for: no exception pointer, an instance method without an instance (Mono warns and returns
// NULL), the profiler's method events on, a method before its first call, a runtime without the export. IL2CPP
// players have one domain (g_domain), so the table needs no domain key.
// (Not mono_method_get_unmanaged_thunk: its native-to-managed wrapper dispatches virtually and adds its own frame to
// every exception's stack trace; tools/mono64/fitest compares the two ways.)
typedef MonoObject *(*invoke_fn)(void *obj, void **params, MonoObject **exc, void *code);
#define FI_SLOTS 8192
static struct { MonoMethod *m; invoke_fn f; void *code; } g_fi[FI_SLOTS];   // published by m (release)
static pthread_mutex_t g_fi_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_fi_on = -1;
static int (*m_invoke_info)(MonoMethod *, void **, void **);
static int (*m_prof_events)(void);
// Mono 6 has no mono_profiler_get_events: its runtime (invoke-info-6000.0.patch) exports whether a profiler takes
// the method begin/end invoke events, given here as 2017.4's MONO_PROFILE_METHOD_EVENTS bit
static int (*m_invoke_profiled)(void);
static int prof_events_mono6(void) { return m_invoke_profiled() ? 1 << 16 : 0; }
static inline size_t fi_slot(MonoMethod *m) { return ((uintptr_t)m >> 4) * 2654435761u % FI_SLOTS; }
static int fast_lookup(MonoMethod *m, invoke_fn *f, void **code)
{
    size_t h = fi_slot(m);
    for (int i = 0; i < 64; i++, h = (h + 1) % FI_SLOTS) {
        MonoMethod *k = __atomic_load_n(&g_fi[h].m, __ATOMIC_ACQUIRE);
        if (k == m) { *f = g_fi[h].f; *code = g_fi[h].code; return 1; }
        if (!k) break;
    }
    return 0;
}
static void fast_keep(MonoMethod *m)
{
    void *f = NULL, *code = NULL;
    if (!m_invoke_info(m, &f, &code)) return;          // not made yet, or not initialised yet: asked again next time
    pthread_mutex_lock(&g_fi_lock);
    size_t h = fi_slot(m);
    for (int i = 0; i < 64; i++, h = (h + 1) % FI_SLOTS) {
        if (g_fi[h].m == m) break;
        if (!g_fi[h].m) { g_fi[h].f = (invoke_fn)f; g_fi[h].code = code; __atomic_store_n(&g_fi[h].m, m, __ATOMIC_RELEASE); break; }
    }
    pthread_mutex_unlock(&g_fi_lock);
}
// UA_MONO64_FAST_INVOKE_TOGGLE=<file> (a measurement): each time <file> appears (checked every 0.2 s, then deleted) the
// cached invoke is turned off or on again, logged with the time: an A/B inside one run, the same room and heat
static void *fi_toggle_main(void *arg)
{
    const char *f = arg;
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        usleep(200000);
        if (access(f, F_OK) != 0) continue;
        unlink(f);
        if (__atomic_load_n(&g_fi_on, __ATOMIC_RELAXED) < 0 || !m_invoke_info || !m_prof_events) continue;   // not decided yet, or no export
        int on = !__atomic_load_n(&g_fi_on, __ATOMIC_RELAXED);
        __atomic_store_n(&g_fi_on, on, __ATOMIC_RELAXED);
        struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
        logf_("cached invoke toggled %s at %.1f s", on ? "on" : "off", (t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) / 1e9);
    }
    return NULL;
}
static void fi_toggle_install(void)
{
    const char *tg = getenv("UA_MONO64_FAST_INVOKE_TOGGLE");
    if (tg && *tg) { pthread_t t; if (pthread_create(&t, NULL, fi_toggle_main, (void *)strdup(tg)) == 0) pthread_detach(t); }
}
// UA_MONO64_INVOKE_STATS=<s> (a measurement): every <s> seconds `[mono64] [invoke]` lines: il2cpp_runtime_invoke's calls a
// second (every script message libunity sends: Update, LateUpdate, FixedUpdate, Awake, OnEnable, coroutine steps...),
// how many went to methods whose IL body computes nothing (nops, then ret: `void Update() {}`; not synchronized),
// the most called methods and the most called empty ones by name. Counts per method, from every thread (relaxed
// atomics); a method's IL is read once (mono_method_get_header). What the calls do is unchanged.
#define IS_SLOTS 16384
static struct { MonoMethod *m; uint32_t n; uint8_t empty; } g_is[IS_SLOTS];   // published by m (release)
static pthread_mutex_t g_is_lock = PTHREAD_MUTEX_INITIALIZER;
static double g_is_every, g_is_next;
static unsigned g_is_count;
static void *(*is_get_header)(MonoMethod *);
static const uint8_t *(*is_header_code)(void *, uint32_t *, uint32_t *);
static char *(*is_full_name)(MonoMethod *, gboolean);
static double is_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
// an IL body that computes nothing: nops, then ret (a void method: a value-returning one cannot end at a bare ret)
static int il2cpp_mono_il_empty(const uint8_t *code, uint32_t size)
{
    if (!code || !size || code[size - 1] != 0x2a) return 0;
    for (uint32_t i = 0; i + 1 < size; i++) if (code[i] != 0x00) return 0;
    return 1;
}
static int is_classify(MonoMethod *m)
{
    uint32_t iflags = 0;
    m_mono_method_get_flags(m, &iflags);
    if (iflags & 0x0020) return 0;                       // MethodImplAttributes.Synchronized: the call takes a lock
    void *h = is_get_header ? is_get_header(m) : NULL;   // (none: abstract, runtime, internal call)
    uint32_t size = 0, ms = 0;
    const uint8_t *code = h && is_header_code ? is_header_code(h, &size, &ms) : NULL;
    if (!il2cpp_mono_il_empty(code, size)) return 0;
    if (!m_mono_method_signature || !m_mono_signature_get_return_type || !m_mono_type_get_type) return 0;
    MonoMethodSignature *sig = m_mono_method_signature(m);
    MonoType *rt = sig ? m_mono_signature_get_return_type(sig) : NULL;
    return rt && m_mono_type_get_type(rt) == 0x01;      // MONO_TYPE_VOID
}
static int is_by_n(const void *a, const void *b)
{
    uint32_t x = g_is[*(const int *)a].n, y = g_is[*(const int *)b].n;
    return (x < y) - (x > y);
}
static void is_report(double dt)
{
    static int idx[IS_SLOTS];
    int n = 0, ne = 0;
    double all = 0, empty = 0;
    for (int i = 0; i < IS_SLOTS; i++) {
        if (!__atomic_load_n(&g_is[i].m, __ATOMIC_ACQUIRE) || !g_is[i].n) continue;
        all += g_is[i].n; if (g_is[i].empty) { empty += g_is[i].n; ne++; }
        idx[n++] = i;
    }
    qsort(idx, (size_t)n, sizeof *idx, is_by_n);
    logf_("[invoke] %.0f s: %.0f calls a second, %.0f of them (%.1f %%) to %d empty methods; %u methods seen", dt, all / dt, empty / dt,
          all ? 100 * empty / all : 0, ne, g_is_count);
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0, k = 0; i < n && k < (pass ? 25 : 15); i++) {
            if (pass && !g_is[idx[i]].empty) continue;
            char *nm = is_full_name ? is_full_name(g_is[idx[i]].m, 0) : NULL;
            logf_("[invoke]   %s%8.1f/s %s", pass ? "empty " : "", g_is[idx[i]].n / dt, nm ? nm : "?");
            free(nm);
            k++;
        }
    for (int i = 0; i < IS_SLOTS; i++) __atomic_store_n(&g_is[i].n, 0, __ATOMIC_RELAXED);
}
static void is_count(MonoMethod *m)
{
    size_t h = ((uintptr_t)m >> 4) * 2654435761u % IS_SLOTS;
    for (int i = 0; i < 256; i++, h = (h + 1) % IS_SLOTS) {
        MonoMethod *k = __atomic_load_n(&g_is[h].m, __ATOMIC_ACQUIRE);
        if (k == m) { __atomic_fetch_add(&g_is[h].n, 1, __ATOMIC_RELAXED); break; }
        if (!k) {
            pthread_mutex_lock(&g_is_lock);
            if (!g_is[h].m) {
                g_is[h].empty = (uint8_t)is_classify(m); g_is[h].n = 1; g_is_count++;
                __atomic_store_n(&g_is[h].m, m, __ATOMIC_RELEASE);
                pthread_mutex_unlock(&g_is_lock);
                break;
            }
            pthread_mutex_unlock(&g_is_lock);
            i--; continue;                                // (taken meanwhile: look at it again)
        }
    }
    double t = is_now();
    if (t < g_is_next) return;
    pthread_mutex_lock(&g_is_lock);
    if (t >= g_is_next) {
        if (g_is_next) is_report(g_is_every + (t - g_is_next));
        g_is_next = t + g_is_every;
    }
    pthread_mutex_unlock(&g_is_lock);
}
static int is_on(void)
{
    static int on = -1;
    if (on >= 0) return on;
    const char *e = getenv("UA_MONO64_INVOKE_STATS");
    g_is_every = e ? atof(e) : 0;
    on = g_is_every > 0;
    if (on) {
        is_get_header = dlsym(g_mono, "mono_method_get_header");
        is_header_code = dlsym(g_mono, "mono_method_header_get_code");
        is_full_name = dlsym(g_mono, "mono_method_full_name");
        logf_("[invoke] il2cpp_runtime_invoke's calls counted (UA_MONO64_INVOKE_STATS=%s)%s", e,
              is_get_header && is_header_code ? "" : "; this Mono lacks mono_method_get_header: no empty methods found");
    }
    return on;
}
API MonoObject *il2cpp_runtime_invoke(MonoMethod *m, void *obj, void **params, MonoObject **exc)
{
    attached();
    if (is_on()) is_count(m);
    if (g_fi_on < 0) {
        const char *e = getenv("UA_MONO64_FAST_INVOKE");
        m_invoke_info = (int (*)(MonoMethod *, void **, void **))dlsym(g_mono, "mono_unity_runtime_invoke_info");
        m_prof_events = (int (*)(void))dlsym(g_mono, "mono_profiler_get_events");
        if (!m_prof_events && (m_invoke_profiled = (int (*)(void))dlsym(g_mono, "mono_unity_runtime_invoke_profiled")))
            m_prof_events = prof_events_mono6;   // Mono 6 (6000.0): no mono_profiler_get_events; the export says it
        g_fi_on = (!e || strcmp(e, "0")) && m_invoke_info && m_prof_events;
        logf_("cached invoke: %s", g_fi_on ? "on (each method's runtime-invoke wrapper and code kept after its first call)"
                                           : m_invoke_info ? "off" : "off (the runtime has no mono_unity_runtime_invoke_info)");
    }
    if (g_fi_on && exc && !(m_prof_events() & (1 << 16) /* MONO_PROFILE_METHOD_EVENTS */)) {
        invoke_fn f; void *code;
        if (fast_lookup(m, &f, &code) && (obj || (m_mono_method_get_flags(m, NULL) & 0x10 /* STATIC */))) {
            *exc = NULL;
            return f(obj, params, exc, code);
        }
        MonoObject *r = m_mono_runtime_invoke(m, obj, params, exc);
        if (!fast_lookup(m, &f, &code)) fast_keep(m);
        return r;
    }
    return m_mono_runtime_invoke(m, obj, params, exc);
}
API MonoObject *il2cpp_runtime_invoke_convert_args(MonoMethod *m, void *obj, MonoObject **params, int n, MonoObject **exc)
{
    attached();
    MonoArray *a = m_mono_array_new(g_domain, m_mono_class_from_name(m_mono_get_corlib(), "System", "Object"), (uintptr_t)n);
    for (int i = 0; i < n; i++) ((MonoObject **)((char *)a + 4 * sizeof(void *)))[i] = params[i];
    return m_mono_runtime_invoke_array(m, obj, a, exc);
}
API void il2cpp_runtime_class_init(MonoClass *k)
{
    attached();
    MonoVTable *vt = m_mono_class_vtable(g_domain, k);
    if (vt) m_mono_runtime_class_init(vt);
}
API void il2cpp_runtime_object_init(MonoObject *o) { attached(); m_mono_runtime_object_init(o); }
API void il2cpp_runtime_object_init_exception(MonoObject *o, MonoObject **exc)
{
    attached();
    if (exc) *exc = NULL;
    MonoMethod *ctor = m_mono_class_get_method_from_name(m_mono_object_get_class(o), ".ctor", 0);
    if (ctor) m_mono_runtime_invoke(ctor, o, NULL, exc);
}
API void il2cpp_runtime_unhandled_exception_policy_set(int p) { if (m_mono_runtime_unhandled_exception_policy_set) m_mono_runtime_unhandled_exception_policy_set(p); }

API void il2cpp_raise_exception(MonoException *e) { m_mono_raise_exception(e); }
API MonoException *il2cpp_exception_from_name_msg(MonoImage *img, const char *ns, const char *name, const char *msg)
{
    attached();
    return m_mono_exception_from_name_msg(img, ns, name, msg);
}
API MonoException *il2cpp_get_exception_argument_null(const char *arg) { attached(); return m_mono_get_exception_argument_null(arg); }
API void il2cpp_unhandled_exception(MonoObject *e) { m_mono_unhandled_exception(e); }

static char *exception_property(MonoObject *ex, const char *prop)
{
    for (MonoClass *c = m_mono_object_get_class(ex); c; c = m_mono_class_get_parent(c)) {
        MonoProperty *p = m_mono_class_get_property_from_name(c, prop);
        if (!p) continue;
        MonoMethod *g = m_mono_property_get_get_method(p);
        MonoObject *inner = NULL;
        MonoString *s = g ? (MonoString *)m_mono_runtime_invoke(g, ex, NULL, &inner) : NULL;
        return s && !inner ? m_mono_string_to_utf8(s) : NULL;
    }
    return NULL;
}
API void il2cpp_format_exception(MonoObject *ex, char *out, int size)
{
    if (!out || size <= 0) return;
    attached();
    MonoClass *k = m_mono_object_get_class(ex);
    char *msg = exception_property(ex, "Message");
    const char *ns = m_mono_class_get_namespace(k);
    snprintf(out, (size_t)size, "%s%s%s: %s", ns && *ns ? ns : "", ns && *ns ? "." : "", m_mono_class_get_name(k), msg ? msg : "");
    if (msg) m_mono_free(msg);
}
API void il2cpp_format_stack_trace(MonoObject *ex, char *out, int size)
{
    if (!out || size <= 0) return;
    attached();
    char *st = exception_property(ex, "StackTrace");
    snprintf(out, (size_t)size, "%s", st ? st : "");
    if (st) m_mono_free(st);
}
API void il2cpp_native_stack_trace(MonoObject *ex, uintptr_t **addresses, int *n, char **uuid, char **image)
{
    (void)ex;
    if (addresses) *addresses = NULL;
    if (n) *n = 0;
    if (uuid) *uuid = NULL;
    if (image) *image = NULL;
}

// ---------------------------------------------------------------------------------------------
// the collector
API void il2cpp_gc_collect(int gen) { attached(); m_mono_gc_collect(gen); }
API int32_t il2cpp_gc_collect_a_little(void) { attached(); return m_mono_gc_collect_a_little ? m_mono_gc_collect_a_little() : 0; }
API void il2cpp_gc_start_incremental_collection(void) { il2cpp_gc_collect_a_little(); }
API void il2cpp_gc_disable(void) { if (m_mono_unity_gc_disable) m_mono_unity_gc_disable(); }
API void il2cpp_gc_enable(void) { if (m_mono_unity_gc_enable) m_mono_unity_gc_enable(); }
API int il2cpp_gc_is_disabled(void) { return m_mono_unity_gc_is_disabled ? m_mono_unity_gc_is_disabled() != 0 : 0; }
API void il2cpp_gc_set_mode(int mode)
{
    // Il2CppGCMode: 0 disabled, 1 enabled, 2 manual
    if (m_mono_unity_gc_set_mode) { m_mono_unity_gc_set_mode(mode); return; }
    if (mode == 1) il2cpp_gc_enable(); else il2cpp_gc_disable();
}
API int64_t il2cpp_gc_get_used_size(void) { return m_mono_gc_get_used_size(); }
API int64_t il2cpp_gc_get_heap_size(void) { return m_mono_gc_get_heap_size(); }
API int il2cpp_gc_is_incremental(void) { return g_incremental; }
API int64_t il2cpp_gc_get_max_time_slice_ns(void) { return m_mono_gc_get_max_time_slice_ns ? m_mono_gc_get_max_time_slice_ns() : 0; }
API void il2cpp_gc_set_max_time_slice_ns(int64_t ns) { if (m_mono_gc_set_max_time_slice_ns) m_mono_gc_set_max_time_slice_ns(ns); }
// libunity stores every managed reference it keeps (on its stack too, obj == NULL) through this.
// With the incremental collector the slot is marked dirty whatever obj is, as IL2CPP does (it
// looks only at the address): a store into the heap with obj == NULL must not be missed
API void il2cpp_gc_wbarrier_set_field(MonoObject *obj, void **target, void *value)
{
    (void)obj;
    *target = value;
    if (g_incremental) m_mono_gc_wbarrier_generic_nostore(target);
}
API int il2cpp_gc_has_strict_wbarriers(void) { return 0; }
API void il2cpp_gc_set_external_allocation_tracker(void (*fn)(void *, size_t, int)) { (void)fn; }
API void il2cpp_gc_set_external_wbarrier_tracker(void (*fn)(void **)) { (void)fn; }
API void il2cpp_gc_foreach_heap(void (*fn)(void *, void *), void *ud) { if (m_mono_unity_gc_heap_foreach) m_mono_unity_gc_heap_foreach(fn, ud); }
API void il2cpp_stop_gc_world(void) { if (m_mono_unity_stop_gc_world) m_mono_unity_stop_gc_world(); }
API void il2cpp_start_gc_world(void) { if (m_mono_unity_start_gc_world) m_mono_unity_start_gc_world(); }
// memory the collector scans but never frees (IL2CPP: GC_MALLOC_UNCOLLECTABLE): a root
API void *il2cpp_gc_alloc_fixed(size_t size)
{
    char *p = calloc(1, size ? size : 1);
    if (p && m_mono_gc_register_root) m_mono_gc_register_root(p, size, NULL, 0 /* MONO_ROOT_SOURCE_EXTERNAL */, NULL, "unity");
    return p;
}
API void il2cpp_gc_free_fixed(void *p)
{
    if (p && m_mono_gc_deregister_root) m_mono_gc_deregister_root(p);
    free(p);
}

// GC handles: IL2CPP's are uint32_t to 2022.3 and pointer-sized (Il2CppGCHandle) from 2023.2
// (2023.1 not checked); Mono's of the same line where the runtime has both (its *_v2 handles are
// pointer-sized), so a handle always fits what libunity keeps of it
static int pointer_handles(void)
{
    return unity_at_least(2023, 1) && m_mono_gchandle_new_v2 && m_mono_gchandle_new_weakref_v2 && m_mono_gchandle_get_target_v2 && m_mono_gchandle_free_v2;
}
API uintptr_t il2cpp_gchandle_new(MonoObject *o, int pinned)
{
    attached();
    if (pointer_handles()) return (uintptr_t)m_mono_gchandle_new_v2(o, pinned);
    return m_mono_gchandle_new(o, pinned);
}
API uintptr_t il2cpp_gchandle_new_weakref(MonoObject *o, int track)
{
    attached();
    if (pointer_handles()) return (uintptr_t)m_mono_gchandle_new_weakref_v2(o, track);
    return m_mono_gchandle_new_weakref(o, track);
}
API MonoObject *il2cpp_gchandle_get_target(uintptr_t h)
{
    if (pointer_handles()) return m_mono_gchandle_get_target_v2((void *)h);
    return m_mono_gchandle_get_target((uint32_t)h);
}
API void il2cpp_gchandle_free(uintptr_t h)
{
    if (pointer_handles()) m_mono_gchandle_free_v2((void *)h);
    else m_mono_gchandle_free((uint32_t)h);
}
API void il2cpp_gchandle_foreach_get_target(void (*fn)(void *, void *), void *ud)
{
    if (m_mono_unity_gc_handles_foreach_get_target) m_mono_unity_gc_handles_foreach_get_target(fn, ud);
}

// Resources.UnloadUnusedAssets: which UnityEngine.Objects managed code still reaches
API void *il2cpp_unity_liveness_calculation_begin(MonoClass *filter, int max, void *cb, void *ud, void *started, void *stopped)
{
    attached();
    return m_mono_unity_liveness_calculation_begin(filter, (uint32_t)max, cb, ud, started, stopped);
}
API void il2cpp_unity_liveness_calculation_end(void *s) { m_mono_unity_liveness_calculation_end(s); }
API void *il2cpp_unity_liveness_allocate_struct(MonoClass *filter, int max, void *cb, void *ud, void *realloc_cb)
{
    attached();
    return m_mono_unity_liveness_allocate_struct(filter, (uint32_t)max, cb, ud, realloc_cb);
}
API void il2cpp_unity_liveness_finalize(void *s) { m_mono_unity_liveness_finalize(s); }
API void il2cpp_unity_liveness_free_struct(void *s) { m_mono_unity_liveness_free_struct(s); }
API void il2cpp_unity_liveness_calculation_from_root(MonoObject *root, void *s) { m_mono_unity_liveness_calculation_from_root(root, s); }
API void il2cpp_unity_liveness_calculation_from_statics(void *s) { m_mono_unity_liveness_calculation_from_statics(s); }

// ---------------------------------------------------------------------------------------------
// monitors
API void il2cpp_monitor_enter(MonoObject *o) { attached(); m_mono_monitor_enter(o); }
API int il2cpp_monitor_try_enter(MonoObject *o, uint32_t ms) { attached(); return m_mono_monitor_try_enter(o, ms) != 0; }
API void il2cpp_monitor_exit(MonoObject *o) { m_mono_monitor_exit(o); }
static MonoObject *monitor_call(const char *name, int argc, void **args)
{
    attached();
    MonoClass *k = m_mono_class_from_name(m_mono_get_corlib(), "System.Threading", "Monitor");
    MonoMethod *m = k ? m_mono_class_get_method_from_name(k, name, argc) : NULL;
    MonoObject *exc = NULL;
    return m ? m_mono_runtime_invoke(m, NULL, args, &exc) : NULL;
}
API void il2cpp_monitor_pulse(MonoObject *o) { void *a[] = { o }; monitor_call("Pulse", 1, a); }
API void il2cpp_monitor_pulse_all(MonoObject *o) { void *a[] = { o }; monitor_call("PulseAll", 1, a); }
API void il2cpp_monitor_wait(MonoObject *o) { void *a[] = { o }; monitor_call("Wait", 1, a); }
API int il2cpp_monitor_try_wait(MonoObject *o, uint32_t ms)
{
    int32_t t = (int32_t)ms;
    void *a[] = { o, &t };
    MonoObject *r = monitor_call("Wait", 2, a);
    return r ? *(uint8_t *)m_mono_object_unbox(r) : 0;
}

// ---------------------------------------------------------------------------------------------
// threads, stacks
static MonoThread **g_threads;
static size_t g_nthreads, g_capthreads;
API MonoThread *il2cpp_thread_current(void) { return m_mono_domain_get && m_mono_domain_get() ? m_mono_thread_current() : NULL; }
API MonoThread *il2cpp_thread_attach(MonoDomain *d)
{
    MonoThread *t = m_mono_thread_attach(d ? d : g_domain);
    pthread_mutex_lock(&g_lock);
    size_t i;
    for (i = 0; i < g_nthreads && g_threads[i] != t; i++) { }
    if (i == g_nthreads) {
        if (g_nthreads == g_capthreads) { g_capthreads = g_capthreads ? g_capthreads * 2 : 32; g_threads = realloc(g_threads, g_capthreads * sizeof *g_threads); }
        g_threads[g_nthreads++] = t;
    }
    pthread_mutex_unlock(&g_lock);
    return t;
}
API void il2cpp_thread_detach(MonoThread *t)
{
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < g_nthreads; i++) if (g_threads[i] == t) { g_threads[i] = g_threads[--g_nthreads]; break; }
    pthread_mutex_unlock(&g_lock);
    if (m_mono_thread_detach) m_mono_thread_detach(t);
}
API MonoThread **il2cpp_thread_get_all_attached_threads(size_t *size) { if (size) *size = g_nthreads; return g_threads; }
API int il2cpp_is_vm_thread(MonoThread *t) { (void)t; return 0; }
API const char *il2cpp_thread_get_name(MonoThread *t, uint32_t *len) { (void)t; if (len) *len = 0; return NULL; }

// Il2CppStackFrameInfo: { method } to 2019.4, + raw_ip in 2020.x, + line, IL offset, file from 2021.1
static size_t frame_size(void)
{
    if (unity_at_least(2021, 1)) return 2 * sizeof(void *) + 8 + sizeof(void *);
    if (unity_at_least(2020, 1)) return 2 * sizeof(void *);
    return sizeof(void *);
}
typedef struct { void (*fn)(const void *, void *); void *ud; int skip, n, want; MonoMethod *found; int il; } walk_ctx;
static gboolean walk_cb(MonoMethod *m, int32_t native, int32_t il, gboolean managed, void *data)
{
    (void)native;
    walk_ctx *c = data;
    if (!managed || !m) return 0;
    if (c->fn) {
        unsigned char info[64];
        memset(info, 0, sizeof info);
        *(MonoMethod **)info = m;
        if (frame_size() > 2 * sizeof(void *)) *(int32_t *)(info + 2 * sizeof(void *) + 4) = il;
        c->fn(info, c->ud);
    }
    if (c->want >= 0 && c->n == c->want) { c->found = m; c->il = il; return 1; }
    c->n++;
    return 0;
}
static void fill_frame(void *frame, MonoMethod *m, int il)
{
    memset(frame, 0, frame_size());
    *(MonoMethod **)frame = m;
    if (frame_size() > 2 * sizeof(void *)) *(int32_t *)((char *)frame + 2 * sizeof(void *) + 4) = il;
}
API void il2cpp_current_thread_walk_frame_stack(void (*fn)(const void *, void *), void *ud)
{
    if (!il2cpp_thread_current()) return;
    walk_ctx c = { fn, ud, 0, 0, -1, NULL, 0 };
    m_mono_stack_walk(walk_cb, &c);
}
API int32_t il2cpp_current_thread_get_stack_depth(void)
{
    if (!il2cpp_thread_current()) return 0;
    walk_ctx c = { NULL, NULL, 0, 0, -1, NULL, 0 };
    m_mono_stack_walk(walk_cb, &c);
    return c.n;
}
API int il2cpp_current_thread_get_frame_at(int32_t offset, void *frame)
{
    if (!il2cpp_thread_current()) return 0;
    walk_ctx c = { NULL, NULL, 0, 0, offset, NULL, 0 };
    m_mono_stack_walk(walk_cb, &c);
    if (!c.found) return 0;
    fill_frame(frame, c.found, c.il);
    return 1;
}
API int il2cpp_current_thread_get_top_frame(void *frame) { return il2cpp_current_thread_get_frame_at(0, frame); }
// another thread's stack: only the calling thread's is walked
API void il2cpp_thread_walk_frame_stack(MonoThread *t, void (*fn)(const void *, void *), void *ud) { if (t == il2cpp_thread_current()) il2cpp_current_thread_walk_frame_stack(fn, ud); }
API int il2cpp_thread_get_top_frame(MonoThread *t, void *frame) { return t == il2cpp_thread_current() ? il2cpp_current_thread_get_top_frame(frame) : 0; }
API int il2cpp_thread_get_frame_at(MonoThread *t, int32_t off, void *frame) { return t == il2cpp_thread_current() ? il2cpp_current_thread_get_frame_at(off, frame) : 0; }
API int32_t il2cpp_thread_get_stack_depth(MonoThread *t) { return t == il2cpp_thread_current() ? il2cpp_current_thread_get_stack_depth() : 0; }
API void il2cpp_override_stack_backtrace(void *fn) { (void)fn; }

// ---------------------------------------------------------------------------------------------
// the rest: memory snapshots, plugins, logging, debugger, statistics
API void *il2cpp_capture_memory_snapshot(void) { attached(); return m_mono_unity_capture_memory_snapshot ? m_mono_unity_capture_memory_snapshot() : calloc(1, 256); }
API void il2cpp_free_captured_memory_snapshot(void *s) { if (m_mono_unity_free_captured_memory_snapshot) m_mono_unity_free_captured_memory_snapshot(s); else free(s); }
API void il2cpp_set_find_plugin_callback(const char *(*fn)(const char *))
{
    g_find_plugin = fn;
    if (g_domain && m_mono_set_find_plugin_callback) m_mono_set_find_plugin_callback(fn);
}
API void il2cpp_register_log_callback(void (*fn)(const char *)) { g_log_cb = fn; }
API void il2cpp_unity_install_unitytls_interface(const void *iface) { if (m_mono_unity_install_unitytls_interface) m_mono_unity_install_unitytls_interface(iface); }
API void il2cpp_unity_set_android_network_up_state_func(void *fn) { (void)fn; }
API void il2cpp_debugger_set_agent_options(const char *o) { (void)o; }
API int il2cpp_is_debugger_attached(void) { return 0; }
API void il2cpp_register_debugger_agent_transport(void *t) { (void)t; }
API int il2cpp_stats_dump_to_file(const char *path) { (void)path; return 0; }
API uint64_t il2cpp_stats_get_value(int stat) { (void)stat; return 0; }
// (a development player's libunity asks for IL2CPP's profiler API at start and refuses to load without it: "Failed to
// load Il2CPP"; Unity's own profiler is not run on Mono here, so each only takes the callbacks and drops them; a
// development donor is a measurement player, e.g. for the census's per-object memory: tools/donor DONOR_DEV=1)
API void il2cpp_profiler_install(void *prof, void *shutdown) { (void)prof; (void)shutdown; }
API void il2cpp_profiler_set_events(int events) { (void)events; }
API void il2cpp_profiler_install_enter_leave(void *enter, void *leave) { (void)enter; (void)leave; }
API void il2cpp_profiler_install_allocation(void *cb) { (void)cb; }
API void il2cpp_profiler_install_gc(void *cb, void *heap_resize) { (void)cb; (void)heap_resize; }
API void il2cpp_profiler_install_fileio(void *cb) { (void)cb; }
API void il2cpp_profiler_install_thread(void *start, void *end) { (void)start; (void)end; }
