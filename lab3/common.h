#ifndef COMMON_H
#define COMMON_H

#include <semaphore.h>

#define SHM_SIZE 4096
#define LINE_MAX 2048

typedef struct {
    char line[LINE_MAX];
    int  sum;
    int  done;
} shared_t;

#endif