# 4. How-to

Short recipes for common situations. Each one uses only what parts 2 and 3 describe.

## A cleaner photo in low light
1. Turn **MULTI-F** on: several frames are merged into one, with less noise.
2. Hold the phone still until the shutter is ready again.
3. On a tripod or a steady surface, use **NIGHT** instead: it plans long frames for you.

## Keep a bright sky from clipping
1. **MULTI-F**, merge **HDR+ Bracketed** (in testing): a burst exposed darker for the highlights, brightened back,
   plus frames for the shadows.
2. Hold still a moment longer, until the shutter is ready.

## The most detail
1. Pick the **50MP** variant of the lens (tap the lens in use, then 50MP).
2. On the tele, **200>50** merges up to 6 frames of 200 MP into a 50 MP DNG; **200 SF** keeps one full 200 MP
   DNG (about 200 MB, no JPEG).

## Set the exposure yourself
1. Tap **SHUTTER** and drag its ruler: the camera still picks the ISO.
2. Tap **ISO** too for full manual; **EV** then shows how far you are from the camera's exposure.
3. A double tap on a value gives it back to the camera.

## Focus by hand with peaking
1. Drag on **AF**: right or up is farther.
2. Swipe down from the top third of the picture and set **PEAKING** to FOCUS (or ALWAYS): the sharp edges are outlined.
3. A double tap on AF returns to autofocus.

## Expose for one subject (a face against a window)
1. Tap **METER** above the picture and pick **SPOT** (in Classic: a swipe down from the top third, **MTR** > Spot).
2. Tap the face: it is focused and the exposure is set for it.
3. To meter one spot without moving the focus, long press there instead (any metering mode).
4. **RESET** in the exposure row puts the metering back to Matrix when you are done.

## Catch something that moves (a bird at a feeder, a passing car)
1. Phone on a tripod or a steady support, framed on where it will happen.
2. **TIMER > AUTO > MED** (Motion). An AUTO badge shows on the picture.
3. Step away: it starts watching after 3 s and takes a photo each time something moves in the frame.
4. Too many shots? Frame out what moves by itself (leaves, a curtain) or use LOW. Missing small subjects? HIGH.
5. A tap on the AUTO badge turns it off.

## Catch lightning
1. Phone on a tripod, pointed at the part of the sky where the storm is.
2. **TIMER > AUTO**, then **MED** in the Lightning row.
3. Keep the shutter short enough that the sky stays dark between flashes (EV down a little if it looks grey).
4. Each flash takes a photo built on the bright frame itself. Stay indoors or under shelter: the phone can wait
   on its own.

## Star trails
1. A dark place, a tripod and a full battery. Frame some of the sky and a little of the ground.
2. **NIGHT**, **PLAN > STAR TRAILS**, **TIME > 20 MIN** or more. The lens moves to the 1x with focus at infinity.
3. Press the shutter and leave the phone alone; the trails grow on the picture.
4. The photo is saved at the end (or when you tap the stop square); the frames are in Documents/Rawr Night.

## A double exposure
1. **DRIVE > DOUBLE**.
2. First photo: a strong shape against a bright background (a profile against the sky).
3. Frame the second over the ghost of the first (a texture: leaves, lights) and press again.
4. The combined photo is saved after the two. **DRIVE > DIPTYCH** puts two half frames side by side instead.

## Pull focus between two subjects (video)
1. **VIDEO**, then drag on **AF** to focus by hand: the RACK FOCUS keys appear on the left edge.
2. Focus on the first subject and tap **A**; focus on the second and tap **B**.
3. Long press the third key and pick the time (2 to 4 s looks natural).
4. Start recording and tap the third key to glide from one to the other; tap again to go back.

## Black-and-white film
1. **FILM**, then the **B&W** tab.
2. Hold a card to compare it on half of the picture; tap to use it. Tri-X for grit and contrast, T-Max 100 or
   Pan F Plus for fine grain, Delta 3200 or T-Max P3200 for night.
3. It prints on Multigrade RC by itself; the **PAPER** tab has Multigrade FB and 2302 for other contrasts.

## Log video for grading
1. **VIDEO**, then **LOG** on.
2. Codec **APV** for the highest quality (large files), or **HEVC** for smaller ones.
3. **Open Gate** records the whole 4:3 sensor, so you can reframe to any shape later.

## Keep every lens on dual gain (or on full resolution)
1. In Studio or Minimal, swipe down on the lower part of the picture.
2. Tap **DG ALL** (or **FULLRES ALL**). The lens keys now hold only those variants, and the zoom stays on them.
3. The round arrow at the end of the row puts every lens back on Normal.

## Use a DCP colour profile
1. Tap **DCP**: in Studio and Minimal it is in the Fn row; in Classic it is in the top bar, between WB and VIEW
   (with **Settings > Display & Control > DCP Quick Select** on). It lists the lens's profiles.
2. Pick one, or the camera's own colour (DEFAULT). The key shows the profile in use; a long press opens the lens
   settings.

## Open Rawr from the lock screen's camera shortcut (HyperOS)
HyperOS's double press on the power button always opens Xiaomi's camera, but the camera shortcut on the lock screen
can open Rawr. It is set once from a Windows computer with adb (Google's
[platform-tools](https://developer.android.com/tools/releases/platform-tools), unzipped anywhere):
1. On the phone, in **Settings > Additional settings > Developer options**, turn on **USB debugging** and
   **USB debugging (Security settings)** (Xiaomi may ask for the Mi account and a SIM card). Connect the phone and
   allow the computer when the phone asks.
2. On the computer, open a Command Prompt and download the script and its two files into one folder:
   ```
   mkdir %USERPROFILE%\Downloads\rawr-hyperos
   cd /d %USERPROFILE%\Downloads\rawr-hyperos
   curl -LO https://raw.githubusercontent.com/utalpt/rawr/xiaomi-17u/tools/hyperos/lock-screen-camera.bat
   curl -LO https://raw.githubusercontent.com/utalpt/rawr/xiaomi-17u/tools/hyperos/lock-screen-camera-release.json
   curl -LO https://raw.githubusercontent.com/utalpt/rawr/xiaomi-17u/tools/hyperos/lock-screen-camera-debug.json
   ```
3. Tell the script where adb is (change the path to where you unzipped platform-tools) and run it with `release`
   (or `debug` for the test build):
   ```
   set ADB=%USERPROFILE%\Downloads\platform-tools\adb.exe
   lock-screen-camera.bat release
   ```
   It saves the current shortcut to `lock-screen-camera-backup.txt` first, then shows the new one: its
   `targetPackage` should be `x17u.rawr.camera` (`x17u.rawr.camera.debug` for the test build).
4. Turn **USB debugging (Security settings)** off again: the shortcut stays.
5. On the lock screen, drag the camera icon: the phone asks to unlock, then Rawr opens in Photo. The icon is still
   Xiaomi's camera icon.

To put Xiaomi's camera back, run `lock-screen-camera.bat stock` from the same folder. Editing the lock screen
shortcuts in HyperOS's own menu, or a system update, may also put it back.

## A bright scene without clipping, from several photos
1. **DRIVE**, then **BRACKET** (in testing): pick how many photos and how far apart, on a tripod or a steady
   surface.
2. Hold **RANGE** to check the darkest and the brightest photo on the viewfinder.
3. Set **HDR** to **JPG** for one merged photo, **DNG** for one 16-bit DNG to edit, or **BOTH**.

## Catch a fast moment
1. **DRIVE**, then **BURST** (in testing): a tap takes 10 to 300 RAW frames at up to 30 fps.
2. A long press on **DRIVE** opens the burst viewer: find the best frame and **SAVE DNG**.

## A time-lapse
1. On a tripod, **DRIVE**, then **INTERVAL** (in testing): one RAW frame every 1 to 60 s.
2. **FRAMES** sets how many (or ∞ until you tap the shutter again).
3. In the burst viewer, save the frames you want as DNGs, or **STACK** / **TRAILS** a range.

## Silky water or clouds
1. **LONG**, **EFFECT: SMOOTH** (in testing), and a **LENGTH**.
2. In daylight it works handheld; in the dark, use a tripod.

## Light trails or star trails
1. On a tripod, **LONG**, **EFFECT: TRAILS** (in testing).
2. Pick a **LENGTH**; in a bright scene it says TOO BRIGHT.

## A panorama
1. **PANO** (in testing), **Wide** or **3x3**.
2. Tap the shutter, then turn to where the guide points and hold still: each frame takes itself.
3. The stitched JPEG is saved beside the frames.

## A frame around the photo
1. **Fn > P.FRAME**: the designs appear drawn on your last photo; hold one to see it large.
2. Tap one to use it, tap it again to edit its text, details and logo.
3. Your next photos get it, saved as a second file named -FRAME; the original stays as it was.

## Open photos in your gallery app
1. **Settings > Display & Control > Gallery app**.
2. Pick the app (Automatic uses the one Android uses for photos).

## Move your settings to another phone (or keep a copy)
1. **Settings > System > Backup > Export Backup**, and pick what goes in.
2. On the other phone, **Import Backup**, pick the zip, then what to restore.

## Save settings you use often
1. Show **MEM** (Studio and Minimal: **Fn > EDIT**, the **+** on MEM, DONE; Original has its own MEM key).
2. Set the exposure, white balance, focus, look and file type, then long press a MEM place to save them.
3. Later, tap MEM and the place: the settings come back. **BACK** undoes it.

Next: [5. Problems and reporting](05-problems.md).
