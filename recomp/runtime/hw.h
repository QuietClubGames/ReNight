// ReNight's side of what the shared front end (frontend/, from ReBusters 2nd) asks of "the hardware":
// the frame counter, the arcade's operator settings, restarts and fatal errors.
#pragma once
#include <stdint.h>

uint32_t hw_frame_number(void);             // frames the game has shown so far
void hw_report(void);                       // end-of-run summary in the log (nothing yet)

// Evil Night's operator settings (its test menu), for the pause menu's System page. Not hooked up yet:
// hw_game_options_ready() stays false, so the menu leaves those rows out.
enum HwGameOption { GOPT_FREE_PLAY, GOPT_DIFFICULTY, GOPT_COIN, GOPT_CONTINUE, GOPT_VIOLENCE, GOPT_DEMO_SOUND,
                    GOPT_LANGUAGE, GOPT_CABINET_PLAYERS, GOPT_COUNT };
extern "C" {   // (the menu declares them this way too)
bool hw_game_options_ready(void);
int  hw_game_option_get(int option);        // -1 when not ready
void hw_game_option_set(int option, int value);
}

[[noreturn]] void hw_fatal(const char* fmt, ...);
extern void (*g_fatal_hook)(const char* message);
extern void (*g_reset_hook)(void);
[[noreturn]] void hw_power_on_reset(const char* why);
bool hw_fatal_claim(void);
bool hw_fatal_busy(void);
