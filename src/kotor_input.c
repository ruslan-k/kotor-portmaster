/*
 * KOTOR controller normalization for the 0810:0001 Twin PS2/USB Gamepad.
 *
 * The Android KOTOR binary consumes SDL_JOY* events directly and assumes the
 * standardized Android/Xbox order.  SDL_GAMECONTROLLERCONFIG alone cannot
 * change those raw joystick event indices, so this small LD_PRELOAD boundary
 * translates only the affected VID/PID before the events reach the game.
 *
 * MIT license.
 */
#include <SDL2/SDL.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef int (*sdl_poll_event_fn)(SDL_Event *);

/* Perfis de pad que precisam de traducao. O jogo Android le SDL_JOY* cru, e
 * cada pad fisico entrega uma ordem de indices diferente. */
enum pad_profile {
  PAD_NONE = 0,
  PAD_TWIN,  /* 0810:0001 Twin PS2/USB (NextOS Mali-450) */
  PAD_GO     /* 484b:1100 "GO-Super Gamepad" (R36S/R36T, odroidgo3-joypad) */
};

static sdl_poll_event_fn real_SDL_PollEvent;
static SDL_JoystickID cached_instance = -1;
static int cached_profile;
static SDL_JoystickID hat_instance = -1;
static Uint8 hat_state;
static SDL_Event queued_hat_events[8];
static unsigned queued_hat_head;
static unsigned queued_hat_count;
static int input_fifo_fd = -2;
static int injected_release_button = -1;
static int injected_center_axis = -1;
static Uint32 injected_release_at;
static Uint8 back_down;
static Uint8 start_down;

static int remap_enabled(void) {
  const char *value = getenv("KOTOR_INPUT_REMAP");
  return !value || strcmp(value, "0") != 0;
}

static int pad_profile(SDL_JoystickID instance) {
  const char *forced = getenv("KOTOR_INPUT_REMAP");
  if (forced && strcmp(forced, "force") == 0)
    return PAD_TWIN;
  if (!remap_enabled())
    return PAD_NONE;

  if (instance == cached_instance)
    return cached_profile;

  cached_instance = instance;
  cached_profile = PAD_NONE;

  SDL_Joystick *joystick = SDL_JoystickFromInstanceID(instance);
  if (!joystick)
    return PAD_NONE;

  const SDL_JoystickGUID guid = SDL_JoystickGetGUID(joystick);
  /* GUID do SDL no Linux: vendor em 4..5 e product em 8..9, little-endian.
   * Os quatro primeiros bytes variam entre builds do SDL e nao servem. */
  if (guid.data[4] == 0x10 && guid.data[5] == 0x08 &&
      guid.data[8] == 0x01 && guid.data[9] == 0x00)
    cached_profile = PAD_TWIN;
  else if (guid.data[4] == 0x4b && guid.data[5] == 0x48 &&
           guid.data[9] == 0x11 &&
           (guid.data[8] == 0x00 || guid.data[8] == 0x01))
    /* 0x1100 = GO-Super (R36S/ArkOS); 0x1101 = retrogame_joypad
     * (muOS H700, ROCKNIX RG DS) — mesmo driver de kernel, mesma ordem
     * de botoes/TRIGGER_HAPPY, so muda o product id. */
    cached_profile = PAD_GO;
  return cached_profile;
}

static int is_0810_0001(SDL_JoystickID instance) {
  return pad_profile(instance) == PAD_TWIN;
}

static Uint8 normalized_button(Uint8 physical) {
  static const Uint8 map[12] = {
      SDL_CONTROLLER_BUTTON_Y,              /* b0: Y */
      SDL_CONTROLLER_BUTTON_B,              /* b1: B */
      SDL_CONTROLLER_BUTTON_A,              /* b2: A */
      SDL_CONTROLLER_BUTTON_X,              /* b3: X */
      SDL_CONTROLLER_BUTTON_INVALID,        /* b4: LT -> axis 4 */
      SDL_CONTROLLER_BUTTON_INVALID,        /* b5: RT -> axis 5 */
      SDL_CONTROLLER_BUTTON_LEFTSHOULDER,   /* b6: LB */
      SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,  /* b7: RB */
      SDL_CONTROLLER_BUTTON_BACK,           /* b8: Select/Back */
      SDL_CONTROLLER_BUTTON_START,          /* b9: Start */
      SDL_CONTROLLER_BUTTON_LEFTSTICK,      /* b10: L3 */
      SDL_CONTROLLER_BUTTON_RIGHTSTICK,     /* b11: R3 */
  };

  return physical < SDL_arraysize(map) ? map[physical] : physical;
}

static void button_to_trigger_axis(SDL_Event *event, Uint8 axis) {
  const Uint32 type = event->type;
  const Uint32 timestamp = event->jbutton.timestamp;
  const SDL_JoystickID which = event->jbutton.which;
  const Sint16 value = type == SDL_JOYBUTTONDOWN ? 32767 : 0;

  memset(event, 0, sizeof(*event));
  event->jaxis.type = SDL_JOYAXISMOTION;
  event->jaxis.timestamp = timestamp;
  event->jaxis.which = which;
  event->jaxis.axis = axis;
  event->jaxis.value = value;
}

/*
 * "GO-Super Gamepad" (R36S/R36T, driver odroidgo3-joypad, 484b:1100).
 * Sem HAT: o D-pad vem como botao. A ordem abaixo e a declarada pelo proprio
 * firmware em gamecontrollerdb (a:b1,b:b0,dpup:b8,...), entao o port se
 * comporta igual a qualquer outro jogo do aparelho.
 */
static Uint8 go_normalized_button(Uint8 physical) {
  static const Uint8 map[17] = {
      SDL_CONTROLLER_BUTTON_B,              /* b0  BTN_SOUTH  -> B */
      SDL_CONTROLLER_BUTTON_A,              /* b1  BTN_EAST   -> A */
      SDL_CONTROLLER_BUTTON_X,              /* b2  BTN_NORTH  -> X */
      SDL_CONTROLLER_BUTTON_Y,              /* b3  BTN_WEST   -> Y */
      SDL_CONTROLLER_BUTTON_LEFTSHOULDER,   /* b4  BTN_TL     -> L1 */
      SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,  /* b5  BTN_TR     -> R1 */
      SDL_CONTROLLER_BUTTON_INVALID,        /* b6  BTN_TL2    -> eixo 4 */
      SDL_CONTROLLER_BUTTON_INVALID,        /* b7  BTN_TR2    -> eixo 5 */
      SDL_CONTROLLER_BUTTON_DPAD_UP,        /* b8 */
      SDL_CONTROLLER_BUTTON_DPAD_DOWN,      /* b9 */
      SDL_CONTROLLER_BUTTON_DPAD_LEFT,      /* b10 */
      SDL_CONTROLLER_BUTTON_DPAD_RIGHT,     /* b11 */
      SDL_CONTROLLER_BUTTON_BACK,           /* b12 TH1 -> SELECT */
      SDL_CONTROLLER_BUTTON_START,          /* b13 TH2 -> START */
      SDL_CONTROLLER_BUTTON_LEFTSTICK,      /* b14 TH3 -> L3 */
      SDL_CONTROLLER_BUTTON_RIGHTSTICK,     /* b15 TH4 -> R3 */
      SDL_CONTROLLER_BUTTON_GUIDE,          /* b16 TH5 -> guide */
  };

  return physical < SDL_arraysize(map) ? map[physical]
                                       : SDL_CONTROLLER_BUTTON_INVALID;
}

static void queue_hat_button(const SDL_JoyHatEvent *source, Uint8 button,
                             Uint32 type) {
  if (queued_hat_count >= SDL_arraysize(queued_hat_events))
    return;
  const unsigned slot =
      (queued_hat_head + queued_hat_count) % SDL_arraysize(queued_hat_events);
  SDL_Event *event = &queued_hat_events[slot];
  memset(event, 0, sizeof(*event));
  event->jbutton.type = type;
  event->jbutton.timestamp = source->timestamp;
  event->jbutton.which = source->which;
  event->jbutton.button = button;
  event->jbutton.state =
      type == SDL_JOYBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
  queued_hat_count++;
}

static int translate_hat_event(SDL_Event *event) {
  if (event->type != SDL_JOYHATMOTION ||
      !is_0810_0001(event->jhat.which))
    return 0;

  if (hat_instance != event->jhat.which) {
    hat_instance = event->jhat.which;
    hat_state = SDL_HAT_CENTERED;
  }

  static const struct {
    Uint8 mask;
    Uint8 android_button;
  } directions[] = {
      {SDL_HAT_UP, SDL_CONTROLLER_BUTTON_DPAD_UP},
      {SDL_HAT_DOWN, SDL_CONTROLLER_BUTTON_DPAD_DOWN},
      {SDL_HAT_LEFT, SDL_CONTROLLER_BUTTON_DPAD_LEFT},
      {SDL_HAT_RIGHT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT},
  };

  const Uint8 old_state = hat_state;
  const Uint8 new_state = event->jhat.value;
  hat_state = new_state;

  /* Release old directions before pressing new ones so diagonals and direct
   * up<->down transitions have the same ordering as Android gamepads. */
  for (unsigned i = 0; i < SDL_arraysize(directions); ++i) {
    if ((old_state & directions[i].mask) &&
        !(new_state & directions[i].mask))
      queue_hat_button(&event->jhat, directions[i].android_button,
                       SDL_JOYBUTTONUP);
  }
  for (unsigned i = 0; i < SDL_arraysize(directions); ++i) {
    if (!(old_state & directions[i].mask) &&
        (new_state & directions[i].mask))
      queue_hat_button(&event->jhat, directions[i].android_button,
                       SDL_JOYBUTTONDOWN);
  }

  if (!queued_hat_count)
    return 0;
  *event = queued_hat_events[queued_hat_head];
  queued_hat_head =
      (queued_hat_head + 1) % SDL_arraysize(queued_hat_events);
  queued_hat_count--;
  return 1;
}

/* Optional test boundary. It is completely dormant in normal launches and
 * lets an SSH test drive the native menu without attaching a debugger or
 * creating a second SDL joystick. Each byte written to the named FIFO is one
 * standardized Android-controller button: a/b/x/y/u/d/l/r. */
static int poll_injected_event(SDL_Event *event) {
  const char *path = getenv("KOTOR_INPUT_FIFO");
  if (!path || !path[0] || !event)
    return 0;

  const SDL_JoystickID which = SDL_JoystickGetDeviceInstanceID(0);
  if (which < 0)
    return 0;

  Uint8 button;
  Uint32 type;
  if (injected_release_button >= 0 || injected_center_axis >= 0) {
    if (!SDL_TICKS_PASSED(SDL_GetTicks(), injected_release_at))
      return 0;
    if (injected_center_axis >= 0) {
      const Uint8 axis = (Uint8)injected_center_axis;
      injected_center_axis = -1;
      memset(event, 0, sizeof(*event));
      event->jaxis.type = SDL_JOYAXISMOTION;
      event->jaxis.timestamp = SDL_GetTicks();
      event->jaxis.which = which;
      event->jaxis.axis = axis;
      event->jaxis.value = 0;
      return 1;
    }
    button = (Uint8)injected_release_button;
    injected_release_button = -1;
    type = SDL_JOYBUTTONUP;
  } else {
    if (input_fifo_fd == -2)
      input_fifo_fd = open(path, O_RDONLY | O_NONBLOCK);
    if (input_fifo_fd < 0)
      return 0;

    char command;
    for (;;) {
      if (read(input_fifo_fd, &command, 1) != 1)
        return 0;
      Sint16 axis_value = 0;
      Uint8 axis = 0;
      if (command == 'U' || command == 'D') {
        axis = 1;
        axis_value = command == 'U' ? -32767 : 32767;
      } else if (command == 'L' || command == 'R') {
        axis = 0;
        axis_value = command == 'L' ? -32767 : 32767;
      }
      if (axis_value) {
        memset(event, 0, sizeof(*event));
        event->jaxis.type = SDL_JOYAXISMOTION;
        event->jaxis.timestamp = SDL_GetTicks();
        event->jaxis.which = which;
        event->jaxis.axis = axis;
        event->jaxis.value = axis_value;
        injected_center_axis = axis;
        injected_release_at = SDL_GetTicks() + 300;
        return 1;
      }
      switch (command) {
        case 'a': button = SDL_CONTROLLER_BUTTON_A; break;
        case 'b': button = SDL_CONTROLLER_BUTTON_B; break;
        case 'x': button = SDL_CONTROLLER_BUTTON_X; break;
        case 'y': button = SDL_CONTROLLER_BUTTON_Y; break;
        case 'u': button = SDL_CONTROLLER_BUTTON_DPAD_UP; break;
        case 'd': button = SDL_CONTROLLER_BUTTON_DPAD_DOWN; break;
        case 'l': button = SDL_CONTROLLER_BUTTON_DPAD_LEFT; break;
        case 'r': button = SDL_CONTROLLER_BUTTON_DPAD_RIGHT; break;
        case 's': button = SDL_CONTROLLER_BUTTON_START; break;
        case 'k': button = SDL_CONTROLLER_BUTTON_BACK; break;
        default: continue;
      }
      break;
    }
    injected_release_button = button;
    injected_release_at = SDL_GetTicks() + 120;
    type = SDL_JOYBUTTONDOWN;
  }

  memset(event, 0, sizeof(*event));
  event->jbutton.type = type;
  event->jbutton.timestamp = SDL_GetTicks();
  event->jbutton.which = which;
  event->jbutton.button = button;
  event->jbutton.state =
      type == SDL_JOYBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
  return 1;
}

static void normalize_event(SDL_Event *event) {
  if (translate_hat_event(event))
    return;

  int profile;
  if (event->type == SDL_JOYAXISMOTION)
    profile = pad_profile(event->jaxis.which);
  else if (event->type == SDL_JOYBUTTONDOWN ||
           event->type == SDL_JOYBUTTONUP)
    profile = pad_profile(event->jbutton.which);
  else
    return;

  if (profile == PAD_NONE)
    return;

  if (event->type == SDL_JOYAXISMOTION) {
    /* TWIN: a2/a3 sao right-Y/right-X e o KOTOR Android espera X/Y.
     * GO: o firmware ja declara leftx:a0 lefty:a1 rightx:a2 righty:a3,
     * que e exatamente a ordem do Android -> nao mexer. */
    if (profile == PAD_TWIN) {
      if (event->jaxis.axis == 2)
        event->jaxis.axis = 3;
      else if (event->jaxis.axis == 3)
        event->jaxis.axis = 2;
    }
    return;
  }

  const Uint8 physical = event->jbutton.button;
  const Uint8 pressed = event->type == SDL_JOYBUTTONDOWN;
  const Uint8 back_physical = profile == PAD_GO ? 12 : 8;
  const Uint8 start_physical = profile == PAD_GO ? 13 : 9;

  if (physical == back_physical)
    back_down = pressed;
  else if (physical == start_physical)
    start_down = pressed;

  if (pressed && back_down && start_down) {
    memset(event, 0, sizeof(*event));
    event->type = SDL_QUIT;
    back_down = 0;
    start_down = 0;
    return;
  }

  /* Os dois pads expoem L2/R2 como botao; o caminho SDL do Android que o
   * KOTOR usa expoe como eixo de gatilho 4/5. */
  if (profile == PAD_GO) {
    if (physical == 6 || physical == 7) {
      button_to_trigger_axis(event, physical == 6 ? 4 : 5);
      return;
    }
    event->jbutton.button = go_normalized_button(physical);
    return;
  }

  if (physical == 4 || physical == 5) {
    button_to_trigger_axis(event, physical);
    return;
  }

  event->jbutton.button = normalized_button(physical);
}

int SDL_PollEvent(SDL_Event *event) {
  if (!real_SDL_PollEvent)
    real_SDL_PollEvent =
        (sdl_poll_event_fn)dlsym(RTLD_NEXT, "SDL_PollEvent");
  if (!real_SDL_PollEvent)
    return 0;

  if (poll_injected_event(event))
    return 1;

  if (event && queued_hat_count) {
    *event = queued_hat_events[queued_hat_head];
    queued_hat_head =
        (queued_hat_head + 1) % SDL_arraysize(queued_hat_events);
    queued_hat_count--;
    return 1;
  }

  const int result = real_SDL_PollEvent(event);
  if (result && event)
    normalize_event(event);
  return result;
}
