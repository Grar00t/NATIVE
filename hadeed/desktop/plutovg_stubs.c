#include <stddef.h>
#include <stdint.h>

extern void *kmalloc(size_t size);
extern void  kfree(void *ptr);
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);

typedef struct { size_t size; size_t pad; } pvg_alloc_hdr_t;

void *malloc(size_t size) {
    if (size == 0) size = 1;
    pvg_alloc_hdr_t *h = (pvg_alloc_hdr_t *)kmalloc(size + sizeof(pvg_alloc_hdr_t));
    if (!h) return NULL;
    h->size = size;
    return (void *)(h + 1);
}

void free(void *ptr) {
    if (!ptr) return;
    kfree((void *)((pvg_alloc_hdr_t *)ptr - 1));
}

void *calloc(size_t nmemb, size_t size) {
    size_t total = nmemb * size;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return NULL; }
    pvg_alloc_hdr_t *h = (pvg_alloc_hdr_t *)ptr - 1;
    size_t old_sz = h->size;
    void *np = malloc(size);
    if (!np) return NULL;
    memcpy(np, ptr, old_sz < size ? old_sz : size);
    free(ptr);
    return np;
}

void *heap_alloc(size_t size) { return malloc(size); }
void  heap_free(void *ptr) { free(ptr); }
void *heap_realloc(void *ptr, size_t size) { return realloc(ptr, size); }

size_t strlen(const char *s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

int strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    while (n && *a && (*a == *b)) { a++; b++; n--; }
    return n ? ((unsigned char)*a - (unsigned char)*b) : 0;
}

long strtol(const char *nptr, char **endptr, int base) {
    const char *s = nptr;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
        else if (s[0] == '0') { base = 8; s++; }
        else base = 10;
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    long val = 0;
    while (*s) {
        int d = -1;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        if (d < 0 || d >= base) break;
        val = val * base + d;
        s++;
    }
    if (endptr) *endptr = (char *)s;
    return neg ? -val : val;
}

void *bsearch(const void *key, const void *base, size_t nmemb, size_t size,
              int (*compar)(const void *, const void *)) {
    size_t l = 0, r = nmemb;
    while (l < r) {
        size_t m = l + (r - l) / 2;
        const void *p = (const char *)base + m * size;
        int c = compar(key, p);
        if (c == 0) return (void *)p;
        if (c < 0) r = m; else l = m + 1;
    }
    return NULL;
}

void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *)) {
    char *b = (char *)base;
    for (size_t i = 1; i < nmemb; i++) {
        for (size_t j = i; j > 0; j--) {
            char *p1 = b + (j - 1) * size;
            char *p2 = b + j * size;
            if (compar(p1, p2) <= 0) break;
            for (size_t k = 0; k < size; k++) {
                char t = p1[k]; p1[k] = p2[k]; p2[k] = t;
            }
        }
    }
}

static unsigned short ctype_b_table[384];
static int ctype_lower_table[384];
static int ctype_init_done = 0;

static void init_ctype_tables(void) {
    if (ctype_init_done) return;
    for (int i = 0; i < 256; i++) {
        unsigned short mask = 0;
        if (i == ' ' || (i >= '\t' && i <= '\r')) mask |= 0x2000;
        if (i >= '0' && i <= '9') mask |= 0x0800;
        if (i >= 'A' && i <= 'Z') mask |= 0x0100 | 0x0400;
        if (i >= 'a' && i <= 'z') mask |= 0x0200 | 0x0400;
        ctype_b_table[128 + i] = mask;
        ctype_lower_table[128 + i] = (i >= 'A' && i <= 'Z') ? (i + 32) : i;
    }
    ctype_init_done = 1;
}

const unsigned short **__ctype_b_loc(void) {
    init_ctype_tables();
    static const unsigned short *p = &ctype_b_table[128];
    return &p;
}

const int **__ctype_tolower_loc(void) {
    init_ctype_tables();
    static const int *p = &ctype_lower_table[128];
    return &p;
}

struct _IO_FILE;
typedef struct _IO_FILE FILE;
FILE *fopen(const char *p, const char *m) { (void)p; (void)m; return NULL; }
int fclose(FILE *f) { (void)f; return 0; }
size_t fread(void *b, size_t s, size_t n, FILE *f) { (void)b; (void)s; (void)n; (void)f; return 0; }
int fseek(FILE *f, long o, int w) { (void)f; (void)o; (void)w; return -1; }
long ftell(FILE *f) { (void)f; return -1; }
int feof(FILE *f) { (void)f; return 1; }
int ferror(FILE *f) { (void)f; return 1; }
int fgetc(FILE *f) { (void)f; return -1; }
int ungetc(int c, FILE *f) { (void)c; (void)f; return -1; }

int _setjmp(void *env) { (void)env; return 0; }
void longjmp(void *env, int val) { (void)env; (void)val; for (;;) __asm__ volatile("hlt"); }

double fabs(double x) { return x < 0.0 ? -x : x; }
float fabsf(float x) { return x < 0.0f ? -x : x; }

double sqrt(double x) {
    double res;
    __asm__ volatile("sqrtsd %1, %0" : "=x"(res) : "x"(x));
    return res;
}

float sqrtf(float x) {
    float res;
    __asm__ volatile("sqrtss %1, %0" : "=x"(res) : "x"(x));
    return res;
}

float floorf(float x) {
    long i = (long)x;
    return (float)(x < (float)i ? i - 1 : i);
}

float ceilf(float x) {
    long i = (long)x;
    return (float)(x > (float)i ? i + 1 : i);
}

float roundf(float x) { return x >= 0.0f ? floorf(x + 0.5f) : ceilf(x - 0.5f); }
long lroundf(float x) { return (long)roundf(x); }

float fmodf(float x, float y) {
    if (y == 0.0f) return 0.0f;
    long q = (long)(x / y);
    return x - (float)q * y;
}

double ldexp(double x, int exp) {
    while (exp > 0) { x *= 2.0; exp--; }
    while (exp < 0) { x *= 0.5; exp++; }
    return x;
}

double hypot(double x, double y) { return sqrt(x * x + y * y); }
float hypotf(float x, float y) { return sqrtf(x * x + y * y); }

static float wrap_pi(float x) {
    const float pi = 3.14159265358979323846f;
    const float two_pi = 6.28318530717958647692f;
    while (x > pi) x -= two_pi;
    while (x < -pi) x += two_pi;
    return x;
}

float sinf(float x) {
    x = wrap_pi(x);
    float x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f)));
}

float cosf(float x) {
    return sinf(x + 1.5707963267948966f);
}

float tanf(float x) {
    float c = cosf(x);
    return (c == 0.0f) ? 0.0f : (sinf(x) / c);
}

float atan2f(float y, float x) {
    const float pi = 3.14159265358979323846f;
    if (x == 0.0f) return (y > 0.0f) ? (pi * 0.5f) : (y < 0.0f ? -pi * 0.5f : 0.0f);
    float z = y / x;
    float az = fabsf(z);
    float a = (az <= 1.0f)
        ? (z / (1.0f + 0.28f * z * z))
        : ((z > 0.0f ? 1.0f : -1.0f) * (pi * 0.5f) - z / (z * z + 0.28f));
    if (x < 0.0f) return (y >= 0.0f) ? (a + pi) : (a - pi);
    return a;
}

double pow(double base, double exp) {
    if (exp == 0.0) return 1.0;
    if (base == 0.0) return 0.0;
    int neg = 0;
    long e = (long)exp;
    if ((double)e == exp) {
        if (e < 0) { neg = 1; e = -e; }
        double r = 1.0;
        while (e > 0) {
            if (e & 1) r *= base;
            base *= base;
            e >>= 1;
        }
        return neg ? (1.0 / r) : r;
    }
    return 1.0;
}

float powf(float base, float exp) { return (float)pow((double)base, (double)exp); }
