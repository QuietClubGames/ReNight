/* ReNight runtime: shared declarations (C++ side). */
#pragma once
#include "ppc_ctx.h"
#include <string>
#include <vector>
#include <map>
#include <functional>

/* ---- logging ---- */
void rt_log(const char *fmt, ...);
[[noreturn]] void rt_fatal(ppc_ctx *c, const char *fmt, ...);
extern bool rt_trace;           /* RENIGHT_TRACE=1: log every OS call */
extern bool rt_installed;       /* run from an install (Setup): data\ and nvram\ next to the exe (rt_main.cpp) */
const char *rt_nv_dir(void);    /* the arcade's saved memory: "nvram" installed, "work/nvram" in the dev tree */
#define TRACE(...) do { if (rt_trace) rt_log(__VA_ARGS__); } while (0)

/* ---- guest memory ---- */
u32 mem_alloc(u32 size, u32 align = 32, bool clear = true);
void mem_free(u32 addr);
u32 mem_size(u32 addr);         /* size of an allocation, 0 if unknown */
u32 guest_strdup(const char *s);
std::string guest_str(u32 addr, u32 max = 4096);
static inline bool guest_ok(u32 a, u32 n = 1) { return a >= 0x1000 && a + n <= PPC_MEM_SIZE && a + n >= a; }

/* ---- calling conventions ---- */
#define ARG(n) (c->r[3 + (n)])
#define RET(v) do { c->r[3] = (u32)(v); } while (0)
void guest_call(ppc_ctx *c, u32 func);   /* call guest code at func and come back here */
u32 rt_host_func(ppc_func f);            /* a guest address that runs host function f when called */

/* ---- items (Portfolio's handles for everything) ---- */
enum : u32 {
    /* MKNODEID(subsystem, type): kernel node 1, types numbered as in Portfolio
       (5 task, 9 message, 10 message port, 14 IOReq, 15 device) */
    IT_TASK = 0x105, IT_MESSAGE = 0x109, IT_MSGPORT = 0x10a, IT_IOREQ = 0x10e, IT_DEVICE = 0x10f,
    IT_MODULE = 0x1f0, IT_SPINLOCK = 0x1f1, IT_OTHER = 0x1ff,
};
struct Item {
    u32 id = 0, type = 0;
    u32 guest = 0;          /* guest copy of the item's structure (what LookupItem returns) */
    std::string name;
    void *obj = nullptr;    /* runtime object (thread, port, ...) */
};
Item *item_new(u32 type, const char *name, u32 guest_size);
Item *item_get(u32 id);
Item *item_find(u32 type, const char *name);
void item_delete(u32 id);

/* ---- threads ---- */
struct GThread {
    ppc_ctx c{};
    void *sp = nullptr;                 /* its PC stack pointer while it isn't running (rt_main.cpp) */
    u8 *stack_mem = nullptr;            /* its PC stack (in the save state area) */
    size_t stack_bytes = 0;
    Item *item = nullptr;
    u32 entry = 0, stack = 0, stack_size = 0;
    int pri = 100;
    u32 sig_alloc = 0xff, sig_recv = 0, sig_wait = 0;
    bool dead = false;
    double wake_at = 0;     /* > 0: sleeping until this time (seconds) */
    double slice_start = 0; /* when it last got the CPU */
    u32 last_loop = 0;      /* address of the last loop it went round (for diagnosis) */
    bool warned = false;
    double last_wait = 0;   /* when it last waited for something (spin detection) */
    std::string name;
    std::function<void()> host_body;   /* a thread that runs PC code instead of guest code */
};
extern GThread *cur_thread;
GThread *thread_create(const char *name, int pri, u32 entry, u32 stack_size, u32 arg0, u32 arg1);
GThread *thread_create_host(const char *name, int pri, std::function<void()> body);
void thread_wait_signals(u32 mask);     /* block until a signal in mask arrives */
void thread_send_signal(GThread *t, u32 mask);
void thread_yield();
void thread_sleep(double seconds);
double rt_time();                        /* the game's clock: seconds since start, less the time it was held (menu) */
double rt_real_time();                   /* seconds since start */
void rt_time_skip(double seconds);       /* the game was held this long: its clock doesn't count it */
void rt_time_set(double seconds);        /* a load: the game's clock carries on from the saved time */
#include <ctime>
time_t rt_wall_time();                   /* the date and time the game sees (repeatable play: fixed + the game's clock) */
void rt_wall_tm(time_t t, struct tm *out);
time_t rt_wall_mktime(struct tm *t);

/* ---- the game image ---- */
extern "C" {
extern const ppc_func_entry game_funcs[];
extern const unsigned game_func_count;
extern const ppc_import_entry game_imports[];
extern const unsigned game_import_count;
extern const ppc_func_entry sound_funcs[];      /* the sound program (started by the game as a task) */
extern const unsigned sound_func_count;
extern const ppc_import_entry sound_imports[];
extern const unsigned sound_import_count;
bool sound_load();                              /* puts the sound program's image in memory (once) */
}
extern std::string disc_dir;             /* extracted disc files */
