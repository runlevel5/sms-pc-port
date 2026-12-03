// Live cutscenes (ext/livecutscene/README.md): with SMS_LIVE_CUTSCENES=1, a
// streaming movie the stage asks for is played as a scene in the stage, with
// the stage's own models, instead of as its video.
//
// A proof of concept with one scene: Gooper Blooper breaking out of the
// containers in Ricco Harbor's first episode (demogeso.thp, movie 10). The
// tentacle that gives way asks for the movie (TBGTentacle::checkDamage,
// TMarDirector::fireStreamingMovie); the streamingMovie hook takes it, the
// scene plays where Mario stands, and the stage the movie led to (0x3B, the
// fight) is asked for when it ends.
//
// The scene follows the movie shot for shot on the movie's clock (frames at 30
// a second): the camera through the camera hook, the containers and the boss
// moved after each tick's movement, the controller taken away meanwhile (A or
// START skips). Mario's part is two animations of the scene's own, read from
// files (tools/livecutscene/make_anims.py makes them from the poses in
// ext/livecutscene/anims/).
#include "port_ext.h"
#include "port_framerate.h"
#include "port_menu_draw.h"

#include <time.h>

#include <Camera/Camera.hpp>
#include <Camera/CameraShake.hpp>
#include <Enemy/BossGesso.hpp>
#include <Enemy/BossGessoTentacle.hpp>
#include <Enemy/Conductor.hpp>
#include <Enemy/EnemyManager.hpp>
#include <Enemy/Spline.hpp>
#include <GC2D/BoundPane.hpp>
#include <GC2D/ConsoleStr.hpp>
#include <GC2D/GCConsole2.hpp>
#include <M3DUtil/M3UModelMario.hpp>
#include <M3DUtil/MActor.hpp>
#include <MSound/MSound.hpp>
#include <MSound/MSoundSE.hpp>
#include <MSound/MSoundBGM.hpp>
#include <MarioUtil/RumbleMgr.hpp>
#include <MarioUtil/ScreenUtil.hpp>
#include <MarioUtil/ShadowUtil.hpp>
#include <MoveBG/MapObjBase.hpp>
#include <Player/Mario.hpp>
#include <Player/MarioAccess.hpp>
#include <Strategic/HitActor.hpp>
#include <Strategic/LiveManager.hpp>
#include <Strategic/ObjModel.hpp>
#include <Strategic/Strategy.hpp>
#include <System/Application.hpp>
#include <System/MarDirector.hpp>
#include <System/Particles.hpp>
#include <JSystem/J2D/J2DOrthoGraph.hpp>
#include <JSystem/J2D/J2DPane.hpp>
#include <JSystem/J3D/J3DGraphAnimator/J3DAnimation.hpp>
#include <JSystem/J3D/J3DGraphAnimator/J3DModel.hpp>
#include <JSystem/J3D/J3DGraphBase/J3DMaterial.hpp>
#include <JSystem/J3D/J3DGraphBase/J3DShape.hpp>
#include <JSystem/J3D/J3DGraphBase/J3DTexture.hpp>
#include <JSystem/J3D/J3DGraphBase/J3DSys.hpp>
#include <JSystem/J3D/J3DGraphLoader/J3DModelLoader.hpp>
#include <JSystem/JKernel/JKRFileLoader.hpp>
#include <JSystem/JKernel/JKRHeap.hpp>
#include <JSystem/JParticle/JPAEmitter.hpp>
#include <JSystem/J3D/J3DGraphLoader/J3DAnmLoader.hpp>
#include <JSystem/JDrama/JDRNameRefGen.hpp>
#include <dolphin/dvd.h>
#include <dolphin/gx.h>
#include <dolphin/thp.h>
#include <dolphin/mtx.h>
#include <dolphin/pad.h>
#include <dolphin/vi.h>
#include <dolphin/os.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace PortMenu;

extern const char* bgeso_bastable[]; // Enemy/bossgesso.cpp

extern "C" uint32_t GXPC_FrameCount(void) __attribute__((weak));

namespace {

typedef JGeometry::TVec3<f32> Vec3;

enum {
	MOVIE_GESO     = 10,   // demogeso.thp
	AREA_RICCO     = 3,
	STAGE_GESO     = 0x3B, // the fight the movie leads to
	// TBossGesso::mAttackMode while the scene has the boss: none of the game's
	// (0 to 7), so moveObject attacks with nothing and perform draws the body.
	ASTATE_SCENE   = 8,
};

// The scene runs on the movie's clock: frames at 30 a second, whatever rate
// the game draws at (demogeso.thp is 314 of them). The movie's cuts:
enum {
	F_CRATE     = 65,  // close on the cracked crate
	F_BURST     = 72,  // the containers give; the boss goes up
	F_SKY       = 76,  // the boss in the sky, from the quay
	F_MARIO_UP  = 140, // Mario from above, looking up at it
	F_SKY2      = 155, // the boss again, at its highest
	F_MARIO_UP2 = 170, // Mario from above, nearer
	F_FALL      = 185, // the boss coming down
	F_MARIO_SIDE = 195, // Mario close, its shadow over him: he ducks
	F_FALL2     = 203,
	F_MARIO_BACK = 210, // Mario from behind, turned from it and crouching
	F_LAND      = 217, // the boss comes down behind him
	F_BOSS      = 247, // the boss, low on the quay
	F_FADE      = 308, // to black, in five frames
	F_END       = 314, // the fight's stage is asked for
	// Mario's part
	F_LOOK_UP   = 112, // he looks up (unseen until F_MARIO_UP)
	F_DUCK      = 195, // he ducks under it, turning from the containers
	F_TUMBLED   = 124, // the boss has stopped spinning, near the top
	F_STAR      = 122, // its tentacles out all round it, at the top
	F_LENS      = 91,  // a side of the crate over the whole lens, two frames
	F_THROWN    = 228, // the stack goes up
	F_BLOWN     = 229, // the landing's blast takes him off his feet
};
const f32 kShake = 38.0f;     // how far the landing throws the camera
const f32 kBlur = 0.6f;       // how much of the picture before stays in the landing shot's
const f32 kBlurReach = 0.07f; // and how far out from the middle it is drawn
const f32 kApex = 10400.0f; // how high the boss goes
const f32 kSlow = 0.4f; // the clock's rate in the landing's shot
const f32 kLean = 55.0f; // how far the boss leans over as it comes down, degrees
const f32 kBlown = 320.0f; // how far the blast throws Mario

int s_on = -1;        // the scene's own options are read (on()'s first call)
f32 s_testAt = -1.0f; // SMS_LIVE_CUTSCENE_TEST: seconds into Ricco's episode 1
f32 s_mouthU = 0.5f, s_mouthV = 0.6f, s_mouthRU = 0.12f, s_mouthRV = 0.17f; // SMS_LIVE_CUTSCENE_MOUTH
// the last shot: the eye and where it looks (each out, side, up of where the boss is), the lens, the picture's
// tip, the boss's lean forward, over and round (SMS_LIVE_CUTSCENE_SHOT11)
f32 s_shot11[11] = { 1250.0f, -420.0f, 28.0f, 0.0f, 120.0f, 300.0f, 36.0f, -5.0f, 0.0f, -8.0f, 0.0f };
f32 s_tilt8 = 520.0f; // SMS_LIVE_CUTSCENE_TILT8: how far the camera's aim is left over the boss by shot 8's end
f32 s_thick[3] = { 1.7f, 2.2f, 1.8f }; // SMS_LIVE_CUTSCENE_THICK: the tentacles in the fall, looped, and arched
f32 s_fan[2]  = { 25.0f, 90.0f }; // SMS_LIVE_CUTSCENE_FAN: the star's inner and outer arms, degrees round from the middle of the four
bool s_fanLogged;
f32 s_swirl   = 2.0f;            // and how far a joint is swept round, for the body's spin
f32 s_arch[3] = { 60.0f, 25.0f, 2.6f };                 // SMS_LIVE_CUTSCENE_ARCH: pitch, bend, length
f32 s_loop[3] = { 20.0f, 25.0f, 2.2f };                 // SMS_LIVE_CUTSCENE_LOOPS: pitch, bend, length
// the eye, where the boss starts and ends (each out, side, up of where it lands), the lens, aim over it, its lean
f32 s_shot8[12] = { 1250.0f, 150.0f, 60.0f, 0.0f, 150.0f, 1546.0f, 350.0f, 150.0f, 900.0f, 60.0f, 250.0f, 0.0f }; // SMS_LIVE_CUTSCENE_SHOT8
f32 s_tentaclePitch = -30.0f, s_tentacleBend = 15.0f, s_tentacleLen = 0.8f; // SMS_LIVE_CUTSCENE_TENTACLES
bool s_debug;         // SMS_LIVE_CUTSCENE_DEBUG
// SMS_LIVE_CUTSCENE_CAM=out,side,up,fovy: one camera for the whole scene, at
// that place by Mario and on his chest (to see a pose being made)
bool s_fixedCam;
f32 s_camOut, s_camSide, s_camUp, s_camFovy;

f32 s_slowFps;     // SMS_LIVE_CUTSCENE_FPS: frames drawn a second while the scene plays
bool s_playing;
bool s_left;       // the fight's stage was asked for
f32 s_frame;       // the scene's frame now, at 30 a second
int s_stageTicks;  // ticks of this stage, for SMS_LIVE_CUTSCENE_TEST
bool s_skip;       // A or START pressed
// SMS_LIVE_CUTSCENE_DEBUG: the scene's clock against the others
int s_ticks;
OSTime s_startTime;
uint32_t s_startFrame;

TBossGesso* s_boss;
TMapObjBase* s_container;
Vec3 s_containerAt; // where the containers stood
Vec3 s_face;        // the foot of the side of the stack the tentacle hangs out of
Vec3 s_out;         // unit vector on the ground, out of that side along the quay
Vec3 s_landAt;      // where the boss comes down
Vec3 s_marioAt;     // where Mario stands
Vec3 s_viewEye, s_viewAt; // the camera's, as camera() last made them
bool s_burst, s_landed, s_raised;

extern "C" int port_live_cutscenes; // platform/port_runtime.cpp
// How thick the boss's tentacles are drawn, of their own (TBGTentacleMtxCalc::calc
// has it by a patch, zzzzz-ext-38): the movie's are thick where it comes down.
extern "C" float port_bg_tentacle_thick;
float port_bg_tentacle_thick = 1.0f;

bool on()
{
	if (s_on < 0) {
		s_on = 1;
		const char* t = getenv("SMS_LIVE_CUTSCENE_TEST");
		if (t && *t)
			s_testAt = (f32)atof(t);
		const char* d = getenv("SMS_LIVE_CUTSCENE_DEBUG");
		s_debug       = d && *d && strcmp(d, "0");
		if (const char* s11 = getenv("SMS_LIVE_CUTSCENE_SHOT11"))
			for (int i = 0; i < 11 && s11; ++i) {
				s_shot11[i] = (f32)atof(s11);
				s11         = strchr(s11, ',');
				if (s11)
					++s11;
			}
		if (const char* t8 = getenv("SMS_LIVE_CUTSCENE_TILT8"))
			s_tilt8 = (f32)atof(t8);
		if (const char* th = getenv("SMS_LIVE_CUTSCENE_THICK"))
			sscanf(th, "%f,%f,%f", &s_thick[0], &s_thick[1], &s_thick[2]);
		if (const char* fn = getenv("SMS_LIVE_CUTSCENE_FAN"))
			sscanf(fn, "%f,%f,%f", &s_fan[0], &s_fan[1], &s_swirl);
		if (const char* ar = getenv("SMS_LIVE_CUTSCENE_ARCH"))
			sscanf(ar, "%f,%f,%f", &s_arch[0], &s_arch[1], &s_arch[2]);
		if (const char* lp = getenv("SMS_LIVE_CUTSCENE_LOOPS"))
			sscanf(lp, "%f,%f,%f", &s_loop[0], &s_loop[1], &s_loop[2]);
		if (const char* s8 = getenv("SMS_LIVE_CUTSCENE_SHOT8"))
			for (int i = 0; i < 12 && s8; ++i) {
				s_shot8[i] = (f32)atof(s8);
				s8         = strchr(s8, ',');
				if (s8)
					++s8;
			}
		if (const char* tn = getenv("SMS_LIVE_CUTSCENE_TENTACLES"))
			sscanf(tn, "%f,%f,%f", &s_tentaclePitch, &s_tentacleBend, &s_tentacleLen);
		if (const char* mth = getenv("SMS_LIVE_CUTSCENE_MOUTH"))
			sscanf(mth, "%f,%f,%f,%f", &s_mouthU, &s_mouthV, &s_mouthRU, &s_mouthRV);
		const char* c = getenv("SMS_LIVE_CUTSCENE_CAM");
		const char* f = getenv("SMS_LIVE_CUTSCENE_FPS");
		if (f && atof(f) > 0)
			s_slowFps = (f32)atof(f);
		s_fixedCam    = c && sscanf(c, "%f,%f,%f,%f", &s_camOut, &s_camSide, &s_camUp, &s_camFovy) == 4;
	}
	// the Gameplay settings' Live Cutscenes (SMS_LIVE_CUTSCENES, live_cutscenes in
	// settings.txt): changed in the pause menu it counts from the next movie, and
	// a scene that is playing plays on
	return port_live_cutscenes || s_playing;
}

f32 clamp01(f32 x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }
// 0 to 1 over the frames a..b, eased at both ends
f32 ease(f32 a, f32 b)
{
	const f32 x = clamp01((s_frame - a) / (b - a));
	return x * x * (3.0f - 2.0f * x);
}
Vec3 mix(const Vec3& a, const Vec3& b, f32 k)
{
	return Vec3(a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k, a.z + (b.z - a.z) * k);
}
// A point by `base`: `out` along the quay, `side` to its right, `up`.
Vec3 by(const Vec3& base, f32 out, f32 side, f32 up)
{
	return Vec3(base.x + s_out.x * out - s_out.z * side, base.y + up, base.z + s_out.z * out + s_out.x * side);
}

// The stage's Gooper Blooper, whatever its scene file calls it: the actor
// whose sound table is the boss's.
TBossGesso* findBoss()
{
	if (!gpConductor)
		return nullptr;
	JGadget::TList<TEnemyManager*>::iterator it = gpConductor->unk20.begin();
	for (; it != gpConductor->unk20.end(); ++it) {
		TEnemyManager* mgr = *it;
		if (mgr->getObjNum() > 0 && mgr->getObj(0) && mgr->getObj(0)->getBasNameTable() == bgeso_bastable)
			return (TBossGesso*)mgr->getObj(0);
	}
	return nullptr;
}

// ------------------------------------------------------------------ the movie's sound
// The movie's own sound track plays under the scene, which keeps its frames:
// read from the movie on the disc (its ADPCM frames, decoded by the SDK's own
// THPAudioDecode) when Ricco's first episode is set up, and played as one clip
// of the port's (platform/audio/port_clips.cpp), at the sound effects' volume.
// With it the scene makes no sounds of its own.
extern "C" void port_clip_play_stereo(const short* lr, int frames, int rate, float gain);
extern "C" void port_clip_stop(const short* pcm);
short* s_track;      // left and right interleaved
int s_trackFrames, s_trackRate;
bool s_trackOn;      // playing under this scene

u32 be32(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

void loadTrack()
{
	static bool tried;
	if (tried)
		return;
	tried = true;
	const char* off = getenv("SMS_LIVE_CUTSCENE_TRACK");
	if (off && !strcmp(off, "0"))
		return;
	DVDFileInfo file;
	if (!DVDOpen((char*)"/data/demogeso.thp", &file))
		return;
	const u32 size = file.length;
	u8* thp        = (u8*)malloc((size + 31) & ~31u);
	const bool got = thp && DVDReadPrio(&file, thp, (s32)((size + 31) & ~31u), 0, 2) >= (s32)size;
	DVDClose(&file);
	if (got && size > 0x40 && be32(thp) == 0x54485000) {
		const u32 version = be32(thp + 4), maxSamples = be32(thp + 0xc), frames = be32(thp + 0x14);
		u32 frameSize = be32(thp + 0x18), at = be32(thp + 0x28);
		const u8* comps = thp + be32(thp + 0x20);
		const u32 ncomp = be32(comps);
		// the components' own records follow their sixteen types: the picture's, then the sound's
		const u8* info = comps + 20;
		int audio      = -1;
		u32 samples = 0;
		for (u32 c = 0; c < ncomp && c < 16; ++c) {
			if (comps[4 + c] == 1) {
				audio         = (int)c;
				s_trackRate   = (int)be32(info + 4);
				samples       = be32(info + 8);
				break;
			}
			info += version >= 0x11000 ? 12 : 8;
		}
		short* tmp = audio >= 0 && samples ? (short*)malloc((maxSamples + 64) * 2 * sizeof(short)) : nullptr;
		s_track    = tmp ? (short*)malloc((samples + maxSamples + 64) * 2 * sizeof(short)) : nullptr;
		for (u32 f = 0; s_track && f < frames && at + 8 + ncomp * 4 <= size && at + frameSize <= size; ++f) {
			const u8* frame = thp + at;
			const u8* data  = frame + 8 + ncomp * 4;
			for (int c = 0; c < audio; ++c)
				data += be32(frame + 8 + c * 4);
			const u32 n = THPAudioDecode(tmp, (u8*)data, 0);
			for (u32 i = 0; i < n && (u32)s_trackFrames < samples; ++i) {
				// the decoder's are right then left
				s_track[s_trackFrames * 2]     = tmp[i * 2 + 1];
				s_track[s_trackFrames * 2 + 1] = tmp[i * 2];
				++s_trackFrames;
			}
			at += frameSize;
			frameSize = be32(frame);
		}
		free(tmp);
	}
	free(thp);
	if (s_debug) {
		int peak = 0;
		for (int i = 0; i < s_trackFrames * 2; ++i)
			if (abs(s_track[i]) > peak)
				peak = abs(s_track[i]);
		fprintf(stderr, "[livecutscene] the movie's sound: %d samples at %d Hz, peak %d\n", s_trackFrames, s_trackRate, peak);
	}
}

void sound(u32 id, const Vec3& at)
{
	if (!s_trackOn)
		SMSGetMSound()->startSoundActor(id, (const Vec*)&at, 0, nullptr, 0, 4);
}

// ------------------------------------------------------------------ Mario's animations
//
// Joint animations of the scene's own (.bck, for Mario's 29 joints), read from
// SMS_LIVE_CUTSCENE_DIR (default mods/livecutscene) when Ricco's first episode
// is set up; without the files Mario stands as he is. One plays by standing in
// for whatever animation his model has on: M3UModelMario::updateInMotion takes
// each part's animation from the model's table every frame, so the table's
// entry is the scene's until it is put back, and the scene sets the frame.

enum { ANM_LOOK_UP, ANM_DUCK, ANM_BLOWN, ANM_COUNT };
const char* const kAnmFile[ANM_COUNT] = { "geso_look_up.bck", "geso_duck.bck", "geso_blown.bck" };
J3DAnmTransform* s_anm[ANM_COUNT];

enum { kMaxSwapped = 8 };
struct Swapped {
	u16 index;
	J3DAnmTransform* own;
} s_swapped[kMaxSwapped];
int s_nswapped;

J3DAnmTransform* loadAnm(const char* dir, const char* name)
{
	char path[1024];
	snprintf(path, sizeof path, "%s/%s", dir, name);
	FILE* f = fopen(path, "rb");
	if (!f)
		return nullptr;
	fseek(f, 0, SEEK_END);
	const long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	u8* data = size > 0x40 && size < (1 << 20) ? new (0x20) u8[size] : 0;
	const bool read = data && fread(data, 1, (size_t)size, f) == (size_t)size;
	fclose(f);
	if (!read || memcmp(data, "J3D1bck1", 8) != 0) {
		fprintf(stderr, "[livecutscene] %s is not a joint animation (.bck)\n", path);
		return nullptr;
	}
	port_res_to_native_named(data, (u32)size, path);
	return (J3DAnmTransform*)J3DAnmLoaderDataBase::load(data);
}

// At the stage's setup: the files' bytes live in the stage's heap.
void loadAnms()
{
	const char* dirs[] = { getenv("SMS_LIVE_CUTSCENE_DIR"), "mods/livecutscene", "../../mods/livecutscene" };
	for (int i = 0; i < ANM_COUNT; ++i) {
		s_anm[i] = nullptr;
		for (int d = 0; d < 3 && !s_anm[i]; ++d)
			if (dirs[d] && *dirs[d])
				s_anm[i] = loadAnm(dirs[d], kAnmFile[i]);
		if (!s_anm[i] && s_debug)
			fprintf(stderr, "[livecutscene] no %s: Mario stands through its part\n", kAnmFile[i]);
	}
}

void restoreAnms()
{
	M3UModelMario* model = gpMarioOriginal ? gpMarioOriginal->getM3UModel() : nullptr;
	for (int i = 0; model && i < s_nswapped; ++i)
		model->unk4->unk4[s_swapped[i].index] = s_swapped[i].own;
	s_nswapped = 0;
}

// Mario's model plays `anm` at `frame` this tick, in place of what it has on.
void playAnm(J3DAnmTransform* anm, f32 frame)
{
	if (!anm || !gpMarioOriginal)
		return;
	M3UModelMario* model = gpMarioOriginal->getM3UModel();
	const f32 last       = (f32)anm->getFrameMax() - 1.0f;
	if (frame > last)
		frame = last;
	for (int part = 0; part < model->unk10; ++part) {
		SomeModelMarioStruct& info = model->unk24[part];
		for (int k = 0; k < 2; ++k) {
			const u16 index         = info.unk4[k];
			J3DAnmTransform*& entry = model->unk4->unk4[index];
			if (entry == anm)
				continue;
			int i = 0;
			while (i < s_nswapped && s_swapped[i].index != index)
				++i;
			if (i == s_nswapped) {
				if (s_nswapped == kMaxSwapped)
					continue;
				s_swapped[s_nswapped].index = index;
				s_swapped[s_nswapped].own   = entry;
				++s_nswapped;
			}
			entry = anm;
		}
		// the scene's frame, not the model's count of its own animation
		J3DFrameCtrl& ctrl = model->getFrameCtrl(info.unk8);
		ctrl.setEnd(anm->getFrameMax());
		ctrl.setFrame(frame);
		ctrl.setRate(0.0f);
	}
}

// Mario's eyes show his blink's pattern (ma_wink_tx, the first of his model's)
// at `frame` this tick.
void setEyes(f32 frame)
{
	M3UModelMario* model = gpMarioOriginal ? gpMarioOriginal->getM3UModel() : nullptr;
	if (!model || !model->unk1C)
		return;
	model->unk1C[0].unk0 = 0;
	J3DFrameCtrl& ctrl   = model->getFrameCtrl(model->unk1C[0].unk1);
	ctrl.setEnd(model->unk4->unk8[0]->getFrameMax());
	ctrl.setFrame(frame);
	ctrl.setRate(0.0f);
}

// Mario's mouth is no joint of his: a patch of his face with one texture, a
// shut mouth's faint line (_mat_mouse). Open, it is that texture shown as a
// picture of an open one (the port's GXPC_SetTextureOverride), there or not.
extern "C" void GXPC_SetTextureOverride(const void* data, size_t bytes, const unsigned char* rgba, int w, int h)
    __attribute__((weak));
bool s_mouthOpen;
const void* s_mouthData;
size_t s_mouthBytes;

void setMouth(bool open)
{
	if (open == s_mouthOpen || !GXPC_SetTextureOverride)
		return;
	if (open && !s_mouthData && gpMarioOriginal) {
		J3DModelData* data = gpMarioOriginal->getM3UModel()->getModel()->getModelData();
		const int mat      = data->getMaterialName()->getIndex("_mat_mouse");
		if (mat < 0)
			return;
		ResTIMG* img = data->getTexture()->getResTIMG(data->getMaterialNodePointer(mat)->getTexNo(0));
		s_mouthData  = (const u8*)img + img->imageDataOffset;
		s_mouthBytes = (size_t)img->width * img->height / 2; // CMPR
	}
	if (!s_mouthData)
		return;
	if (!open) {
		GXPC_SetTextureOverride(s_mouthData, s_mouthBytes, nullptr, 0, 0);
		s_mouthOpen = false;
		return;
	}
	// his skin, and in it the mouth's dark inside, soft at its rim
	enum { W = 128, H = 64 };
	static unsigned char rgba[W * H * 4];
	for (int y = 0; y < H; ++y)
		for (int x = 0; x < W; ++x) {
			const f32 u = ((x + 0.5f) / W - s_mouthU) / s_mouthRU;
			const f32 v = ((y + 0.5f) / H - s_mouthV) / s_mouthRV;
			const f32 k = clamp01((1.0f - sqrtf(u * u + v * v)) * 5.0f);
			unsigned char* px = rgba + (y * W + x) * 4;
			px[0] = (unsigned char)(255.0f + (140.0f - 255.0f) * k);
			px[1] = (unsigned char)(170.0f + (22.0f - 170.0f) * k);
			px[2] = (unsigned char)(132.0f + (28.0f - 132.0f) * k);
			px[3] = 255;
		}
	GXPC_SetTextureOverride(s_mouthData, s_mouthBytes, rgba, W, H);
	s_mouthOpen = true;
}

// ------------------------------------------------------------------ the crates
// The stack is one model of one joint (/scene/mapobj/container.bmd): fourteen
// ten crates and their shadows, with no part of it able to move alone. For the
// scene each crate is its own model: a copy of the stack's with every other
// crate's triangles taken out of its display list. The cracked crate, the one
// the boss is in, is six such copies, a side each.

enum { MAX_PIECES = 24, MAX_PRIMS = 512, MAX_POS = 1024, MAX_CRATES = 16 };

struct Piece {
	J3DModel* model;
	Vec3 centre; // in the stack's model
	int kind;    // PIECE_*
	bool shown;
	Mtx at;
};
enum { PIECE_CRATE, PIECE_PANEL, PIECE_SHADOWS };

Piece s_piece[MAX_PIECES];
int s_npieces;
Vec3 s_crackedCentre; // the cracked crate's, in the stack's model
Mtx s_stackAt;        // the stack's own place

struct Prim {
	u32 from, to; // in the display list
	int crate;
	int side;     // of its crate: 0 to 5
};

J3DModelData* loadStack(u32 flags)
{
	void* res = JKRFileLoader::getGlbResource("/scene/mapobj/container.bmd");
	if (!res)
		return nullptr;
	const long size = JKRFileLoader::getResSize(res, nullptr);
	void* copy      = size > 0 ? JKRHeap::alloc((u32)size, 32, nullptr) : nullptr;
	if (!copy)
		return nullptr;
	memcpy(copy, res, (size_t)size);
	return J3DModelLoaderDataBase::load(copy, flags);
}

// The triangle strips of the crates' shape: where each is in the display
// list, the box about it (16ths of a unit), and which crate it is of. A crate
// is the strips that touch: those with corners at one place.
int readPrims(J3DModelData* data, Prim* prims, int (*box)[6])
{
	static int rep[MAX_POS], crateOf[MAX_POS];
	J3DShape* shape = data->getShapeNodePointer(0);
	if (shape->getMtxGroupNum() != 1)
		return 0;
	int vertex = 0, posAt = -1;
	for (const GXVtxDescList* d = shape->getVtxDesc(); d->attr != GX_VA_NULL; ++d) {
		if (d->type != GX_INDEX8 && d->type != GX_INDEX16)
			return 0;
		if (d->attr == GX_VA_POS) {
			if (d->type != GX_INDEX16)
				return 0;
			posAt = vertex;
		}
		vertex += d->type == GX_INDEX16 ? 2 : 1;
	}
	if (posAt < 0)
		return 0;
	const s16* pos = (const s16*)data->getVtxPosArray();
	const u8* dl   = shape->getShapeDraw(0)->getDisplayList();
	const u32 size = shape->getShapeDraw(0)->getDisplayListSize();
	int n = 0, npos = 0;
	for (u32 p = 0; p < size;) {
		if (dl[p] == 0) {
			++p;
			continue;
		}
		if ((dl[p] & 0x80) == 0 || p + 3 > size || n == MAX_PRIMS)
			return 0;
		const u32 count = (u32)dl[p + 1] << 8 | dl[p + 2];
		const u32 to    = p + 3 + count * vertex;
		if (to > size || count == 0)
			return 0;
		for (u32 k = 0; k < count; ++k) {
			const u8* v   = dl + p + 3 + k * vertex + posAt;
			const int idx = (int)v[0] << 8 | v[1];
			if (idx >= MAX_POS)
				return 0;
			if (idx >= npos)
				npos = idx + 1;
		}
		prims[n].from = p;
		prims[n].to   = to;
		++n;
		p = to;
	}
	// corners at one place are one corner
	for (int i = 0; i < npos; ++i) {
		rep[i] = i;
		for (int j = 0; j < i; ++j)
			if (pos[j * 3] == pos[i * 3] && pos[j * 3 + 1] == pos[i * 3 + 1] && pos[j * 3 + 2] == pos[i * 3 + 2]) {
				rep[i] = j;
				break;
			}
		crateOf[i] = rep[i];
	}
	for (bool again = true; again;) {
		again = false;
		for (int i = 0; i < n; ++i) {
			const u32 count = (prims[i].to - prims[i].from - 3) / vertex;
			int least       = MAX_POS;
			for (int pass = 0; pass < 2; ++pass)
				for (u32 k = 0; k < count; ++k) {
					const u8* v = dl + prims[i].from + 3 + k * vertex + posAt;
					int& c      = crateOf[rep[(int)v[0] << 8 | v[1]]];
					if (pass == 0 && c < least)
						least = c;
					if (pass == 1 && c != least)
						c = least, again = true;
				}
			prims[i].crate = least;
		}
	}
	for (int i = 0; i < n; ++i) {
		const u32 count = (prims[i].to - prims[i].from - 3) / vertex;
		for (u32 k = 0; k < count; ++k) {
			const u8* v   = dl + prims[i].from + 3 + k * vertex + posAt;
			const int idx = (int)v[0] << 8 | v[1];
			for (int c = 0; c < 3; ++c) {
				const int x = pos[idx * 3 + c];
				if (k == 0 || x < box[i][c])
					box[i][c] = x;
				if (k == 0 || x > box[i][c + 3])
					box[i][c + 3] = x;
			}
		}
	}
	// Two crates end to end touch at their corners and came out as one (the
	// cracked crate and the green one behind it): where a plane across such a
	// one cuts none of its strips and leaves a length of it on each side, it
	// is two. A crate's own sides run its whole length, so none is cut in two.
	int next = MAX_POS;
	for (bool again = true; again;) {
		again = false;
		for (int i = 0; i < n && !again; ++i)
			for (int axis = 0; axis < 3 && !again; ++axis) {
				const int at = box[i][axis + 3], whole = prims[i].crate;
				int below = at, above = at;
				bool cut  = false;
				for (int j = 0; j < n && !cut; ++j) {
					if (prims[j].crate != whole)
						continue;
					if (box[j][axis] < at && box[j][axis + 3] > at)
						cut = true;
					if (box[j][axis] < below)
						below = box[j][axis];
					if (box[j][axis + 3] > above)
						above = box[j][axis + 3];
				}
				if (cut || at - below < 16 * 100 || above - at < 16 * 100)
					continue;
				for (int j = 0; j < n; ++j)
					if (prims[j].crate == whole && box[j][axis] >= at)
						prims[j].crate = next;
				++next;
				again = true;
			}
	}
	return n;
}

// Takes out of a shape's display list the strips of other crates (and of the
// crate's other sides); with no strips given, all of it.
void keepPrims(J3DModelData* data, int shapeNo, const Prim* prims, int n, int crate, int side)
{
	J3DShape* shape = data->getShapeNodePointer((u16)shapeNo);
	u8* dl          = shape->getShapeDraw(0)->getDisplayList();
	if (!prims) {
		// not ours at all (the shadows)
		memset(dl, 0, shape->getShapeDraw(0)->getDisplayListSize());
		return;
	}
	for (int i = 0; i < n; ++i)
		if (prims[i].crate != crate || (side >= 0 && prims[i].side != side))
			memset(dl + prims[i].from, 0, prims[i].to - prims[i].from); // GX's no-operation
}

// At the stage's setup, in its heap.
void buildCrates(u32 flags)
{
	static Prim prims[MAX_PRIMS];
	static int box[MAX_PRIMS][6];
	s_npieces          = 0;
	J3DModelData* data = loadStack(flags);
	if (!data || data->getShapeNum() != 2)
		return;
	const int n = readPrims(data, prims, box);
	if (n == 0)
		return;
	// the crates, their boxes, and the cracked one: the one of most strips
	int crate[MAX_CRATES], count[MAX_CRATES], cbox[MAX_CRATES][6], ncrates = 0;
	for (int i = 0; i < n; ++i) {
		int c = 0;
		while (c < ncrates && crate[c] != prims[i].crate)
			++c;
		if (c == ncrates) {
			if (ncrates == MAX_CRATES)
				return;
			crate[c] = prims[i].crate;
			count[c] = 0;
			memcpy(cbox[c], box[i], sizeof cbox[c]);
			++ncrates;
		}
		++count[c];
		for (int k = 0; k < 3; ++k) {
			if (box[i][k] < cbox[c][k])
				cbox[c][k] = box[i][k];
			if (box[i][k + 3] > cbox[c][k + 3])
				cbox[c][k + 3] = box[i][k + 3];
		}
		prims[i].crate = c;
	}
	// (for its length: the crack is many small strips)
	int cracked = 0;
	f32 most    = 0.0f;
	for (int c = 0; c < ncrates; ++c) {
		int length = 1;
		for (int k = 0; k < 3; ++k)
			if (cbox[c][k + 3] - cbox[c][k] > length)
				length = cbox[c][k + 3] - cbox[c][k];
		if ((f32)count[c] / (f32)length > most)
			most = (f32)count[c] / (f32)length, cracked = c;
	}
	// the cracked crate's strips by the side of it they are nearest
	for (int i = 0; i < n; ++i) {
		prims[i].side = 0;
		if (prims[i].crate != cracked)
			continue;
		int best = 0x7fffffff;
		for (int s = 0; s < 6; ++s) {
			const int d = abs((box[i][s % 3] + box[i][s % 3 + 3]) / 2 - cbox[cracked][s]);
			if (d < best)
				best = d, prims[i].side = s;
		}
	}
	const Vec3 crackedCentre((cbox[cracked][0] + cbox[cracked][3]) / 32.0f, (cbox[cracked][1] + cbox[cracked][4]) / 32.0f,
	                         (cbox[cracked][2] + cbox[cracked][5]) / 32.0f);

	// a model each: the crates, the cracked one's sides, the shadows
	for (int c = 0; c < ncrates + 1; ++c) {
		for (int s = 0; s < (c == cracked ? 6 : 1); ++s) {
			Vec3 centre = crackedCentre;
			int kind    = PIECE_SHADOWS;
			if (c < ncrates) {
				kind = c == cracked ? PIECE_PANEL : PIECE_CRATE;
				centre.set((cbox[c][0] + cbox[c][3]) / 32.0f, (cbox[c][1] + cbox[c][4]) / 32.0f, (cbox[c][2] + cbox[c][5]) / 32.0f);
				if (c == cracked) {
					bool any = false;
					for (int i = 0; i < n; ++i)
						any = any || (prims[i].crate == c && prims[i].side == s);
					if (!any)
						continue;
					// the middle of that side
					(&centre.x)[s % 3] = cbox[c][s] / 16.0f;
				}
			}
			if (s_npieces == MAX_PIECES)
				break;
			if (!data)
				data = loadStack(flags);
			if (!data) {
				s_npieces = 0;
				return;
			}
			if (c < ncrates) {
				keepPrims(data, 0, prims, n, c, c == cracked ? s : -1);
				keepPrims(data, 1, nullptr, 0, 0, 0);
			} else {
				keepPrims(data, 0, prims, n, -1, -1);
			}
			Piece& p = s_piece[s_npieces++];
			p.model  = new J3DModel(data, 0, 1);
			p.centre = centre;
			p.kind   = kind;
			p.shown  = false;
			data     = nullptr;
		}
	}
	s_crackedCentre = crackedCentre;
	if (s_debug)
		fprintf(stderr, "[livecutscene] the stack: %d strips, %d crates, the cracked one at %.0f %.0f %.0f, %d models\n", n,
		        ncrates, crackedCentre.x, crackedCentre.y, crackedCentre.z, s_npieces);
}

// A number from 0 to 1 that is always the same for the same piece and use.
f32 chance(int piece, int use)
{
	u32 x = (u32)(piece * 7919 + use * 104729 + 12345);
	x ^= x << 13, x ^= x >> 17, x ^= x << 5;
	return (f32)(x & 0xffff) / 65535.0f;
}

// A piece `moved` in the world from where it stands in the stack, turned about its middle.
void placePiece(Piece& p, const Vec3& centre, const Vec3& moved, const Vec3& turned)
{
	Mtx m, r;
	MTXTrans(m, centre.x, centre.y, centre.z);
	MTXRotRad(r, 'x', turned.x * 0.017453292f);
	MTXConcat(m, r, m);
	MTXRotRad(r, 'y', turned.y * 0.017453292f);
	MTXConcat(m, r, m);
	MTXRotRad(r, 'z', turned.z * 0.017453292f);
	MTXConcat(m, r, m);
	MTXTrans(r, -centre.x, -centre.y, -centre.z);
	MTXConcat(m, r, m);
	MTXConcat(s_stackAt, m, m);
	m[0][3] += moved.x, m[1][3] += moved.y, m[2][3] += moved.z;
	MTXCopy(m, p.at);
	p.shown = true;
}

int s_lensPiece = -1;     // the cracked crate's side that crosses the lens (the first of them)

// The cracked crate shakes, then flies apart about the boss; the others stand
// until it comes down on them, and are thrown every way from under it.
void moveCrates()
{
	const f32 secs    = s_frame / 30.0f;
	const f32 gravity = 2500.0f;
	for (int i = 0; i < s_npieces; ++i) {
		Piece& p = s_piece[i];
		p.shown  = false;
		if (p.kind == PIECE_PANEL && s_lensPiece < 0)
			s_lensPiece = i;
		if (p.kind == PIECE_SHADOWS) {
			if (s_frame < F_LAND)
				placePiece(p, p.centre, Vec3(0.0f, 0.0f, 0.0f), Vec3(0.0f, 0.0f, 0.0f));
		} else if (p.kind == PIECE_PANEL) {
			if (s_frame < F_BURST) {
				// the whole crate, harder as it comes
				const f32 k = ease(12.0f, F_BURST);
				placePiece(p, s_crackedCentre,
				           Vec3(sinf(secs * 61.0f) * 9.0f * k, fabsf(sinf(secs * 47.0f)) * 12.0f * k, cosf(secs * 53.0f) * 9.0f * k),
				           Vec3(sinf(secs * 43.0f) * 2.0f * k, 0.0f, sinf(secs * 38.0f) * 3.0f * k));
				continue;
			}
			const f32 t = (s_frame - F_BURST) / 30.0f;
			if (t > 2.6f)
				continue;
			// out from the crate's middle, and up after the boss
			Vec3 way = p.centre;
			way -= s_crackedCentre;
			const f32 len = sqrtf(way.x * way.x + way.y * way.y + way.z * way.z);
			way.scale(len > 1.0f ? 1.0f / len : 0.0f);
			if (i == s_lensPiece && s_frame >= F_LENS - 1.0f) {
				// one of them comes at the camera: over the whole picture
				// for two frames, and off it up and to the left
				if (s_frame >= F_LENS + 7.0f)
					continue;
				const f32 off = clamp01((s_frame - F_LENS - 1.0f) / 5.0f);
				const f32 in  = clamp01(s_frame - F_LENS + 1.0f);
				Vec3 f(s_viewAt.x - s_viewEye.x, s_viewAt.y - s_viewEye.y, s_viewAt.z - s_viewEye.z);
				f.scale(1.0f / sqrtf(f.x * f.x + f.y * f.y + f.z * f.z));
				Vec3 r(-f.z, 0.0f, f.x);
				r.scale(1.0f / sqrtf(r.x * r.x + r.z * r.z + 0.0001f));
				const Vec3 u(r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x);
				const f32 gone = 1.0f - (1.0f - off) * (1.0f - off); // fast off the middle, slow in the corner
				const f32 far = 130.0f, side = -230.0f * gone - 30.0f, high = 170.0f * gone - 260.0f * (1.0f - in);
				const Vec3 at(s_viewEye.x + f.x * far + r.x * side + u.x * high, s_viewEye.y + f.y * far + r.y * side + u.y * high,
				              s_viewEye.z + f.z * far + r.z * side + u.z * high);
				// its face to the camera: its way out of the crate turned onto the view's
				Vec3 n;
				MTXMultVecSR(s_stackAt, &way, &n);
				Mtx turn, m;
				Vec3 axis(n.y * -f.z - n.z * -f.y, n.z * -f.x - n.x * -f.z, n.x * -f.y - n.y * -f.x);
				const f32 sine = sqrtf(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
				const f32 cosine = -(n.x * f.x + n.y * f.y + n.z * f.z);
				if (sine > 0.001f)
					MTXRotAxisRad(turn, &axis, atan2f(sine, cosine) + 0.35f);
				else
					MTXIdentity(turn);
				Vec3 c;
				MTXMultVec(s_stackAt, &p.centre, &c);
				MTXTrans(m, -c.x, -c.y, -c.z);
				MTXConcat(turn, m, m);
				m[0][3] += at.x, m[1][3] += at.y, m[2][3] += at.z;
				MTXConcat(m, s_stackAt, m);
				MTXCopy(m, p.at);
				p.shown = true;
				continue;
			}
			const f32 speed = 900.0f + 700.0f * chance(i, 0);
			placePiece(p, p.centre,
			           Vec3(way.x * speed * t, (way.y * 600.0f + 1500.0f + 1300.0f * chance(i, 1)) * t - 0.5f * gravity * t * t,
			                way.z * speed * t),
			           Vec3((300.0f + 500.0f * chance(i, 2)) * t, (chance(i, 3) - 0.5f) * 600.0f * t,
			                (chance(i, 4) - 0.5f) * 900.0f * t));
		} else {
			// the stack stands through the slam, and goes up a moment after it
			if (s_frame < F_THROWN) {
				placePiece(p, p.centre, Vec3(0.0f, 0.0f, 0.0f), Vec3(0.0f, 0.0f, 0.0f));
				continue;
			}
			if (s_frame >= F_BOSS + 10.0f || (s_frame >= F_FALL2 && s_frame < F_MARIO_BACK))
				continue; // these shots have the boss alone, as the movie's (the last once they are out of its sky)
			// the landing's shot is in slow motion, as the movie's is
			const f32 slow = s_frame < F_BOSS ? s_frame - F_THROWN : (f32)(F_BOSS - F_THROWN);
			const f32 t    = (kSlow * slow + (s_frame - F_THROWN - slow)) / 30.0f;
			// away from where it came down, the nearer the harder
			Vec3 at;
			MTXMultVec(s_stackAt, &p.centre, &at);
			Vec3 way(at.x - s_landAt.x, 0.0f, at.z - s_landAt.z);
			const f32 len = sqrtf(way.x * way.x + way.z * way.z);
			if (len > 1.0f)
				way.scale(1.0f / len);
			else
				way.set(-s_out.x, 0.0f, -s_out.z);
			// some of the way round, so that no two go off together
			const f32 turn = (chance(i, 5) - 0.5f) * 1.2f;
			const Vec3 dir(way.x * cosf(turn) - way.z * sinf(turn), 0.0f, way.z * cosf(turn) + way.x * sinf(turn));
			const f32 speed = 900.0f + 1500.0f * chance(i, 6);
			const f32 up    = 2700.0f + 1500.0f * chance(i, 7);
			const f32 y     = up * t - 0.5f * gravity * t * t;
			if (y < -40.0f)
				continue; // into the quay: gone
			placePiece(p, p.centre, Vec3(dir.x * speed * t, y, dir.z * speed * t),
			           Vec3((chance(i, 8) - 0.5f) * 700.0f * t, (chance(i, 9) - 0.5f) * 500.0f * t,
			                (chance(i, 10) - 0.5f) * 700.0f * t));
		}
	}
}

// What draws them: one of the stage's objects, beside Mario in its list.
class TCrates : public THitActor {
public:
	TCrates()
	    : THitActor("livecutscene crates")
	{
	}
	virtual void perform(u32 cue, JDrama::TGraphics* graphics)
	{
		if (!s_playing)
			return;
		for (int i = 0; i < s_npieces; ++i) {
			Piece& p = s_piece[i];
			if (!p.shown)
				continue;
			if (cue & CUE_CALC_ANIM) {
				p.model->setBaseTRMtx(p.at);
				p.model->calc();
			}
			if (cue & CUE_CALC_VIEW) {
				MTXCopy(graphics->getViewMtx(), j3dSys.mViewMtx);
				p.model->viewCalc();
			}
			if (cue & CUE_ENTRY)
				p.model->entry();
		}
	}
};

// ------------------------------------------------------------------ the scene

// A map object with collision is posed once, not every tick: pose it here.
void pose(TMapObjBase* obj)
{
	obj->calcRootMatrix();
	obj->getModel()->calc();
}

void start()
{
	s_playing = true;
	// the stage's music is silent under the scene, as under the movie
	MSBgm::setAllTracksVolume(0.0f, 10);
	// its sound track, but in the slow motion for looking at the scene
	s_trackOn = s_track && s_trackFrames > 0 && s_slowFps <= 0.0f;
	if (s_trackOn)
		port_clip_play_stereo(s_track, s_trackFrames, s_trackRate, 1.0f);
	s_left    = false;
	s_frame   = 0.0f;
	s_skip    = false;
	s_ticks   = 0;
	s_startTime  = OSGetTime();
	s_startFrame = GXPC_FrameCount ? GXPC_FrameCount() : 0;
	s_burst = s_landed = s_raised = false;
	s_containerAt = s_container->mPosition;
	if (s_npieces) {
		// the crates' own models stand in for the stack from here
		pose(s_container);
		MTXCopy(s_container->getModel()->getBaseTRMtx(), s_stackAt);
		s_container->removeMapCollision();
		s_container->kill();
		s_container = nullptr;
	}
	// out of the stack: the way its tentacle hangs out of it
	s_face   = s_boss->getTentacle(0)->mNodes[0].getPosition();
	s_face.y = s_containerAt.y;
	Vec3 d   = s_face;
	d -= s_containerAt;
	d.y = 0.0f;
	const f32 len = sqrtf(d.x * d.x + d.z * d.z);
	if (len > 1.0f)
		d.scale(1.0f / len);
	else
		d.set(-1.0f, 0.0f, 0.0f);
	s_out     = d;
	s_marioAt = by(s_face, 850.0f, 0.0f, 0.0f);
	// on the front of the stack, behind him
	s_landAt  = by(s_face, 50.0f, 0.0f, 0.0f);
	port_hud_set_hidden(PORT_HUD_BY_CUTSCENE, PORT_HUD_ALL);
	// the stage's "GO!" may still be flying apart, its letters trailing stars
	TConsoleStr* str = gpMarDirector->getConsole() ? gpMarDirector->getConsole()->unk94 : nullptr;
	if (str && str->unk2B4 == 1) {
		for (int i = 0; i < 3; ++i) {
			str->unk28[i]->getPane()->hide();
			if (str->unk2A8[i]) {
				str->unk2A8[i]->stopCreateParticle();
				str->unk2A8[i]->deleteAllParticle();
			}
		}
		str->unk2B4 = 0;
	}
	if (s_debug) {
		const Vec3 m = SMS_GetMarioPos();
		const Vec3& b = s_boss->mPosition;
		fprintf(stderr, "[livecutscene] retrace %u\n", (unsigned)VIGetRetraceCount());
		fprintf(stderr, "[livecutscene] start: container %.0f %.0f %.0f, boss %.0f %.0f %.0f, mario %.0f %.0f %.0f, out %.2f %.2f\n",
		        s_containerAt.x, s_containerAt.y, s_containerAt.z, b.x, b.y, b.z, m.x, m.y, m.z, s_out.x, s_out.z);
	}
}

void finish()
{
	if (s_left)
		return;
	s_left = true;
	if (s_trackOn)
		port_clip_stop(s_track);
	s_trackOn              = false;
	port_bg_tentacle_thick = 1.0f;
	setMouth(false);
	if (gpCamera)
		gpCamera->mUp.set(0.0f, 1.0f, 0.0f);
	MSBgm::setAllTracksVolume(1.0f, 30);
	restoreAnms();
	// as fireStreamingMovie(10) leaves, without its movie
	gpMarDirector->setNextStage(STAGE_GESO, nullptr);
	port_hud_set_hidden(PORT_HUD_BY_CUTSCENE, 0);
	if (s_debug)
		fprintf(stderr, "[livecutscene] end at frame %.0f%s: %d ticks, %u frames drawn, %.2f s of the clock, at %d fps\n", s_frame,
		        s_skip ? " (skipped)" : "", s_ticks, (unsigned)((GXPC_FrameCount ? GXPC_FrameCount() : 0) - s_startFrame),
		        OSTicksToMilliseconds(OSGetTime() - s_startTime) / 1000.0, port_active_frame_rate);
}

// Without the crates' own models: the stack trembles, then is thrown off the quay whole.
void moveContainer()
{
	if (s_npieces) {
		moveCrates();
		return;
	}
	if (!s_container)
		return;
	const f32 secs = s_frame / 30.0f;
	if (!s_burst) {
		const f32 k = ease(12.0f, F_BURST);
		s_container->mPosition.set(s_containerAt.x + sinf(secs * 61.0f) * 14.0f * k,
		                           s_containerAt.y + fabsf(sinf(secs * 47.0f)) * 10.0f * k,
		                           s_containerAt.z + cosf(secs * 53.0f) * 14.0f * k);
		s_container->mRotation.z = sinf(secs * 38.0f) * 2.5f * k;
		pose(s_container);
		return;
	}
	const f32 t = (s_frame - F_BURST) / 30.0f;
	if (t > 2.2f) {
		s_container->kill();
		s_container = nullptr;
		return;
	}
	// up and back over the quay's wall, turning over
	s_container->mPosition   = by(s_containerAt, -1500.0f * t, 400.0f * t, 3300.0f * t - 2400.0f * t * t);
	s_container->mRotation.x = 200.0f * t;
	s_container->mRotation.z = 140.0f * t;
	pose(s_container);
}

// The boss's four tentacles hang from its body by springs, and trail long and
// loose behind it as it flies. Stiff, `k` of the way, each is held in a pose
// of the scene's own: out from where it joins the body, `pitch` degrees up
// from the body's level there and `bend` more at each joint after, turned and
// leant with the body.
void stiffenTentacles(f32 k)
{
	static const int kJoint[4] = { 8, 14, 28, 34 }; // TBGTentacle::moveConstraint's
	// the joints are where the body last drew: on, by how far it has moved since
	static Vec3 s_drawnAt;
	static f32 s_drawnFrame = -1.0f;
	Vec3 moved(0.0f, 0.0f, 0.0f);
	if (s_drawnFrame >= 0.0f && s_drawnFrame <= s_frame)
		moved = Vec3(s_boss->mPosition.x - s_drawnAt.x, s_boss->mPosition.y - s_drawnAt.y, s_boss->mPosition.z - s_drawnAt.z);
	s_drawnAt    = s_boss->mPosition;
	s_drawnFrame = s_frame;
	port_bg_tentacle_thick = 1.0f;
	if (k <= 0.0f)
		return;
	// thin as the star in the sky, thick from the fall to the landing
	port_bg_tentacle_thick = 1.0f + (s_thick[s_frame >= F_LAND - 1.0f ? 2 : s_frame >= F_FALL2 - 2.0f ? 1 : 0] - 1.0f) * ease(F_MARIO_UP2, F_FALL);
	MtxPtr body = s_boss->getModel()->getBaseTRMtx();
	Vec3 up(body[0][1], body[1][1], body[2][1]);
	up.scale(1.0f / sqrtf(up.x * up.x + up.y * up.y + up.z * up.z));
	// where each joins the body, and the way out from the body there
	Vec3 root[4], out[4], mid(0.0f, 0.0f, 0.0f);
	for (int t = 0; t < 4; ++t) {
		MtxPtr m = s_boss->getModel()->getAnmMtx(kJoint[t]);
		root[t]  = Vec3(m[0][3] + moved.x, m[1][3] + moved.y, m[2][3] + moved.z);
		Vec3 o(root[t].x - s_boss->mPosition.x, root[t].y - s_boss->mPosition.y, root[t].z - s_boss->mPosition.z);
		const f32 high = o.x * up.x + o.y * up.y + o.z * up.z;
		o = Vec3(o.x - up.x * high, o.y - up.y * high, o.z - up.z * high);
		o.scale(1.0f / sqrtf(o.x * o.x + o.y * o.y + o.z * o.z));
		out[t] = o;
		mid    = Vec3(mid.x + o.x, mid.y + o.y, mid.z + o.z);
	}
	mid.scale(1.0f / sqrtf(mid.x * mid.x + mid.y * mid.y + mid.z * mid.z));
	const Vec3 across(up.y * mid.z - up.z * mid.y, up.z * mid.x - up.x * mid.z, up.x * mid.y - up.y * mid.x);

	// The flight up, as the movie's: hanging straight down under it in a
	// bunch as it leaves the crate, opening like legs, swept round after its
	// spin in a pinwheel, and as the spin stops straight out, a star from
	// below (frame, degrees up from level, more at each joint, length, how
	// wide the four fan out).
	static const f32 kFlight[][5] = {
		{ F_BURST, -88.0f, 0.0f, 1.5f, 0.6f }, { 84.0f, -88.0f, 0.0f, 1.5f, 0.6f },  { 91.0f, -45.0f, -16.0f, 1.5f, 0.7f },
		{ 99.0f, -12.0f, -4.0f, 1.5f, 0.7f },  { 116.0f, -5.0f, 0.0f, 1.5f, 0.8f },  { F_STAR, 3.0f, 0.0f, 1.6f, 1.0f },
	};
	enum { N_FLIGHT = sizeof(kFlight) / sizeof(kFlight[0]) };
	f32 flight[4] = { kFlight[N_FLIGHT - 1][1], kFlight[N_FLIGHT - 1][2], kFlight[N_FLIGHT - 1][3], kFlight[N_FLIGHT - 1][4] };
	for (int i = 0; i + 1 < N_FLIGHT; ++i)
		if (s_frame < kFlight[i + 1][0]) {
			const f32 w = ease(kFlight[i][0], kFlight[i + 1][0]);
			for (int j = 0; j < 4; ++j)
				flight[j] = kFlight[i][j + 1] + (kFlight[i + 1][j + 1] - kFlight[i][j + 1]) * w;
			break;
		}
	// swept round after the spin (moveBoss's), each joint more: degrees a joint
	const f32 spinning = s_frame < F_TUMBLED ? 720.0f * (1.0f - (s_frame - F_BURST) / (f32)(F_TUMBLED - F_BURST)) / (F_TUMBLED - F_BURST) : 0.0f;
	f32 swirl          = -s_swirl * spinning;
	if (swirl < -22.0f)
		swirl = -22.0f;
	// from there to the fall's pose while Mario is looked at, the fan as the body has them
	const f32 falls   = ease(F_MARIO_UP2, F_FALL);
	const f32 fall[3] = { flight[0] + (s_tentaclePitch - flight[0]) * falls, flight[1] + (s_tentacleBend - flight[1]) * falls,
		                  flight[2] + (s_tentacleLen - flight[2]) * falls };
	// each one's own way round from the middle of the four, and which two are
	// the furthest round: in the flight those are set to the star's angles,
	// each on its own side, so that none crosses another
	f32 own[4];
	bool outer[4] = { false, false, false, false };
	for (int t = 0; t < 4; ++t)
		own[t] = atan2f(out[t].x * across.x + out[t].y * across.y + out[t].z * across.z, out[t].x * mid.x + out[t].y * mid.y + out[t].z * mid.z);
	for (int side = 0; side < 2; ++side) {
		// the furthest round on each side
		int far = -1;
		for (int t = 0; t < 4; ++t)
			if ((own[t] < 0.0f) == (side == 0) && (far < 0 || fabsf(own[t]) > fabsf(own[far])))
				far = t;
		if (far >= 0)
			outer[far] = true;
	}
	if (s_debug && !s_fanLogged && s_frame >= F_STAR) {
		s_fanLogged = true;
		fprintf(stderr, "[livecutscene] tentacles round from their middle: %.0f %.0f %.0f %.0f\n", own[0] * 57.3f, own[1] * 57.3f,
		        own[2] * 57.3f, own[3] * 57.3f);
	}
	// whether the middle of the four is down the camera's picture
	Vec3 f(s_viewAt.x - s_viewEye.x, s_viewAt.y - s_viewEye.y, s_viewAt.z - s_viewEye.z);
	Vec3 r(-f.z, 0.0f, f.x);
	const Vec3 u(r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x);
	// (how far, 0 to 1: by degrees as the boss goes over the camera, and not
	// while it spins, when the middle of them goes round the picture)
	const f32 ulen = sqrtf(u.x * u.x + u.y * u.y + u.z * u.z);
	const f32 down = ulen > 0.001f ? -(mid.x * u.x + mid.y * u.y + mid.z * u.z) / ulen : 0.0f;
	const f32 half = clamp01(0.5f + down / 0.6f);
	const f32 below = half * half * (3.0f - 2.0f * half) * ease(F_STAR - 8.0f, F_STAR);
	for (int t = 0; t < 4; ++t) {
		TBGTentacle* tentacle = s_boss->getTentacle(t);
		Vec3 at               = root[t];
		// in the flight the four fan out from the middle of them, the outer
		// pair to the sides and the inner pair close: the star's arms
		f32 turn = own[t];
		f32 star = (outer[t] ? s_fan[1] : s_fan[0]) * flight[3];
		star += (180.0f - 2.0f * star) * below; // the close pair up the picture, as the movie's, whichever side of it the camera is
		turn += (star * 0.017453293f * (turn < 0.0f ? -1.0f : 1.0f) - turn) * (1.0f - falls);
		// then: looped up over it as it comes down face first, and arched
		// high over it and Mario as it lands, shaken by the landing
		const f32* pose = s_frame >= F_LAND - 1.0f ? s_arch : s_frame >= F_FALL2 - 2.0f ? s_loop : fall;
		const f32 shook = s_frame >= F_LAND && s_frame < F_BOSS ? expf(-(s_frame - F_LAND) / 9.0f) * sinf((s_frame - F_LAND) * 1.1f + t) : 0.0f;
		const f32 len   = tentacle->getNodeLen() * pose[2];
		const f32 bend  = pose[1] + 5.0f * shook;
		f32 pitch       = (pose[0] - 6.0f * shook) * 0.017453293f;
		for (int n = 0; n < tentacle->mNodeNum; ++n) {
			const JGeometry::TVec3<f32>& now = tentacle->mNodes[n].getPosition();
			JGeometry::TVec3<f32> to(now.x + (at.x - now.x) * k, now.y + (at.y - now.y) * k, now.z + (at.z - now.z) * k);
			tentacle->mNodes[n].setPosition(to);
			tentacle->mNodes[n].setVelocity(JGeometry::TVec3<f32>(0.0f, 0.0f, 0.0f));
			tentacle->mSpline->setPoint(n, to);
			const Vec3 o(mid.x * cosf(turn) + across.x * sinf(turn), mid.y * cosf(turn) + across.y * sinf(turn),
			             mid.z * cosf(turn) + across.z * sinf(turn));
			const f32 c = cosf(pitch) * len, sn = sinf(pitch) * len;
			at.x += o.x * c + up.x * sn;
			at.y += o.y * c + up.y * sn;
			at.z += o.z * c + up.z * sn;
			pitch += bend * 0.017453293f;
			turn += swirl * 0.017453293f;
		}
	}
}

// The boss's shadow on the quay as it comes down over Mario, as the movie has
// it and not as the sun would: over him from before him and his left in the
// shot of him ducking, and reaching for him from his right, a tentacle's, in
// the shot over his back. The game's own round shadows, asked for each frame.
void shadowAt(const Vec3& at, f32 radius)
{
	TCircleShadowRequest request;
	request.mPosition.set(at.x, at.y + 50.0f, at.z);
	request.mRadiusX = request.mRadiusZ = radius;
	gpBindShadowManager->request(request, s_boss->getActorType());
}
// The game draws no round shadow wider than 220 or so: a wide one is many,
// side by side.
void wideShadowAt(const Vec3& at, f32 radius)
{
	const f32 step = 230.0f;
	const int n    = (int)(radius / step) + 1;
	for (int i = -n; i <= n; ++i)
		for (int j = -n; j <= n; ++j) {
			const f32 x = (i + (j & 1) * 0.5f) * step, z = j * step * 0.866f;
			if (sqrtf(x * x + z * z) <= radius - 150.0f)
				shadowAt(by(at, x, z, 0.0f), 220.0f);
		}
}
void castShadow()
{
	const Vec3& m = s_marioAt;
	if (s_frame >= F_MARIO_SIDE - 1.0f && s_frame < F_FALL2) {
		// in the picture's corner as the shot starts
		const f32 k = clamp01((s_frame - F_MARIO_SIDE + 1.0f) / (f32)(F_FALL2 - F_MARIO_SIDE));
		wideShadowAt(mix(by(m, 930.0f, -640.0f, 0.0f), by(m, 330.0f, -300.0f, 0.0f), k), 780.0f);
	} else if (s_frame >= F_MARIO_BACK - 1.0f && s_frame < F_LAND) {
		// a tentacle's: its broad end to his right, growing and coming down
		// the picture, and the arm of it up and away to the right
		const f32 k    = clamp01((s_frame - F_MARIO_BACK) / (f32)(F_LAND - F_MARIO_BACK));
		const Vec3 tip = mix(by(m, 70.0f, 128.0f, 0.0f), by(m, -45.0f, 112.0f, 0.0f), k);
		shadowAt(tip, (52.0f + 40.0f * k) / 0.8f);
		static const f32 kArm[][2] = { { 45.0f, 30.0f }, { 85.0f, 52.0f }, { 125.0f, 66.0f }, { 165.0f, 74.0f },
			                           { 205.0f, 78.0f }, { 245.0f, 80.0f }, { 285.0f, 80.0f } };
		for (int i = 0; i < 7; ++i)
			shadowAt(by(tip, kArm[i][0] + 30.0f * k, kArm[i][1], 0.0f), (30.0f + 8.0f * k) / 0.8f);
	}
}

// How hard the landing is felt, 1 to 0: at the slam, dying away, and again as
// the stack is thrown up.
f32 landingForce()
{
	if (s_frame < F_LAND || s_frame >= F_BOSS)
		return 0.0f;
	const f32 slam   = expf(-(s_frame - F_LAND) / 7.0f);
	const f32 thrown = s_frame >= F_THROWN ? 0.8f * expf(-(s_frame - F_THROWN) / 6.0f) : 0.0f;
	return slam > thrown ? slam : thrown;
}

// The landing shot's dust and its blur: the dust the boss's own (its slam's)
// round its foot, again and again while the shot lasts; the blur the game's
// own after-image (TAfterEffect, the dash's and the gates'), out from the
// middle of the picture.
void landingEffects()
{
	if (s_frame < F_LAND || s_frame >= F_BOSS)
		return;
	static int s_puffed = -1;
	const int beat = (int)((s_frame - F_LAND) / 6.0f);
	if (beat != s_puffed) {
		s_puffed = beat;
		// to its sides and behind it: before it, it would hide Mario
		for (int i = 0; i < 2 && beat < 5; ++i) {
			const Vec3 at = by(s_landAt, (beat & 1) ? 120.0f : -150.0f, (i ? 1.0f : -1.0f) * (420.0f + 90.0f * beat), 0.0f);
			gpMarioParticleManager->emit(BGESO_JPA_MS_BOGE_HITDOWN, &at, 0, nullptr);
		}
	}
	// (not into the cut: the picture before would show through the next shot)
	if (gpAfterEffect && kBlur > 0.0f && s_frame < F_BOSS - 3.0f) {
		const f32 hard        = 0.35f + 0.65f * landingForce();
		gpAfterEffect->unk15  = 2;
		gpAfterEffect->unk1C  = (u8)(255.0f * kBlur * hard);
		gpAfterEffect->unk50  = kBlurReach * hard;
		gpAfterEffect->unk5C.set(0.0f, 0.0f, 1.0f);
	}
}

Vec3 shot8Eye() { return by(s_landAt, s_shot8[0], s_shot8[1], s_shot8[2]); }

// Up out of the stack, high over the quay, and down behind Mario.
void moveBoss()
{
	if (!s_burst)
		return;
	Vec3 from = by(s_face, -500.0f, 0.0f, 0.0f);
	if (s_npieces) {
		// out of the cracked crate
		MTXMultVec(s_stackAt, &s_crackedCentre, &from);
		from.y -= 150.0f;
	}
	const f32 k     = clamp01((s_frame - F_BURST) / (f32)(F_LAND - F_BURST));
	Vec3 p          = mix(from, s_landAt, k);
	p.y += kApex * 4.0f * k * (1.0f - k);
	// thrown out, it spins once round on its own axis on the way up, fast
	// at first, and has stopped as it slows at the top
	const f32 u    = 1.0f - clamp01((s_frame - F_BURST) / (f32)(F_TUMBLED - F_BURST));
	const f32 spin = 360.0f * (1.0f - u * u);
	s_boss->mVelocity.set(0.0f, 0.0f, 0.0f);
	// facing out along the quay (the model faces +Z at 0)
	s_boss->mRotation.y = atan2f(s_out.x, s_out.z) * 57.29578f + spin;
	if (s_frame >= F_FALL2 - 2.0f && s_frame < F_MARIO_BACK) {
		// the shot of it coming down face first is the movie's and no place
		// on its way: over where it lands, the hills behind it, its face to
		// the camera on the quay (and there two frames before the cut, for
		// its tentacles to be about it)
		const f32 t  = clamp01((s_frame - F_FALL2) / (f32)(F_MARIO_BACK - F_FALL2));
		p            = mix(by(s_landAt, s_shot8[3], s_shot8[4], s_shot8[5]), by(s_landAt, s_shot8[6], s_shot8[7], s_shot8[8]), t);
		const Vec3 e = shot8Eye();
		s_boss->mRotation.y = atan2f(e.x - p.x, e.z - p.z) * 57.29578f;
	}
	s_boss->mPosition = p;
	// coming down it leans over towards the quay, its face to who is under
	// it, and is upright again as it lands
	s_boss->mRotation.x = kLean * ease(F_FALL - 10.0f, F_FALL2) * (1.0f - ease(F_MARIO_BACK, F_LAND - 1.0f));
	if (s_frame >= F_FALL2 - 2.0f && s_frame < F_MARIO_BACK)
		s_boss->mRotation.x = s_shot8[11];
	if (s_frame >= F_BOSS) {
		// slumped where it came down, over on its side a little
		s_boss->mRotation.x = s_shot11[8];
		s_boss->mRotation.z = s_shot11[9];
		s_boss->mRotation.y += s_shot11[10];
	} else
		s_boss->mRotation.z = 0.0f;
	if (s_frame >= F_BOSS - 6.0f) {
		// and sits still: its waiting sways its whole body
		if (J3DFrameCtrl* ctrl = s_boss->getMActor()->getFrameCtrl(0)) {
			ctrl->setFrame(80.0f);
			ctrl->setRate(0.0f);
		}
	}
}

// He stands before the stack, looks up at the boss, ducks and turns from it, and stands again once it is down.
void moveMario()
{
	TMario* mario = gpMarioOriginal;
	if (!mario)
		return;
	// on the quay where he is put, at the height he stands at
	// (and out of the last shot: further off the same way, so that the
	// boss, which turns to him, does not turn)
	// and the landing's blast throws him off his feet, towards the camera
	const f32 blown    = clamp01((s_frame - F_BLOWN) / (f32)(F_BOSS - F_BLOWN));
	const Vec3 stand   = s_frame < F_BOSS ? by(s_marioAt, kBlown * blown * blown, 0.0f, 0.0f)
	                                      : by(s_landAt, 1700.0f, 0.0f, 0.0f);
	mario->mPosition.x = stand.x;
	mario->mPosition.z = stand.z;
	mario->mVel.x = mario->mVel.z = 0.0f;
	mario->mForwardVel            = 0.0f;
	const f32 toStack    = atan2f(-s_out.x, -s_out.z);
	const f32 yaw        = toStack + 3.14159265f * ease(F_DUCK + 2.0f, F_DUCK + 10.0f);
	mario->mFaceAngle.y  = (s16)(int)(yaw * 10430.378f);
	// his eyes as the movie's, frame for frame: a blink in each shot of him
	// looking up, and shut as he ducks (of ma_wink_tx's frames 12 is open, 3
	// half shut and 5 shut)
	const int f     = (int)s_frame;
	const bool half = f == 149 || f == 152 || f == 179 || f == 182 || f == 197;
	const bool shut = f == 150 || f == 151 || f == 180 || f == 181 || (f >= 198 && f < F_MARIO_BACK);
	setEyes(shut ? 5.0f : half ? 3.0f : 12.0f);
	setMouth((f >= 180 && f < F_MARIO_SIDE) || (f >= F_BLOWN && f < F_BOSS));
	if (s_frame >= F_BLOWN && s_anm[ANM_BLOWN])
		playAnm(s_anm[ANM_BLOWN], s_frame - F_BLOWN);
	else if (s_frame >= F_DUCK)
		playAnm(s_anm[ANM_DUCK], s_frame - F_DUCK);
	else if (s_frame >= F_LOOK_UP)
		playAnm(s_anm[ANM_LOOK_UP], s_frame - F_LOOK_UP);
}

void update()
{
	// The stage moves several times for each frame drawn (twice, as on the
	// GameCube): the clock goes on with the first, by the share of a 30 Hz
	// frame that one drawn frame is.
	++s_ticks;
	const bool newFrame = gpMarDirector->checkFlag(TMarDirector::DIRECTOR_FLAG_FIRST_SIMULATION_TICK);
	if (newFrame) {
		s_frame += port_frame_scale();
		if (s_slowFps > 0.0f) {
			// slow motion, to look at the scene: each drawn frame held
			struct timespec t = { 0, 0 };
			const double hold = 1.0 / s_slowFps;
			t.tv_sec  = (time_t)hold;
			t.tv_nsec = (long)((hold - (double)t.tv_sec) * 1e9);
			nanosleep(&t, nullptr);
		}
	}
	if (s_skip && s_frame < F_FADE)
		s_frame = F_FADE;

	if (newFrame && !s_burst && SMSRumbleMgr) {
		// the tremble in the hands, four times a second, harder as it comes
		static int s_last;
		const int beat = (int)(s_frame / 7.5f);
		if (beat != s_last)
			SMSRumbleMgr->start(s_frame > F_BURST * 0.5f ? 19 : 20, (f32*)nullptr);
		s_last = beat;
	}

	if (!s_burst) {
		// the movie has no tentacle out of the stack: the one Mario pulled is
		// kept inside the cracked crate until the boss comes out
		Vec3 in = by(s_face, -500.0f, 0.0f, 300.0f);
		if (s_npieces)
			MTXMultVec(s_stackAt, &s_crackedCentre, &in);
		TBGTentacle* held = s_boss->getTentacle(0);
		for (int n = 0; n < held->mNodeNum; ++n) {
			held->mNodes[n].setPosition(JGeometry::TVec3<f32>(in.x, in.y, in.z));
			held->mNodes[n].setVelocity(JGeometry::TVec3<f32>(0.0f, 0.0f, 0.0f));
		}
	}
	if (!s_burst && s_frame >= F_BURST) {
		s_burst = true;
		s_boss->changeAttackMode(ASTATE_SCENE);
		// all of them, the one Mario held too: left held, it stays flapping on the quay
		s_boss->forceAllTentacleState(8);
		if (s_container)
			s_container->removeMapCollision();
		sound(MSD_SE_OBJ_STAND_BREAK, s_face);
		sound(MSD_SE_BS_GESO_V_ANGER, s_face);
		const Vec3 at = by(s_face, 0.0f, 0.0f, 400.0f);
		gpMarioParticleManager->emit(BGESO_JPA_MS_BOGE_HITDOWN, &at, 0, nullptr);
		gpMarioParticleManager->emit(BGESO_JPA_MS_BOGE_ATTACK_A, &at, 0, nullptr);
		gpMarioParticleManager->emit(BGESO_JPA_MS_BOGE_ATTACK_B, &at, 0, nullptr);
		gpCameraShake->startShake(CAM_SHAKE_MODE_BOGE_TUMBLE, 1.0f);
	}
	if (!s_raised && s_frame >= F_LAND - 24) {
		// its tentacles are raised as it comes down, and stay up once it is down
		s_raised = true;
		s_boss->forceAllTentacleState(0);
		sound(MSD_SE_BS_GESO_VO_ATTACK, s_landAt);
	}
	if (!s_landed && s_frame >= F_LAND) {
		s_landed = true;
		sound(MSD_SE_BS_GESO_LAND, s_landAt);
		gpMarioParticleManager->emit(BGESO_JPA_MS_BOGE_HITDOWN, &s_landAt, 0, nullptr);
		gpMarioParticleManager->emit(BGESO_JPA_MS_BOGE_ATTACK_A, &s_landAt, 0, nullptr);
		gpMarioParticleManager->emit(BGESO_JPA_MS_BOGE_ATTACK_B, &s_landAt, 0, nullptr);
		gpCameraShake->startShake(CAM_SHAKE_MODE_BOGE_LAND, 1.0f);
		if (SMSRumbleMgr)
			SMSRumbleMgr->start(8, (f32*)nullptr);
	}

	moveContainer();
	moveBoss();
	if (newFrame)
		castShadow();
	// posed from the burst (stiffenTentacles has what); its own again for
	// the last shot, thick and settling about it
	stiffenTentacles(s_burst && s_frame < F_BOSS - 4.0f ? ease(F_BURST, F_BURST + 4.0f) : 0.0f);
	if (newFrame)
		landingEffects();
	moveMario();

	if (s_frame >= F_END)
		finish();
}

// ------------------------------------------------------------------ hooks

int streamingMovie(int movie)
{
	if (!on() || movie != MOVIE_GESO || s_playing || !gpMarDirector || gpMarDirector->getCurrentMap() != AREA_RICCO)
		return 0;
	s_boss      = findBoss();
	s_container = (TMapObjBase*)JDrama::TNameRefGen::search<THitActor>("container");
	if (!s_boss || !s_container) {
		if (s_debug)
			fprintf(stderr, "[livecutscene] movie %d: boss %p, container %p: the video plays\n", movie, (void*)s_boss,
			        (void*)s_container);
		return 0;
	}
	start();
	return 1;
}

void stageSetup()
{
	s_playing    = false;
	s_stageTicks = 0;
	s_boss       = nullptr;
	s_container  = nullptr;
	s_nswapped   = 0; // Mario's model is the new stage's
	for (int i = 0; i < ANM_COUNT; ++i)
		s_anm[i] = nullptr;
	s_npieces    = 0;
	if (on() && gpMarDirector && gpMarDirector->getCurrentMap() == AREA_RICCO && gpMarDirector->getCurrentStage() == 0) {
		loadAnms();
		loadTrack();
		// the crates' models, loaded as the stack's own is, and what draws them
		TMapObjBase* stack  = (TMapObjBase*)JDrama::TNameRefGen::search<THitActor>("container");
		TIdxGroupObj* group = gpStrategy ? gpStrategy->unk10[6] : nullptr; // Mario's
		if (stack && stack->getActorKeeper() && group) {
			buildCrates(stack->getActorKeeper()->getModelLoaderFlags());
			if (s_npieces) {
				THitActor* crates = new TCrates;
				group->add(crates);
			}
		}
	}
}

void afterMovement()
{
	if (!on() || !gpMarDirector)
		return;
	if (s_playing) {
		update();
		return;
	}
	// SMS_LIVE_CUTSCENE_TEST: Mario by the containers, then as if the tentacle had given way
	const bool test = s_testAt >= 0.0f && gpMarDirector->getCurrentMap() == AREA_RICCO
	    && gpMarDirector->getCurrentStage() == 0 && gpMarDirector->mState == TMarDirector::STATE_UNK4;
	if (test && s_stageTicks == 0 && gpMarioOriginal)
		gpMarioOriginal->mPosition.set(10700.0f, 1700.0f, 2450.0f);
	if (test && ++s_stageTicks == (int)(s_testAt * 2.0f * port_active_frame_rate) + 1) {
		TBossGesso* boss = findBoss();
		if (boss && boss->getAttackMode() == 6)
			boss->getTentacle(0)->changeStateAndFixNodes(4);
		gpMarDirector->fireStreamingMovie(MOVIE_GESO);
	}
}

void padRead(void* raw)
{
	if (!s_playing)
		return;
	PADStatus* pads = (PADStatus*)raw;
	if (s_frame > 15.0f && (pads[0].button & (PAD_BUTTON_A | PAD_BUTTON_START))) {
		s_skip = true;
		if (s_trackOn)
			port_clip_stop(s_track);
	}
	for (int i = 0; i < 4; ++i) {
		pads[i].button = 0;
		pads[i].stickX = pads[i].stickY = 0;
		pads[i].substickX = pads[i].substickY = 0;
		pads[i].triggerLeft = pads[i].triggerRight = 0;
		pads[i].analogA = pads[i].analogB = 0;
	}
}

// Nothing reaches Mario while the scene plays: the boss comes down by him.
int playerDamage(void*, int*) { return s_playing; }
int playerMessage(void*, void*, unsigned) { return s_playing; }

void camera(void* cam, float* eye, float* at, float* fovy)
{
	if (!s_playing || cam != (void*)gpCamera)
		return;
	const Vec3& m = s_marioAt;
	Vec3 boss     = s_boss->mPosition;
	boss.y += 350.0f;
	Vec3 e, a;
	f32 fov;
	if (s_fixedCam) {
		e   = by(m, s_camOut, s_camSide, s_camUp);
		a   = by(m, 0.0f, 0.0f, 90.0f);
		fov = s_camFovy;
	} else if (s_npieces && ((s_frame >= F_CRATE && s_frame < F_MARIO_UP) || (s_frame >= F_SKY2 && s_frame < F_MARIO_UP2))) {
		// close before the cracked crate, a little over the ones it stands on
		Vec3 c;
		MTXMultVec(s_stackAt, &s_crackedCentre, &c);
		// square on to it: out along the stack's own axis, not the tentacle's
		Vec3 n(s_stackAt[0][0], 0.0f, s_stackAt[2][0]);
		const Vec3 z(s_stackAt[0][2], 0.0f, s_stackAt[2][2]);
		if (fabsf(z.x * s_out.x + z.z * s_out.z) > fabsf(n.x * s_out.x + n.z * s_out.z))
			n = z;
		n.scale((n.x * s_out.x + n.z * s_out.z < 0.0f ? -1.0f : 1.0f) / sqrtf(n.x * n.x + n.z * n.z));
		e.set(c.x + n.x * 933.0f, c.y + 20.0f, c.z + n.z * 933.0f);
		a.set(c.x + n.x * 200.0f, c.y - 80.0f, c.z + n.z * 200.0f);
		fov = 50.0f;
		if (s_frame >= F_SKY2) {
			// and from there again, up at the boss at its highest
			a   = boss;
			fov = 38.0f;
		} else if (s_frame >= F_BURST) {
			// the one shot goes on: it swings up after the boss, behind it at
			// first, and has it by the time it is small in the sky
			const f32 w = ease(F_BURST, F_BURST + 11.0f);
			Vec3 d0     = a - e;
			Vec3 d1     = boss - e;
			d0.scale(1.0f / sqrtf(d0.x * d0.x + d0.y * d0.y + d0.z * d0.z));
			d1.scale(1.0f / sqrtf(d1.x * d1.x + d1.y * d1.y + d1.z * d1.z));
			a.set(e.x + (d0.x + (d1.x - d0.x) * w) * 1000.0f, e.y + (d0.y + (d1.y - d0.y) * w) * 1000.0f,
			      e.z + (d0.z + (d1.z - d0.z) * w) * 1000.0f);
			fov = 50.0f - 4.0f * w;
		}
	} else if (s_frame < F_SKY) {
		// behind Mario, level with the quay: the stack over his head
		e   = by(m, 470.0f, 0.0f, 35.0f);
		a   = by(s_face, 0.0f, 0.0f, 570.0f);
		fov = 59.0f;
	} else if (s_frame < F_MARIO_UP || (s_frame >= F_SKY2 && s_frame < F_MARIO_UP2)) {
		// from the quay, up at the boss against the sky
		e   = by(m, 250.0f, 300.0f, 60.0f);
		a   = boss;
		fov = 46.0f;
	} else if (s_frame < F_FALL) {
		// down at Mario from the stack's side, moving in on him, and nearer
		// the second time
		const f32 d = s_frame < F_SKY2 ? 350.0f - 35.0f * clamp01((s_frame - F_MARIO_UP) / (f32)(F_SKY2 - F_MARIO_UP))
		                               : 275.0f - 45.0f * clamp01((s_frame - F_MARIO_UP2) / (f32)(F_FALL - F_MARIO_UP2));
		e           = by(m, -0.64f * d, 0.0f, 95.0f + 0.77f * d);
		a   = by(m, 0.0f, 0.0f, 95.0f);
		fov = 46.0f;
	} else if (s_frame < F_MARIO_SIDE) {
		e   = by(m, 120.0f, 200.0f, 50.0f);
		a   = boss;
		fov = 32.0f;
	} else if (s_frame < F_FALL2) {
		// close over him, from above and before
		e   = by(m, -120.0f, -100.0f, 250.0f);
		a   = by(m, 0.0f, 0.0f, 65.0f);
		fov = 42.0f;
	} else if (s_frame < F_MARIO_BACK) {
		// from the quay before it, up at it as it comes down facing us
		e   = shot8Eye();
		a   = boss;
		// it comes down the picture as the camera follows it down, slower
		a.y += s_shot8[10] + s_tilt8 * clamp01((s_frame - F_FALL2) / (f32)(F_MARIO_BACK - F_FALL2));
		fov = s_shot8[9];
	} else if (s_frame < F_LAND) {
		// close over his back, from the stack's side
		e   = by(m, -125.0f, 25.0f, 215.0f);
		a   = by(m, 30.0f, 0.0f, 55.0f);
		fov = 44.0f;
	} else if (s_frame < F_BOSS) {
		// Mario facing us, the boss down behind him
		e   = by(m, 620.0f, 0.0f, 90.0f);
		a   = by(m, 0.0f, 0.0f, 190.0f);
		fov = 52.0f;
		// the quay shakes under the landing, and again as the stack goes up
		const f32 hard = kShake * landingForce();
		const f32 up   = hard * sinf(s_frame * 2.9f), side = 0.35f * hard * sinf(s_frame * 4.7f + 1.0f);
		e              = by(e, 0.0f, side, up);
		a              = by(a, 0.0f, side, up * 0.8f);
	} else {
		// low on the quay close before it and to one side, the picture tipped
		// over a little, drifting in
		const f32 k = ease(F_BOSS, F_END);
		e   = by(s_landAt, s_shot11[0] - 40.0f * k, s_shot11[1] + 20.0f * k, s_shot11[2]);
		a   = by(s_landAt, s_shot11[3], s_shot11[4], s_shot11[5]);
		fov = s_shot11[6];
	}
	// tipped over (the last shot's) or level: the view is made with its up
	{
		const f32 roll = s_frame >= F_BOSS ? s_shot11[7] * 0.017453293f : 0.0f;
		Vec3 f(a.x - e.x, 0.0f, a.z - e.z);
		const f32 len = sqrtf(f.x * f.x + f.z * f.z);
		CPolarSubCamera* view = gpCamera;
		if (len > 1.0f)
			view->mUp.set(-f.z / len * sinf(roll), cosf(roll), f.x / len * sinf(roll));
	}
	s_viewEye = e;
	s_viewAt  = a;
	eye[0] = e.x, eye[1] = e.y, eye[2] = e.z;
	at[0] = a.x, at[1] = a.y, at[2] = a.z;
	*fovy = fov;
}

void draw(float width, float height)
{
	if (!s_playing)
		return;
	J2DOrthoGraph graph(JDrama::TRect(0, 0, (int)width, (int)height));
	graph.setPort();
	graph.setup2D();
	wholeScreen(width, height);
	// the bars close in, as over a movie
	const f32 bar = 44.0f * ease(0.0f, 15.0f);
	fill(width * 0.5f, bar * 0.5f, width, bar, 0.0f, 0x000000FF, 255);
	fill(width * 0.5f, height - bar * 0.5f, width, bar, 0.0f, 0x000000FF, 255);
	const f32 dark = clamp01((s_frame - F_FADE) / (f32)(F_END - F_FADE - 1));
	if (dark > 0.0f)
		fill(width * 0.5f, height * 0.5f, width, height, 0.0f, 0x000000FF, (u8)(dark * 255.0f));
}

PortExtension s_extension;

struct Register {
	Register()
	{
		s_extension.name           = "livecutscene";
		s_extension.stageSetup     = stageSetup;
		s_extension.afterMovement  = afterMovement;
		s_extension.padRead        = padRead;
		s_extension.camera         = camera;
		s_extension.playerDamage   = playerDamage;
		s_extension.playerMessage  = playerMessage;
		s_extension.draw           = draw;
		s_extension.streamingMovie = streamingMovie;
		port_ext_register(&s_extension);
	}
} s_register;

} // namespace
