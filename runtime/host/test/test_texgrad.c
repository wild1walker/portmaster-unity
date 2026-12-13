// gltexgrad.c's rewrite and UA_GL_TEXGRAD in glhooks.c's glShaderSource, against fake_progcache_gl.c (as
// libGLESv2.so.2). Run by pointer_test.sh: test_texgrad <scenario> [dir]
//   rewrite         texgrad_rewrite on sources: what is given gradients, what is left, what is not looked at
//   setting <dir>   UA_GL_TEXGRAD's values; auto follows the services node (a file in dir stands in for it) or a DRM
//                   device driven by pvrsrvkm (dir/drm stands in for /sys/class/drm)
//   hook_on         UA_GL_TEXGRAD=1: a fragment shader's reads reach the driver rewritten, a vertex shader and a
//                   fragment shader without a read as they were; the counts
//   hook_off        UA_GL_TEXGRAD=0: no glShaderSource hook of its own, the sources as they were
//   cache_on <dir>, cache_on_again <dir>, cache_off <dir>, cache_off_again <dir> (in this order, one dir):
//                   Unity's program binary cache emptied when the rule is turned on or off, kept while it stays
//   pc_off <dir>, pc_on <dir> (in this order, one dir): with UA_GL_PROGCACHE, a program linked with the rule off is
//                   not loaded for its rewritten twin (linked anew, from the rewritten source); one without a read is
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../glhooks.h"
#include "../gltexgrad.h"
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
unsigned glCreateShader(unsigned), glCreateProgram(void);
void glCompileShader(unsigned);
const char *fake_source(unsigned);
uint64_t fake_exe(unsigned), fake_exe_of(unsigned);
extern int fake_links, fake_binary_loads;
void glrec_note_program_binary(unsigned p, const void *b, long l) { (void)p; (void)b; (void)l; }
void glrec_note_get_program_binary(unsigned p, long l, const void *b) { (void)p; (void)b; (void)l; }

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
static const so_shim *g_t;
static void *fn(const char *name) { for (const so_shim *s = g_t; s && s->name; s++) if (!strcmp(s->name, name)) return s->fn; return NULL; }

// the rewrite of src is want (NULL: nothing changed), with that many reads rewritten and left
static void expect(const char *src, const char *want, int done, int left)
{
    int d = -1, l = -1;
    char *r = texgrad_rewrite(src, strlen(src), &d, &l);
    int ok = want ? r && !strcmp(r, want) : r == NULL;
    if (!ok || d != done || l != left) {
        failures++;
        printf("FAIL rewrite (done %d left %d, want %d %d):\n%s\n--- got:\n%s\n--- want:\n%s\n", d, l, done, left, src,
               r ? r : "(nothing changed)", want ? want : "(nothing changed)");
    }
    free(r);
}

#define HEAD "#version 300 es\nprecision highp float;\nprecision highp sampler2D;\n"
static const char *VS = "#version 300 es\nuniform sampler2D a;\nin vec2 p;\nout vec2 uv;\nvoid main(){ uv = p; gl_Position = vec4(p, 0.0, texture(a, p).x); }\n";
static const char *FS = HEAD "uniform  sampler2D _MainTex;\nin vec2 vs_TEXCOORD0;\nout vec4 o;\n"
                        "void main(){ o = texture(_MainTex, vs_TEXCOORD0.xy); }\n";
static const char *FS_R = HEAD "uniform  sampler2D _MainTex;\nin vec2 vs_TEXCOORD0;\nout vec4 o;\n"
                          "void main(){ o = textureGrad(_MainTex, vs_TEXCOORD0.xy, dFdx(vs_TEXCOORD0.xy), dFdy(vs_TEXCOORD0.xy)); }\n";
static const char *FS_PLAIN = HEAD "uniform vec4 c;\nout vec4 o;\nvoid main(){ o = c; }\n";

static void rewrite(void)
{
    // Unity's sprite shader (as its shader compiler writes it for GLES 3): both reads
    expect(HEAD "uniform \tfloat _EnableExternalAlpha;\nuniform  sampler2D _MainTex;\nuniform  sampler2D _AlphaTex;\n"
           "in  vec4 vs_COLOR0;\nin  vec2 vs_TEXCOORD0;\nlayout(location = 0) out vec4 SV_Target0;\nvec4 u_xlat10_0;\nvec4 u_xlat1;\n"
           "void main()\n{\n    u_xlat10_0 = texture(_AlphaTex, vs_TEXCOORD0.xy);\n    u_xlat1 = texture(_MainTex, vs_TEXCOORD0.xy);\n"
           "    SV_Target0 = u_xlat1 * vs_COLOR0 + u_xlat10_0.x * _EnableExternalAlpha;\n    return;\n}\n",
           HEAD "uniform \tfloat _EnableExternalAlpha;\nuniform  sampler2D _MainTex;\nuniform  sampler2D _AlphaTex;\n"
           "in  vec4 vs_COLOR0;\nin  vec2 vs_TEXCOORD0;\nlayout(location = 0) out vec4 SV_Target0;\nvec4 u_xlat10_0;\nvec4 u_xlat1;\n"
           "void main()\n{\n    u_xlat10_0 = textureGrad(_AlphaTex, vs_TEXCOORD0.xy, dFdx(vs_TEXCOORD0.xy), dFdy(vs_TEXCOORD0.xy));\n"
           "    u_xlat1 = textureGrad(_MainTex, vs_TEXCOORD0.xy, dFdx(vs_TEXCOORD0.xy), dFdy(vs_TEXCOORD0.xy));\n"
           "    SV_Target0 = u_xlat1 * vs_COLOR0 + u_xlat10_0.x * _EnableExternalAlpha;\n    return;\n}\n", 2, 0);
    // what is left: a bias, a cube sampler, coordinates the shader computes (arithmetic, a constructor, a call); given
    // gradients: an element of a sampler array, a sampler declared after a macro, a swizzle, spaces inside the call
    expect("#version 310 es\nuniform mediump sampler2D a;\nuniform samplerCube c;\nuniform sampler2D t[2];\n"
           "UNITY_LOCATION(3) uniform highp sampler2D b;\nin vec2 uv; in vec3 d;\nout vec4 o;\nvec2 f(vec2 x){return x;}\n"
           "void main(){\n o = texture(a, uv, -0.5) + texture(c, d) + texture(t[1], uv) + texture(b, uv * 2.0 + vec2(1.0))"
           " + texture(b, f(uv)) + texture(b, uv*0.5+uv.yx) + texture ( a ,  uv.yx ) ;\n}\n",
           "#version 310 es\nuniform mediump sampler2D a;\nuniform samplerCube c;\nuniform sampler2D t[2];\n"
           "UNITY_LOCATION(3) uniform highp sampler2D b;\nin vec2 uv; in vec3 d;\nout vec4 o;\nvec2 f(vec2 x){return x;}\n"
           "void main(){\n o = texture(a, uv, -0.5) + texture(c, d) + textureGrad(t[1], uv, dFdx(uv), dFdy(uv))"
           " + texture(b, uv * 2.0 + vec2(1.0)) + texture(b, f(uv)) + texture(b, uv*0.5+uv.yx)"
           " + textureGrad(a, uv.yx, dFdx(uv.yx), dFdy(uv.yx)) ;\n}\n", 2, 5);
    // inputs: with a precision, two components of a wider one (a whole one is not a 2D coordinate), Unity's copy of two
    // vec2 inputs (phase0_Input...); left: its scaled and offset coordinate (_MainTex_ST), a local copy of an input
    expect(HEAD "uniform sampler2D a;\nuniform vec4 _MainTex_ST;\nin highp vec2 vs_TEXCOORD0;\nin  vec2 vs_TEXCOORD1;\n"
           "in mediump vec4 vs_TEXCOORD2;\nout vec4 o;\nvec4 phase0_Input0_1;\nvec2 u_xlat0;\nvec2 u_xlat1;\nvoid main(){\n"
           "    phase0_Input0_1 = vec4(vs_TEXCOORD0, vs_TEXCOORD1);\n    u_xlat0.xy = vs_TEXCOORD0.xy * _MainTex_ST.xy + _MainTex_ST.zw;\n    u_xlat1 = vs_TEXCOORD1;\n"
           "    o = texture(a, phase0_Input0_1.zw) + texture(a, vs_TEXCOORD2.zw) + texture(a, u_xlat0.xy) + texture(a, u_xlat1);\n}\n",
           HEAD "uniform sampler2D a;\nuniform vec4 _MainTex_ST;\nin highp vec2 vs_TEXCOORD0;\nin  vec2 vs_TEXCOORD1;\n"
           "in mediump vec4 vs_TEXCOORD2;\nout vec4 o;\nvec4 phase0_Input0_1;\nvec2 u_xlat0;\nvec2 u_xlat1;\nvoid main(){\n"
           "    phase0_Input0_1 = vec4(vs_TEXCOORD0, vs_TEXCOORD1);\n    u_xlat0.xy = vs_TEXCOORD0.xy * _MainTex_ST.xy + _MainTex_ST.zw;\n    u_xlat1 = vs_TEXCOORD1;\n"
           "    o = textureGrad(a, phase0_Input0_1.zw, dFdx(phase0_Input0_1.zw), dFdy(phase0_Input0_1.zw))"
           " + textureGrad(a, vs_TEXCOORD2.zw, dFdx(vs_TEXCOORD2.zw), dFdy(vs_TEXCOORD2.zw)) + texture(a, u_xlat0.xy) + texture(a, u_xlat1);\n}\n", 2, 2);
    // a dependent read: the inner read given gradients, the outer (a call in its coordinate) left
    expect(HEAD "uniform sampler2D a;\nuniform sampler2D b;\nin vec2 uv;\nout vec4 o;\nvoid main(){ o = texture(a, texture(b, uv).xy); }\n",
           HEAD "uniform sampler2D a;\nuniform sampler2D b;\nin vec2 uv;\nout vec4 o;\n"
           "void main(){ o = texture(a, textureGrad(b, uv, dFdx(uv), dFdy(uv)).xy); }\n", 1, 1);
    // a sampler parameter of a function: its coordinate parameter (`in` or not) is not an input of the shader
    expect(HEAD "uniform sampler2D a;\nin vec2 uv;\nout vec4 o;\nvec4 g(sampler2D s, in vec2 p){ return texture(s, p); }\n"
           "void main(){ o = g(a, uv); }\n", NULL, 0, 1);
    // not looked at: other functions, comments, preprocessor lines, shadow and external samplers
    expect("#version 300 es\n#extension GL_OES_EGL_image_external_essl3 : require\nprecision highp float;\n"
           "uniform sampler2D a;\nuniform highp sampler2DShadow s;\nuniform samplerExternalOES e;\nin vec2 uv;\nout vec4 o;\n"
           "#define READ texture(a, uv)\nvec4 my_texture(sampler2D x, vec2 p){ return textureLod(x, p, 0.0); }\n"
           "void main(){ // texture(a, uv)\n /* texture(a, uv) */ o = my_texture(a, uv) + textureProj(a, vec3(uv, 1.0))"
           " + texture(s, vec3(uv, 0.5)) + texture(e, uv); }\n", NULL, 0, 2);
    // GLSL ES 1.00 (texture2D) and a source without a version line: not looked at
    expect("#version 100\nprecision mediump float;\nuniform sampler2D a;\nvarying vec2 uv;\nvoid main(){ gl_FragColor = texture2D(a, uv); }\n", NULL, 0, 0);
    expect("uniform sampler2D a;\nvarying vec2 uv;\nvoid main(){ gl_FragColor = texture2D(a, uv); }\n", NULL, 0, 0);
    expect(FS, FS_R, 1, 0);
}

int main(int argc, char **argv)
{
    const char *sc = argc > 1 ? argv[1] : "rewrite", *dir = argc > 2 ? argv[2] : "/tmp/texgrad";
    char path[1200], cache[1100], mark[1100];
    snprintf(cache, sizeof cache, "%s/UnityShaderCache", dir);
    snprintf(mark, sizeof mark, "%s/uatexgrad.on", dir);
    struct stat st;
    if (!strcmp(sc, "rewrite")) rewrite();
    else if (!strcmp(sc, "setting")) {
        // the services node: a file in dir; the DRM class folder: dir/drm, its devices' driver links made below
        char drm[1200], dev[1300], lnk[1400];
        snprintf(path, sizeof path, "%s/pvrsrvkm", dir);
        snprintf(drm, sizeof drm, "%s/drm", dir);
        CHECK(texgrad_setting(NULL, path, drm) == 0 && texgrad_setting("auto", path, drm) == 0);
        FILE *f = fopen(path, "w");
        if (f) fclose(f);
        CHECK(texgrad_setting(NULL, path, drm) == 1 && texgrad_setting("auto", path, drm) == 1 && texgrad_setting("", path, drm) == 1);
        CHECK(texgrad_setting("0", path, drm) == 0 && texgrad_setting("off", path, drm) == 0);
        unlink(path);
        CHECK(texgrad_setting("1", path, drm) == 1 && texgrad_setting("on", path, drm) == 1);
        // no services node: a DRM device driven by another driver (and a plain file) leaves it off, one driven by
        // pvrsrvkm turns it on
        mkdir(drm, 0755);
        snprintf(lnk, sizeof lnk, "%s/version", drm);
        if ((f = fopen(lnk, "w"))) fclose(f);
        const char *cards[2][2] = { { "card1", "../../../bus/platform/drivers/mali" }, { "card0", "../../../bus/platform/drivers/pvrsrvkm" } };
        for (int i = 0; i < 2; i++) {
            snprintf(dev, sizeof dev, "%s/%s", drm, cards[i][0]);
            mkdir(dev, 0755);
            snprintf(dev, sizeof dev, "%s/%s/device", drm, cards[i][0]);
            mkdir(dev, 0755);
            snprintf(lnk, sizeof lnk, "%s/driver", dev);
            CHECK(symlink(cards[i][1], lnk) == 0);
            CHECK(texgrad_setting(NULL, path, drm) == i && texgrad_setting("auto", path, drm) == i);
        }
        CHECK(texgrad_setting("0", path, drm) == 0 && texgrad_setting(NULL, path, NULL) == 0);
    } else if (!strcmp(sc, "hook_on") || !strcmp(sc, "hook_off")) {
        int on = !strcmp(sc, "hook_on");
        setenv("UA_GL_TEXGRAD", on ? "1" : "0", 1);
        setenv("UA_HITCH_CAUSES", "0", 1);
        g_t = glhooks_table();
        void (*src)(unsigned, int, const char *const *, const int *) = (void (*)(unsigned, int, const char *const *, const int *))fn("glShaderSource");
        CHECK(on ? src != NULL : src == NULL);
        if (src) {
            unsigned v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), g = glCreateShader(GL_FRAGMENT_SHADER);
            src(v, 1, &VS, NULL);
            // the fragment source in two pieces with lengths, as a game may pass it
            const char *two[2] = { FS, "// end\n" };
            int lens[2] = { (int)strlen(FS), -1 };
            src(f, 2, two, lens);
            src(g, 1, &FS_PLAIN, NULL);
            char want[2048];
            snprintf(want, sizeof want, "%s// end\n", FS_R);
            CHECK(!strcmp(fake_source(v), VS));
            CHECK(!strcmp(fake_source(f), want));
            CHECK(!strcmp(fake_source(g), FS_PLAIN));
            glhooks_texgrad_report("test");
        }
    } else if (!strncmp(sc, "cache_", 6)) {
        int on = !strncmp(sc, "cache_on", 8), again = strstr(sc, "again") != NULL;
        setenv("UA_GL_TEXGRAD", on ? "1" : "0", 1);
        mkdir(dir, 0755); mkdir(cache, 0755);
        snprintf(path, sizeof path, "%s/abc", cache);
        FILE *f = fopen(path, "w");
        if (f) { fputs("binary", f); fclose(f); }
        texgrad_cache(dir);
        int kept = stat(path, &st) == 0, marked = stat(mark, &st) == 0;
        CHECK(again ? kept : !kept);                 // emptied when the rule changed, kept while it stays
        CHECK(on ? marked : !marked);
    } else if (!strcmp(sc, "pc_off") || !strcmp(sc, "pc_on")) {
        int on = !strcmp(sc, "pc_on");
        setenv("UA_GL_TEXGRAD", on ? "1" : "0", 1);
        setenv("UA_GL_PROGCACHE", "1", 1);
        glhooks_set_cache_dir(dir);
        g_t = glhooks_table();
        void (*src)(unsigned, int, const char *const *, const int *) = (void (*)(unsigned, int, const char *const *, const int *))fn("glShaderSource");
        void (*att)(unsigned, unsigned) = (void (*)(unsigned, unsigned))fn("glAttachShader");
        void (*link)(unsigned) = (void (*)(unsigned))fn("glLinkProgram");
        CHECK(src && att && link);
        if (src && att && link) {
            unsigned p[2];
            const char *fs[2] = { FS, FS_PLAIN };
            for (int i = 0; i < 2; i++) {
                unsigned v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
                p[i] = glCreateProgram();
                src(v, 1, &VS, NULL); src(f, 1, &fs[i], NULL);
                att(p[i], v); att(p[i], f); link(p[i]);
            }
            glhooks_progcache_flush(5000);              // (the stores are written by the writer thread: on disk for pc_on)
            if (!on) CHECK(fake_links == 2 && fake_binary_loads == 0);
            // with the rule: the program with a read linked anew from its rewritten source, the other from the cache
            else CHECK(fake_links == 1 && fake_binary_loads == 1 && fake_exe(p[0]) == fake_exe_of(p[0]) && fake_exe(p[1]) == fake_exe_of(p[1]));
        }
    } else { printf("unknown scenario %s\n", sc); return 2; }
    printf("%s %s\n", failures ? "FAIL" : "PASS", sc);
    return failures != 0;
}
