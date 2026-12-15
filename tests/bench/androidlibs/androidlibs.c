/* CPU cost of Android's own libraries, for comparing two builds of them (baseline and x86-64-v3: docs/X86_64.md): loads them with bionic_translation
 * and times real work in sqlite, zlib, FreeType and expat. A library with main that btload --main runs (it exports what Android's libraries
 * expect of the platform). Run by ab.sh. Usage: androidlibs FONT.ttf; the libraries are found in $BIONIC_LD_LIBRARY_PATH. Prints "<name> <best ms>" and a checksum of the results (stderr), which must be equal between builds. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void *lib(const char *n) { void *h = dlopen(n, RTLD_NOW); if (!h) { fprintf(stderr, "%s: %s\n", n, dlerror()); exit(1); } return h; }
static void *sym(void *h, const char *n) { void *p = dlsym(h, n); if (!p) { fprintf(stderr, "no %s\n", n); exit(1); } return p; }
static double ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static unsigned long sum;
static void mix(const void *p, size_t n) { const unsigned char *b = p; for (size_t i = 0; i < n; i++) sum = sum * 31 + b[i]; }
#define BEST(name, reps, body) do { double best = 1e18; for (int r_ = 0; r_ < (reps); r_++) { double t = ms(); body; t = ms() - t; if (t < best) best = t; } \
    printf("%-18s %9.3f\n", name, best); fprintf(stderr, "%s %lx\n", name, sum); sum = 0; } while (0)

static int row(void *u, int n, char **v, char **c) { (void)u; (void)c; for (int i = 0; i < n; i++) if (v[i]) mix(v[i], strlen(v[i])); return 0; }
static long elements;
static void start(void *u, const char *n, const char **a) { (void)u; (void)n; (void)a; elements++; }

int main(int argc, char **argv)
{
    if (argc < 2) return 2;

    void *h = lib("libsqlite.so");
    int (*s_open)(const char *, void **) = sym(h, "sqlite3_open"), (*s_exec)(void *, const char *, void *, void *, char **) = sym(h, "sqlite3_exec"), (*s_close)(void *) = sym(h, "sqlite3_close");
    BEST("sqlite", 15, {
        void *db;
        if (s_open(":memory:", &db)) return 1;
        s_exec(db, "create table t(a integer primary key, b text, c real); create index i on t(b);"
            "with recursive n(x) as (select 1 union all select x+1 from n where x<40000) insert into t select x, 'name'||((x*7919)%40000), x*0.37 from n;", 0, 0, 0);
        s_exec(db, "select count(*), sum(c), max(b) from t where b like '%99%'; select b, c from t order by c*((a*31)%101) limit 50;"
            "select substr(b,1,6) p, avg(c), count(*) from t group by p order by 3 desc limit 20;", (void *)row, 0, 0);
        s_close(db); });

    size_t n = 8 << 20;
    unsigned char *in = malloc(n), *out = malloc(n * 2), *back = malloc(n);
    unsigned x = 1;
    for (size_t i = 0; i < n; i++) { if (i % 64 < 40 && i > 5000) in[i] = in[i - 4096 - (x & 15)]; else { x = x * 1103515245 + 12345; in[i] = "etaoin shrdlu{}<>/="[(x >> 16) % 19]; } }
    h = lib("libz.so");
    int (*z_c)(void *, unsigned long *, const void *, unsigned long, int) = sym(h, "compress2"), (*z_u)(void *, unsigned long *, const void *, unsigned long) = sym(h, "uncompress");
    unsigned long cn = 0, bn;
    BEST("zlib deflate 6", 7, { cn = n * 2; z_c(out, &cn, in, n, 6); });
    BEST("zlib inflate", 15, { bn = n; z_u(back, &bn, out, cn); });
    mix(back, n); fprintf(stderr, "inflated %lx %d\n", sum, memcmp(in, back, n)); sum = 0;

    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); long fn = ftell(f); rewind(f);
    unsigned char *font = malloc(fn);
    if (fread(font, 1, fn, f) != (size_t)fn) return 1;
    fclose(f);
    h = lib("libft2.so");
    int (*ft_init)(void **) = sym(h, "FT_Init_FreeType"), (*ft_face)(void *, const void *, long, long, void **) = sym(h, "FT_New_Memory_Face"),
        (*ft_size)(void *, unsigned, unsigned) = sym(h, "FT_Set_Pixel_Sizes"), (*ft_char)(void *, unsigned long, int) = sym(h, "FT_Load_Char");
    void *ft, *face;
    if (ft_init(&ft) || ft_face(ft, font, fn, 0, &face)) return 1;
    BEST("freetype render", 15, { for (int px = 12; px <= 96; px += 12) { ft_size(face, 0, px); for (int c = 33; c < 600; c++) sum = sum * 31 + ft_char(face, c, 4 /* FT_LOAD_RENDER */); } });

    char *xml = malloc(n), *p = xml;
    p += sprintf(p, "<r>");
    for (int i = 0; p < xml + n / 2; i++) p += sprintf(p, "<node index=\"%d\" text=\"item %d\" class=\"android.widget.TextView\">some text %d</node>\n", i, i, i * 7);
    p += sprintf(p, "</r>");
    h = lib("libexpat.so");
    void *(*x_new)(const char *) = sym(h, "XML_ParserCreate");
    void (*x_set)(void *, void *, void *) = sym(h, "XML_SetElementHandler"), (*x_free)(void *) = sym(h, "XML_ParserFree");
    int (*x_parse)(void *, const char *, int, int) = sym(h, "XML_Parse");
    BEST("expat", 15, { void *q = x_new(0); x_set(q, (void *)start, 0); if (!x_parse(q, xml, (int)(p - xml), 1)) return 1; x_free(q); sum = elements; elements = 0; });
    return 0;
}
