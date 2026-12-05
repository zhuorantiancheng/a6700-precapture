/* Host regression for masked native picker selection and dependent row text. */
#include "pilot_menu_ui.c"
#include <assert.h>

static uint32_t reserve_choices = 3u;

static uint32_t choice_mask(size_t row)
{
    return row == 1u ? reserve_choices : UINT32_MAX;
}

static void reserve_changed(PilotUiOption *reserve, void *user)
{
    PilotUiOption *range = user;
    if (reserve->value == 1)
        range->value = 0;
}

int main(void)
{
    const char *range_choices[] = { "0.5 sec", "0.8 sec" };
    const char *headroom_choices[] = { "4 slots", "6 slots", "2 slots" };
    PilotUiOption options[] = {
        { .label = "Range", .kind = PILOT_UI_OPT_ENUM, .value = 1,
          .choices = range_choices, .choice_count = 2 },
        { .label = "RAW Reserve", .kind = PILOT_UI_OPT_ENUM, .value = 0,
          .choices = headroom_choices, .choice_count = 3, .on_change = reserve_changed },
    };
    options[1].user = &options[0];
    g_mod_count = 1;
    strcpy(g_mod_names[0], "precap-test.so");
    assert(pilot_ui_register_options_v1(g_mod_names[0], options, 2u) == PILOT_STATUS_OK);
    assert(pilot_ui_register_choice_mask_v1(g_mod_names[0], choice_mask) == PILOT_STATUS_OK);
    (void)build_module_opt_list_page(NULL);
    assert(strcmp(g_mod_opt_values[0][0], "0.8 sec") == 0);

    g_pilot_2a7_row_idx = 1u;
    g_pilot_2a7_mod_idx = 0u;
    g_pilot_2a7_choice_count = 1u;
    g_2a7_choice_source[0] = 1u;
    reserve_choices = 1u;
    pilot_2a7_apply_selection(0u);
    assert(options[1].value == 0 && strcmp(g_mod_opt_values[0][0], "0.8 sec") == 0);

    reserve_choices = 3u;
    pilot_2a7_apply_selection(0u);
    assert(options[1].value == 1);
    assert(strcmp(g_mod_opt_values[0][0], "0.5 sec") == 0);
    assert(strcmp(g_mod_opt_values[0][1], "6 slots") == 0);
    puts("PASS picker rejects unavailable choices and refreshes the dependent range row");
    return 0;
}
