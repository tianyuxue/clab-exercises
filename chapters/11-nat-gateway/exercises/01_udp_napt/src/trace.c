#include "trace.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define TRACE_LINE_MAX 2048

static FILE *trace_fp;
static unsigned int trace_seq;
static char trace_line[TRACE_LINE_MAX];
static size_t trace_off;

static long long now_us(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void append(const char *text)
{
    size_t n;

    if (trace_fp == NULL || trace_off >= TRACE_LINE_MAX - 1)
        return;
    n = strlen(text);
    if (n > TRACE_LINE_MAX - 1 - trace_off)
        n = TRACE_LINE_MAX - 1 - trace_off;
    memcpy(trace_line + trace_off, text, n);
    trace_off += n;
    trace_line[trace_off] = '\0';
}

static void append_escaped(const char *value)
{
    const unsigned char *p = (const unsigned char *)value;

    append("\"");
    for (; *p != '\0'; p++) {
        char buf[8];

        if (*p == '"' || *p == '\\') {
            buf[0] = '\\';
            buf[1] = (char)*p;
            buf[2] = '\0';
            append(buf);
        } else if (*p < 0x20) {
            snprintf(buf, sizeof(buf), "\\u%04x", *p);
            append(buf);
        } else {
            buf[0] = (char)*p;
            buf[1] = '\0';
            append(buf);
        }
    }
    append("\"");
}

static void append_key(const char *key)
{
    append(",\"");
    append(key);
    append("\":");
}

void trace_open(const char *path)
{
    if (path == NULL)
        return;
    trace_fp = fopen(path, "w");
    if (trace_fp == NULL) {
        perror("nat-gateway: trace");
        return;
    }
    trace_seq = 0;
    trace_off = 0;
}

void trace_close(void)
{
    if (trace_fp != NULL) {
        fflush(trace_fp);
        fclose(trace_fp);
        trace_fp = NULL;
    }
}

bool trace_enabled(void)
{
    return trace_fp != NULL;
}

void trace_event(const char *ev, const char *code)
{
    char buf[64];

    if (trace_fp == NULL)
        return;

    trace_seq++;
    trace_off = 0;
    trace_line[0] = '\0';
    snprintf(buf, sizeof(buf), "{\"seq\":%u,\"t_us\":%lld,\"ev\":",
             trace_seq, now_us());
    append(buf);
    append_escaped(ev);
    append(",\"code\":");
    append_escaped(code);
}

void trace_field_str(const char *key, const char *value)
{
    if (trace_fp == NULL)
        return;
    append_key(key);
    append_escaped(value);
}

void trace_field_int(const char *key, long long value)
{
    char buf[32];

    if (trace_fp == NULL)
        return;
    append_key(key);
    snprintf(buf, sizeof(buf), "%lld", value);
    append(buf);
}

void trace_field_bool(const char *key, bool value)
{
    if (trace_fp == NULL)
        return;
    append_key(key);
    append(value ? "true" : "false");
}

void trace_commit(void)
{
    if (trace_fp == NULL)
        return;
    append("}\n");
    fputs(trace_line, trace_fp);
    fflush(trace_fp);
    trace_off = 0;
    trace_line[0] = '\0';
}
