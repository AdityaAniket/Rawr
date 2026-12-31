# 3. Settings, menu by menu

Open the settings with **SETUP** in the Fn row (Studio and Minimal) or **CONFIG** in Classic's top bar. The home
page groups them by what you want to do, and **Search settings** at the top finds any option by name and opens
its page. A row with a switch and a divider before it also opens a page; a dot marks a value you changed. An
**i** beside a name explains the option. A double tap on a slider, or on its value, puts the default back.

This part goes through every page in the order the app shows them. Options marked *17 Ultra* appear only on
the Xiaomi 17 Ultra.

## Photo
*Capture, multiframe, DNG, JPEG*

### Capture

- **Multiframe:** the merge of several frames into one photo (its page is below). The row shows the merge and
  how many frames it takes; the switch turns it off for single-frame photos.
- **Auto Exposure:** **Rawr** (Rawr's own auto exposure, for photo and video) or **Device** (the camera's own).
  Its page is below.
- **OIS:** the lens's optical stabilisation for photos.
- **Shutter Sound** and **Follow System Shutter Rule:** the click on each photo. Where the system requires the
  sound (some regions), it plays even with Shutter Sound off, unless you turn off Follow System Shutter Rule.
- **LOFIC Camera**, **LOFIC Lens (1x LOFIC)**, **LOFIC DNG as 16-bit float** and **LOFIC RAW app** *(17 Ultra)*:
  the main camera's two LOFIC exposures as one wide-range RAW. They need Anton Tretiakov's X17U LOFIC RAW root
  module. LOFIC Lens adds a "1x LOFIC" lens to the lens bar; the float DNG keeps the merge's full range (off:
  16-bit integers, Ed's layout).
- **Multi-lens Camera (test)** *(17 Ultra)*: 0.6x, 1x and 3.2x at once, one DNG from each per press.
- **Comparison Lenses (test)** *(17 Ultra)*: adds the lenses the Q lenses replaced (1x 50>25, Tele 200>50 and
  200>25), for side-by-side tests. Off by default.
- **Lens switch** *(17 Ultra, in testing)*: **Seamless** (the default) keeps 0.6x, 1x and Tele in one camera (Normal, DCG, DSG and ISZ), so the
  viewfinder and a recording go on through a switch; **Classic** closes one lens and opens the next (about 0.6 s).
- **S/I Toggle:** one tap between ISO priority (still scenes) and shutter priority (motion), each with its own
  value (**ISO Priority Value**, **Shutter Priority Value**). Picked from a list: Off, **Top bar** (a button next to
  the timer; a long press goes back to Auto) or **Exposure cell** (an S or I tab on the exposure cell). Photo mode
  only.
- **Face Detection:** boxes on faces, and focus that goes to the face or the eye. Off, only the camera's own
  autofocus is left.
- **Location Tagging:** writes where the photo was taken (GPS, with the lens's heading) into the photo.

#### Multiframe

- **Multiframe:** on or off. Off takes single-frame photos.
- **Lens / Own settings for (lens):** off, the lens uses the shared settings; on, the settings below apply to
  that lens only. Switch lenses on the capture screen to set up another one.
- **Save Base DNG:** also saves the single base frame as a DNG, beside the merged one.
- **Zoom Detail** *(in testing, off by default)*: JPEG only. From 1.2x digital zoom, adds detail the burst's frames saw
  between the pixels instead of only enlarging. Takes 2 to 3 s more. Not used with Rexolution or Quad Merge.
- **Merge Algorithm:** every merge uses the sharpest frame of the last quarter second before the shutter as its
  base.
  - **HDR+ Quality:** per-frequency merge, clean with mild sharpening; where something moved, that frame is left
    out, so moving subjects stay sharp.
  - **HDR+ Bracketed:** HDR+ Quality on a burst metered darker to keep skies and lamps from clipping, brightened
    back, plus a few longer frames right after the shutter for cleaner shadows. Hold still a moment longer.
  - **Rexture:** merges the whole burst at full resolution, aligned and weighted pixel by pixel. Above about
    56 MP it merges in overlapping strips and the JPEG is developed at half size.
- **Output** sliders: how many frames, and the merge's own strengths. Some lenses limit the frames (the row says
  so).
- **Rexture Native RGB:** JPEG only. Renders the JPEG from Rexture's own merged colour instead of going back to
  RAW and the Demosaic setting. The DNG is unchanged.
- **Rexturation:** recovers fine detail the merge softens, with slightly more grain. **Rexturation Grain:**
  **Even** keeps a fine, even grain (faint texture a little softer); **Full** is the full strength, more texture
  and more grain.
- **Rexolution** (experimental, from Ed, off by default): with Rexture on a 12 MP lens, goes over the burst once more and saves a
  24 MP JPEG and merged DNG with more real detail. The photo takes about 2.5 s longer and the files are about twice the size.
  Hold the phone in your hand: the small movements are what it works with. Best for scenes that stand still: moving water can
  show a fine mesh when zoomed in a lot. Not used on high-resolution lenses or with Quad Merge; with too little free memory the
  photo is saved at its normal size, and a message says so.
- **Bracket** (experimental, from Ed): with Rexture, takes up to nine shorter and longer exposures after the shutter, for
  highlights the normal frames lose (up to 4 stops above white) and cleaner shadows. Needs Rawr AE, on lenses that
  merge viewfinder frames. It replaces Long Frames. The file name ends in _BKT and the number of extra frames.
- **Quad Merge** (experimental): on full-resolution quad lenses, merges the frames as the sensor gives them:
  more colour detail and faster, but moving parts can show colour speckle. Best with 12 or more frames.
- **CPU Alignment:** **Auto** aligns on the processor only on phones whose graphics chip is slow at it (learned
  from your shots); **On** always (can cost a few percent on a fast phone); **Off** leaves it to the graphics
  chip.
- **HDR+ Bracketed:** the exposures of the bracket, relative to auto exposure: the frames from before the
  shutter go darker to protect highlights, those after it brighter to clean up shadows. The page shows how many
  frames of each it will take. With Rawr AE the darker exposure comes from Rawr AE itself, up to this setting.

#### Exposure

- **Auto Exposure:** **Rawr AE** picks shutter and ISO in Auto, shutter priority and ISO priority, for photo and
  video; **Device AE** uses the camera's own.
- With Rawr AE:
  - **Metering:** **Matrix** (whole frame, the centre counts more; darkens a little to save highlights, lets
    windows and very bright skies clip), **Centre** (an average weighted to the centre), **Average** (the whole
    frame; bright areas pull it darker, no highlight protection), **Highlight** (keeps the brightest areas just
    below white; the rest may go dark) or **Spot** (a small circle where you tap to focus; drag it to meter
    elsewhere). A long press on the viewfinder meters a spot in any mode; Matrix also leans toward the focus area.
    On **1x LOFIC** *(17 Ultra)*, the viewfinder meters at Long white so autofocus can see bright detail.
    At the shutter, Matrix, Centre, Average and Highlight use both Long and Short. Highlight protection can
    shorten the shutter by up to 2 EV in Matrix, Centre and Average or 5 EV in Highlight. Auto and I use the
    same **Slowest Shutter** limit as 1x DCG. The gyro helps select the steadiest frame without changing
    the shutter time. S holds shutter, I holds ISO and Spot uses the viewfinder exposure. Known
    defect: just after the camera opens or this lens is picked, a photo without a tap can focus short of a bright
    subject. A tap to focus avoids it until it is fixed.
  - **Night Look:** how dim scenes are shown: **Natural** (they stay dark, as they look), **Bright** (only
    slightly darker than day) or **Off** (every scene at day brightness).
  - **Slowest Shutter:** in dim light the shutter never goes slower than this; ISO makes up the rest. Auto is
    1/15 s for photo and the frame time for video.
  - **Shutter / ISO Balance:** shifts the shutter by whole stops and lets ISO make up the difference: slower and
    cleaner with more blur, or faster with more ISO. No effect in bright light.
  - **Digital Gain:** brightening past the sensor's highest real ISO, applied after RAW (DNGs carry it as
    BaselineExposure). Maximum has no limit and gets noisy in the dark.
  - **Adaptation Speed:** how fast the exposure follows the scene.
- **Anti-flicker:** keeps shutter speeds in step with mains lighting so it does not band. Both auto exposures;
  no effect in Manual. Auto follows the phone's flicker sensor when it has one; without one, with Rawr AE, it
  assumes the mains frequency of the country the phone is in. Pick 50 or 60 Hz if that is wrong.
- **ISO and Shutter Steps:** how far one step goes when you set ISO or the shutter speed: **1/3 EV** (the default),
  **1/2 EV**, or **Fine** (24 small steps to a stop). The video shutter keeps its own list.
- **Brightness Boost:** digital gain the camera adds in low light, evenly over the whole image. **Boost Limit**
  caps it, and **Above the Limit** sets how far highlights may go past that limit: **Soft** (up to 2 EV more,
  brightest, most clipping), **Normal** (1 EV) or **Hard** (0.5 EV, safest highlights).
- **Full Manual Instead of Priority:** locking shutter or ISO enters full Manual instead of shutter or ISO
  priority. On cameras without priority modes it is always full Manual.

### DNG

- **DNG Compression:** **Lossless** writes compressed DNGs at about half the size; **Uncompressed** keeps the
  older layout, for apps that do not read compressed DNGs.

### JPEG

- **Color Space:** **sRGB** (works everywhere) or **Display P3** (wider colours; viewers that ignore colour
  profiles show it dull).
- **Chroma Subsampling:** how much colour detail the JPEG keeps: **4:4:4** (the most, largest files),
  **4:2:2** (balanced) or **4:2:0** (smallest files, works everywhere).
- **Ultra HDR:** adds a gain map to the JPEG, so HDR screens show its bright highlights; other screens show the
  normal picture.
- **Photo frame:** a frame drawn around the finished photo (opens the Frames screen; see part 2, FRAMES).

## Look
*Tone & colour, film simulation, dynamic range, LUT*

### Looks
Shown when **Rextone Engine** is on (System > Experimental). The look library - the built-in RAWR NTRL and AgX
RAWR and your own looks. Drag to reorder, untick to hide from the capture screen, tap to open a look in
Rextone. Built-in looks can be duplicated, not edited. **Add**, **Import** and **Export** (a .zip carries the
look's LUTs). Rextone builds the look in tabs, left to right: **Spatial** (Local tone, Dehaze), **Colour**,
**Curves**, **Tonemap**, **Look LUT** (a LUT made for the screen; one that expects log goes in Tonemap as a
**Technical LUT**) and **Film**. **⋮ > Save** keeps the changes.

#### Adding a LUT (.cube)

1. Save the .cube file on the phone (in Telegram: save it to Downloads).
2. **Settings > Look > Looks > Add look**: give it a name and tap **Add**. If **Looks** is not there, turn on
   **System > Experimental > Rextone Engine** first.
3. Tap the new look in the list: it opens in Rextone.
4. **Look LUT** tab > **Import .cube LUT**: pick the file. It is applied right away; **Strength** sets how much of it.
5. Tap **Save**, at the top left beside the look's name.
6. In the camera, open **LOOKS** and pick it.

It takes 3D LUTs of 2 to 65 points per side. A LUT that expects log goes in the **Tonemap** tab instead, as a
**Technical LUT**.

**RAWR 17U LUMA** *(17 Ultra)* is RAWR NTRL that follows the light. In strong daylight, photos get up to 0.8 EV more
exposure when the highlights have room, and at least 0.7 EV more against the sun or bright clouds (0.5 EV for a bright
view seen from the shade), with the clouds held down. Under a cloudy sky, with no sunlit part in the picture, it does
about half of that. Shadows are lifted, more in open sun, while the blacks stay down;
blues and clouds by day get a little more colour; on the main camera, up to 0.75 EV more is kept in the RAW for a bright
sky (with Multiframe). At night and in dim rooms (with Multiframe) photos get up to 0.8 EV more (0.6 EV when lamps or a
bright sky leave no room, and about half in the dark, so night stays night), and lamps and lit walls are held down. It
needs Rawr AE with Matrix metering; with a spot and on the LOFIC lens it is the same as RAWR NTRL. In video (*in testing*, not in
LOG) it holds a bright view down and, in open sun, gives up to 0.8 EV more when the highlights have room. A photo's
details say what it did. In the Renderer (**Render > Profile**) it goes on any Rawr DNG: a photo taken with it opens as
the camera made it, and on another one the values are worked out from the RAW.

### Tone & Color

- **Lens / Own look for (lens):** off, the lens uses the shared look; on, the profile, tone sliders, AgX choice
  and film look apply to that lens only.
- **Tone Mapping:** turns scene light into the photo or video: contrast, highlight roll-off and colour. It runs
  after Dynamic Range. LOG recording skips it. The profiles: Rawr's base look, **AgX**, the LOG profiles and
  your imported LUTs (**Import LUT**).
- **Look** (with AgX): variations of AgX, each with its own adjustments below it.
- **1x LOFIC** *(17 Ultra)* starts with its own **AgX Blender Base** look. An existing per-lens look is kept.
  Select another profile here or on the capture screen. Turn off **Own look** to use the shared profile.
  LOFIC Camera uses the same photo look as the 1x LOFIC lens. On a new LOFIC DNG the Renderer calculates
  the Black and White EV of all built-in AgX looks from BaselineExposure and NoiseProfile. A slider at its
  factory value follows the DNG. A changed limit stays fixed, and saved looks keep both limits.
  The viewfinder uses the camera controls until the merged DNG is available.
- **Tone** sliders: stored per render profile. **Exposure** applies to scene light, before everything;
  **Grade** works before the render; **Output** after it, and sets where display white and black land.
- **Saved looks:** a saved look keeps its base look and every AgX control. **Save current look as new**,
  **Import look file**, and on each look: edit, update with the current one, rename, export, delete.

### Film Simulation

Renders the picture through a film negative and a print paper instead of the standard tone mapping. The switch
turns it on; the quickest way to choose a film is the **FILM** key on the capture screen (part 2).

- **Preset / Current preset:** the factory film looks and yours. **Save & manage** saves the current look as a
  preset, updates, renames, exports or deletes one, and imports a look file (also from a JPEG or DNG taken with
  Rawr). **Revert** goes back to the preset after changes.
- **Film:** the stock, its format (from Super 8 to IMAX 70), the workflow (print or scan), push/pull,
  chemistry and the spectral model. The stocks include Felix Jablonka's FLX Film Lab ones (Konica, Agfa,
  Kodachrome 25 and the black-and-white films); a black-and-white film picks the Multigrade RC paper by itself.
- **DIR Couplers:** the film's own chemistry that adds edge contrast and colour separation.
- **Print:** the paper, the print exposure, its chemistry and filtration, printer lights, preflash and the
  enlarger.
- **Filters:** UV and IR filters on the camera.
- **Diffusion:** a diffusion filter in front of the lens (Glimmerglass, Black Pro-Mist, Pro-Mist, CineBloom),
  and print diffusion.
- **Grain:** on or off, the model, sub-layers, animated grain in video, and its strength, size and texture.
- **Halation:** the red glow of light bouncing back through the film base around bright lights.
- **Scanner:** the scan's white and black correction, levels, sharpness and glare.
- **Output:** the colour space the film renders to.

### Dynamic Range

- **Photo:** fits a high-contrast scene into the picture by brightening shadows; highlights keep their
  brightness. It runs before Tone Mapping, on the JPEG and the viewfinder, not on LOG. **Global** is one curve
  for the whole picture; **Local** works area by area:
  - **Strength:** how far dark areas may be brightened (lowered on its own when the frame is too noisy).
  - **Highlight protection:** uses a darker exposure for bright areas.
  - **Exposure selectivity**, **Blend scale** and **Shadow detail:** how sharply shadows and highlights are
    separated, over how large an area, and how much detail and grain stay in dark flat areas.
  - **Local contrast boost:** wider ranges (up to 5 EV of lift, 4 EV less in highlights); strong settings
    exaggerate edges and noise.
  - **1x LOFIC and LOFIC Camera** *(17 Ultra)* use the Photo choice (Off, Global or Local) at shutter
    press for the queued JPEG. Global meters the merged DNG. Opening a LOFIC DNG separately in Renderer
    starts from the current Photo settings. The DNG samples stay unchanged.
- **Video:** video uses the global curve. Not on LOG.

### LUT Profile

A chain of LUTs used as a look: **Add LUT**, order or remove them, and say what goes in (**LUT Input:** gamut
and transfer) and what comes out (**LUT Output**). **After LUT:** **Use directly** takes the LUT's output as it
is; **Convert to JPEG sRGB** converts it from the LUT Output you set.

## RAW development
*Demosaic, denoise, sharpening, lens corrections, Renderer*

- **Demosaic · Photo:** how the colour is rebuilt from the sensor for photos (the viewfinder is unchanged):
  **AMaZE**, **RCD** or **VNG4**, or **AMaZE + VNG4** / **RCD + VNG4**, which use the first on detailed areas
  and VNG4 on flat ones (**Auto threshold**, or a set **Contrast threshold**, decides where). **False color correction steps:** removes colour moiré in photos. **Video false
  color correction:** one correction step in video recordings.
- **Denoise:** removes colour noise only; grain and detail stay. The noise is measured from each image, so there
  is nothing to tune.
- **Capture sharpening** (photo only): restores detail lost to the lens and the demosaic.
- **Defringe:** reduces purple and blue halos around bright edges; **Strength** for photo and for video.
- **Lens Shading:** corrects the darker corners (the camera's own map). Photo covers the viewfinder and photos;
  Video the recordings.
- **Distortion Correction:** straightens lens distortion on lenses with a calibration. Photo covers the
  viewfinder, photos and the DNG's lens correction; Video the recordings.
- **Highlight Reconstruction:** rebuilds clipped highlights. **Color propagation** or **Inpaint Opposed
  (Coloropp)**, for photo and for video; **Highlight threshold** (higher rebuilds more pixels) and **Highlight
  compression** (how gently highlights roll off on normal screens; Ultra HDR colour is not compressed). The
  viewfinder always uses colour propagation.
- **Renderer:** develops DNGs, Rawr's own and DNGs from other apps. **Open Renderer**, and **Icon in app
  drawer** to start it from the launcher.

## Video
*Encoder, format and bitrate*

Encoder settings apply to the next recording.

- **Aspect ratio:** chosen from the aspect button in the video top bar: a centred crop of 1080p, 4K or Open Gate.
- **Bit depth:** 10 or 8-bit (with LOG on it is 10-bit).
- **Codec:** HEVC; **APV** (4:2:2 10-bit, every frame a key frame, for grading; large files, opens in DaVinci
  Resolve, FFmpeg and Klipp); **DV** (testing: Dolby Vision over an HLG picture; players without Dolby Vision
  show the HLG); **RAW** (testing: the sensor's frames, losslessly compressed with the sound, to one .rraw file
  in Documents/Rawr RAW; about 11 GB a minute at 4096x3072 30 fps).
- **APV bitrate:** in bits per pixel per frame, so it follows the size and frame rate (3.7 is about the camera
  app's own rate).
- **Bitrate mode** and the HEVC **bitrate**, **I-frame interval** (how often a full frame is stored; Every frame
  is All-I), **Max B-frames** and the resulting **GOP at 30 fps**.
- **Motion data** and **Gyroflow gyro log:** the gyroscope and accelerometer (about 200 Hz) in a .gcsv file
  named like the video, for stabilising in Gyroflow afterwards.
- **Audio:** 48 kHz, **PCM** (uncompressed, .mov) or **AAC** (smaller, .mp4); the **Source**, **Input**,
  **Gain** (digital; watch the MIC meter), **Low cut**, **Channels** (stereo falls back to mono if the microphone
  can't) and the AAC **Bitrate**.
- **CinemaDNG:** converts a RAW video clip to a folder of DNGs with its sound as a WAV, in Documents/Rawr
  RAW/<clip>_CinemaDNG. **Lossless JPEG** keeps the size and opens in DaVinci Resolve and Adobe apps;
  **Uncompressed** (about 2.5x larger) is for apps that do not read compressed DNGs. Tap a clip to convert it,
  or **Convert another .rraw**.
- **2x and 8.6x in video** *(17 Ultra)*: **Digital zoom** (the default) enlarges the 1x and the tele: less detail in 4K, but the
  focus follows by itself; while recording it needs **Pinch while recording**. **ISZ** uses the middle of the sensor at its full
  detail, up to 30 fps; on the 2x the focus stays where it is while recording until you tap. RAW video always uses ISZ.
- **Do not disturb:** turns on Do Not Disturb while recording (banners over the viewfinder can cost a frame or
  two) and restores it after. Needs Do Not Disturb access.
- **Front camera:** the front camera recorded inside the video at the same time: **PIP** (a box in the top
  right corner) or **DUAL** (half the picture). HEVC and APV. **FRONT button** puts a key beside the record
  button to change it.
- **Shutter as an angle:** the video shutter reads as an angle (180° is half the frame time) instead of a speed.
- **Stabilisation:** 3D gyro stabilisation (mikebilly's, PR #18) inside the sensor's spare area: **Standard**
  zooms in 1.20x and **Strong** 1.25x in 4K and 1080p; in Open Gate they crop instead. Do not stabilise again in
  Gyroflow.
  - **Optical + image stabilisation:** keeps the lens OIS on and also measures the picture's own motion,
    looking 20 frames ahead. Steadier, but about 3 W more at 4K60, a softer viewfinder while recording, and the
    first second can miss frames. On the Xiaomi 15's tele Rawr uses it by itself whenever Stabilisation is on, even
    with this switch off, because that lens's OIS does not turn off.
  - **Lighter stabilisation:** moves the frame in 2-pixel steps instead of resampling it: no zoom, about 1 W
    less at 4K60, a cooler phone in long takes. It does not steady the roll and leaves a fine jitter.
  - **Level horizon:** keeps the horizon level from the gravity sensor however the phone is held (zooms in 1.1x
    to 1.25x; turns up to about 9 degrees). More GPU work, more heat.
- **Stabilisation lab** (debug build only): experimental parts of the stabilisation and of the video exposure,
  for comparing clips. Each recording keeps the values it started with.
  - **Wide roll correction:** without Level horizon, the frame can turn up to about 4.6 degrees (instead of about
    1.1) against the hand's roll, so walking sway is removed.
  - **Look-ahead:** smooths each frame with the motion of the next 0.15 s, like stock cameras do, so pans start
    and stop more gently. While recording, the picture (viewfinder too) runs that many frames behind; when you
    stop, the held frames are finished, so the clip keeps its end. Each held frame takes about 25 MB at 4K: 10
    covers 60 fps, 20 is for 120 fps.
  - **Look-ahead window:** how far ahead each frame is smoothed (10 frames at 60 fps is 167 ms). Longer starts
    pans earlier and evens out more shake.
  - **Stabilisation crop:** the extra zoom that leaves room to steady the frame (stock cameras crop about 1.2x).
    More room means less sliding at the edges.
  - **Gyro timing offset:** shifts which gyro reading goes with each frame. Leave it at 0.
  - **Stabilisation diagnostic log** and **OIS diagnostic log:** files and logs for measuring the stabiliser
    (about 5 MB a minute).
  - **Responsive video exposure:** Rawr AE in video follows your AE speed, darkens at once when the scene
    brightens (highlights no longer blow out during the fade) and settles the tone curve with the exposure.

## Display & Control
*Display, controls (zoom, focus, remote), style*

The page itself is titled **Display & Control**.

### Display

- **Grid:** off, rule of thirds or crosshair.
- **Level meter:** a horizon line for tilt, a pitch gauge, and a bubble level when the camera points at the sky
  or the ground.
- **Light meter:** reads the sensors beside the rear cameras: lux, incident EV, colour temperature, mains
  flicker and the laser AF distance, with a warning when the shutter speed will band.
- **DCP Quick Select:** a DCP key to change the lens's colour profile from the capture screen (in the Fn row in
  Studio and Minimal; in the top bar in Classic).
- **Exposure row on viewfinder:** the ISO, shutter, EV, WB and AF buttons over the picture.
- **Info bar:** the exposure readout under the top bar.
- **Eye button shows/hides these** (Classic): adds a VF tab to the top sheet (eye button, or a swipe down from the top) to
  turn them on and off while shooting. In Studio and Minimal they are only here.
- **Viewfinder Resolution (Photo)** and **(Video):** lower resolution means less GPU load and heat; photos and
  videos are not affected. In video, **Fast** leaves the GPU to the recording.
- **Keep the bottom layout in landscape:** held sideways, the controls stay under the picture and only their
  labels turn. Off: they move to a panel beside the picture.

### Controls

- **Lens Bar:** **Auto** keeps every lens on one row while they fit, else one button per lens with its modes
  above it; **Grouped** always does that; **All lenses** never does and scrolls sideways. A lens can still have a
  button of its own beside its group: Settings > Lenses > the lens > **Own button in the lens bar**.
- **Lens Button Size:** scales the lens buttons and the area that answers a tap.
- **Double tap for the next variant** / **Tap again for the next variant:** a tap or double tap on the lens in
  use steps through its variants (1x DCG, 50MP, ISZ, 10x...) instead of opening the list.
- **Tap focus holds for:** in continuous AF, how long a tapped focus point holds before AF goes back to the
  whole frame (or until another tap, a focus mode or a lens change).
- **Refocus a blurred picture** *(17 Ultra, 1x, photo; in testing)*: when autofocus leaves the whole picture blurred, the
  app looks for the focus itself and holds it until you turn the phone. A photo pressed meanwhile waits for it.
- **Zoomed focal length in EXIF:** a zoomed JPEG's 35 mm focal length counts the digital zoom. The DNG keeps the lens's own.
- **Pinch to zoom:** digital zoom up to 28x on the lens in use, for the viewfinder, JPEG and HEVC / APV video.
  The DNG and RAW video keep the whole frame. **Pinch while recording:** recordings follow the zoom (no gyro
  stabilisation then).
- **ISZ by itself in video** *(17 Ultra, off by default)*: with Pinch while recording, a zoom that rests at 2x, or at 8.6x on the
  tele, goes on in the in-sensor zoom. The picture stops for up to 0.2 s at each switch; up to 30 fps, not in the dark.
- **Full screen:** hides the status bar on the capture screen; a swipe down from the top shows it for a moment.
- **Gallery app:** the app the gallery button opens photos in. **Automatic** uses the one Android uses.
- **Tele Zoom Control** and **Tele Zoom Always On:** the look of the tele's optical zoom control (a bar above the
  exposure row, or a wheel, dial or rocker on the viewfinder's edge), and whether it always shows.
- **Auto Trigger:** the shutter fires by itself on **Motion** (something moves in the frame) or **Lightning** (the
  whole frame flashes brighter), each at Low, Medium or High. Also under the TIMER key in Photo (part 2, TIMER and
  AUTO TRIGGER). Needs a still phone; not in Night.
- **Voice Shutter:** say "Cheese" or "Capture" to take a photo, in Photo mode. The speech model runs on the phone
  (nothing is sent); English only; the first start unpacks a 68 MB model.
- **Watch Remote:** the Rawr Remote app on a paired Wear OS watch shows the viewfinder and takes photos. Open
  Rawr first, in Photo mode, then Rawr Remote on the watch.
- **Photography Kit** (while the Xiaomi grip is attached): its own page, see below.
- **Focus ring**, **Focus ring speed** and **Reverse the ring** (Leitzphone only): the ring around the camera
  zooms (about a turn from 0.6x to 4.3x) or focuses manually; Fine needs twice the turn, Fast half.

### Monitoring

- **Peaking Sensitivity:** how strongly focus peaking marks sharp edges. Peaking and the scopes themselves are
  turned on from the capture screen (part 2, Monitoring).

### Layout

- **Layout:** the capture screen. **Studio** (options in a row above the picture, values and lenses below, Fn
  for the rest), **Minimal** (the same with the values in one slim line and the options in a drawer), **Classic**
  (Rawr's earlier screen) or **Original** (Ed's own screen; hold the buttons around the shutter to arrange it).
- **Buttons:** **Flat** (a hairline beside each key, a dot under what is in use) or **Relief** (raised keys;
  what is in use sinks).
- **Controls over the picture / Backing:** how dark the backing is where the picture runs under the controls
  (16:9 video, 3:2 and 16:9 photos).
- **Controls over the picture / Buttons:** how solid the Relief keys themselves are over the picture, the option rows
  that open on it too: 100% as before, 0% only their text, with a shadow. The panels and trays (TIMER, DRIVE,
  LOOK, FILM, MEM...) follow it, but keep at least 35% of their backing.
- Classic: **Controls** (sliders in the viewfinder, or Compact buttons by the shutter), **Material**, **Button
  shape** (SQUARE or PILL) and **Surfaces**.
- **Value backgrounds:** boxes behind ISO, SS, EV, WB, LOOK and the lens buttons (off: text with a shadow).
  **Drag scale:** the size of the neighbouring values while dragging.
- **Tap opens slider bar:** a tap on ISO, SS, EV, WB or focus opens a bar above the row; drag left or right.
- **Exposure memory:** **Per camera** (each lens keeps its own exposure mode, ISO, shutter, EV and WB) or
  **Shared** (one set for every lens, like one camera body; focus stays per lens).
- **Colours:** EMBER is the default; the others change the accent. **Custom colours** takes hex values;
  **Reset to EMBER** goes back.

## Lenses
*The lens buttons and each lens's setup*

The lenses on the capture screen, in order: drag to reorder, untick to hide, tap to edit; copy or delete one.
**Add lens**, **Load device profile** (a built-in lens set for this phone) and **Reset to device default**.
Each lens's setup is for advanced use: the camera and sensor mode, streams, vendor keys, levels, the DCP
profile, long exposure up to 120 s.

**Colour matrix** (in a lens's setup) picks what turns the camera's colours into the photo's: **HAL** is the camera's
own for each frame, **DNG Spec** the sensor's standard calibration, and **Auto** chooses for the phone (on the
17 Ultra's 1x and tele, HAL). It is not used with a DCP profile.

## System
*Storage, language, experimental, debug, backup*

- **Storage / Save Location:** where photos and videos are saved (DCIM/Camera by default, or any folder you
  pick; Rawr keeps access after a restart).
- **Language:** English and eleven more (Bengali, French, German, Italian, Polish, Portuguese, Russian,
  Simplified Chinese, Spanish, Turkish, Ukrainian). The translations are machine-made: **Export language file**, fix or fill the texts, and
  **Import language file**; empty texts stay in English.
- **Experimental:**
  - **Rextone Engine:** Ed's new look engine. Each look becomes one recipe (tonemap, colour, curves, LUT,
    Local tone, Dehaze, film) built in Rextone (Settings > Look > Looks). Your current settings become a look
    of their own, so the picture does not change.
  - **Zero Copy:** a faster way for the RAW preview to reach the GPU. It can show corrupted RAW on some
    camera and driver combinations.
  - **Fine Detail Sharpening:** capture sharpening that boosts fine texture by its own noise level instead of
    deconvolving. JPEG only; uses the Capture sharpening level.
  - **Persistent Engine:** keeps the photo processing engines between shots instead of rebuilding them, which
    saves time per photo.
  - **GPU Driver:** a custom Vulkan driver for Rawr (on phones that support it); takes effect when you return to
    the camera.
- **Debug:** **Export Diagnostic Bundle**, the recent logs as a zip to attach to a problem report (see part 5).
  The developer options (**Pipeline Diagnostics**, **Dump RZSL on Shutter**) are slow and should stay off.
- **Backup:** **Export Backup** saves what you pick (settings, saved looks, lens profiles, LUT profiles) as one
  zip; **Import Backup** restores from one. The save location and GPU driver stay on the phone.

## Photography Kit
*What the grip's dial and buttons do*

Shown while the Xiaomi Photography Kit grip is attached.

- **Read the grip over USB:** Rawr reads the grip while its viewfinder is open: the dial turns both ways, the red
  button works and the shutter no longer opens the system camera. Off: only the shutter and the lever work.
- **Offer Rawr when the grip is attached:** Android offers to open Rawr when you attach the grip (tick "always"
  there to keep the permission).
- **Dial:** what it changes, one step per click (right goes up).
- **Zoom lever:** zooms like the stock camera, from 0.6x up, changing lens on the way, then digital zoom; or
  steps through the lenses. **Zoom while recording:** HEVC and APV keep zooming while recording (no gyro
  stabilisation then).
- **Red button:** record (in Photo it switches to Video, a second press records), or switch modes.
- **Half press:** autofocus again on the focus point.

## About
*Version, credits, licences*

The version, the credits, links to this fork on GitHub, the changelog and the Telegram community, the licence
(GNU GPL v3.0 only) and the open-source licences.

Next: [4. How-to](04-how-to.md).
