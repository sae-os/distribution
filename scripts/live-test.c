// SPDX-License-Identifier: AGPL-3.0-only
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// Checksum of the file that make squashfs-test generates from a fixed seed.
#define LARGE_SUM 0x506a1260e932f89cUL

// Read all 33 MiB. A small machine must evict cached pages to finish.
static int verify_large(void) {
    static unsigned char buffer[65536];
    FILE *file = fopen("/usr/large", "rb");
    unsigned long sum = 5381;
    size_t count;
    if (!file)
        return 1;
    while ((count = fread(buffer, 1, sizeof buffer, file)) > 0)
        for (size_t i = 0; i < count; ++i)
            sum = sum * 33 + buffer[i];
    fclose(file);
    return sum != LARGE_SUM;
}

int main(int argc, char **argv) {
    // The second pass finds a mix of cached and evicted pages.
    if (argc == 2 && !strcmp(argv[1], "child"))
        return verify_large() || verify_large();

    // Two fresh process images fault in the same executable and loader.
    pid_t readers[2];
    for (int i = 0; i < 2; ++i) {
        readers[i] = fork();
        if (readers[i] < 0)
            return 2;
        if (!readers[i]) {
            char *args[] = {"/bin/live-hello", "child", NULL};
            char *env[] = {NULL};
            execve(args[0], args, env);
            _exit(3);
        }
    }
    for (int i = 0; i < 2; ++i) {
        int status = -1;
        if (waitpid(readers[i], &status, 0) != readers[i] || status != 0)
            return 4;
    }
    puts("live: dynamic executable and libc loaded from SquashFS");
    return 0;
}
