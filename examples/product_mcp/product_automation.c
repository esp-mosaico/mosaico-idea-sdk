#include "product_automation.h"

static mosaico_board_automation_hook_t capabilities[] = {
    {.key = "desk.open", .label = "门打开"},
    {.key = "desk.lamp", .label = "台灯亮度百分比", .max_value = 100},
};

bool product_automation_init(bool (*queue_lamp)(uint16_t, void *), void *context)
{
    if (!queue_lamp || capabilities[1].apply) return false;
    capabilities[1].apply = queue_lamp;
    capabilities[1].context = context;
    return mosaico_board_automation_bind(capabilities, sizeof capabilities / sizeof *capabilities);
}

bool product_door_opened(void)
{
    return mosaico_board_automation_signal("desk.open");
}
