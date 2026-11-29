#ifndef SYSTEM_SHELL_CONTROL_H
#define SYSTEM_SHELL_CONTROL_H

/* Parent-shell actions reported by external commands over captured stdout. */
#define SHELL_CONTROL_PREFIX "\x1e"
#define SHELL_CONTROL_CWD_PREFIX SHELL_CONTROL_PREFIX "CD:"
#define SHELL_CONTROL_EXIT_LINE SHELL_CONTROL_PREFIX "EXIT\n"

#endif
