// pad.h - Native Windows controller support for Console Link (DualSense, DualSense Edge, DualShock 4 USB/BT, XInput, WinMM).
#pragma once

#include <cstdint>

extern "C" {
#include <chiaki/controller.h>
}

enum class PadKind
{
	None,
	XInput,
	DualSense,
	DualShock4,
	Generic
};

struct PadOutputState
{
	uint8_t rumble_left = 0;
	uint8_t rumble_right = 0;
	bool has_led = false;
	uint8_t led_r = 0;
	uint8_t led_g = 0;
	uint8_t led_b = 0;
	bool has_triggers = false;
	uint8_t trig_left_type = 0;
	uint8_t trig_right_type = 0;
	uint8_t trig_left[10] = {};
	uint8_t trig_right[10] = {};
};

void PadInit();
void PadShutdown();

// Scans HID interfaces once for Sony DualSense (0x0CE6) or DualSense Edge (0x0DF2).
bool PadHasDualSense();

// Polls active controller(s) without blocking. menu_combo_pressed edge-triggers on PS+Options / Guide+Start.
bool PadPoll(ChiakiControllerState &out, bool &menu_combo_pressed, PadKind &active_kind);

void PadSetRumble(uint8_t left, uint8_t right);
void PadSetLed(uint8_t r, uint8_t g, uint8_t b);
void PadSetTriggerEffects(uint8_t type_left, const uint8_t left[10], uint8_t type_right, const uint8_t right[10]);

// Automated deterministic self-test + live controller enumeration probe ("mfgsm-console pad-test").
int PadSelfTest();

// Lightweight 120 Hz native Windows HID/XInput/WinMM bridge ("mfgsm-console pad-bridge") for Xbox Remote Play.
int PadBridgeRun();
