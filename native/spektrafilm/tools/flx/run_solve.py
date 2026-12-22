import sys, json, solve_neutral_filters as S
films = sys.argv[1].split(","); papers = sys.argv[2].split(","); out = sys.argv[3]
try: res = json.load(open(out))
except Exception: res = {}
for p in papers:
    for f in films:
        if res.get(p,{}).get(f): continue
        try: v, r = S.solve(f, p)
        except Exception as e: print("ERR", f, p, e, flush=True); continue
        res.setdefault(p, {})[f] = v + [r]
        print(f"{f:30s} {p:32s} {v[1]:6.1f} {v[2]:6.1f} res {r:.3f}", flush=True)
        json.dump(res, open(out, "w"), indent=1)
