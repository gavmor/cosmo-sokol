// Calls the host C library through cosmo_dlopen() from several threads. Adapted from the test in
// Cosmopolitan pull request 1539. Run: scripts/test-dlopen
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#define FMT "%d %d %d %d %d %d %d %d %d %d %d %d %g %g %g %g"
#define ARGS 1,2,3,4,5,6,7,8,9,10,11,12,1.5,2.5,3.5,4.5
#define WANT "1 2 3 4 5 6 7 8 9 10 11 12 1.5 2.5 3.5 4.5"
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); return 1; } } while (0)
static void *(*hmalloc)(size_t); static void (*hfree)(void *); static int *(*herrno)(void);
static unsigned long (*hself)(void); static int (*hsnprintf)(char *, size_t, const char *, ...);
static void *import(void *h, const char *n) { return cosmo_dltramp(cosmo_dlsym(h, n)); }
struct Id { unsigned long self; int *e; }; static pthread_barrier_t alive;
static void *ident(void *a) { struct Id *i = a; i->self = hself(); i->e = herrno(); pthread_barrier_wait(&alive); return 0; }
static void *churn(void *a) { void *s[64] = {0}; unsigned r = (unsigned)(long)a;
  for (int i = 0; i < 100000; ++i) { int k = (r = r * 1103515245 + 12345) >> 16 & 63;
    if (s[k]) { hfree(s[k]); s[k] = 0; } else { s[k] = hmalloc(16 + (r >> 8 & 255)); memset(s[k], k, 16); } }
  for (int k = 0; k < 64; ++k) hfree(s[k]); return 0; }
static void *fmt(void *a) { return (void *)(long)hsnprintf(a, 128, FMT, ARGS); }
int main(void) {
  void *h = cosmo_dlopen(0, RTLD_LAZY); if (!h) { printf("dlopen: %s\n", cosmo_dlerror()); return 2; }
  hmalloc = import(h, "malloc"); hfree = import(h, "free"); herrno = import(h, "__errno_location");
  hself = import(h, "pthread_self"); hsnprintf = import(h, "snprintf");
  char b[128] = {0}; pthread_t t[8]; struct Id id[3];
  fmt(b); CHECK(!strcmp(b, WANT)); puts("ok main thread call");
  pthread_barrier_init(&alive, 0, 3); for (int i = 0; i < 2; ++i) pthread_create(&t[i], 0, ident, &id[i + 1]);
  ident(&id[0]); for (int i = 0; i < 2; ++i) pthread_join(t[i], 0);
  for (int i = 0; i < 3; ++i) { CHECK(id[i].self); for (int j = 0; j < i; ++j) { CHECK(id[i].self != id[j].self); CHECK(id[i].e != id[j].e); } }
  puts("ok each thread has its own host thread");
  for (long i = 0; i < 8; ++i) pthread_create(&t[i], 0, churn, (void *)(i + 1)); for (int i = 0; i < 8; ++i) pthread_join(t[i], 0);
  puts("ok 8 threads use host malloc");
  memset(b, 0, sizeof b); pthread_create(&t[0], 0, fmt, b); pthread_join(t[0], 0); CHECK(!strcmp(b, WANT)); puts("ok stack arguments on a new thread"); return 0; }
