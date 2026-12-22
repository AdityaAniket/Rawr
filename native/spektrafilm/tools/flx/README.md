# Stocks from FLX Film Lab

The film simulation's stocks after Provia 100F, and the papers after 2393, come from
FLX Film Lab by Felix Jablonka (https://github.com/felixjablonka/flx-film-lab, `profiles/`,
at 627f70d, version 2.4.0). Its profiles are built from the manufacturers' published data
sheets in spektrafilm's profile format and are licensed CC BY-SA 4.0, as spektrafilm's are.
They are used unmodified.

Films: Konica Centuria Super 100 and 1600, Konica Impresa 50, Agfa Optima II 100,
Agfa Portrait XPS 160, Kodak Kodachrome 25, Kodak Tri-X 400
(and pushed two stops), T-Max 100, T-Max P3200, Double-X 5222, Ilford HP5 Plus, FP4 Plus,
Pan F Plus, Delta 100, 400 and 3200, Ortho Plus, Fujifilm Neopan 100 Acros II,
Neopan 1600, Agfa APX 25, 100 and 400, Polaroid 553, Polaroid Polapan Pro 100.
Papers: Ilford Multigrade RC Deluxe, Ilford Multigrade FB Classic, Kodak 2302.

How the tables are made:

1. Copy those profiles into spektrafilm-ofx 86476af `Resources/data/profiles/`, replace
   `tools/ofx_stock_lists.py` with `ofx_stock_lists.py` here and
   `Resources/data/filters/neutral_print_filters.json` with the one here, then run
   `tools/generate_profile_curves.py` as for the original stocks. With the original stock
   lists the same command still reproduces the shipped tables.
2. `neutral_print_filters.json` is spektrafilm-ofx's table plus this fork's additions:
   - the five new colour negatives on the eight colour papers, solved by
     `solve_neutral_filters.py` (run through `run_solve.py`): magenta and yellow that print a
     0.184 grey with a* = b* = 0, through Andrea Volpato's spektrafilm (3bb2c2d) runtime.
     The same solve reproduces spektrafilm's own table within 0.4 on the stocks it covers.
     A profile with no hanatos2025 window is given an open one (300/900 nm), as the
     Rawr engine treats it.
   - every film on the three black-and-white papers: no filtration (a silver paper prints
     neutral through any filtration).
   Black-and-white films on colour papers keep the generator's default filtration; the app
   puts a black-and-white film on a black-and-white paper when it is chosen.
