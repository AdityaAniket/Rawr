import sys, warnings, numpy as np
warnings.filterwarnings("ignore")
from spektrafilm.runtime.params_builder import init_params, digest_params
from spektrafilm.runtime.process import Simulator
M = np.array([[0.4124,0.3576,0.1805],[0.2126,0.7152,0.0722],[0.0193,0.1192,0.9505]])
WH = M.sum(1)
IMG = np.full((8,8,3), 0.184, dtype=np.float64)
def lab(rgb):
    t = (M@rgb)/WH; f = np.where(t>0.008856, np.cbrt(t), 7.787*t+16/116)
    return np.array([116*f[1]-16, 500*(f[0]-f[1]), 200*(f[1]-f[2])])
def base(film, paper, db):
    p = init_params(film, paper)
    import numpy as _np
    for prof in (p.film, p.print):
        w = getattr(prof.data, "hanatos2025_adaptation_window_params", None)
        if w is not None and _np.size(w) == 0:
            # Our engine treats an empty window as no window (all 1); same here.
            prof.data.hanatos2025_adaptation_window_params = _np.array([300.0, 5.0, 900.0, 5.0])
    p.io.input_color_space = "sRGB"; p.io.input_cctf_decoding = False
    p.io.output_color_space = "sRGB"; p.io.output_cctf_encoding = False
    p.camera.auto_exposure = False
    p.film_render.grain.active = False; p.film_render.halation.active = False
    try: p.print_render.glare.active = False
    except Exception: pass
    p.settings.neutral_print_filters_from_database = db
    return p
def measure(film, paper, my=None):
    p = base(film, paper, my is None)
    if my is not None:
        p.enlarger.c_filter_neutral = 0.0; p.enlarger.m_filter_neutral = float(my[0]); p.enlarger.y_filter_neutral = float(my[1])
    out = Simulator(digest_params(p)).process(IMG.copy())
    return lab(np.asarray(out)[2:6,2:6].reshape(-1,3).mean(0))
def solve(film, paper, start=(65.0,55.0)):
    my = np.array(start)
    for _ in range(25):
        F = measure(film, paper, my)[1:]
        if np.linalg.norm(F) < 0.05: break
        J = np.column_stack([(measure(film,paper,my+[2,0])[1:]-F)/2, (measure(film,paper,my+[0,2])[1:]-F)/2])
        my = np.clip(my - np.linalg.solve(J, F), 0, 300)
    return [0.0, float(my[0]), float(my[1])], float(np.linalg.norm(F))
