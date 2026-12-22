// Verifies tonemap::look::colorbalance and tonemap::look::gamutlimit against reference values from an
// independent port of darktable's colorbalancergb.c and channelmixerrgb.c gamut handling (fixture
// tests/look_fixtures/cb_gl.txt), plus neutral / identity checks and a timing report.
//
// Usage: test_colorbalance_gamutlimit [path/to/cb_gl.txt]
// Default path: TONEMAP_LOOK_FIXTURES (compile definition) or tests/look_fixtures/cb_gl.txt.
// Pass criterion per output channel: |out - ref| <= 1e-5 where |ref| <= 1, relative <= 1e-5 above;
// non-finite references must be matched exactly (NaN with NaN, +-inf with the same inf).

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "tonemap/look/ColorBalanceRgb.h"
#include "tonemap/look/GamutLimit.h"

#ifndef TONEMAP_LOOK_FIXTURES
#define TONEMAP_LOOK_FIXTURES "tests/look_fixtures/cb_gl.txt"
#endif

namespace cb = tonemap::look::colorbalance;
namespace gl = tonemap::look::gamutlimit;
using tonemap::look::Vec3d;

namespace {

struct Field {
    const char* name;
    double cb::Params::*member;
};
const Field kFields[] = {
    {"hue_angle", &cb::Params::hue_angle},
    {"vibrance", &cb::Params::vibrance},
    {"contrast", &cb::Params::contrast},
    {"chroma_global", &cb::Params::chroma_global},
    {"saturation_global", &cb::Params::saturation_global},
    {"brilliance_global", &cb::Params::brilliance_global},
    {"global_Y", &cb::Params::global_Y},
    {"global_C", &cb::Params::global_C},
    {"global_H", &cb::Params::global_H},
    {"shadows_Y", &cb::Params::shadows_Y},
    {"shadows_C", &cb::Params::shadows_C},
    {"shadows_H", &cb::Params::shadows_H},
    {"midtones_Y", &cb::Params::midtones_Y},
    {"midtones_C", &cb::Params::midtones_C},
    {"midtones_H", &cb::Params::midtones_H},
    {"highlights_Y", &cb::Params::highlights_Y},
    {"highlights_C", &cb::Params::highlights_C},
    {"highlights_H", &cb::Params::highlights_H},
    {"chroma_shadows", &cb::Params::chroma_shadows},
    {"chroma_midtones", &cb::Params::chroma_midtones},
    {"chroma_highlights", &cb::Params::chroma_highlights},
    {"saturation_shadows", &cb::Params::saturation_shadows},
    {"saturation_midtones", &cb::Params::saturation_midtones},
    {"saturation_highlights", &cb::Params::saturation_highlights},
    {"brilliance_shadows", &cb::Params::brilliance_shadows},
    {"brilliance_midtones", &cb::Params::brilliance_midtones},
    {"brilliance_highlights", &cb::Params::brilliance_highlights},
    {"shadows_weight", &cb::Params::shadows_weight},
    {"highlights_weight", &cb::Params::highlights_weight},
    {"mask_grey_fulcrum", &cb::Params::mask_grey_fulcrum},
    {"white_fulcrum", &cb::Params::white_fulcrum},
    {"grey_fulcrum", &cb::Params::grey_fulcrum},
};

int g_failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        g_failures++;
    }
}

double parseNum(const std::string& s) { return std::strtod(s.c_str(), nullptr); }  // accepts NaN / Infinity

struct Stats {
    double absMax = 0;  // |ref| <= 1
    double relMax = 0;  // |ref| > 1
    long values = 0, nonFinite = 0, bad = 0;
    std::string worst;
};

// returns true if within tolerance
bool compare(double out, double ref, Stats& st, const std::string& where) {
    st.values++;
    if (!std::isfinite(ref)) {
        st.nonFinite++;
        const bool ok = std::isnan(ref) ? std::isnan(out) : out == ref;
        if (!ok) {
            st.bad++;
            if (st.bad <= 5) std::printf("  mismatch (non-finite) %s: out %.9g ref %.9g\n", where.c_str(), out, ref);
        }
        return ok;
    }
    if (!std::isfinite(out)) {
        st.bad++;
        if (st.bad <= 5) std::printf("  mismatch %s: out %.9g ref %.9g\n", where.c_str(), out, ref);
        return false;
    }
    const double d = std::fabs(out - ref);
    double e;
    if (std::fabs(ref) <= 1) {
        e = d;
        if (e > st.absMax) {
            st.absMax = e;
            if (e > 1e-7) st.worst = where;
        }
    } else {
        e = d / std::fabs(ref);
        if (e > st.relMax) {
            st.relMax = e;
            if (e > 1e-7) st.worst = where;
        }
    }
    if (e > 1e-5) {
        st.bad++;
        if (st.bad <= 5) std::printf("  mismatch %s: out %.12g ref %.12g\n", where.c_str(), out, ref);
        return false;
    }
    return true;
}

template <class F>
double nsPerApply(F&& fn, const std::vector<Vec3d>& in, int reps) {
    double sink = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int r = 0; r < reps; r++)
        for (const Vec3d& v : in) {
            const Vec3d o = fn(v);
            sink += o[0] + o[1] + o[2];
        }
    const auto t1 = std::chrono::steady_clock::now();
    volatile double keep = sink;
    (void)keep;
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / (static_cast<double>(in.size()) * reps);
}

}  // namespace

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : TONEMAP_LOOK_FIXTURES;
    std::ifstream f(path);
    if (!f) {
        std::printf("cannot open fixtures %s\n", path);
        return 2;
    }

    // ---------- fixtures ----------
    std::vector<Vec3d> inputs;
    Stats cbD, cbF, glD, glF;  // double API, float API
    int cbSets = 0, glSets = 0;
    std::string tok;
    bool sawEnd = false;
    while (f >> tok) {
        if (tok[0] == '#') {
            std::getline(f, tok);
            continue;
        }
        if (tok == "inputs") {
            size_t n = 0;
            f >> n;
            inputs.resize(n);
            for (size_t i = 0; i < n; i++)
                for (int c = 0; c < 3; c++) {
                    f >> tok;
                    // float32 values printed with 9 digits: parse as float to get the exact reference value
                    inputs[i][c] = static_cast<double>(std::strtof(tok.c_str(), nullptr));
                }
        } else if (tok == "set") {
            std::string mod, label, line;
            size_t rows = 0;
            f >> mod >> label >> rows;
            std::getline(f, line);
            cb::Params cp;
            gl::Params gp;
            size_t pos = 0;
            while (pos < line.size()) {
                while (pos < line.size() && line[pos] == ' ') pos++;
                size_t endp = line.find(' ', pos);
                if (endp == std::string::npos) endp = line.size();
                if (endp > pos) {
                    const std::string kv = line.substr(pos, endp - pos);
                    const size_t eq = kv.find('=');
                    const std::string k = kv.substr(0, eq);
                    const double v = parseNum(kv.substr(eq + 1));
                    bool known = false;
                    if (mod == "cb") {
                        for (const Field& fd : kFields)
                            if (k == fd.name) {
                                cp.*fd.member = v;
                                known = true;
                            }
                    } else {
                        if (k == "on") gp.on = v != 0, known = true;
                        if (k == "gamut") gp.gamut = v, known = true;
                        if (k == "clip") gp.clip = v != 0, known = true;
                    }
                    if (!known) {
                        std::printf("unknown key %s in set %s\n", k.c_str(), label.c_str());
                        return 2;
                    }
                }
                pos = endp;
            }
            const bool isCb = mod == "cb";
            (isCb ? cbSets : glSets)++;
            const cb::Prepared cP = cb::prepare(cp);
            const gl::Prepared gP = gl::prepare(gp);
            for (size_t r = 0; r < rows; r++) {
                size_t idx = 0;
                double ref[3];
                f >> idx;
                for (double& v : ref) {
                    f >> tok;
                    v = parseNum(tok);
                }
                if (idx >= inputs.size()) {
                    std::printf("bad index\n");
                    return 2;
                }
                const Vec3d& in = inputs[idx];
                const Vec3d o = isCb ? cb::apply(in, cP) : gl::apply(in, gP);
                const tonemap::color::Vec3 inF{static_cast<float>(in[0]), static_cast<float>(in[1]),
                                               static_cast<float>(in[2])};
                const tonemap::color::Vec3 oF = isCb ? cb::apply(inF, cP) : gl::apply(inF, gP);
                for (int c = 0; c < 3; c++) {
                    char where[160];
                    std::snprintf(where, sizeof where, "%s/%s in#%zu (%.9g %.9g %.9g) ch%d", mod.c_str(),
                                  label.c_str(), idx, in[0], in[1], in[2], c);
                    compare(o[c], ref[c], isCb ? cbD : glD, where);
                    compare(static_cast<double>(oF[c]), ref[c], isCb ? cbF : glF, where);
                }
            }
        } else if (tok == "end") {
            sawEnd = true;
            break;
        } else {
            std::printf("unexpected token %s\n", tok.c_str());
            return 2;
        }
    }
    check(sawEnd && cbSets > 0 && glSets > 0 && !inputs.empty(), "fixtures complete");
    std::printf("fixtures: %zu inputs, %d colour balance sets, %d gamut limit sets\n", inputs.size(), cbSets, glSets);
    auto report = [](const char* name, const Stats& st) {
        std::printf("  %-28s values %7ld  max abs err (|ref|<=1) %.3e  max rel err (|ref|>1) %.3e  "
                    "non-finite refs %ld  failures %ld\n",
                    name, st.values, st.absMax, st.relMax, st.nonFinite, st.bad);
        if (!st.worst.empty()) std::printf("    worst: %s\n", st.worst.c_str());
    };
    report("colorbalance (double API)", cbD);
    report("colorbalance (float API)", cbF);
    report("gamutlimit (double API)", glD);
    report("gamutlimit (float API)", glF);
    check(cbD.bad == 0 && cbF.bad == 0, "colour balance matches the reference");
    check(glD.bad == 0 && glF.bad == 0, "gamut limit matches the reference");

    // ---------- isNeutral ----------
    {
        cb::Params p;
        check(cb::isNeutral(p), "colorbalance defaults are neutral");
        for (const Field& fd : kFields) {
            cb::Params q;
            q.*fd.member += 0.01;
            if (cb::isNeutral(q)) {
                std::printf("  field %s\n", fd.name);
                check(false, "colorbalance: changing a field makes it non-neutral");
            }
        }
        gl::Params g;
        g.on = true;
        check(!gl::isNeutral(g), "gamutlimit on is not neutral");
        g.on = false;
        check(gl::isNeutral(g), "gamutlimit off is neutral");
    }

    // ---------- near-identity behaviour ----------
    {
        // colour balance at defaults keeps greys (scene-linear, dark to bright)
        const cb::Prepared P = cb::prepare(cb::Params{});
        double worst = 0;
        for (int i = 0; i <= 160; i++) {
            const double v = 0.18 * std::pow(2.0, -12 + 18 * i / 160.0);
            const Vec3d o = cb::apply(Vec3d{v, v, v}, P);
            for (int c = 0; c < 3; c++) worst = std::fmax(worst, std::fabs(o[c] - v) / std::fmax(v, 1e-3));
        }
        std::printf("colorbalance defaults on greys: max rel deviation %.3e\n", worst);
        check(worst <= 1e-5, "colorbalance defaults keep greys");
        // a moderately saturated in-gamut colour stays put at defaults
        const Vec3d mid{0.3, 0.2, 0.1};
        const Vec3d om = cb::apply(mid, P);
        double dm = 0;
        for (int c = 0; c < 3; c++) dm = std::fmax(dm, std::fabs(om[c] - mid[c]));
        std::printf("colorbalance defaults on (0.3 0.2 0.1): max abs deviation %.3e\n", dm);
        check(dm <= 1e-5, "colorbalance defaults keep an in-gamut colour");

        // gamut limit with compression 0 is the matrix round trip for colours away from the Rec2020 primaries
        // (near the primaries the D50 XYZ clip moves them, as in darktable: Rec2020 red has Z < 0 in D50)
        gl::Params g;
        g.gamut = 0;
        const gl::Prepared G = gl::prepare(g);
        double gw = 0;
        for (const Vec3d& in : inputs) {
            const double mx = std::fmax(in[0], std::fmax(in[1], in[2]));
            const double mn = std::fmin(in[0], std::fmin(in[1], in[2]));
            if (!(mn >= 0.05 * mx) || !std::isfinite(mx)) continue;
            const Vec3d o = gl::apply(in, G);
            for (int c = 0; c < 3; c++) gw = std::fmax(gw, std::fabs(o[c] - in[c]) / std::fmax(1.0, std::fabs(in[c])));
        }
        std::printf("gamutlimit gamut=0 on unsaturated inputs: max deviation %.3e\n", gw);
        check(gw <= 1e-5, "gamutlimit gamut=0 is an identity on unsaturated input");
        // neutral greys are never moved by the default limit
        const gl::Prepared Gd = gl::prepare(gl::Params{});
        double gg = 0;
        for (double v : {1e-4, 0.01, 0.18, 1.0, 16.0}) {
            const Vec3d o = gl::apply(Vec3d{v, v, v}, Gd);
            for (int c = 0; c < 3; c++) gg = std::fmax(gg, std::fabs(o[c] - v) / std::fmax(1.0, v));
        }
        std::printf("gamutlimit defaults on greys: max deviation %.3e\n", gg);
        check(gg <= 1e-5, "gamutlimit defaults keep greys");
    }

    // ---------- timing ----------
    {
        std::vector<Vec3d> in;
        for (const Vec3d& v : inputs)
            if (std::isfinite(v[0] + v[1] + v[2])) in.push_back(v);
        const int reps = 40;
        cb::Params wheels;
        wheels.shadows_Y = 0.2, wheels.shadows_C = 0.3, wheels.shadows_H = 120;
        wheels.highlights_Y = -0.2, wheels.highlights_C = 0.15, wheels.highlights_H = 250;
        wheels.midtones_Y = 0.1, wheels.midtones_C = 0.08, wheels.midtones_H = 40;
        wheels.global_Y = 0.02, wheels.global_C = 0.008, wheels.global_H = 300;
        wheels.contrast = 0.3, wheels.hue_angle = 25, wheels.chroma_midtones = 0.2, wheels.saturation_global = 0.2;
        cb::Params global;
        global.chroma_global = 0.3, global.vibrance = 0.4, global.saturation_global = -0.3;
        const cb::Prepared Pd = cb::prepare(cb::Params{}), Pw = cb::prepare(wheels), Pg = cb::prepare(global);
        const gl::Prepared Gd = gl::prepare(gl::Params{});
        gl::Params g25;
        g25.gamut = 2.5;
        const gl::Prepared G25 = gl::prepare(g25);
        const double tD = nsPerApply([&](const Vec3d& v) { return cb::apply(v, Pd); }, in, reps);
        const double tG = nsPerApply([&](const Vec3d& v) { return cb::apply(v, Pg); }, in, reps);
        const double tW = nsPerApply([&](const Vec3d& v) { return cb::apply(v, Pw); }, in, reps);
        const double tL = nsPerApply([&](const Vec3d& v) { return gl::apply(v, Gd); }, in, reps);
        const double tL25 = nsPerApply([&](const Vec3d& v) { return gl::apply(v, G25); }, in, reps);
        std::printf("timing (%zu inputs x %d): colorbalance defaults %.0f ns/apply, global controls %.0f, "
                    "all wheels + masks %.0f; gamutlimit default %.0f, gamut 2.5 %.0f\n",
                    in.size(), reps, tD, tG, tW, tL, tL25);
    }

    std::printf(g_failures == 0 ? "PASS\n" : "FAILED (%d)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
