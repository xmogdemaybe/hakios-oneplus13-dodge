/*
 * Copyright © 2026 HakiOS contributors
 * SPDX-License-Identifier: MIT
 */

/*
 * Gated per-phase CPU micro-timers for rwa_render_draw() and
 * rwa_dispatch_buffers(), enabled only when kern.bootargs contains
 * rw_profile=1. Zero dlsym/dladdr/sysctl calls under the render lock;
 * boot-args, process name, PID, and timebase are cached once via
 * pthread_once during rwa_device_open().
 */

#ifdef __APPLE__
#include <mach/mach_time.h>
#include <pthread.h>
#include <unistd.h>

static bool air_prof_on;
static pthread_once_t air_prof_once = PTHREAD_ONCE_INIT;
static mach_timebase_info_data_t air_prof_tb;
static uint64_t air_prof_interval_ticks;
static const char *air_prof_proc = "unknown";
static int air_prof_pid;

struct air_prof_state {
   uint64_t last_emit;
   unsigned draws;
   unsigned disps;
   uint64_t chk;
   uint64_t fbs;
   uint64_t bnd;
   uint64_t clr;
   uint64_t vbo;
   uint64_t unb;
   uint64_t ds;
   uint64_t df;
   uint64_t dwb;
};

static struct air_prof_state air_prof;

static void
air_prof_init_once(void)
{
   char args[1024] = "";
   size_t size = sizeof(args) - 1;
   if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0)
      return;
   bool found = false;
   for (const char *at = strstr(args, "rw_profile="); at;
        at = strstr(at + 1, "rw_profile=")) {
      if (at == args || at[-1] == ' ') {
         found = (at[strlen("rw_profile=")] == '1');
         break;
      }
   }
   if (!found)
      return;
   mach_timebase_info(&air_prof_tb);
   if (air_prof_tb.numer == 0)
      air_prof_tb.numer = 1;
   if (air_prof_tb.denom == 0)
      air_prof_tb.denom = 1;
   air_prof_interval_ticks =
      (1000000000ull * (uint64_t)air_prof_tb.denom) / (uint64_t)air_prof_tb.numer;
   const char *name = getprogname();
   if (name && name[0])
      air_prof_proc = name;
   air_prof_pid = (int)getpid();
   air_prof.last_emit = mach_absolute_time();
   air_prof_on = true;
}

static inline void
air_prof_init(void)
{
   pthread_once(&air_prof_once, air_prof_init_once);
}

static inline uint64_t
air_prof_now(void)
{
   return air_prof_on ? mach_absolute_time() : 0;
}

static inline double
air_prof_ms(uint64_t ticks)
{
   return ((double)ticks * (double)air_prof_tb.numer) /
          ((double)air_prof_tb.denom * 1000000.0);
}

static inline void
air_prof_maybe_emit(uint64_t now)
{
   if (!air_prof_on || (!air_prof.draws && !air_prof.disps))
      return;
   if (now - air_prof.last_emit < air_prof_interval_ticks)
      return;
   fprintf(stderr,
           "air-prof[%s %d]: d=%u chk=%.1fms fbs=%.1fms bnd=%.1fms clr=%.1fms "
           "vbo=%.1fms unb=%.1fms | k=%u ds=%.1fms df=%.1fms dwb=%.1fms\n",
           air_prof_proc, air_prof_pid, air_prof.draws,
           air_prof_ms(air_prof.chk), air_prof_ms(air_prof.fbs),
           air_prof_ms(air_prof.bnd), air_prof_ms(air_prof.clr),
           air_prof_ms(air_prof.vbo), air_prof_ms(air_prof.unb),
           air_prof.disps, air_prof_ms(air_prof.ds),
           air_prof_ms(air_prof.df), air_prof_ms(air_prof.dwb));
   air_prof.last_emit = now;
   air_prof.draws = 0;
   air_prof.disps = 0;
   air_prof.chk = 0;
   air_prof.fbs = 0;
   air_prof.bnd = 0;
   air_prof.clr = 0;
   air_prof.vbo = 0;
   air_prof.unb = 0;
   air_prof.ds = 0;
   air_prof.df = 0;
   air_prof.dwb = 0;
}

static inline void
air_prof_add_draw(uint64_t chk, uint64_t fbs, uint64_t bnd,
                  uint64_t clr, uint64_t vbo, uint64_t unb, uint64_t end)
{
   if (!air_prof_on)
      return;
   air_prof.draws++;
   air_prof.chk += chk;
   air_prof.fbs += fbs;
   air_prof.bnd += bnd;
   air_prof.clr += clr;
   air_prof.vbo += vbo;
   air_prof.unb += unb;
   air_prof_maybe_emit(end);
}

static inline void
air_prof_add_disp(uint64_t ds, uint64_t df, uint64_t dwb, uint64_t end)
{
   if (!air_prof_on)
      return;
   air_prof.disps++;
   air_prof.ds += ds;
   air_prof.df += df;
   air_prof.dwb += dwb;
   air_prof_maybe_emit(end);
}
#else
static inline void air_prof_init(void) {}
static inline uint64_t air_prof_now(void) { return 0; }
static inline void air_prof_add_draw(uint64_t chk, uint64_t fbs, uint64_t bnd,
                                     uint64_t clr, uint64_t vbo, uint64_t unb,
                                     uint64_t end)
{
   (void)chk; (void)fbs; (void)bnd; (void)clr; (void)vbo; (void)unb; (void)end;
}
static inline void air_prof_add_disp(uint64_t ds, uint64_t df, uint64_t dwb,
                                     uint64_t end)
{
   (void)ds; (void)df; (void)dwb; (void)end;
}
#endif
