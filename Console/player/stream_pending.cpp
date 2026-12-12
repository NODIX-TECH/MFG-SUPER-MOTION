// stream_pending.cpp - the build before FFmpeg is in tools\ffmpeg: the stream command says so (stream.cpp replaces it).
#include "player.h"

int Stream(int argc, char **argv)
{
	(void)argc; (void)argv;
	Say("@error this build has no stream yet (FFmpeg not in Console\\tools\\ffmpeg)");
	return 5;
}
