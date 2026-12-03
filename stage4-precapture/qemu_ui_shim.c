/* Fake menu module for the QEMU collect smoke.
 *
 * The real pilot_menu_ui.so provides the five pilot_ui_* symbols; the controller
 * resolves them with dlsym(RTLD_DEFAULT). This shim keeps the registered option
 * table so the harness can drive the menu entries (Collect Mode) without a UI. */

#include <stddef.h>
#include <stdint.h>

#include "pilot.h"
#include "pilot_ui.h"

static PilotUiOption *g_options;
static size_t g_option_count;
static int g_busy;

PilotStatus pilot_ui_register_options_v1(const char *module_name,
                                         PilotUiOption *options,
                                         size_t option_count)
{
    (void)module_name;
    g_options = options;
    g_option_count = option_count;
    return PILOT_STATUS_OK;
}

PilotStatus pilot_ui_text_show_v1(const char *text, uint32_t duration_ms)
{
    (void)text;
    (void)duration_ms;
    return PILOT_STATUS_OK;
}

PilotStatus pilot_ui_text_clear_v1(void) { return PILOT_STATUS_OK; }

PilotStatus pilot_ui_show_busy_v1(void)
{
    g_busy = 1;
    return PILOT_STATUS_OK;
}

PilotStatus pilot_ui_hide_busy_v1(void)
{
    g_busy = 0;
    return PILOT_STATUS_OK;
}

/* Harness entry points. */
PilotUiOption *ui_shim_options(size_t *count)
{
    if (count)
        *count = g_option_count;
    return g_options;
}

int ui_shim_busy(void) { return g_busy; }
