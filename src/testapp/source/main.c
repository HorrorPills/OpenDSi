// OpenDSi test app. Proves a clean handoff from the OpenDSi loader.
#include <nds.h>
#include <fat.h>
#include <stdio.h>
#include <sys/stat.h>

int main(int argc, char **argv)
{
    consoleDemoInit();
    BG_PALETTE_SUB[0] = RGB15(0, 8, 0);
    printf("OpenDSi TESTAPP\nThe loader handoff is good.\n");
    printf("argc=%d\n", argc);
    for (int i = 0; i < argc; i++)
        printf("argv[%d]=%s\n", i, argv[i]);
    bool sd = fatInitDefault();
    printf("SD: %s\n", sd ? "ok" : "fail");
    if (sd) {
        mkdir("/OpenDSi", 0777);
        mkdir("/OpenDSi/logs", 0777);
        FILE *f = fopen("/OpenDSi/logs/TESTAPP.LOG", "a");
        if (f) {
            fprintf(f, "TESTAPP OK dsi_mode=%d argc=%d argv0=%s\n", isDSiMode(), argc,
                    argc > 0 ? argv[0] : "(none)");
            fclose(f);
            printf("TESTAPP.LOG written.\n");
        }
    }
    while (1)
        swiWaitForVBlank();
}
