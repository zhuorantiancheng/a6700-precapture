/* Menu settings expressed in units of the CP RAW pool. The physical pool is
 * read before setting a limit; the CP hook also checks live occupancy. */
#define PRECAP_AP_FORMAT   0x08D35EB4u
#define PRECAP_AP_RAW_TYPE 0x08D35EC8u

struct precap_capacity {
    uint32_t pool_units;
    uint32_t units_per_frame;
    uint32_t fps_milli;
    unsigned cadence_key;
};

enum { PRECAP_CADENCE_KEYS = 3 * 5 * 8 };
static uint32_t g_precap_fps[PRECAP_CADENCE_KEYS]; /* guarded by g_cp_lock */
static uint32_t g_precap_capacity_word;          /* last applied CP plan */

static struct precap_capacity precap_capacity_profile(const PilotApi *api, uintptr_t base,
                                                       uint32_t pool_units, int drive)
{
    struct precap_capacity profile = { .pool_units = pool_units, .units_per_frame = 4u };
    /* Use prior electronic-shutter Hi+ measurements when the format class
     * is known, and the native drive maximum otherwise. */
    profile.fps_milli = drive == 2 ? 8000u : 11000u;
    uint8_t format[4], raw[4];
    if (!base || !api || !api->memory_read ||
        api->memory_read(base + PRECAP_AP_FORMAT, format, sizeof(format)) != PILOT_STATUS_OK)
        return profile;
    const uint32_t type = rd_u32_le(format, 0u);
    if (type > 4u)
        return profile;
    unsigned quality = 0;
    if (type == 3u) {
        profile.units_per_frame = 1u;
    } else if (type < 3u && api->memory_read(base + PRECAP_AP_RAW_TYPE, raw, sizeof(raw)) == PILOT_STATUS_OK) {
        const uint32_t raw_type = rd_u32_le(raw, 0u);
        quality = raw_type <= 6u ? raw_type + 1u : 0u;
        if (raw_type == 5u) {
            profile.units_per_frame = 2u;
            if (drive == 1)
                profile.fps_milli = 11100u;
        } else if (drive == 1 && raw_type > 0u && raw_type < 5u) {
            profile.fps_milli = 6680u;
        }
    }
    if (drive == 1 || drive == 2) {
        profile.cadence_key = ((unsigned)drive * 5u + type) * 8u + quality;
        if (g_precap_fps[profile.cadence_key])
            profile.fps_milli = g_precap_fps[profile.cadence_key];
    }
    return profile;
}

static struct precap_capacity precap_read_capacity(const PilotApi *api, uintptr_t base)
{
    uint8_t units[4];
    if (!api || !api->cp_mem || !api->cp_mem->read ||
        api->cp_mem->read(CP_VA_RAW_POOL_FULL + 0x24u, units, sizeof(units)) != PILOT_STATUS_OK)
        return (struct precap_capacity){0};
    return precap_capacity_profile(api, base, rd_u32_le(units, 0u), precap_selected_drive(api));
}

static unsigned precap_capacity_frames(struct precap_capacity p, int32_t headroom,
                                       unsigned *reserved_out)
{
    const unsigned reserve = kHeadroomSlots[headroom];
    if (!p.pool_units || !p.units_per_frame || reserve < p.units_per_frame)
        return 0;
    /* Account for the next frame as well as an asynchronous reclaim. */
    const unsigned minimum = 2u * p.units_per_frame;
    const unsigned effective = reserve < minimum ? minimum : reserve;
    *reserved_out = effective;
    if (p.pool_units <= effective)
        return 0;
    const unsigned frames = (p.pool_units - effective) / p.units_per_frame;
    return frames < 32u ? frames : 32u;
}

static unsigned precap_capacity_time_ceiling(struct precap_capacity p, unsigned frames)
{
    unsigned idx = 0;
    /* Keep the first preset that can use the entire frame budget, clipped
     * by the CP frame cap. Longer presets add no usable frames. */
    while (idx + 1u < PRE_TIME_COUNT &&
           (kPreTimeTicks10ms[idx] * p.fps_milli + 99999u) / 100000u < frames)
        ++idx;
    return idx;
}

static uint32_t precap_capacity_ranges(struct precap_capacity p, int32_t headroom)
{
    unsigned reserve;
    const unsigned frames = precap_capacity_frames(p, headroom, &reserve);
    if (!frames)
        return 0;
    uint32_t mask = (1u << (precap_capacity_time_ceiling(p, frames) + 1u)) - 1u;
    if (frames >= 5u)
        mask |= 1u << PRE_TIME_COUNT;
    if (frames >= 10u)
        mask |= 1u << (PRE_TIME_COUNT + 1);
    return mask;
}

static uint32_t precap_capacity_reserves(struct precap_capacity p)
{
    uint32_t mask = 0;
    for (int32_t menu = 0; menu < HEADROOM_COUNT; ++menu) {
        unsigned reserve;
        if (precap_capacity_frames(p, headroom_cfg_idx_from_menu(menu), &reserve))
            mask |= 1u << menu;
    }
    return mask;
}

static uint32_t precap_capacity_normalize(struct precap_capacity p, struct stage4_config *cfg)
{
    uint32_t masks = precap_capacity_reserves(p);
    if (!masks)
        return 0;
    if (!(masks & (1u << headroom_menu_idx_from_cfg(cfg->headroom_idx)))) {
        /* Prefer the smallest available reserve that can still hold a frame. */
        int32_t menu = HEADROOM_COUNT - 1;
        while (!(masks & (1u << menu)))
            --menu;
        cfg->headroom_idx = headroom_cfg_idx_from_menu(menu);
    }

    unsigned reserve = 0;
    const unsigned frames = precap_capacity_frames(p, cfg->headroom_idx, &reserve);
    const uint32_t ranges = precap_capacity_ranges(p, cfg->headroom_idx);
    if (!(ranges & (1u << range_idx_from_cfg(cfg))))
        apply_range_idx_to_cfg((int32_t)precap_capacity_time_ceiling(p, frames), cfg);
    return ((uint32_t)frames << 16u) | reserve;
}

static void precap_commit_capacity_locked(const PilotApi *api, const struct stage4_config *cfg)
{
    if (g_cfg.pre_time_idx != cfg->pre_time_idx || g_cfg.limit_mode_idx != cfg->limit_mode_idx ||
        g_cfg.headroom_idx != cfg->headroom_idx) {
        g_cfg.pre_time_idx = cfg->pre_time_idx;
        g_cfg.limit_mode_idx = cfg->limit_mode_idx;
        g_cfg.headroom_idx = cfg->headroom_idx;
        (void)cfg_save_locked(api, &g_cfg);
    }
    g_menu_options[1].value = range_idx_from_cfg(&g_cfg);
    g_menu_options[3].value = headroom_menu_idx_from_cfg(g_cfg.headroom_idx);
}
