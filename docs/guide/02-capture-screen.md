# 2. Capture screen

The capture screen is where you take photos and videos. This part goes through it piece by piece.

## 2.1 The four screens

Rawr 17U has four capture screens. You pick one on the first-start card and can change it any time in
**Settings > Display & Control > Layout**, the same page that holds the colours and the style of the keys.

| Screen | In short | Best for |
|---|---|---|
| **Studio** | The default. Options above the picture, exposure values and lenses below, and **Fn** for the rest | Most people: everything one tap away |
| **Minimal** | Studio with less around the picture: the values in one slim line, the options in a drawer | A bigger, cleaner view |
| **Classic** | The fork's earlier screen (it was called Original until 0.5.2-17u.29) | Whoever is used to it |
| **Original** | Ed's own capture screen, as he ships it | Following Ed's app as it is |

Studio and Minimal are where this fork tries new things: EDIT and the backing over the picture are only there.
Original stays as Ed makes it, so it keeps up with his updates; NIGHT and the flash are not in it.

### Studio

From top to bottom:

1. **The row above the picture:** the options you set before the shot. In Photo: FORMAT, TIMER, FLASH, FILM,
   MULTI-F (multiframe) and others; in Video: resolution, codec, frame rate, LOG, format and STAB
   (stabilisation).
2. **The picture.**
3. **The exposure values:** ISO, SHUTTER, EV, WB and AF (see 2.3).
4. **The lenses** (see 2.4).
5. **The gallery, the shutter and Fn.** The gallery button shows your newest Rawr photo or video; a tap opens it
   with the rest of the camera roll, in the app chosen in **Settings > Display & Control > Gallery app**. Fn
   (the round key beside the shutter) opens a second row of options over the bottom of the picture, for example
   FILE, DCP, P.FRAME, VIEW, SETUP and **EDIT**. Beside Fn, **LOOK** shows the look in use and
   opens its panel.
6. **The modes:** PHOTO, VIDEO, NIGHT, LONG and PANO (see 2.5).

Whatever a key opens (a value's ruler, a list, the options, LOOK or FILM) appears over the bottom of the picture,
one at a time. A key with several values (TIMER, DRIVE, the chips of the NIGHT, LONG and DRIVE rows, METER and
the others) opens them all to pick from, as FORMAT does: in Studio and Minimal as a tray of keys over the bottom of
the picture, in the other screens as a list at the key. Pick one and the tray closes; nothing steps through the
values one tap at a time.

### Swipes on the picture (Studio and Minimal)

| Swipe | What it opens |
|---|---|
| **Down, from the top third** | The **options**: frames, metering, peaking, scopes (see 2.6) |
| **Down, on the rest of the picture** | The **lens filter**: which variants the lens keys hold (see 2.4) |
| **Up** | The **quick adjustments** (see 2.7) |

Each is one panel over the bottom of the picture, all its keys in view. A swipe down closes it; the options and the lens
filter also close by themselves after 8 s without a touch. A long press on a key explains it.

### Minimal

The same as Studio, with less around the picture:

- the exposure values in one slim line, the name beside the value (ISO 1600 · SS 1/100);
- the row above the picture in a drawer, opened from the handle above the picture (a tap, or a pull down);
- no footer line in Photo.

Minimal is the idea and drawing of iG0Lka_ru (Telegram).

### Backing over the picture (Studio and Minimal)

With 16:9 video, and 3:2 or 16:9 photos, the picture runs under the values, the lenses and the shutter. A dark
backing keeps them readable: **Settings > Display & Control > Layout > Controls over the picture >
Backing**, from 0% (fully transparent) to 100% (black), 55% by default.

## 2.2 Arranging the keys: EDIT and MEM

### EDIT (Studio and Minimal)

**Fn > EDIT** arranges the screen. While it is on, a card shows the gestures:

| Gesture | What it does |
|---|---|
| Tap a key | Moves it between the row above the picture and the Fn row |
| Hold and drag | The key follows your finger: along its row, or to the other one |
| **-** / **+** | Hides it / shows it again (options, exposure values and lenses) |
| RESET | Puts this mode back as it came |
| DONE | Finishes |

Photo, Video and NIGHT each keep their own arrangement, also after the app is reopened. A row whose keys are
all hidden takes no room.

### MEM (Photo)

MEM keeps five sets of photo settings, like a camera's custom modes: the exposure mode with shutter, ISO and
EV, the white balance, AF or MF, the look, and DNG / JPEG. In Studio and Minimal it is hidden at first:
**Fn > EDIT**, the **+** on MEM, then DONE. Original has Ed's own MEM (a MEM page in its drawers and a MEM key),
on the same five places. Not in Classic. The places are saved with the other settings and go into a backup.

- A tap on MEM shows the five places and what each holds (the file type in full, as DNG+JPG); a tap on a place
  applies it to the lens in use.
- A long press on a place saves the current settings there, renames it (up to 8 letters, shown on the key) or
  deletes it.
- **BACK** (or a long press on the MEM key) returns to the settings you had before the first place was applied.
- **RESET** sets auto exposure, EV 0, auto white balance and AF.

MEM is iG0Lka_ru's idea (Telegram); Ed built his on it (his #225).

### Long press on a key

A long press on most keys explains what the key does: RES, FORMAT, FPS, LOG, FILE, TIMER, TORCH, VIEW, SETUP and EDIT.
On these it does something instead:

| Key | Long press |
|---|---|
| **FILM**, **MULTI-F**, **STAB**, **CODEC**, **LOOK**, **DCP**, a lens | Opens its settings |
| **DRIVE** | Opens the burst viewer |
| **METER** | Settings > Exposure |
| **FLASH** (photo) | Turns the torch on and off |
| **MEM** | Goes back to the settings before |
| **P.FRAME** | Turns the photo frame on or off |
| **ISO**, **SHUTTER**, **WB**, **AF** | Locks the value in use |
| The last photo | Opens the Renderer |

A long press on a choice in the row a key opens (METER's MATRIX, DRIVE's BURST, a lens's ISZ...) explains that choice;
a tap picks it.

The same list is in **Settings > Display & Control > Long press on the keys**.

## 2.3 The exposure values

Under the picture in Studio, or in one slim line in Minimal: **ISO**, **SHUTTER**, **EV**, **WB** and
**AF**, plus **TELE** while the tele is in use. Each one works the same way:

| Gesture | What it does |
|---|---|
| **Tap** | Opens its ruler over the bottom of the picture; drag the ruler to set the value. **AUTO** (0.0 on EV) at its start gives it back to the camera. A tap on another value opens its ruler instead |
| **Drag on the value** | Sets it straight away, without the ruler: left/right, or up/down (right and up raise it) |
| **Double tap** | Puts it back: ISO and SHUTTER to auto, EV to 0.0, WB to auto, AF to continuous autofocus, TELE to 75 mm |
| **Long press** | Locks the value the camera is using now (ISO, SHUTTER, WB); on AF, locks the focus |

A value you have set yourself is shown in the theme's colour; one the camera is choosing is shown in white.

### Metering, Spot and RESET

With Rawr AE (the default), **METER** in the row above the picture (in Classic, **MTR** in the top sheet: a swipe down from
the top third of the picture) chooses how the camera reads the light: **Matrix** (the whole frame, the centre counts a little more), **Centre**, **Average**,
**Highlight** (keeps the brightest areas just below white) and **Spot**.

- **Spot** meters a small circle where you tap to focus: tap the face of someone against a bright window, and
  the exposure is set for the face. The AE circle shows the spot; drag it to meter somewhere else. Picking Spot
  starts the spot where the focus is.
- A **long press** on the picture meters a spot there without moving the focus, in any metering mode.
- **RESET** in the exposure row puts the lens in use back to Auto (exposure mode, ISO, shutter, EV, white
  balance and focus) and also the metering to Matrix and the slowest auto shutter (MAX SHUTTER) to Auto; **UNDO** brings
  everything back for a few seconds.

Tip: Matrix suits most scenes. Use Spot when the subject is much brighter or darker than its surroundings (a
stage, a backlit portrait), and Highlight for scenes where the bright parts matter most (sunsets, neon signs).

- **ISO and SHUTTER:** set one and the camera still chooses the other; set both for full manual exposure. In
  full manual, **EV** shows the meter instead: how far your exposure is from the camera's, read-only.
- **EV:** brighter or darker, while the camera keeps choosing ISO and shutter.
- **WB:** left/right changes the temperature, up/down the tint; the first direction you drag in wins.
- **AF:** the focus distance. Drag for manual focus (right or up is farther); double tap for autofocus again.
- **TELE** (the tele): its optical zoom, 75 to 100 mm (3.2x to 4.3x); the tele's lens key shows the zoom the
  optics are at. How it is set (a bar, a tape, or a wheel, dial or rocker at the picture's edge) is chosen in
  **Settings > Display & Control > Tele Zoom Control**.

If you prefer that a tap does not open the ruler, turn off **Settings > Display & Control > Tap opens slider
bar**; the drag and the double tap keep working.

## 2.4 The lenses and their variants

The lens row has one key per camera: **0.6x** (ultra-wide), **1x** (main), **3.2x** (the periscope tele, named
by the zoom its optics are at, 3.2x to 4.3x),
**Front** and **Multi** (just for fun: the 0.6x, 1x and 3.2x live at once in a grid, one press saves a
photo from each; hidden at first: **Fn > EDIT**, the **+** on Multi).
Under each key's name is the **variant** in use: the same camera run in another way.

- **A tap on another lens** switches to it, on the variant you last used there.
- **A tap on the lens in use** lists its variants over the bottom of the picture; tap one to switch.
- **Settings > Display & Control > Tap again for the next variant** (off by default): a tap on the lens in
  use steps to its next variant instead of opening the list.
- **Drag sideways on the lens buttons** for the **zoom dial** *(in testing)*: one arc through the lenses, the tele's optics and
  digital zoom, 0.6x to 120x on the 17 Ultra. Drag left to zoom in; let go and it closes.
- On the 17 Ultra, 0.6x, 1x and 3.2x switch without closing the camera *(in testing)*, in Normal, DCG, DSG and ISZ; the picture stops
  for 0.1 to 0.2 s at most changes. The 50 MP, LOFIC and front lenses still close one camera and open the next, about 0.6 s. **Settings > Photo > Capture > Lens switch > Classic** brings that back for
  all of them.
- A press of the shutter **while the lens is still switching** waits for the new lens (up to 3 s) and then takes
  the photo, so it is not lost. Where the camera had to close, that first photo is a single frame, even with MULTI-F on.
  Without closing, a merged photo waits up to 1 s for the new lens's frames, and can have fewer of them than usual.
- **Held sideways**, more than four lenses stand in two rows; while recording, the lens keys sit by your thumb.

### The lens filter (Studio and Minimal)

A **swipe down on the lower part of the picture** picks which variants the lens keys hold:

| Key | What it does |
|---|---|
| **ALL** | The lens in use holds all its variants |
| **FULLRES** / **DG** | The lens in use holds only its full-resolution / dual-gain ones; the other lenses stay as they are. With FULLRES a second row picks which one |
| **FULLRES ALL** / **DG ALL** | The same on every lens. With DG ALL the zoom stays on dual gain from one lens to the next |
| **The round arrow** | Every lens back to Normal |

A tap on the lit key takes it off. Each lens remembers its own filter, also after the app is reopened.

### 2x ISZ and 8.6x ISZ (Xiaomi 17 Ultra, *in testing*)

Two keys of their own in the lens row: the in-sensor zoom of the 1x and of the tele, always, in the dark too. The tele's list
also has a **6.4x ISZ**, whose optics move up to 8.6x.

- **By itself:** a zoom that rests at 2x, or at 8.6x on the tele, goes on in the in-sensor zoom when there is enough light.
- **Focus on 2x ISZ:** Rawr finds the sharpest distance itself, in about 3 s, when you go to it or tap. It then holds it until you
  turn the phone or the scene changes; a photo waits for it. While recording it moves only when you tap.
- **In video**, **Settings > Video > 2x and 8.6x in video** chooses between digital zoom (the default:
  less detail in 4K, the focus follows by itself) and ISZ (more detail).

### The variants (Xiaomi 17 Ultra)

| Variant | Lenses | What it is |
|---|---|---|
| **Normal** | All | The everyday mode: the sensor's binned 4:3 RAW (4096x3072, about 12 MP), fast and clean |
| **DCG / DSG / DAG** | 1x, 3.2x / 0.6x / Front | The sensor's 14-bit dual-gain readout, with a lower top ISO. Front DAG is 16:9 |
| **50MP** | 0.6x, 1x, 3.2x | The full 50 MP photo; the viewfinder stays binned at 30 fps. The camera does the remosaic |
| **50MP Q** | 1x, 3.2x | *Experimental.* 50 MP from the sensor's quad RAW, remosaiced by Rawr instead of the camera. For fine detail in sunlight, the plain 1x 50MP keeps a little more |
| **50>25** | 1x | The 50 MP photo resampled to 25 MP: faster merges, half-size DNGs |
| **200>50 / 200>25** | 3.2x | The tele's 200 MP frames merged (up to 6) into a 50 MP or 25 MP DNG |
| **200 SF** | 3.2x | One full 200 MP DNG (about 200 MB, DNG only) |
| **ISZ** | 1x, 3.2x | In-sensor zoom: the centre of the sensor at full resolution, a lossless 2x of that lens |
| **LOFIC** | 1x | Off by default (**Settings > Photo > Capture > LOFIC Lens**); needs Anton Tretiakov's X17U LOFIC RAW root module |

Every lens and variant can be changed in **Settings > Lenses**; **Reset to device default**, at the bottom of
the list, puts the built-in setup back.

## 2.5 The modes: Photo, Video, Night, Long and Pano

The five tabs at the bottom switch the mode; held sideways they fit in the side panel. Each mode keeps its own
lens and its own arrangement of keys. The rows of NIGHT, LONG and DRIVE sit across the picture: a long press on
any of their chips explains it, a double tap puts it back to its first value.

### Photo

A press of the shutter takes the photo; with **MULTI-F** on, several frames are taken and merged into one, for
less noise (hold the phone still until the shutter is ready again). In a quick series the later photos have fewer frames, as they
share the room with the ones still being made. The options above the picture:

| Key | What it sets |
|---|---|
| **FORMAT** | The photo's shape: Full (the whole sensor), 3:2, 5:4, 1:1, 16:9, 2.39 Scope or XPan. Only the JPEG is cropped; the DNG stays whole |
| **TIMER** | The self-timer (3, 5 or 10 s) and, in Photo, **AUTO TRIGGER** (see below) |
| **FLASH** | OFF, AUTO, ON or TORCH. A long press goes straight to TORCH and back |
| **METER** | How Rawr AE meters: MATRIX, CENTRE, AVG, HIGH or SPOT. Not in NIGHT and LONG |
| **FILM** | A film simulation over the look (see LOOK) |
| **MULTI-F** | Multiframe: the merge and its number of frames (Rexture, HDR+ Quality, HDR+ Bracketed) |
| **DRIVE** | SINGLE, BURST, INTERVAL, BRACKET, DOUBLE or DIPTYCH (see below) |
| **FILE** (Fn) | DNG, JPEG or both |
| **P.FRAME** (Fn) | A frame drawn on the finished photo (see below) |

**LOOK** (beside Fn) shows the look in use; a tap opens its panel: the looks in a row and, under them, every value of the one
in use.

- **Drag a value sideways** to change it, **tap** it for its ruler, **double tap** to put it back.
- **RESET** puts them all back; for 5 seconds it reads **UNDO**.
- On an AgX look, **ADV** shows the rest of its values.

In Classic it is a sheet with the looks as cards and their settings in tabs.

#### DRIVE (*in testing*)

Each choice has its settings in a row across the picture.

- **SINGLE:** one photo per press.
- **BURST:** a tap takes 10 to 300 RAW frames at 10, 15 or 30 fps into one .rraw file.
- **INTERVAL:** one RAW frame every 1 to 60 s into one .rraw, for time-lapses; **FRAMES** sets how many (up to
  600, or ∞ until you tap the shutter again). A burst or an interval stops by itself when less than 1 GB is free.
- **BRACKET:** a set of 3 to 9 ordinary photos around the meter, 1/3 to 3 EV apart, ISO held. **CENTRE** moves
  the set darker or brighter; hold **RANGE** and the viewfinder shows the photo under your finger. **HDR** merges
  the set afterwards: **JPG** (one photo, with ghosts removed), **DNG** (one 16-bit DNG with the whole range, for
  raw editors), **BOTH** or **OFF**. Not on the 50 MP lenses.
- **DOUBLE:** a double exposure, as film exposed twice. The first press takes the first photo; while you frame the
  second, the first shows over the picture as a ghost, so you can place the two together; the second press takes it.
  The combined photo is made from the two RAWs and saved after them (each photo is also saved on its own). The row
  shows which photo is next (1/2, 2/2), **CANCEL** after the first, and the result.
- **DIPTYCH:** two half frames side by side, as a half-frame film camera: the middle half of each photo, with a thin
  black line between. The parts left out are shaded on the picture while you frame.
- DOUBLE and DIPTYCH are not on the 50 MP and 200 MP lenses.
- A long press on **DRIVE** opens the **burst viewer**: the bursts, intervals and RAW videos as small pictures;
  **SAVE DNG** for one frame, and **STACK** (aligned and averaged) or **TRAILS** (the brightest of each frame) over
  up to 100 frames, into one 16-bit DNG.

Tips for DOUBLE: the photo is the average of the two, so a bright part of one shows through the dark parts of the
other. A face or a silhouette against a bright sky for the first photo and a texture (leaves, a city at night) for
the second works well; two busy photos turn to mush. A tripod keeps the two aligned if you want the same framing.

#### TIMER and AUTO TRIGGER

**TIMER** opens the self-timer (OFF, 3s, 5s, 10s) and, in Photo, **AUTO**. AUTO TRIGGER takes the photo by itself
when something happens in the frame. The phone has to stay still: a tripod or a steady support.

- **Motion** (LOW, MED, HIGH): fires when something moves in part of the frame - a bird landing on a feeder, a car
  passing, a jump. HIGH fires on smaller changes.
- **Lightning** (LOW, MED, HIGH): fires when the whole frame suddenly gets brighter - lightning, fireworks. The
  photo is built on the bright frame itself.
- While it is on, an **AUTO** badge shows on the picture with the shots taken; a tap on the badge turns it off. With
  AUTO on and no timer, the TIMER key reads AUTO.
- It starts watching 3 s after it is turned on (or after you come back to the camera), so your own hand does not
  fire it. A light switched on or off does not count as motion; flickering lights (LED strips, TVs) are left out.
- Not in NIGHT or LONG. Also in **Settings > Display & Control > Auto Trigger**.

Tips: start with **Motion · MED**. If it fires without reason, look at what moves in the frame (leaves, a pet, the
support itself) and frame it out or go to LOW. For lightning, point at the sky where the storm is and use **MED**,
with a short shutter so the sky does not wash out between flashes. Each shot is an ordinary photo, so MULTI-F, the
look and FILE apply as usual.

#### FILM

**FILM** turns the film simulation on and opens its panel, in the same place as LOOK's: the kinds of film (PRESETS, NEGATIVE,
CINEMA, SLIDE, **B&W**), the films of the one picked, then PAPER, MODEL, FILTER, GRAIN and HALATION, and the exposures (FILM EV,
PUSH, PRINT EV). A tap uses a film; **hold** one to see it on half of the picture without changing anything. **ALL PARAMS**
shows every film value, **RESET** goes back, **LOOKS** opens the looks. In Classic it is a sheet with tabs.

- **MODEL** is the spectral model: how the colours of the scene become light on the film. Hanatos 2026 is the usual one;
  Arctic 2026 and Athanor 2027 change the colours slightly, mostly in skies.
- **CineStill 800T** (CINEMA) draws a red halo around bright lights. It is slower than the other films; no halo in video.
- Besides the Kodak and Fujifilm stocks, there are stocks from Felix Jablonka's **FLX Film Lab**: Konica Centuria
  100 and 1600 and Impresa 50, Agfa Optima II 100 and Portrait XPS 160, Kodachrome 25, and 19 black-and-white films
  in the **B&W** tab (Tri-X, T-Max, Double-X, HP5 Plus, FP4 Plus, Pan F Plus, Delta, Ortho Plus, Acros, Neopan, APX,
  Polaroid 553 and Polapan). They are not LUTs: each is computed through the same film model as the other stocks,
  from the maker's data sheet.
- A black-and-white film prints on **Multigrade RC** by itself; PAPER also has Multigrade FB and the 2302 print
  film for a different contrast. Polaroid 553 and Polapan are instant prints and use no paper.

#### Photo frames (P.FRAME)

A frame drawn on the finished photo, with the phone's model, the shot's settings, your own text and a logo. Nine
designs in three kinds: text over the photo (OVERLAY, STAMP), a strip added to it (BAR, BAR DARK, CINEMA, FILM
EDGE) and a margin all round (BORDER, PLAIN, INSTANT), shown already drawn on your last photo. Hold one to see it
large; a tap uses it, a second tap opens its editor (position, size, colour, which details show, your text with
{date}, {lens} and {look}, the logo). **Save as my frame** keeps a design. The frame is drawn after the photo is
saved, by default as a second file named -FRAME beside the original; DNGs are never changed. Also in **Settings >
Photo > JPEG > Photo frame**.

### Video

The options above the picture are the resolution (1080p, 4K or **Open Gate**, the whole 4:3 sensor), the codec,
the frame rate, **LOG**, the frame's shape (cinema formats from 1.43:1 to 2.76:1) and **STAB**.

| Codec | What it is |
|---|---|
| **HEVC** | The everyday choice: small files |
| **HDR10 / DV** | HDR video; DV is Dolby Vision, on phones with its hardware encoder |
| **APV** | High-quality 10-bit 4:2:2, every frame a key frame; large files for editing |
| **RAW** | *In testing.* The sensor's RAW frames (Open Gate only), converted later to CinemaDNG in Settings > Video |

- **STAB** (*in testing*): gyro stabilisation (Standard zooms in 1.20x, Strong 1.25x; in Open Gate they record a
  crop instead), the lens OIS, or off. The viewfinder shows the stabilised picture before and while recording, and
  STAB on the recording line says what is steadying it (GYRO, OIS or OFF). **Level horizon**, **Optical + image
  stabilisation** and **Lighter stabilisation** are in Settings > Video (part 3).
- **LOG:** the log profiles for grading. The HDR profiles (HDR HLG and HLG ODRT, HDR PQ and PQ ODRT) are HDR
  pictures, not log: they are greyed out unless the codec is DV (the HLG pair) or HDR10 (the PQ pair).
- **FILM** (*in testing*): the film simulation in the recording too (SDR, up to 30 fps), with the film panel as in
  Photo. The key is at the right end of the row above the picture. Halation, the scanner and the print diffusion are photo only.
  With LOG or HDR on, above 30 fps or with a lens DCP the recording leaves the film out, and the key shows LOG,
  30+ or DCP instead of ON.
- **A lens DCP** colours the recording too. *In testing:* the first take with one after opening Rawr can stop for a moment at
  the start.
- **RACK FOCUS:** with manual focus (drag on **AF**), three keys appear on the picture's left edge. Focus on the
  first subject and tap **A**; focus on the second and tap **B** (a long press on A or B clears it). The third key
  glides the focus from one to the other over 1, 2, 4, 6 or 10 s (a long press picks the time), easing in and out,
  also while recording. The points are forgotten when you change lens. Tips: a tripod or a gimbal, two subjects at
  clearly different distances, and 2 to 4 s for a natural pull; the glide makes no sound, so it does not reach the
  recording.
- **FRONT** (*in testing*): the front camera in the recording, as a box (PIP) or half of the picture (DUAL).
- While recording, the controls fade out (a swipe brings them back) and **Settings > Video > Do not disturb**
  can silence the phone.
- While recording, the figures (sound, frame rate, dropped frames, GPU, CPU, power, heat, the clip's size, free
  storage, STAB) are in the line under the picture; held sideways, in one column in the black margin away from
  the shutter; in Open Gate held sideways, in the panel in place of the PHOTO / VIDEO strip.

### Night (*in testing*)

For shots on a tripod or a steady surface. NIGHT keeps a lens of its own; leaving it goes back to the lens Photo was on. In a row at the bottom of the picture:

- **PLAN:** AUTO, LOW LIGHT, ASTRO or **STAR TRAILS** (ASTRO and STAR TRAILS move to the 1x with focus at
  infinity).
- **TIME:** AUTO, or from 30 s to 6 min (STAR TRAILS: 10, 20, 30 min, 1 h or ∞).
- The shot it will take, and STEADY or TRIPOD from the gyroscope.

A press plans the shot from what the viewfinder sees and merges long frames (up to 8 s in Low light, 15 s in
Astro). During the run the shutter becomes a stop square and the screen dims. The row over the
picture goes, so the whole picture shows: a ring around the shutter fills as the time passes, and the frame, the
time left, the shot and its ISO stand beside it (LONG too).

**ASTRO** lines the frames up on the stars and keeps the ground still, so stars stay points; the JPEG gets a dark sky, the
DNG does not. It reads the sky when you press (up to 10 s) and picks the ISO; an ISO you set yourself is kept.

#### STAR TRAILS (*in testing*)

The stars' arcs across the sky as the Earth turns. The engine is apos-fandango's, from his Rawr X14U.

- On a tripod, pick **PLAN > STAR TRAILS** and a **TIME**, then press the shutter and leave the phone alone. It
  takes 10 s frames one after another and adds each to the picture as it comes in, so you see the trails grow.
- At the press it measures the sky: a dark sky gets ISO 800; a city sky gets a lower ISO (down to 50) and, if that
  is not enough, shorter frames, so the sky does not turn grey.
- TIME counts the exposure; each frame also takes about 1.8 s to save, so the panel shows the real length
  (for example "~11:48" for 10 MIN) and, during the run, the time left of it.
- Planes, satellites and hot pixels are taken out; frames smeared by a knock are left out. The optical
  stabilisation is off during the run and comes back after.
- The run ends at the TIME, with a tap on the stop square (the photo so far is kept), at 45 °C, or if three frames
  in a row do not come. The photo goes to the camera roll; the frames are DNGs in
  **Documents/Rawr Night/TRAILS_<date>**, for other stacking software on a computer.

Tips: the darker the sky, the more stars - away from street lights, with no moon if you can. Point to the north (in
the northern hemisphere) for circles around the pole star, elsewhere for longer lines. Include a little of the
ground for scale. 20 to 30 minutes give clear arcs; an hour or more, long ones. A full battery, or a power bank.
On the 17U a fine zigzag in the trails was seen once and is still being checked: feedback with clear-sky runs is
welcome.

### Long (*in testing*)

Long exposure as its own mode. In the row across the picture:

- **EFFECT:** **SMOOTH** averages the frames (moving water, clouds and crowds blur); **TRAILS** keeps the
  brightest of each frame (light trails, star trails).
- **LENGTH:** how long the exposure lasts.

In daylight SMOOTH stacks up to 30 short viewfinder frames handheld, aligned to the middle one. In the dark, and
TRAILS always, it takes frames of 1/4 s to 4 s: use a tripod. TRAILS in a bright scene says TOO BRIGHT.

### Pano (*in testing*)

Panoramas, **Wide** (one row, in any direction) or **3x3**. A tap starts the set and a guide shows where to point
next; each frame takes itself when the phone holds still on its place. The phone stitches the frames into one
JPEG, saved beside them.

## 2.6 Monitoring

In Studio and Minimal, what helps you judge the picture is in the **options**: swipe down from the top third of the picture, or
Fn > VIEW. All of it is in view at once:

| Key | What it does |
|---|---|
| **FRAMES** | How many photos are merged on this lens: tap or slide on the strip; a double tap goes back to the default |
| **AUTO EXPOSURE** | Rawr's own auto exposure or the camera's |
| **MAX SHUTTER** | The slowest shutter auto exposure may use |
| **OWN MF** / **OWN LOOK** | This lens keeps its own multiframe settings / its own look |
| **PEAKING**, **PEAK LEVEL** | Outlines what is sharp: OFF, FOCUS (while you focus by hand) or ALWAYS, and how strongly (LOW, NORMAL, HIGH) |
| **HIGHLIGHTS**, **SHADOWS** | Marks what is clipped in the RAW, and what goes black |
| **FALSE COLOUR** | Shows the exposure as colours |
| **WAVEFORM**, **VECTORSCOPE** | The scopes, as a small card over the picture: LUMA, RGB or PARADE, with lines at 0, 50 and 100% and clipping in red |
| **RESET LENS** | Exposure, white balance and focus of this lens back to automatic |

In Classic the same swipe, or the eye button, opens the **top sheet**, with tabs: exposure mode, the frames per lens, and the
monitoring and viewfinder panels.

**Level meter** and **Light meter** (lux, EV, colour temperature, flicker), and what shows on the screen (the exposure row, the
info bar, the lens bar and the size of its buttons) are in **Settings > Display & Control**.

## 2.7 Quick adjustments: swipe up

In Studio and Minimal, a **swipe up on the picture** opens a row with the values used most; a swipe down closes it.

- **Drag sideways on a key** to change it at once, the value large above it; to the right is more, as on the ISO and EV
  keys.
- A **tap** opens the list (HIGHLIGHTS, SHARPENING), switches NOISE REDUCTION, or opens the same ruler ISO, shutter, EV,
  WB and focus have; the key at its left, or a **double tap** on the value's key, goes back to the first value. A
  **long press** explains, on the keys, in the lists and on the ruler.
- **HIGHLIGHTS**: how blown-out areas are rebuilt (OFF, PROPAGATION, OPPOSED); with OPPOSED, a drag sets where they
  start. **COMPRESSION**: how softly they roll off to white (with OPPOSED).
- **RANGE** and **SHADOWS**: added to the look in use, which does not change; they stay when you change the look.
- **SHARPENING** and **NOISE REDUCTION**.
- A name too long for its key rolls.
- With **Fn > EDIT** on, the row shows too: hide its keys or drag them into another order.

Next: [3. Settings, menu by menu](03-settings.md).
