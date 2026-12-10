#include "io.h"
#include <unistd.h>
#include <errno.h>

int write_all(int fd, const void *buf, size_t n){
    const char *ptr = (const char *)buf;
    size_t feito = 0;

    while (feito < n) {
        ssize_t r = write(fd, ptr + feito, n - feito);

        if (r == -1){
            if (errno == EINTR)
                continue;        // interrompido por um sinal: tenta outra vez
            return -1;
        }
        feito += (size_t)r;
    }
    return 0;
}

int read_all(int fd, void *buf, size_t n){
    char *ptr = (char *)buf;
    size_t feito = 0;

    while (feito < n){
        ssize_t r = read(fd, ptr + feito, n - feito);

        if (r == -1){
            if (errno == EINTR){
                continue;
            }
            return -1;
        }

        if (r == 0){
            return 1;   // EOF: o outro lado fechou o pipe
        }

        feito += (size_t)r;
    }
    return 0;
}