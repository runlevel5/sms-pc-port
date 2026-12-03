// Short sound clips of the port's own (not the game's sound engine's): 16-bit mono PCM at any rate
// (or stereo, a movie's sound track for the scene played in its place: port_clip_play_stereo),
// played on top of the game's mix as each audio DMA block starts (platform/audio/ai.cpp, next to
// the streamed music), at the sound effects' volume (dsp_mixer.h). A few at once; a new one when
// all are busy takes the place of the oldest. Played for mods (audio->play_clip,
// ext/modapi/game/modapi_world.cpp). Nothing plays until one is asked for, so without them the
// mix is untouched.
#include "port_compat.h"
#include "dsp_mixer.h"

#include <mutex>
#include <stdint.h>

namespace {

struct Voice {
	const int16_t* pcm;
	int frames;
	double step; // the clip's samples a frame of output
	double at;   // where it is
	int gain;    // 256 = as recorded
	int stereo;  // 1: left and right interleaved (frames of two)
	unsigned age;
};

const int kVoices = 4;
Voice g_voices[kVoices];
unsigned g_age;
int g_rate = 32000; // the output's (set as blocks are mixed)
std::mutex g_mu;

} // namespace

// Play a clip (16-bit mono PCM, `frames` long at `rate`), louder or softer by gain (1 as recorded).
// The clip's memory must last (a constant).
static void play(const short* pcm, int frames, int rate, float gain, int stereo);
extern "C" void port_clip_play(const short* pcm, int frames, int rate, float gain) { play(pcm, frames, rate, gain, 0); }
// The same of a stereo clip: left and right interleaved, `frames` of them.
extern "C" void port_clip_play_stereo(const short* lr, int frames, int rate, float gain) { play(lr, frames, rate, gain, 1); }
// Stops a clip that is playing, by its memory.
extern "C" void port_clip_stop(const short* pcm)
{
	std::lock_guard<std::mutex> lk(g_mu);
	for (int i = 0; i < kVoices; i++)
		if (g_voices[i].pcm == (const int16_t*)pcm)
			g_voices[i].pcm = 0;
}

static void play(const short* pcm, int frames, int rate, float gain, int stereo)
{
	if (!pcm || frames <= 0 || rate <= 0)
		return;
	std::lock_guard<std::mutex> lk(g_mu);
	Voice* v = &g_voices[0];
	for (int i = 0; i < kVoices; i++) {
		if (!g_voices[i].pcm) {
			v = &g_voices[i];
			break;
		}
		if (g_voices[i].age < v->age)
			v = &g_voices[i];
	}
	v->pcm    = (const int16_t*)pcm;
	v->frames = frames;
	v->step   = (double)rate / (double)g_rate;
	v->at     = 0.0;
	v->gain   = (int)(gain * 256.0f);
	v->stereo = stereo;
	v->age    = ++g_age;
}

// Mixed into a block of the output (interleaved stereo, `frames` long at `outRate`).
extern "C" void port_clip_mix(int16_t* lr, size_t frames, uint32_t outRate)
{
	std::lock_guard<std::mutex> lk(g_mu);
	g_rate = (int)outRate;
	const int32_t sfx = port_dspmix_class_gain(PORT_DSPMIX_CLASS_SFX); // 1 << 15 full
	for (int k = 0; k < kVoices; k++) {
		Voice& v = g_voices[k];
		if (!v.pcm)
			continue;
		for (size_t i = 0; i < frames && lr; i++) {
			const int j = (int)v.at;
			if (j + 1 >= v.frames) {
				v.pcm = 0;
				break;
			}
			const double f = v.at - j;
			for (int c = 0; c < 2; c++) {
				const int16_t* p = v.stereo ? v.pcm + j * 2 + c : v.pcm + j;
				const int next   = v.stereo ? 2 : 1;
				int32_t s        = (int32_t)(p[0] + (p[next] - p[0]) * f);
				s                = (int32_t)((int64_t)s * v.gain >> 8);
				s                = (int32_t)((int64_t)s * sfx >> 15);
				int32_t m = lr[i * 2 + c] + s;
				lr[i * 2 + c] = (int16_t)(m > 32767 ? 32767 : m < -32768 ? -32768 : m);
			}
			v.at += v.step;
		}
	}
}
