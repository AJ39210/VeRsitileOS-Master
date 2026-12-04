#ifndef DOOMGENERIC_VERSITILE_COMPAT_H
#define DOOMGENERIC_VERSITILE_COMPAT_H

int remove(const char *path);
int rename(const char *old_path, const char *new_path);
int sscanf(const char *input, const char *format, ...);
int system(const char *command);
int mkdir(const char *path, unsigned int mode);

#endif
