# ext/livecutscene: a movie played as a scene in the stage

A proof of concept: with **Live Cutscenes** on in the pause menu's Gameplay settings (or `live_cutscenes = on` in `settings.txt`, or `SMS_LIVE_CUTSCENES=1`), a streaming movie the stage asks for is played with the stage's own models, where Mario stands, instead of as its video.
It has one scene: Gooper Blooper breaking out of the containers in Ricco Harbor's first episode (`demogeso.thp`, movie 10).
Off, as it is by default, the video plays as ever.
Changed in the menu, it counts from the next movie.

| Variable | What it does |
| --- | --- |
| `SMS_LIVE_CUTSCENES=1` | play the scenes there are instead of their videos |
| `SMS_LIVE_CUTSCENE_TEST=<seconds>` | debugging: that long into Ricco Harbor's episode 1, put Mario by the containers and start the scene as if the tentacle had given way (with `SMS_WARP=3,0 SMS_WARP_DIRECT=1`) |
| `SMS_LIVE_CUTSCENE_DEBUG=1` | log the scene's start and end, and its clock against the frames drawn and the real time |

## Mario's animations

Mario's part is three joint animations of the scene's own, `geso_look_up.bck`, `geso_duck.bck` and `geso_blown.bck`, read from `mods/livecutscene/` (or `SMS_LIVE_CUTSCENE_DIR`).
`geso_blown.bck`, Mario thrown by the landing, is a stand-in: the double jump's pose (`ma_2jmp2`), leant and lifted, the nearest of his stock animations to the movie's (of the nineteen tried, `ma_sffdn` and `ma_broad_jump` came next).
The movie's own has his arms flung wide and his legs trailing, which none of his has; an animation made for this scene alone would be the way to it.

Make them once from your disc:

```sh
python3 tools/livecutscene/make_anims.py        # the image in rom/, or --iso /path/to/GMSE01.iso
```

Without the files the scene plays and Mario stands through it.
The files are whole animations for Mario's 29 joints, so they carry a frame of the game's own idle animation (the skeleton's lengths, the joints left alone); that is why they are made from the disc and not kept here.
What is kept here is the poses, `ext/livecutscene/anims/*.json`: for a few joints, turns in degrees about the joint's own axes at key frames, away from the idle pose (the format is in `make_anims.py`).
The tool eases between the keys and writes a key every frame.

To see a pose while changing it, `SMS_LIVE_CUTSCENE_CAM=out,side,up,fovy` holds one camera on Mario for the whole scene (`-300,160,110,36` is his front while he looks up, `330,130,110,36` once he has turned); the files are read again at each load of the stage, so no rebuild is needed.
`SMS_LIVE_CUTSCENE_FPS=5` holds each drawn frame so that only that many are shown a second while the scene plays: slow motion (six times slower at `SMS_FRAME_RATE=30`), without the movie's sound track.
For Mario's arms, turning the upper arm (`jnt_arm_R1`) about y raises it out to the side, about z swings it back (negative: forward); the left arm's y is the other way round.
For the head and chest, negative z leans back.

## How

- **Taking the movie:** the tentacle that gives way asks for the movie and the stage after it (`TBGTentacle::checkDamage`, `TMarDirector::fireStreamingMovie(10)`).
  The `streamingMovie` hook (`port_ext.h`, patch `zzzzz-ext-37`) takes it when the stage has the boss and the containers; the stage stays as it is.
- **The clock:** the scene counts frames at 30 a second, as the movie does (314 of them), whatever rate the game draws at.
  The stage moves several times for each frame drawn, so the clock goes on once a drawn frame (`DIRECTOR_FLAG_FIRST_SIMULATION_TICK`) by `port_frame_scale()`.
- **The shots:** the movie's, cut at its frames: Mario before the stack, the boss thrown up against the sky, Mario from above looking up, the boss at its highest, Mario again from nearer, the boss coming down, Mario's side as he ducks, the boss nearer, Mario turned away and crouching from behind, the boss down behind him with its tentacles held up as he stands again and its landing's blast throws him off his feet towards the camera, the boss alone from low on the quay close before it, sitting still with its tentacles up.
- **The actors:** after each tick's movement (`afterMovement`) the scene puts the containers and the boss where its timeline has them.
  The containers are one map object (`container`) of one model and one joint, so no crate of it can move alone.
  At the stage's setup the scene makes a model for each of the fourteen crates: a copy of the stack's with every other crate's triangle strips blanked in its display list (a crate is the strips whose corners touch, cut in two where two crates stand end to end, as the cracked blue crate and the green one behind it do), and six such copies for the cracked crate, a side each.
  The scene's own object in the stage's list draws them in place of the stack: the cracked crate shakes and flies apart as the boss leaves it, the other thirteen stand until it comes down on them and are thrown every way from under it.
  If the models cannot be made, the stack is thrown off whole.
  The boss leaves the game's "in the container" mode (6) for one of the scene's own (8): `TBossGesso::perform` then draws its body, and `moveObject` attacks with nothing.
  Its animations, sounds, particles and camera shakes are the fight's.
- **Mario:** the controller is taken away (`padRead`; A or START skips to the fade) and nothing hurts him; he is kept at his mark and turned by the scene.
  An animation of the scene's plays by standing in for whatever his model has on: `M3UModelMario::updateInMotion` takes each part's animation from the model's table every frame, so the scene puts its own in those entries, sets the frame itself, and puts the game's back at the end.
- **The picture:** the HUD is hidden (`port_hud_set_hidden`), with bars over it as over a movie.
- **The end:** `setNextStage(0x3B)`, the fight's stage, as the movie's request would have, without the movie.

## What it does not do yet

- The movie's sound is its own track, read from the THP on the disc and played under the scene from its first frame (not in `SMS_LIVE_CUTSCENE_FPS`'s slow motion; `SMS_LIVE_CUTSCENE_TRACK=0` leaves it out and the scene makes the game's sounds instead). It goes by the sound effects' volume, where the movie's goes by the music's.
- The movie's rumble file (`subtitle.szs`, `rnbl/demogeso.bcr`).
- The cracked crate breaks into its six sides, not into the movie's many shards, and the thrown crates pass through each other and the quay.
- The boss's shadow growing over Mario as it comes down, and acting of the boss's own: it has only its fight's animations.
- The camera and the moves are written in code, not read from files.
