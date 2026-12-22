// What the wake word started, on top of whatever screen is shown (LVGL's top layer): Listening, Thinking, the answer, or
// why there is none. It never changes the app in front. Call voice_ui_start with the display lock held.
#pragma once
void voice_ui_start(void);
