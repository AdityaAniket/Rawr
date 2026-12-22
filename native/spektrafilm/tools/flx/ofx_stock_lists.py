"""Shared OFX stock ordering for the self-contained native plugin build."""

from __future__ import annotations


DEFAULT_FILM_STOCK = "kodak_portra_400"
DEFAULT_PAPER_STOCK = "kodak_portra_endura"

_LEGACY_FILM_ORDER = (
    "kodak_ektar_100",
    "kodak_portra_160",
    "kodak_portra_400",
    "kodak_portra_800",
    "kodak_portra_800_push1",
    "kodak_portra_800_push2",
    "kodak_gold_200",
    "kodak_ultramax_400",
    "kodak_vision3_50d",
    "kodak_vision3_250d",
    "kodak_verita_200d",
    "kodak_vision3_200t",
    "kodak_vision3_500t",
    "fujifilm_pro_400h",
    "fujifilm_c200",
    "fujifilm_xtra_400",
    "kodak_ektachrome_100",
    "kodak_kodachrome_64",
    "fujifilm_velvia_100",
    "fujifilm_provia_100f",
    "konica_centuria_super_100",
    "konica_centuria_super_1600",
    "konica_impresa_50",
    "agfa_optima_ii_100",
    "agfa_portrait_xps_160",
    "kodak_kodachrome_25",
    "kodak_tri_x_400",
    "kodak_tri_x_400_push2",
    "kodak_t_max_100",
    "kodak_t_max_p3200",
    "kodak_double_x_5222",
    "ilford_hp5_plus",
    "ilford_fp4_plus",
    "ilford_pan_f_plus",
    "ilford_delta_100",
    "ilford_delta_400",
    "ilford_delta_3200",
    "ilford_ortho_plus",
    "fujifilm_neopan_100_acros_ii",
    "fujifilm_neopan_1600",
    "agfa_apx_25",
    "agfa_apx_100",
    "agfa_apx_400",
    "polaroid_553",
    "polaroid_polapan_pro_100",
)

_LEGACY_PAPER_ORDER = (
    "kodak_endura_premier",
    "kodak_ultra_endura",
    "kodak_ektacolor_edge",
    "kodak_supra_endura",
    "kodak_portra_endura",
    "fujifilm_crystal_archive_typeii",
    "kodak_2383",
    "kodak_2393",
    "ilford_multigrade_rc_deluxe",
    "ilford_multigrade_fb_classic",
    "kodak_2302",
)


FILMS = list(_LEGACY_FILM_ORDER)
PAPERS = list(_LEGACY_PAPER_ORDER)
DEFAULT_FILM_INDEX = FILMS.index(DEFAULT_FILM_STOCK)
DEFAULT_PAPER_INDEX = PAPERS.index(DEFAULT_PAPER_STOCK)


__all__ = [
    "DEFAULT_FILM_INDEX",
    "DEFAULT_FILM_STOCK",
    "DEFAULT_PAPER_INDEX",
    "DEFAULT_PAPER_STOCK",
    "FILMS",
    "PAPERS",
]
