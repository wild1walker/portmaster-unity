// Fragment shaders' texture() reads of 2D samplers at an input coordinate given explicit gradients
// (UA_GL_TEXGRAD=auto|1|0; auto, the default, is on where PowerVR's kernel driver pvrsrvkm runs: its node
// /dev/pvrsrvkm, or a DRM device it drives).
//
// PowerVR Rogue GE8300, driver and firmware 1.19 (TrimUI Smart Pro, Knulli): in a 2D game's dense sprite scenes the
// GPU's 3D unit locks up now and then while it samples the sprite atlases: "Guilty Lockup" resets, each a hitch of
// 0.1 - 0.5 s, and now and then a reset of the geometry and 3D units together after which the picture stands for 40 s
// (one GPU job that does not come back until the firmware's 40 s limit). A game killed inside such a standstill leaves
// its GPU memory taken until the next reboot. Shaders flattened one by one (UA_SHADER_OVERRIDE) pinned it on the
// implicit-level-of-detail reads (texture(s, uv): the GPU derives the mip level from the quad's derivatives) of ASTC
// 4x4 atlases; asking for the same sample with the gradients given, textureGrad(s, uv, dFdx(uv), dFdy(uv)), ended it.
// GLSL ES 3.00 defines texture(s, P) on a 2D sampler as that textureGrad call, so the same texels are fetched and
// filtered and the picture is the same.
//
// Only the reads at a coordinate as the shader gets it are rewritten: an input (a vec2, or two components of a wider
// one) or Unity's copy of inputs (phase0_Input...). Those are the sprite shaders' atlas reads. Left as they are: reads
// at a coordinate the shader computes (a dependent read, e.g. scaled and offset by _MainTex_ST, or a full-screen
// pass's second texture). Given gradients as well, they cost most of the gradient path's price for few of the lockups.
// Smart Pro, one sprite scene, a launch's walk: without the rule 28.2 fps between 8 - 13 resets and a 40 s standstill
// in each launch; every read rewritten 26.8 fps, 0 resets; the input reads only 29.1 fps, 1 short reset in 6
// launches and no standstill. The input reads made dependent without gradients still locked up (3 - 7 resets).
//
// The rule, applied by glhooks.c's glShaderSource to every fragment shader the driver gets (#version 300 es and later;
// GLSL ES 1.00's texture2D is left alone): texture(<s>, <P>) becomes textureGrad(<s>, <P>, dFdx(<P>), dFdy(<P>))
// where <s> is declared sampler2D (also an array of them: <s>[i]) and <P> is an input coordinate as above. Left as
// they are: a bias argument, other sampler types (cube, 3D, arrays, shadow, external), other coordinates; their count
// is logged.
//
// Unity's program binary cache (data/cache/UnityShaderCache) holds programs as the driver linked them, so a cache made
// with the rule in another state would be loaded as it is: when the rule's state changed since the last run
// (data/cache/uatexgrad.on), the cache is emptied once before the player starts and Unity compiles each program from
// its source once more (texgrad_cache, as glspec.c does for UA_GL_SPEC).
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64           // (readdir on 32-bit: large inode numbers)
#include "gltexgrad.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// PowerVR's kernel driver is pvrsrvkm. Older kernels give it its own node; newer ones (TrimUI Smart Pro on Knulli,
// TrimUI Brick on muOS) make it a DRM device with no such node: /dev/dri/card0, whose sysfs driver link names it.
#define PVR_NODE "/dev/pvrsrvkm"
#define DRM_CLASS "/sys/class/drm"

// a device in <drm> (as /sys/class/drm) whose driver is pvrsrvkm
static int pvr_drm(const char *drm)
{
    DIR *d = drm ? opendir(drm) : NULL;
    if (!d) return 0;
    struct dirent *e;
    char p[1024], t[1024];
    int found = 0;
    while (!found && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s/device/driver", drm, e->d_name);
        ssize_t n = readlink(p, t, sizeof t - 1);
        if (n <= 0) continue;
        t[n] = 0;
        const char *b = strrchr(t, '/');
        found = !strcmp(b ? b + 1 : t, "pvrsrvkm");
    }
    closedir(d);
    return found;
}

int texgrad_setting(const char *env, const char *node, const char *drm)
{
    if (env && (!strcmp(env, "1") || !strcmp(env, "on"))) return 1;
    if (env && (!strcmp(env, "0") || !strcmp(env, "off"))) return 0;
    return (node && access(node, F_OK) == 0) || pvr_drm(drm);
}

int texgrad_on(void)
{
    static int on = -1;
    if (on < 0) on = texgrad_setting(getenv("UA_GL_TEXGRAD"), PVR_NODE, DRM_CLASS);
    return on;
}

// ---- Unity's program binary cache emptied when the rule changed

static void remove_tree(const char *path)
{
    DIR *d = opendir(path);
    if (!d) { unlink(path); return; }
    struct dirent *e;
    char p[1024];
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", path, e->d_name);
        struct stat st;
        if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode)) remove_tree(p); else unlink(p);
    }
    closedir(d);
    rmdir(path);
}

void texgrad_cache(const char *cache_dir)
{
    static const char want[] = "UA_GL_TEXGRAD: Unity's program binaries are of rewritten fragment shaders v2\n";  // v2: inputs only
    char mark[1024], dir[1024], have[200] = "";
    snprintf(mark, sizeof mark, "%s/uatexgrad.on", cache_dir);
    snprintf(dir, sizeof dir, "%s/UnityShaderCache", cache_dir);
    int on = texgrad_on();
    FILE *m = fopen(mark, "r");
    int marked = m != NULL;
    if (m) { if (!fgets(have, sizeof have, m)) have[0] = 0; fclose(m); }
    if (on && marked && !strcmp(have, want)) return;
    if (!on && !marked) return;
    struct stat st;
    int had = stat(dir, &st) == 0;
    remove_tree(dir);
    if (on) {
        FILE *f = fopen(mark, "w");
        if (f) { fputs(want, f); fclose(f); }
    } else unlink(mark);
    if (had)
        fprintf(stderr, "[gl] UA_GL_TEXGRAD turned %s: Unity's program binary cache emptied (%s)\n", on ? "on" : "off", dir);
}

// ---- the rewrite

typedef struct { char *b; size_t n, cap; int bad; } out_t;

static void put(out_t *o, const char *s, size_t n)
{
    if (o->bad) return;
    if (o->n + n + 1 > o->cap) {
        size_t c = o->cap ? o->cap : 256;
        while (c < o->n + n + 1) c *= 2;
        char *b = realloc(o->b, c);
        if (!b) { o->bad = 1; return; }
        o->b = b; o->cap = c;
    }
    memcpy(o->b + o->n, s, n);
    o->n += n;
    o->b[o->n] = 0;
}

static int id_start(int c) { return isalpha(c) || c == '_'; }
static int id_char(int c) { return isalnum(c) || c == '_'; }

// the end of a comment or preprocessor line starting at i, or i when there is none
static size_t skip_comment(const char *s, size_t n, size_t i, int line_start)
{
    if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') { while (i < n && s[i] != '\n') i++; return i; }
    if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
        for (i += 2; i + 1 < n && !(s[i] == '*' && s[i + 1] == '/'); i++) ;
        return i + 1 < n ? i + 2 : n;
    }
    if (line_start && s[i] == '#') { while (i < n && s[i] != '\n') i++; return i; }
    return i;
}

#define MAX_SAMPLERS 128
typedef struct { const char *p; size_t n; } span_t;

static int is_sampler(const span_t *names, int count, const char *p, size_t n)
{
    for (int i = 0; i < count; i++) if (names[i].n == n && !memcmp(names[i].p, p, n)) return 1;
    return 0;
}

static void trim(const char **p, size_t *n)
{
    while (*n && isspace((unsigned char)**p)) { (*p)++; (*n)--; }
    while (*n && isspace((unsigned char)(*p)[*n - 1])) (*n)--;
}

// a sampler argument: <name> or <name>[...]; its name's span
static int sampler_arg(const char *p, size_t n, span_t *name)
{
    trim(&p, &n);
    size_t k = 0;
    if (!n || !id_start((unsigned char)p[0])) return 0;
    while (k < n && id_char((unsigned char)p[k])) k++;
    name->p = p; name->n = k;
    while (k < n && isspace((unsigned char)p[k])) k++;
    if (k == n) return 1;
    if (p[k] != '[' || p[n - 1] != ']') return 0;
    return 1;
}

#define MAX_VARS 128
typedef struct { const char *p; size_t n; int comps; } var_t;

static const var_t *find_var(const var_t *v, int count, const char *p, size_t n)
{
    for (int i = 0; i < count; i++) if (v[i].n == n && !memcmp(v[i].p, p, n)) return &v[i];
    return NULL;
}

// the word at s + i, if it is one: its end, else i
static size_t word(const char *s, size_t n, size_t i, const char *w)
{
    size_t l = strlen(w);
    if (i + l > n || memcmp(s + i, w, l) || (i + l < n && id_char((unsigned char)s[i + l]))) return i;
    return i + l;
}

static size_t spaces(const char *s, size_t n, size_t i)
{
    while (i < n && isspace((unsigned char)s[i])) i++;
    return i;
}

// the fragment shader's inputs as the rule takes them: `in` vec2 / vec3 / vec4 declared at global scope (with any
// qualifiers before `in` and a precision after it), and the copies Unity's shader compiler makes of them,
// <name> = vec4(<vec2 input>, <vec2 input>); (its phase0_Input... variables), as vec4s
static int inputs(const char *s, size_t n, var_t *v)
{
    int count = 0, braces = 0, parens = 0, line_start = 1;
    for (size_t i = 0; i < n;) {
        size_t e = skip_comment(s, n, i, line_start);
        if (e != i) { i = e; continue; }
        unsigned char c = (unsigned char)s[i];
        if (!id_start(c)) {
            braces += c == '{' ? 1 : c == '}' ? -1 : 0;
            parens += c == '(' ? 1 : c == ')' ? -1 : 0;
            line_start = c == '\n' ? 1 : (isspace(c) ? line_start : 0);
            i++;
            continue;
        }
        size_t j = i;
        while (j < n && id_char((unsigned char)s[j])) j++;
        line_start = 0;
        size_t k = spaces(s, n, j);
        if (!braces && !parens && j - i == 2 && !memcmp(s + i, "in", 2)) {
            size_t q;
            if ((q = word(s, n, k, "highp")) != k || (q = word(s, n, k, "mediump")) != k || (q = word(s, n, k, "lowp")) != k)
                k = spaces(s, n, q);
            if (k + 4 < n && !memcmp(s + k, "vec", 3) && s[k + 3] >= '2' && s[k + 3] <= '4' && isspace((unsigned char)s[k + 4])) {
                int comps = s[k + 3] - '0';
                size_t a = spaces(s, n, k + 4), b = a;
                while (b < n && id_char((unsigned char)s[b])) b++;
                if (b > a && id_start((unsigned char)s[a]) && count < MAX_VARS) v[count++] = (var_t){ s + a, b - a, comps };
            }
        } else if (braces && k < n && s[k] == '=' && (k + 1 >= n || s[k + 1] != '=')) {
            // <name> = vec4(<a>, <b>); with a and b vec2 inputs
            size_t m0 = spaces(s, n, k + 1), m = word(s, n, m0, "vec4");
            int ok = m != m0;
            m = spaces(s, n, m);
            ok = ok && m < n && s[m] == '(';
            for (int a = 0; ok && a < 2; a++) {
                size_t b = spaces(s, n, m + 1);
                m = b;
                while (m < n && id_char((unsigned char)s[m])) m++;
                const var_t *in = find_var(v, count, s + b, m - b);
                m = spaces(s, n, m);
                ok = in && in->comps == 2 && m < n && s[m] == (a ? ')' : ',');
            }
            if (ok && (m = spaces(s, n, m + 1)) < n && s[m] == ';' && count < MAX_VARS) v[count++] = (var_t){ s + i, j - i, 4 };
        }
        i = j;
    }
    return count;
}

// a coordinate as the fragment shader gets it: an input (a vec2, or two components of a wider one) or two components of
// a copy of inputs. The rule leaves reads at a coordinate the shader computes (a dependent read).
static int input_coord(const char *p, size_t n, const var_t *v, int count)
{
    trim(&p, &n);
    size_t k = 0;
    if (!n || !id_start((unsigned char)p[0])) return 0;
    while (k < n && id_char((unsigned char)p[k])) k++;
    const var_t *in = find_var(v, count, p, k);
    if (!in) return 0;
    k = spaces(p, n, k);
    if (k == n) return in->comps == 2;
    if (p[k] != '.') return 0;
    size_t a = spaces(p, n, k + 1), b = a;
    while (b < n && p[b] && strchr("xyzwrgbastpq", p[b])) b++;
    return b - a == 2 && spaces(p, n, b) == n;
}

char *texgrad_rewrite(const char *s, size_t n, int *done, int *left)
{
    *done = *left = 0;
    // GLSL ES 3.00 and later only (texture() with a 2D sampler, textureGrad, dFdx in the core)
    const char *v = NULL;
    for (size_t i = 0; i + 8 <= n; i++) if (!memcmp(s + i, "#version", 8)) { v = s + i + 8; break; }
    if (!v) return NULL;
    while (v < s + n && (*v == ' ' || *v == '\t')) v++;
    int ver = atoi(v);
    const char *es = v;
    while (es + 1 < s + n && *es != '\n' && !(es[0] == 'e' && es[1] == 's')) es++;
    if (ver < 300 || es + 1 >= s + n || *es == '\n') return NULL;

    // the names declared sampler2D (uniforms, arrays of them, function parameters)
    span_t names[MAX_SAMPLERS];
    int count = 0, line_start = 1;
    for (size_t i = 0; i < n;) {
        size_t e = skip_comment(s, n, i, line_start);
        if (e != i) { i = e; continue; }
        unsigned char c = (unsigned char)s[i];
        if (id_start(c)) {
            size_t j = i;
            while (j < n && id_char((unsigned char)s[j])) j++;
            if (j - i == 9 && !memcmp(s + i, "sampler2D", 9)) {
                size_t k = j;
                while (k < n && isspace((unsigned char)s[k])) k++;
                size_t a = k;
                while (k < n && id_char((unsigned char)s[k])) k++;
                if (k > a && id_start((unsigned char)s[a]) && count < MAX_SAMPLERS) names[count++] = (span_t){ s + a, k - a };
            }
            i = j; line_start = 0;
            continue;
        }
        line_start = c == '\n' ? 1 : (isspace(c) ? line_start : 0);
        i++;
    }
    if (!count) return NULL;
    var_t ins[MAX_VARS];
    int nins = inputs(s, n, ins);

    out_t o = { 0 };
    size_t copied = 0;
    line_start = 1;
    for (size_t i = 0; i < n;) {
        size_t e = skip_comment(s, n, i, line_start);
        if (e != i) { i = e; continue; }
        unsigned char c = (unsigned char)s[i];
        if (!id_start(c)) { line_start = c == '\n' ? 1 : (isspace(c) ? line_start : 0); i++; continue; }
        size_t j = i;
        while (j < n && id_char((unsigned char)s[j])) j++;
        line_start = 0;
        if (j - i != 7 || memcmp(s + i, "texture", 7) || (i > 0 && s[i - 1] == '.')) { i = j; continue; }
        size_t k = j;
        while (k < n && isspace((unsigned char)s[k])) k++;
        if (k >= n || s[k] != '(') { i = j; continue; }
        // the arguments: commas at the call's own depth, up to its closing parenthesis
        size_t argb[4], arge[4], a = k + 1, end = 0;
        int nargs = 0, depth = 0;
        for (size_t m = k + 1; m < n; m++) {
            char ch = s[m];
            if (ch == '(' || ch == '[') depth++;
            else if ((ch == ')' || ch == ']') && depth > 0) depth--;
            else if (ch == ')' && depth == 0) { if (nargs < 4) { argb[nargs] = a; arge[nargs] = m; } nargs++; end = m; break; }
            else if (ch == ',' && depth == 0) { if (nargs < 4) { argb[nargs] = a; arge[nargs] = m; } nargs++; a = m + 1; }
        }
        if (!end) { i = j; continue; }
        span_t sm;
        if (nargs != 2 || !sampler_arg(s + argb[0], arge[0] - argb[0], &sm) || !is_sampler(names, count, sm.p, sm.n) ||
            !input_coord(s + argb[1], arge[1] - argb[1], ins, nins)) {
            (*left)++;
            i = j;                      // (a read inside the arguments is looked at on its own)
            continue;
        }
        const char *sp = s + argb[0], *pp = s + argb[1];
        size_t sn = arge[0] - argb[0], pn = arge[1] - argb[1];
        trim(&sp, &sn); trim(&pp, &pn);
        put(&o, s + copied, i - copied);
        put(&o, "textureGrad(", 12); put(&o, sp, sn); put(&o, ", ", 2); put(&o, pp, pn);
        put(&o, ", dFdx(", 7); put(&o, pp, pn); put(&o, "), dFdy(", 8); put(&o, pp, pn); put(&o, "))", 2);
        copied = i = end + 1;
        (*done)++;
    }
    if (!*done || o.bad) { free(o.b); if (o.bad) *done = 0; return NULL; }
    put(&o, s + copied, n - copied);
    if (o.bad) { free(o.b); *done = 0; return NULL; }
    return o.b;
}
