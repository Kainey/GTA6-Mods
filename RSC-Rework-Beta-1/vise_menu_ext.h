#pragma once
#include <stdint.h>
#include "vise.h"

typedef uint32_t vise_menu_ext_handle_t;

typedef struct vise_menu_ext_v1 {
    vise_status_t (*register_submenu)(const char*, const char*, const char*, vise_menu_ext_handle_t*);
    vise_status_t (*register_header)(const char*, const char*, vise_menu_ext_handle_t*);
    vise_status_t (*register_toggle)(const char*, const char*, const char*, int32_t, void (VISE_CALL*)(void*, int32_t), void*, vise_menu_ext_handle_t*);
    vise_status_t (*register_float)(const char*, const char*, const char*, float, float, float, float, void (VISE_CALL*)(void*, float), void*, vise_menu_ext_handle_t*);
    vise_status_t (*register_int)(const char*, const char*, const char*, int32_t, int32_t, int32_t, int32_t, void (VISE_CALL*)(void*, int32_t), void*, vise_menu_ext_handle_t*);
    vise_status_t (*register_action)(const char*, const char*, const char*, void (VISE_CALL*)(void*), void*, vise_menu_ext_handle_t*);
    void (*set_toggle_state)(vise_menu_ext_handle_t, int32_t);
    void (*set_float)(vise_menu_ext_handle_t, float);
    void (*set_int)(vise_menu_ext_handle_t, int32_t);
    void (*unregister_submenu)(vise_menu_ext_handle_t);
} vise_menu_ext_v1;

typedef const vise_menu_ext_v1* (VISE_CALL* vise_menu_get_ext_v1_fn)(void);

static inline int vise_menu_ext_compatible(const vise_menu_ext_v1*) { return 0; }
static inline int vise_menu_ext_has_value_items(const vise_menu_ext_v1*) { return 0; }