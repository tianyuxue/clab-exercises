#ifndef TRACE_H
#define TRACE_H

#include <stdbool.h>
#include <stdint.h>

void trace_open(const char *path);
void trace_close(void);
bool trace_enabled(void);

void trace_event(const char *ev, const char *code);
void trace_field_str(const char *key, const char *value);
void trace_field_int(const char *key, long long value);
void trace_field_bool(const char *key, bool value);
void trace_commit(void);

#endif /* TRACE_H */
