#ifndef NOTES_HOST_DIRENT_H
#define NOTES_HOST_DIRENT_H
struct dirent { char d_name[256]; };
typedef struct { unsigned index; char path[512]; struct dirent entry; } DIR;
DIR *opendir(const char *path);
struct dirent *readdir(DIR *dir);
int closedir(DIR *dir);
#endif
