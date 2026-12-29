// player.h - what the player's parts share (main.cpp: the commands, the app's lines; stream.cpp: the stream itself).
#pragma once
extern "C" {
#include <chiaki/log.h>
#include <chiaki/session.h>
}

// One line to the app on stdout ("@<what> ...").
void Say(const char *format, ...);
// libchiaki's log, said as "@log" lines.
void MakeLog(ChiakiLog *log);
// The regist key as libchiaki holds it, from the 32 hex digits the app keeps.
bool RegistKeyFromHex(const char *hex, char out[CHIAKI_SESSION_AUTH_SIZE]);
// mfgsm-console stream ... (stream.cpp)
int Stream(int argc, char **argv);
// mfgsm-console pad-test (pad.cpp)
int PadSelfTest();
