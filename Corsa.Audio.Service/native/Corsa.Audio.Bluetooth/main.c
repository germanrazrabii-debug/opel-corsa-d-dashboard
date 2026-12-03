#include <stdio.h>
#include <string.h>
#include "worker_frame.h"

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0) {
        if (worker_frame_self_test()) {
            puts("PASS: worker frame codec");
            return 0;
        }
        fputs("FAIL: worker frame codec\n", stderr);
        return 1;
    }
    puts("Corsa.Audio.Bluetooth worker bootstrap");
    return 0;
}
