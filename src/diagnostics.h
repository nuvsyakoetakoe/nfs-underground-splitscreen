#pragma once

/* One bounded log shared by the loader and both game layouts. */
void split_log(const char *format, ...);
void split_log_executable(void);
