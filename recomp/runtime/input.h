// Player controls: mouse, keyboard + XInput gamepads -> the input ports and gun positions the HNG64
// I/O board reads.
#pragma once
#include <stdint.h>

// Beast Busters 2 cabinet (MAME INPUT_PORTS(hng64_shoot)), all buttons active low (0 = pressed):
//   IN0: P1 trigger 01, pump 02, bomb 04 | P2 trigger 10, pump 20, bomb 40
//   IN1: P3 trigger 01, pump 02, bomb 04 | start 1 10, start 2 20, start 3 40
//   IN2: coin 1-3 01/02/04, service 1-3 10/20/40, test 80
//   IN3: the developers' debug switches (all off = 0xFF); IN4-IN7: not connected (0xFF)
// The three guns are position guns: each is two 8-bit values read by the I/O board's ADC,
//   AN0/AN1 = P1 X/Y, AN2/AN3 = P2 X/Y, AN4/AN5 = P3 X/Y.
constexpr int GUN_PLAYERS = 3;
struct InputFrame {
    uint8_t port[8];
    uint8_t analog[8];
};

// Sample the host mouse/keyboard/gamepads. Called once per emulated frame (at vblank), so the game
// sees one consistent input state per frame. This is also the hook for replays and netplay.
void input_sample_frame(void);
const InputFrame& input_current(void);
void input_print_help(void);

// Replace host input with a script: "frame=control,control;frame=..." (see input.cpp).
void input_set_script(const char* script);

// Where each player is aiming, 0..1 across and down the arcade's 4:3 picture (for the crosshair the
// front end draws, and the menu). Valid after input_sample_frame.
void input_aim(int player, float* x, float* y);
