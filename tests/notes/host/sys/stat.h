#ifndef NOTES_HOST_SYS_STAT_H
#define NOTES_HOST_SYS_STAT_H
struct stat { long st_size; int st_mode; };
#define S_ISDIR(m) ((m) != 0)
#define S_ISREG(m) ((m) == 0)
int stat(const char *path, struct stat *out);
int fstat(int fd, struct stat *out);
int mkdir(const char *path, int mode);
#endif
