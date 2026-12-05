/* The CP hook uses the existing reserved tail and a separate bounded RAM
 * journal. Never wait for or write to the SD card on the CP capture thread. */
#define FIRST_TRACE_CONTROL  ((uint64_t)CP_HOOKS_STATE_BASE + 0x158u)
#define FIRST_TRACE_RECORDS  0x01ABF400ull
#define FIRST_TRACE_CAPACITY 64u
#define FIRST_TRACE_STRIDE   16u

struct first_trace {
    uint32_t session;
    unsigned next;
    int reported_read_error;
};

static const char *const kFirstTracePhase[] = {
    [1] = "shutter_dispatch", [2] = "start_allowed", [3] = "start_blocked",
    [4] = "frame_kind_input", [5] = "stage4_enter", [6] = "stage4_reject",
    [7] = "stage4_manager", [8] = "vdf_enter", [9] = "vdf_return",
    [10] = "stage4_stock", [11] = "stage6_claim",
    [16] = "lv_read_enter", [17] = "lv_read_return",
    [18] = "wait_4000_enter", [19] = "wait_4000_return",
    [20] = "wait_8000_enter", [21] = "wait_8000_return",
    [22] = "enqueue_submit_enter", [23] = "enqueue_submit_return",
};

static void first_trace_emit(const PilotApi *api, const uint8_t record[FIRST_TRACE_STRIDE])
{
    const uint32_t seq = rd_u32_le(record, 0u);
    const uint32_t info = rd_u32_le(record, 4u);
    const uint32_t phase = info & 0x7fu;
    const uint32_t fid = rd_u32_le(record, 8u);
    const uint32_t detail = rd_u32_le(record, 12u);
    const char *name = phase < sizeof(kFirstTracePhase) / sizeof(kFirstTracePhase[0])
        && kFirstTracePhase[phase] ? kFirstTracePhase[phase] : "unknown";
    char line[240];
    if (phase == 1u) {
        snprintf(line, sizeof(line),
                 "[CP_FIRST] session=%u seq=%u read_ms=%llu phase=%s key=%u pressed=%u f1=0x%02x",
                 (unsigned)(seq >> 16), (unsigned)(seq & 0xffffu), collect_monotonic_ms(),
                 name, (unsigned)(detail >> 16), (unsigned)((detail >> 8) & 0xffu),
                 (unsigned)(detail & 0xffu));
    } else {
        snprintf(line, sizeof(line),
                 "[CP_FIRST] session=%u seq=%u read_ms=%llu phase=%s fid=%u mode=%d kind=%d value=0x%08x",
                 (unsigned)(seq >> 16), (unsigned)(seq & 0xffffu), collect_monotonic_ms(),
                 name, (unsigned)fid,
                 (phase < 4u || (info & 0x80u)) ? -1 : (int)((info >> 8) & 0xffu),
                 (phase < 4u || (info & 0x80u)) ? -1 : (int)((info >> 16) & 0xffu),
                 (unsigned)detail);
    }
    trace_emit(api, line);
}

static void first_trace_poll(const PilotApi *api, struct first_trace *trace, int ending)
{
    const PilotCpMemApi *cp = api->cp_mem;
    if (!cp || !cp->read)
        return;

    uint8_t header[4];
    uint8_t records[FIRST_TRACE_STRIDE * FIRST_TRACE_CAPACITY];
    unsigned read_count = 0;
    unsigned count = 0;
    int started = 0;
    int failed = 0;
    pthread_mutex_lock(&g_cp_lock);
    pthread_mutex_lock(&g_state_lock);
    const int owned = g_hooks_installed && g_precap_armed && !g_safety_locked && !g_safe_stop;
    pthread_mutex_unlock(&g_state_lock);
    if (!owned && !trace->session)
        goto done;

    if (cp->read(FIRST_TRACE_CONTROL, header, sizeof(header)) != PILOT_STATUS_OK) {
        failed = 1;
        goto done;
    }
    const uint32_t control = rd_u32_le(header, 0u);
    const uint32_t session = control & 0xffff0000u;
    if (owned && session && session != trace->session) {
        trace->session = session;
        trace->next = 0;
        started = 1;
    }
    if (!trace->session || (session && session != trace->session))
        goto done;
    /* OFF can clear the control word after an idle drain. Already committed
     * entries are still in the journal and can be discovered by their tag. */
    count = session ? (control & 0xffffu) : FIRST_TRACE_CAPACITY;
    if (count > FIRST_TRACE_CAPACITY || count < trace->next) {
        failed = 1;
        goto done;
    }
    read_count = count - trace->next;
    if (read_count && cp->read(FIRST_TRACE_RECORDS + trace->next * FIRST_TRACE_STRIDE,
                               records, read_count * FIRST_TRACE_STRIDE) != PILOT_STATUS_OK) {
        read_count = 0;
        failed = 1;
    }

done:
    pthread_mutex_unlock(&g_cp_lock);
    if (started) {
        char line[116];
        snprintf(line, sizeof(line), "[CP_FIRST_READY] session=%u mono_ms=%llu capacity=%u",
                 (unsigned)(trace->session >> 16), collect_monotonic_ms(), FIRST_TRACE_CAPACITY);
        trace_emit(api, line);
        log_event("INFO", "CP_FIRST_READY", line);
    }
    for (unsigned i = 0; i < read_count; ++i) {
        const uint8_t *record = &records[i * FIRST_TRACE_STRIDE];
        /* A second CP core may have reserved a slot and not committed yet. */
        if (rd_u32_le(record, 0u) != (trace->session | (trace->next + 1u)))
            break;
        first_trace_emit(api, record);
        ++trace->next;
        if (trace->next == FIRST_TRACE_CAPACITY)
            trace_emit(api, "[CP_FIRST_FULL] First 64 records saved; regular state sampling continues.");
    }
    if (failed && !trace->reported_read_error) {
        trace->reported_read_error = 1;
        log_event("WARN", "CP_FIRST_IO", "first-frame journal access failed; regular sampling continues");
    }
    if (ending && count && (rd_u32_le(header, 0u) & 0xffff0000u) == trace->session &&
        trace->next < count)
        trace_emit(api, "[CP_FIRST_PARTIAL] Some reserved records did not commit before the final poll.");
}
