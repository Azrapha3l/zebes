#pragma once

#include <cstddef>

namespace mpt::ui {

void opt_begin(const char* id, float scale);
void opt_section(const char* title);
bool opt_toggle(const char* label, bool* v, bool def, const char* desc);
bool opt_choice(const char* label, int* v, const char* const* names, int n, int def,
                const char* desc, bool wrap = true);
bool opt_slider(const char* label, float* v, float lo, float hi, float step, float def,
                const char* fmt, const char* desc);
bool opt_button(const char* label, const char* value, const char* desc);
void opt_disable_next();
void opt_end();
void opt_focus_first(bool on);

} // namespace mpt::ui
