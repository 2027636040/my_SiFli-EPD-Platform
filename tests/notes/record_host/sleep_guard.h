#ifndef NOTES_RECORD_HOST_SLEEP_GUARD_H
#define NOTES_RECORD_HOST_SLEEP_GUARD_H
#include <stdbool.h>
typedef struct { const char *id; bool held; } sleep_guard_owner_t;
bool sleep_guard_acquire(sleep_guard_owner_t *owner);
void sleep_guard_release(sleep_guard_owner_t *owner);
#endif
