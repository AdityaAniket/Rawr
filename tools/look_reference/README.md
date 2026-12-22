# Look engine reference fixtures

Independent JavaScript ports of the darktable maths the look engine implements (colour balance rgb, the scene
colour limit from colour calibration, the colour equalizer, and the grading curves), and the scripts that turn
them into the golden files the C++ tests compare against.

| Script | Writes (`native/tonemap_engine/tests/look_fixtures/`) | Used by |
|---|---|---|
| `fixtures_cb_gl.mjs` | `cb_gl.txt` | `tests/look/test_colorbalance_gamutlimit.cpp` |
| `fixtures_ce_cv.mjs` | `colorequal.bin`, `grading_curves.bin` | `tests/look/test_colorequal_curves.cpp` |

The fixtures are committed so the tests need no extra tools. Regenerate them only after a deliberate change to
the maths (needs Node 18 or newer):

```sh
node tools/look_reference/fixtures_cb_gl.mjs
node tools/look_reference/fixtures_ce_cv.mjs
```

The output is deterministic: running the scripts on an unchanged port reproduces the committed files byte for byte.
