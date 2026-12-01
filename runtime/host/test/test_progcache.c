// glhooks.c's UA_GL_PROGCACHE against fake_progcache_gl.c (as libGLESv2.so.2). Run by pointer_test.sh:
// test_progcache <scenario> <cache dir> (each scenario in a fresh folder)
//   hit      programs linked once are loaded from the cache the second time: the same executable, no link
//   order    the shaders attached in another order: still a hit
//   attribs  other attribute bindings, another source: a link each (never a wrong binary)
//   refused  another driver build: the cached binary is refused, the program linked from source, the file renewed
//   tf       transform-feedback varyings or a program parameter: never cached
//   damaged, short, old  the cached file with one byte of its binary flipped, cut one byte short, or in the first format
//            (no checksum): never given to the driver; linked from source, the file renewed, a hit after that
//   cap      the folder already at UA_GL_PROGCACHE_MB (1 MB of another file): nothing stored, every program linked
//   queuefull UA_GL_PROGCACHE_QUEUE smaller than a store: the store dropped (never waited for), the next link from source
//   tmpleft  a half-written store of an earlier run (<key>.<pid>.tmp) is deleted when the cache starts
//   off      UA_GL_PROGCACHE unset, or UA_SHADER_DUMP set: glLinkProgram not wrapped (UA_HITCH_CAUSES=0); with the
//            hitch causes (the default) wrapped only to be counted: one link, counted once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include "../glhooks.h"
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
unsigned glCreateShader(unsigned), glCreateProgram(void);
void glCompileShader(unsigned);
uint64_t fake_exe(unsigned), fake_exe_of(unsigned);
extern int fake_links, fake_binary_loads, fake_build;
// (glrec.c's notes, which glhooks.c's UA_GL_PROGLOG calls)
void glrec_note_program_binary(unsigned p, const void *b, long l) { (void)p; (void)b; (void)l; }
void glrec_note_get_program_binary(unsigned p, long l, const void *b) { (void)p; (void)b; (void)l; }

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
static const so_shim *g_t;
static void *fn(const char *name) { for (const so_shim *s = g_t; s && s->name; s++) if (!strcmp(s->name, name)) return s->fn; return NULL; }
#define CALL(name, type) ((type)fn(name))

// a program of the vertex and fragment source, the attribute named in bind (NULL: none) at 0; vs first or not
static unsigned make(const char *vs, const char *fs, const char *bind, int vs_first)
{
    void (*src)(unsigned, int, const char *const *, const int *) = CALL("glShaderSource", void (*)(unsigned, int, const char *const *, const int *));
    void (*att)(unsigned, unsigned) = CALL("glAttachShader", void (*)(unsigned, unsigned));
    void (*bnd)(unsigned, unsigned, const char *) = CALL("glBindAttribLocation", void (*)(unsigned, unsigned, const char *));
    void (*link)(unsigned) = CALL("glLinkProgram", void (*)(unsigned));
    unsigned v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    src(v, 1, &vs, NULL); src(f, 1, &fs, NULL); glCompileShader(v); glCompileShader(f);
    if (vs_first) { att(p, v); att(p, f); } else { att(p, f); att(p, v); }
    if (bind) bnd(p, 0, bind);
    link(p);
    glhooks_progcache_flush(5000);              // (the store is written by the writer thread: on the card before the next link)
    return p;
}

int main(int argc, char **argv)
{
    const char *sc = argc > 1 ? argv[1] : "hit";
    glhooks_set_cache_dir(argc > 2 ? argv[2] : "/tmp/pc");
    if (strcmp(sc, "off")) setenv("UA_GL_PROGCACHE", "1", 1);
    else setenv("UA_HITCH_CAUSES", "0", 1);
    g_t = glhooks_table();
    const char *VS = "void main(){gl_Position=vec4(0.0);}", *FS = "void main(){}", *FS2 = "void main(){ /*2*/ }";
    if (!strcmp(sc, "off")) {
        CHECK(!fn("glLinkProgram"));
        setenv("UA_GL_PROGCACHE", "1", 1); setenv("UA_SHADER_DUMP", argc > 2 ? argv[2] : "/tmp/pcd", 1);
        g_t = glhooks_table();
        CHECK(!fn("glLinkProgram"));
        unsetenv("UA_HITCH_CAUSES"); unsetenv("UA_GL_PROGCACHE"); unsetenv("UA_SHADER_DUMP");
        g_t = glhooks_table();
        void (*link)(unsigned) = CALL("glLinkProgram", void (*)(unsigned));
        unsigned long n0 = 0, n1 = 0; double ms0, ms1;
        glhooks_prog_stats(&n0, &ms0);
        CHECK(link != NULL && fn("glProgramBinary") && fn("glCompileShader") && !fn("glAttachShader"));
        if (link) link(glCreateProgram());
        glhooks_prog_stats(&n1, &ms1);
        CHECK(fake_links == 1 && n1 == n0 + 1 && ms1 >= ms0);
    } else if (!strcmp(sc, "hit") || !strcmp(sc, "order")) {
        unsigned a = make(VS, FS, "in_POSITION0", 1), b = make(VS, FS2, NULL, 1);
        CHECK(fake_links == 2 && fake_exe(a) && fake_exe(b) && fake_exe(a) != fake_exe(b));
        int order = !strcmp(sc, "order");
        unsigned a2 = make(VS, FS, "in_POSITION0", !order), b2 = make(VS, FS2, NULL, !order);
        CHECK(fake_links == 2 && fake_binary_loads == 2);           // no link: both from the cache
        CHECK(fake_exe(a2) == fake_exe(a) && fake_exe(b2) == fake_exe(b));
        CHECK(fake_exe(a2) == fake_exe_of(a2) && fake_exe(b2) == fake_exe_of(b2));   // what a link would have made
    } else if (!strcmp(sc, "attribs")) {
        unsigned a = make(VS, FS, "in_POSITION0", 1);
        unsigned b = make(VS, FS, "in_NORMAL0", 1), c = make(VS, FS2, "in_POSITION0", 1);
        CHECK(fake_links == 3 && fake_binary_loads == 0);
        CHECK(fake_exe(b) == fake_exe_of(b) && fake_exe(c) == fake_exe_of(c) && fake_exe(a) != fake_exe(b));
    } else if (!strcmp(sc, "refused")) {
        make(VS, FS, NULL, 1);
        fake_build = 8;                                             // a driver update between launches
        unsigned b = make(VS, FS, NULL, 1);
        CHECK(fake_links == 2 && fake_exe(b) == fake_exe_of(b));
        unsigned c = make(VS, FS, NULL, 1);                         // the renewed file: this build's
        CHECK(fake_links == 2 && fake_exe(c) == fake_exe(b));
    } else if (!strcmp(sc, "tf")) {
        void (*tf)(unsigned, int, const char *const *, unsigned) = CALL("glTransformFeedbackVaryings", void (*)(unsigned, int, const char *const *, unsigned));
        void (*pp)(unsigned, unsigned, int) = CALL("glProgramParameteri", void (*)(unsigned, unsigned, int));
        void (*src)(unsigned, int, const char *const *, const int *) = CALL("glShaderSource", void (*)(unsigned, int, const char *const *, const int *));
        void (*att)(unsigned, unsigned) = CALL("glAttachShader", void (*)(unsigned, unsigned));
        void (*link)(unsigned) = CALL("glLinkProgram", void (*)(unsigned));
        for (int round = 0; round < 2; round++)
            for (int kind = 0; kind < 2; kind++) {
                unsigned v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
                src(v, 1, &VS, NULL); src(f, 1, &FS, NULL); att(p, v); att(p, f);
                const char *out = "o";
                if (kind == 0) tf(p, 1, &out, 0x8C8C); else pp(p, 0x8258 /* GL_PROGRAM_SEPARABLE */, 1);
                link(p);
            }
        CHECK(fake_links == 4 && fake_binary_loads == 0);
    } else if (!strcmp(sc, "damaged") || !strcmp(sc, "short") || !strcmp(sc, "old")) {
        const char *dir = argc > 2 ? argv[2] : "/tmp/pc";
        char path[600] = "";
        make(VS, FS, NULL, 1);
        char d2[560]; snprintf(d2, sizeof d2, "%s/ua_progcache", dir);
        DIR *dp = opendir(d2); struct dirent *de;
        while (dp && (de = readdir(dp))) if (de->d_name[0] != '.') snprintf(path, sizeof path, "%s/%s", d2, de->d_name);
        if (dp) closedir(dp);
        CHECK(path[0] && fake_links == 1);
        FILE *f = fopen(path, "r+b");
        CHECK(f != NULL);
        if (f) {
            fseek(f, 0, SEEK_END); long size = ftell(f);
            if (!strcmp(sc, "damaged")) { fseek(f, size - 1, SEEK_SET); int c = fgetc(f); fseek(f, size - 1, SEEK_SET); fputc(c ^ 0x40, f); fclose(f); }
            else if (!strcmp(sc, "short")) { fclose(f); CHECK(truncate(path, size - 1) == 0); }
            else { uint32_t old[3] = { 0x43504155u, 0x8f61, 8 }; uint64_t exe = 0; fseek(f, 0, SEEK_SET); fwrite(old, 4, 3, f); fwrite(&exe, 8, 1, f); fclose(f); CHECK(truncate(path, 20) == 0); }
        }
        unsigned b = make(VS, FS, NULL, 1);
        CHECK(fake_links == 2 && fake_binary_loads == 0 && fake_exe(b) == fake_exe_of(b));   // never given to the driver
        unsigned c = make(VS, FS, NULL, 1);
        CHECK(fake_links == 2 && fake_binary_loads == 1 && fake_exe(c) == fake_exe(b));     // the renewed file
    } else if (!strcmp(sc, "cap")) {
        const char *dir = argc > 2 ? argv[2] : "/tmp/pc";
        char d2[560], big[600]; snprintf(d2, sizeof d2, "%s/ua_progcache", dir); snprintf(big, sizeof big, "%s/filler", d2);
        mkdir(d2, 0755);
        FILE *f = fopen(big, "wb"); CHECK(f != NULL);
        if (f) { static char z[1 << 20]; fwrite(z, 1, sizeof z, f); fclose(f); }
        setenv("UA_GL_PROGCACHE_MB", "1", 1);
        make(VS, FS, NULL, 1); make(VS, FS, NULL, 1);
        CHECK(fake_links == 2 && fake_binary_loads == 0);
        int n = 0; DIR *dp = opendir(d2); struct dirent *de;
        while (dp && (de = readdir(dp))) if (de->d_name[0] != '.') n++;
        if (dp) closedir(dp);
        CHECK(n == 1);                                              // the filler alone
    } else if (!strcmp(sc, "tmpleft")) {
        const char *dir = argc > 2 ? argv[2] : "/tmp/pc";
        char d2[560], t[600]; snprintf(d2, sizeof d2, "%s/ua_progcache", dir); snprintf(t, sizeof t, "%s/0123456789abcdef.1.tmp", d2);
        mkdir(d2, 0755);
        FILE *f = fopen(t, "wb"); if (f) { fputs("half", f); fclose(f); }
        g_t = glhooks_table();                                      // (the cache started again: its lister runs)
        for (int i = 0; i < 200 && access(t, F_OK) == 0; i++) usleep(10000);
        CHECK(access(t, F_OK) != 0);
    } else if (!strcmp(sc, "queuefull")) {
        setenv("UA_GL_PROGCACHE_QUEUE", "1", 1);
        make(VS, FS, NULL, 1); make(VS, FS, NULL, 1);
        CHECK(fake_links == 2 && fake_binary_loads == 0);
    } else { printf("unknown scenario %s\n", sc); return 2; }
    printf("%s %s (links %d, binary loads %d)\n", failures ? "FAIL" : "PASS", sc, fake_links, fake_binary_loads);
    return failures != 0;
}
