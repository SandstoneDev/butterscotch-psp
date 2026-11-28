#include "log.h"

#include <stdio.h>

FILE* demo_log_file;

void platformLog(logType type, const char* format, va_list args) {
    FILE* output = demo_log_file ? demo_log_file : stderr;
    if (type == LOG_TYPE_WARNING) fputs("warning: ", output);
    if (type == LOG_TYPE_ERROR) fputs("error: ", output);
    vfprintf(output, format, args);
}
