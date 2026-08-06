/* main.c -- KOTOR (Aspyr / Odyssey, armeabi-v7a) so-loader for Mali-450.
 *
 * Unlike the GLSurfaceView LEGO ports, KOTOR is a standard SDL2 game: its entry
 * is SDL_main and it owns the window/GL/event/audio loop through SDL2. We load
 * libKOTOR.so + its native deps (libandroid_port, libfmod, libfreetype,
 * libLzmaLib, libminiz, libhidapi) as bionic modules, resolve them against our
 * shim table + the device's NATIVE SDL2/GLESv2/EGL (dlsym fallback), reproduce
 * the Aspyr Java handshake (mountObb/mountPatchObb), then call SDL_main.
 *
 * libSDL2.so and libstub.so (Play DRM) from the APK are NOT loaded: SDL is the
 * device-native build, and DRM is bypassed by not running the dex.
 *
 * MIT license. See LICENSE.
 */
#include <dirent.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>

#include <SDL2/SDL.h>

#include "config.h"
#include "so_util.h"
#include "util.h"
#include "jni_fake.h"
#include "softfp_shim.h"

/* the shim tables */
extern DynLibFunction dynlib_functions[];
extern size_t dynlib_numfunctions;
extern void update_imports(void);
extern void exidx_register(uintptr_t lo, uintptr_t hi, uintptr_t exidx, int count);
extern void kotor_set_android_compressed_tex(void *function);
extern void kotor_set_win32_set_last_error(void *function);
extern void kotor_bind_fmod_api(void *init_fn, void *set_output_fn,
                                void *get_output_fn);
extern void kotor_bind_fmod_audio_system_api(
    void *create_sound, void *release_sound, void *play_sound,
    void *get_sound_length, void *get_sound_sample_rate, void *create_stream,
    void *close_stream, void *play_stream, void *get_stream_length,
    void *get_is_channel_playing, void *get_channel_position);
extern void kotor_install_fmod_audio_system_hooks(
    DynLibFunction *functions, int count);

/* image range of the main module (libKOTOR) for the crash reporter */
static uintptr_t g_kotor_lo = 0, g_kotor_hi = 0;

/* combined resolution table: base shims + libm softfp + each module's exports */
static DynLibFunction *g_comb;
static int g_comb_n;
typedef int (*jni_onload_fn)(void *vm, void *reserved);

static void comb_append(DynLibFunction *tbl, int n) {
  g_comb = realloc(g_comb, sizeof(DynLibFunction) * (g_comb_n + n));
  memcpy(g_comb + g_comb_n, tbl, sizeof(DynLibFunction) * n);
  g_comb_n += n;
}

/* ---- crash handler (armhf sigcontext) ------------------------------------- */
static void crash_handler(int sig, siginfo_t *info, void *uctx) {
  ucontext_t *uc = (ucontext_t *)uctx;
  mcontext_t *m = &uc->uc_mcontext;
  uintptr_t pc = m->arm_pc, lr = m->arm_lr;

  /* FMOD's non-logging Android build uses raise/tgkill(SIGBUS/SIGSEGV) as a
   * debugger assertion.  SI_USER/SI_TKILL have si_code <= 0 and are distinct
   * from actual alignment/address faults (BUS_ADRALN/BUS_ADRERR and
   * SEGV_MAPERR/SEGV_ACCERR, all positive).  Continue only the deliberate
   * signal; real memory faults still take the fatal path below. */
  if ((sig == SIGBUS || sig == SIGSEGV) && info && info->si_code <= 0 &&
      !getenv("KOTOR_NO_ASSERT_IGNORE")) {
    static unsigned int sent_asserts;
    if (sent_asserts++ < 8)
      fprintf(stderr,
              "[FMOD ASSERT] sent signal %d (si_code=%d) ignored at pc=%p\n",
              sig, info->si_code, (void *)pc);
    return;
  }

  fprintf(stderr, "\n=== CRASH sig=%d fault=%p pc=%p lr=%p ===\n", sig,
          info ? info->si_addr : NULL, (void *)pc, (void *)lr);
  if (pc >= g_kotor_lo && pc < g_kotor_hi)
    fprintf(stderr, "PC in libKOTOR +0x%lx\n", (unsigned long)(pc - g_kotor_lo));
  if (lr >= g_kotor_lo && lr < g_kotor_hi)
    fprintf(stderr, "LR in libKOTOR +0x%lx\n", (unsigned long)(lr - g_kotor_lo));
  fprintf(stderr, "  r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx r5=%08lx\n",
          (unsigned long)m->arm_r0, (unsigned long)m->arm_r1, (unsigned long)m->arm_r2,
          (unsigned long)m->arm_r3, (unsigned long)m->arm_r4, (unsigned long)m->arm_r5);
  uintptr_t sp = m->arm_sp; int n = 0;
  for (uintptr_t a = sp; a < sp + 0x3000 && n < 24; a += 4) {
    uintptr_t v = *(uintptr_t *)a;
    if (v >= g_kotor_lo && v < g_kotor_hi) { fprintf(stderr, "  libKOTOR+0x%lx\n", (unsigned long)(v - g_kotor_lo)); n++; }
  }
  fprintf(stderr, "=== END CRASH ===\n");
  fflush(stderr);
  _exit(139);
}
static void install_crash_handler(void) {
  struct sigaction sa; memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = crash_handler; sa.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
  sigaction(SIGILL, &sa, NULL); sigaction(SIGABRT, &sa, NULL);
}

/* ---- one module: load into its own RWX heap, resolve, init, snapshot ------ */
static int load_module(const char *name, int heap_mb, int snapshot) {
  size_t hs = (size_t)heap_mb * 1024 * 1024;
  void *heap = mmap(NULL, hs, PROT_READ | PROT_WRITE | PROT_EXEC,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (heap == MAP_FAILED) { fprintf(stderr, "mmap %s failed\n", name); return -1; }
  debugPrintf("--- %s (heap %p, %d MB) ---\n", name, heap, heap_mb);
  if (so_load(name, heap, hs) < 0) { fprintf(stderr, "so_load %s failed\n", name); return -1; }
  if (so_relocate() < 0) { fprintf(stderr, "so_relocate %s failed\n", name); return -1; }
  if (so_resolve(g_comb, g_comb_n, 0) < 0) { fprintf(stderr, "so_resolve %s failed\n", name); return -1; }

  /* register this module's exidx for the C++ unwinder */
  uintptr_t lo, hi, exidx; int ecount;
  if (so_current_exidx(&lo, &hi, &exidx, &ecount) == 0)
    exidx_register(lo, hi, exidx, ecount);
  if (!strcmp(name, SO_NAME)) { g_kotor_lo = lo; g_kotor_hi = hi; }

  so_finalize();
  so_flush_caches();
  so_execute_init_array();   /* static C++ constructors (ObbFile, FMod, ...) */

  /* Android's native loader invokes a library's JNI_OnLoad immediately after
   * its ELF constructors, passing the process JavaVM.  FMOD stores that VM and
   * resolves its org/fmod classes here; omitting this native lifecycle step
   * leaves the Android output driver with zero/invalid device metadata. */
  uintptr_t jni_onload_addr = so_find_addr_safe("JNI_OnLoad");
  if (jni_onload_addr) {
    int version = ((jni_onload_fn)jni_onload_addr)(fake_vm, NULL);
    debugPrintf("%s: JNI_OnLoad(%p) -> 0x%x\n", name, fake_vm, version);
    if (version <= 0) {
      fprintf(stderr, "JNI_OnLoad failed for %s (0x%x)\n", name, version);
      return -1;
    }
  }

  if (!strcmp(name, "libfmod.so")) {
    kotor_bind_fmod_api(
        (void *)so_find_addr_safe("_ZN4FMOD6System4initEijPv"),
        (void *)so_find_addr_safe(
            "_ZN4FMOD6System9setOutputE15FMOD_OUTPUTTYPE"),
        (void *)so_find_addr_safe(
            "_ZN4FMOD6System9getOutputEP15FMOD_OUTPUTTYPE"));
  }

  if (snapshot) {
    int n = 0;
    DynLibFunction *t = so_snapshot_symbols(&n);
    if (t && n > 0) { comb_append(t, n); debugPrintf("%s: +%d exported symbols\n", name, n); }
  }
  return 0;
}

/* ---- screen geometry ------------------------------------------------------
 * O drawable REAL vence a geometria presumida (video-backend.md). Ordem:
 *   1. KOTOR_W/KOTOR_H  - override manual, so para diagnostico;
 *   2. conector DRM conectado (KMSDRM: R36S e demais RK3326/Panfrost);
 *   3. modo do fb0 (fbdev: Amlogic Mali-450).
 *      Le "modes"/"mode", NUNCA "virtual_size": em fbdev com double buffer o
 *      virtual_size vem com a altura dobrada (as duas metades do pan).
 *   4. fallback compilado, so se nada acima responder.
 * O valor usado e sempre logado uma vez, com a origem.                       */
static int parse_mode_line(const char *s, int *w, int *h) {
  /* aceita "640x480p60", "U:640x480p-0", "1280x720" */
  while (*s && *s != ':' && (*s < '0' || *s > '9')) s++;
  if (*s == ':') s++;
  int a = 0, b = 0;
  while (*s >= '0' && *s <= '9') a = a * 10 + (*s++ - '0');
  if (*s != 'x' || a <= 0) return 0;
  s++;
  while (*s >= '0' && *s <= '9') b = b * 10 + (*s++ - '0');
  if (b <= 0) return 0;
  *w = a; *h = b;
  return 1;
}

static int read_mode_file(const char *path, int *w, int *h) {
  FILE *f = fopen(path, "r");
  if (!f) return 0;
  char line[128];
  int ok = fgets(line, sizeof line, f) && parse_mode_line(line, w, h);
  fclose(f);
  return ok;
}

static int probe_drm(int *w, int *h) {
  DIR *d = opendir("/sys/class/drm");
  if (!d) return 0;
  struct dirent *e;
  int ok = 0;
  while (!ok && (e = readdir(d))) {
    if (strncmp(e->d_name, "card", 4) || !strchr(e->d_name, '-')) continue;
    char p[256], st[32] = {0};
    snprintf(p, sizeof p, "/sys/class/drm/%s/status", e->d_name);
    FILE *f = fopen(p, "r");
    if (!f) continue;
    if (!fgets(st, sizeof st, f)) st[0] = 0;
    fclose(f);
    if (strncmp(st, "connected", 9)) continue;
    snprintf(p, sizeof p, "/sys/class/drm/%s/modes", e->d_name);
    ok = read_mode_file(p, w, h);
  }
  closedir(d);
  return ok;
}

static void detect_screen_geometry(void) {
  const char *w = getenv("KOTOR_W"), *h = getenv("KOTOR_H");
  int dw = 0, dh = 0;

  if (w && h && atoi(w) > 0 && atoi(h) > 0) {
    screen_width = atoi(w); screen_height = atoi(h);
    debugPrintf("screen: %dx%d (override KOTOR_W/KOTOR_H)\n",
                screen_width, screen_height);
    return;
  }
  if (probe_drm(&dw, &dh)) {
    screen_width = dw; screen_height = dh;
    debugPrintf("screen: %dx%d (conector DRM)\n", screen_width, screen_height);
    return;
  }
  if (read_mode_file("/sys/class/graphics/fb0/modes", &dw, &dh) ||
      read_mode_file("/sys/class/graphics/fb0/mode",  &dw, &dh)) {
    screen_width = dw; screen_height = dh;
    debugPrintf("screen: %dx%d (fb0)\n", screen_width, screen_height);
    return;
  }
  debugPrintf("screen: %dx%d (fallback compilado; drawable real nao respondeu)\n",
              screen_width, screen_height);
}

/* ---- entry ---------------------------------------------------------------- */
typedef int  (*sdl_main_fn)(int, char **);
typedef void (*mount_fn)(void *env, void *obj, void *jstr);
typedef void (*lifecycle_fn)(void *env, void *obj);

int main(int argc, char *argv[]) {
  (void)argc; (void)argv;
  setvbuf(stderr, NULL, _IONBF, 0);
  install_crash_handler();
  debugPrintf("=== Star Wars: KOTOR -> Mali-450 (Linux/SDL2/GLES2) ===\n");

  detect_screen_geometry();

  struct stat st;
  if (stat(SO_NAME, &st) < 0) { fprintf(stderr, "FATAL: missing %s in cwd\n", SO_NAME); return 1; }

  /* combined table: base shims + libm softfp thunks (module snapshots appended
   * as each dep loads). */
  g_comb_n = (int)dynlib_numfunctions;
  g_comb = malloc(sizeof(DynLibFunction) * (g_comb_n + softfp_table_count() + 8));
  memcpy(g_comb, dynlib_functions, sizeof(DynLibFunction) * g_comb_n);
  g_comb_n += softfp_fill_table(g_comb + g_comb_n);

  update_imports();
  jni_init();

  /* dependency order: leaves first, each becomes a symbol source for the next */
  if (load_module("libLzmaLib.so",     8,  1) < 0) return 1;
  if (load_module("libminiz.so",       8,  1) < 0) return 1;
  if (load_module("libfreetype.so",    16, 1) < 0) return 1;
  if (load_module("libfmod.so",        24, 1) < 0) return 1;
  load_module("libhidapi.so",          8,  1);   /* optional (native SDL handles pads) */
  if (load_module("libandroid_port.so",32, 1) < 0) return 1;
  kotor_set_android_compressed_tex(
      (void *)so_find_addr_safe("android_port_glCompressedTexImage2D"));
  /* FindFirstFileA/FindNextFileA fakes reportam fim de enumeracao no
   * last-error do layer Win32 da Aspyr (fix do freeze do Quick Save). */
  kotor_set_win32_set_last_error(
      (void *)so_find_addr_safe("_Z12SetLastErrorm"));
  /*
   * Bind the original Aspyr audio wrapper while libandroid_port is still the
   * current module, then replace only its entries in the combined table.  Its
   * own relocations remain untouched; libKOTOR, loaded next, gets transparent
   * diagnostic wrappers that always delegate to the native implementation.
   */
  kotor_bind_fmod_audio_system_api(
      (void *)so_find_addr_safe(
          "_ZN15FModAudioSystem11CreateSoundEPciPvmii"),
      (void *)so_find_addr_safe("_ZN15FModAudioSystem12ReleaseSoundEi"),
      (void *)so_find_addr_safe("_ZN15FModAudioSystem9PlaySoundEi"),
      (void *)so_find_addr_safe("_ZN15FModAudioSystem14GetSoundLengthEi"),
      (void *)so_find_addr_safe(
          "_ZN15FModAudioSystem18GetSoundSampleRateEi"),
      (void *)so_find_addr_safe(
          "_ZN15FModAudioSystem12CreateStreamEPcP9SDL_RWopsiiiii"),
      (void *)so_find_addr_safe("_ZN15FModAudioSystem11CloseStreamEm"),
      (void *)so_find_addr_safe("_ZN15FModAudioSystem10PlayStreamEmi"),
      (void *)so_find_addr_safe("_ZN15FModAudioSystem15GetStreamLengthEm"),
      (void *)so_find_addr_safe(
          "_ZN15FModAudioSystem19GetIsChannelPlayingEm"),
      (void *)so_find_addr_safe(
          "_ZN15FModAudioSystem26GetChannelPlaybackPositionEm"));
  kotor_install_fmod_audio_system_hooks(g_comb, g_comb_n);
  if (load_module(SO_NAME,             96, 1) < 0) return 1;

  debugPrintf("all modules loaded (%d combined symbols)\n", g_comb_n);

  sdl_main_fn sdl_main = (sdl_main_fn)so_find_addr_safe("SDL_main");
  mount_fn mountObb   = (mount_fn)so_find_addr_safe("Java_com_aspyr_kotor_KOTOR_mountObb");
  mount_fn mountPatch = (mount_fn)so_find_addr_safe("Java_com_aspyr_kotor_KOTOR_mountPatchObb");
  lifecycle_fn createMutex = (lifecycle_fn)so_find_addr_safe(
      "Java_com_aspyr_kotor_KOTOR_nativeCreateMutex");
  lifecycle_fn onResume = (lifecycle_fn)so_find_addr_safe(
      "Java_com_aspyr_kotor_KOTOR_nativeOnResume");
  debugPrintf("entry: SDL_main=%p mountObb=%p mountPatchObb=%p "
              "createMutex=%p onResume=%p\n",
              (void *)sdl_main, (void *)mountObb, (void *)mountPatch,
              (void *)createMutex, (void *)onResume);
  if (!sdl_main) { fprintf(stderr, "FATAL: SDL_main not found\n"); return 1; }

  /* seed the Aspyr-SDL surface geometry globals (the game also queries SDL). */
  extern int g_SDL_BufferGeometry_w, g_SDL_BufferGeometry_h;
  g_SDL_BufferGeometry_w = screen_width;
  g_SDL_BufferGeometry_h = screen_height;

  /* we are the game's main; SDL_main will do SDL_Init itself. */
  SDL_SetMainReady();

  /* KOTOR.onCreate() performs this native handshake before delegating to
   * SDLActivity.onCreate().  It creates the UI mutex/condition pair used by
   * native-to-Java callbacks; leaving them NULL can park a live loading loop
   * forever.  Once SDLActivity has a focused surface, KOTOR.onResume() clears
   * the native pause flag before the SDL main thread is allowed to run. */
  if (createMutex) {
    debugPrintf("nativeCreateMutex()\n");
    createMutex(fake_env, (void *)0x41435431);
  }
  if (onResume) {
    debugPrintf("nativeOnResume()\n");
    onResume(fake_env, (void *)0x41435431);
  }

  /* Aspyr Java handshake: mount the OBBs (ObbFile indexes the zip). */
  if (mountObb && access(OBB_MAIN, R_OK) == 0) {
    debugPrintf("mountObb(%s)\n", OBB_MAIN);
    mountObb(fake_env, (void *)0x41435431, jni_make_string(OBB_MAIN));
  } else {
    debugPrintf("WARN: %s missing or mountObb unresolved\n", OBB_MAIN);
  }
  if (mountPatch && access(OBB_PATCH, R_OK) == 0) {
    debugPrintf("mountPatchObb(%s)\n", OBB_PATCH);
    mountPatch(fake_env, (void *)0x41435431, jni_make_string(OBB_PATCH));
  }

  char *av[] = { (char *)"kotor", NULL };
  debugPrintf("calling SDL_main...\n");
  int rc = sdl_main(1, av);
  debugPrintf("SDL_main returned %d\n", rc);
  return rc;
}
