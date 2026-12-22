#include "app.h"

const app_t *const APPS[] = {&dashboard_app, &ha_app, &photos_app, &settings_app};
const int APP_COUNT = sizeof(APPS) / sizeof(APPS[0]);

const app_t *app_get(ui_app_t id) {
    for (int i = 0; i < APP_COUNT; i++) if (APPS[i]->id == id) return APPS[i];
    return NULL;
}
