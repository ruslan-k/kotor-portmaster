#include <SDL2/SDL.h>

/* SDL_ResetHint was added after the SDL2 version available in Debian Buster.
 * The PortMaster runtime only needs the documented reset-to-default behavior. */
void SDL_ResetHint(const char *name) {
  (void)SDL_SetHint(name, NULL);
}