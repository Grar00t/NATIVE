/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#include "native_object.h"

static native_object_t g_object_pool[NATIVE_OBJ_POOL_SIZE];
static uint32_t g_slot_generation[NATIVE_OBJ_POOL_SIZE];
static uint32_t g_live_objects;

static void native_object_zero(native_object_t *obj)
{
    volatile uint8_t *bytes = (volatile uint8_t *)obj;
    for (size_t i = 0; i < sizeof *obj; ++i)
        bytes[i] = 0U;
}

static uint32_t native_object_make_id(uint32_t slot, uint32_t generation)
{
    return (generation << NATIVE_OBJ_ID_SLOT_BITS) | (slot + 1U);
}

void native_object_system_init(void)
{
    for (uint32_t i = 0; i < NATIVE_OBJ_POOL_SIZE; ++i) {
        native_object_zero(&g_object_pool[i]);
        g_slot_generation[i] = 1U;
    }
    g_live_objects = 0U;
}

native_object_t *native_object_alloc(native_obj_kind_t kind, const char *name)
{
    if (kind <= NATIVE_OBJ_KIND_FREE || kind >= NATIVE_OBJ_KIND_COUNT)
        return NULL;
    for (uint32_t i = 0; i < NATIVE_OBJ_POOL_SIZE; ++i) {
        native_object_t *obj = &g_object_pool[i];
        if (obj->kind != NATIVE_OBJ_KIND_FREE)
            continue;
        if (g_slot_generation[i] == 0U)
            g_slot_generation[i] = 1U;
        native_object_zero(obj);
        obj->id = native_object_make_id(i, g_slot_generation[i]);
        obj->kind = kind;
        if (name) {
            size_t len = 0;
            while (len < NATIVE_OBJ_NAME_MAX - 1U && name[len]) {
                obj->name[len] = name[len];
                ++len;
            }
            obj->name[len] = '\0';
        }
        ++g_live_objects;
        return obj;
    }
    return NULL;
}

bool native_object_free(native_object_t *obj)
{
    if (!obj || obj < &g_object_pool[0] ||
        obj >= &g_object_pool[NATIVE_OBJ_POOL_SIZE])
        return false;
    const uint32_t slot = (uint32_t)(obj - &g_object_pool[0]);
    if (obj->kind == NATIVE_OBJ_KIND_FREE)
        return false;
    native_object_zero(obj);
    g_slot_generation[slot] = (g_slot_generation[slot] + 1U) & NATIVE_OBJ_GEN_MASK;
    --g_live_objects;
    return true;
}

native_object_t *native_object_get_by_id(uint32_t id)
{
    const uint32_t slot_plus_one = id & NATIVE_OBJ_ID_SLOT_MASK;
    if (slot_plus_one == 0U || slot_plus_one > NATIVE_OBJ_POOL_SIZE)
        return NULL;
    native_object_t *obj = &g_object_pool[slot_plus_one - 1U];
    if (obj->kind == NATIVE_OBJ_KIND_FREE || obj->id != id)
        return NULL;
    return obj;
}

native_object_t *native_object_at(uint32_t index)
{
    if (index >= NATIVE_OBJ_POOL_SIZE)
        return NULL;
    native_object_t *obj = &g_object_pool[index];
    return obj->kind == NATIVE_OBJ_KIND_FREE ? NULL : obj;
}

uint32_t native_object_live_count(void)
{
    return g_live_objects;
}
