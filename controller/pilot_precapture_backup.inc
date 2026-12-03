/* Patches live CP instructions only. The small code slot stays resident until
 * CP reloads so a copy already executing can return after its call is reset. */
static int configure_backup_guard(const PilotApi *api, int enable)
{
    static const struct {
        uint64_t address;
        uint32_t stock;
        uint32_t patch;
    } sites[] = {
        { CP_BACKUP_RAM_SITE, CP_BACKUP_RAM_STOCK, CP_BACKUP_RAM_PATCH },
        { CP_BACKUP_NOTIFY_SITE, CP_BACKUP_NOTIFY_STOCK, CP_BACKUP_NOTIFY_PATCH },
    };
    const PilotCpMemApi *cp = api ? api->cp_mem : NULL;
    if (!cp || !cp->read || !cp->patch)
        return 0;

    unsigned patched = 0u;
    for (size_t i = 0; i < sizeof(sites) / sizeof(sites[0]); ++i) {
        uint8_t buf[4];
        if (cp->read(sites[i].address, buf, sizeof(buf)) != PILOT_STATUS_OK)
            return 0;
        const uint32_t word = rd_u32_le(buf, 0);
        if (word == sites[i].patch)
            patched |= 1u << i;
        else if (word != sites[i].stock)
            return 0;
    }

    if (enable) {
        uint8_t code[CP_BACKUP_GUARD_SIZE];
        if (cp->read(CP_BACKUP_GUARD_BASE, code, sizeof(code)) != PILOT_STATUS_OK)
            return 0;
        if (memcmp(code, CP_BACKUP_GUARD_BLOB, sizeof(code)) != 0) {
            if (patched || memcmp(code, CP_BACKUP_GUARD_STOCK, sizeof(code)) != 0 ||
                cp->patch(CP_BACKUP_GUARD_BASE, CP_BACKUP_GUARD_STOCK,
                          CP_BACKUP_GUARD_BLOB, sizeof(code)) != PILOT_STATUS_OK ||
                cp->read(CP_BACKUP_GUARD_BASE, code, sizeof(code)) != PILOT_STATUS_OK ||
                memcmp(code, CP_BACKUP_GUARD_BLOB, sizeof(code)) != 0)
                return 0;
        }
    }

    for (size_t i = 0; i < sizeof(sites) / sizeof(sites[0]); ++i) {
        const int installed = (patched & (1u << i)) != 0;
        if (installed == enable)
            continue;
        uint8_t before[4], wanted[4], verify[4];
        wr_u32_le(before, 0, enable ? sites[i].stock : sites[i].patch);
        wr_u32_le(wanted, 0, enable ? sites[i].patch : sites[i].stock);
        if (cp->patch(sites[i].address, before, wanted, sizeof(wanted)) != PILOT_STATUS_OK ||
            cp->read(sites[i].address, verify, sizeof(verify)) != PILOT_STATUS_OK ||
            memcmp(wanted, verify, sizeof(wanted)) != 0)
            return 0;
    }
    return 1;
}
