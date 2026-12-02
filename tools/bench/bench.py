#!/usr/bin/env python3
"""TIC-80 PSP compatibility bench. Runs ON THE BUILD HOST (see run.sh).

  bench.py run <tag> [cart ids...]   every cart in carts/ (or the ids): host-pristine, host-ours, then PPSSPP
  bench.py report <tag> [<old tag>]  table (+ before/after counts)

Per cart: results/<tag>/<id>/{lastrun.log,ppsspp.log,psp.png,host-pristine.txt,host-ours.txt,host-*.ppm}.
host-pristine = untouched upstream core on Linux (doubles), host-ours = our engine tree on Linux (LUA_32BITS),
psp = the BENCH EBOOT (scripted input, bench_input.h) in PPSSPP (PSPModel 1, 333 MHz), SLOTS in parallel, silent.
"""
import concurrent.futures as cf, json, os, re, shutil, subprocess, sys, time, zlib
from collections import Counter

# workspace holding the sibling repos + rigs: $PSPURP_WORKSPACE, default = parent dir of this repo
W = os.environ.get("PSPURP_WORKSPACE") or os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
B = f"{W}/tic80-bench"
CARTS, BIN, EMU = os.environ.get("CARTS", f"{B}/carts"), f"{B}/bin", f"{B}/emu"
SLOTS = int(os.environ.get("SLOTS", "4"))
WALL = 60   # s per PSP run (the BENCH EBOOT stops itself after 1500 ticks or 40 s)


def code_of(path):
    d, banks, code, i = open(path, "rb").read(), {}, b"", 0
    while i + 4 <= len(d):
        t, bank, size = d[i] & 31, d[i] >> 5, d[i + 1] | d[i + 2] << 8
        if size == 0 and t in (5, 19): size = 0x10000
        body = d[i + 4:i + 4 + size]; i += 4 + size
        if t == 5: banks[bank] = body
        elif t == 16:
            try: code += zlib.decompress(body)
            except Exception: pass
    code = b"".join(banks[k] for k in sorted(banks, reverse=True)) + code   # the core joins banks 7..0
    return code.decode("latin-1")


def input_needs(code):
    c = re.sub(r"--\[(=*)\[.*?\]\1\]|--[^\n]*", "", code, flags=re.S)
    pad = bool(re.search(r"\bbtnp?\s*\(", c))
    mouse = bool(re.search(r"\bmouse\s*\(", c))
    kbd = bool(re.search(r"\bkeyp?\s*\(", c))
    return {"pad": pad, "mouse": mouse, "kbd": kbd}


def host(binname, cid, out):
    try:
        p = subprocess.run([f"{BIN}/{binname}", f"{CARTS}/{cid}.tic", f"{out}/{binname}.ppm"], capture_output=True,
                           text=True, errors="replace", timeout=180)
        txt = p.stdout + (f"\nrc={p.returncode} {p.stderr[-500:]}" if p.returncode else "")
    except subprocess.TimeoutExpired:
        txt = "hang timeout"
    open(f"{out}/{binname}.txt", "w").write(txt)
    return txt


def psp_slot_setup(n):
    h = f"{EMU}/s{n}"
    m = f"{h}/.config/ppsspp"
    if not os.path.isdir(m):
        src = f"{W}/tic80-emu/home/.config/ppsspp"
        shutil.copytree(src, m, ignore=shutil.ignore_patterns("games", "AUDIO", "chain", "*.wav"))
        ini = f"{m}/PSP/SYSTEM/ppsspp.ini"
        s = open(ini).read().replace("DumpAudio = True", "DumpAudio = False")
        open(ini, "w").write(s)
    g = f"{m}/PSP/GAME/PSPURP"
    os.makedirs(f"{g}/players/tic80", exist_ok=True)
    shutil.copy(f"{BIN}/EBOOT-bench.PBP", f"{g}/players/tic80/EBOOT.PBP")
    return h, g


def psp(slot, cid, out):
    h, g = slot["home"], slot["game"]
    gd = f"{g}/games/{cid}"
    shutil.rmtree(gd, ignore_errors=True); os.makedirs(gd)
    shutil.copy(f"{CARTS}/{cid}.tic", f"{gd}/{cid}.tic")
    open(f"{g}/players/tic80/pspurp-launch.txt", "w").write(f"rom=ms0:/PSP/GAME/PSPURP/games/{cid}/{cid}.tic\nreturn=none\n")
    env = dict(os.environ, HOME=h, DISPLAY=slot["disp"], SDL_AUDIODRIVER="dummy")
    pp = subprocess.Popen(["PPSSPPSDL", "--windowed", f"--log={out}/ppsspp.log", f"{g}/players/tic80/EBOOT.PBP"],
                          env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    lr, t0, shot, state = f"{gd}/lastrun.log", time.time(), False, "timeout"
    while time.time() - t0 < WALL:
        time.sleep(0.5)
        txt = open(lr, errors="replace").read() if os.path.exists(lr) else ""
        if "bench_done" in txt or re.search(r"^(error|oom)=", txt, re.M):
            time.sleep(0.7); state = "ended"; break
        if pp.poll() is not None:
            state = "emu_exit"; break
    if pp.poll() is None:
        try:
            wid = subprocess.run(["xdotool", "search", "--pid", str(pp.pid)], env=env, capture_output=True,
                                 text=True, timeout=5).stdout.split()
            if wid:
                subprocess.run(["import", "-window", wid[-1], f"{out}/psp.png"], env=env, timeout=10,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except Exception:
            pass
        pp.terminate()
        try: pp.wait(3)
        except subprocess.TimeoutExpired: pp.kill(); pp.wait()
    if os.path.exists(lr): shutil.copy(lr, f"{out}/lastrun.log")
    open(f"{out}/psp_state.txt", "w").write(state)
    shutil.rmtree(gd, ignore_errors=True)


def parse_host(txt):
    if not txt: return {"s": "none"}
    m = re.search(r"^error (.*)", txt, re.M | re.S)
    if m: return {"s": "error", "msg": m.group(1).strip().splitlines()[0][:200] if m.group(1).strip() else ""}
    if txt.startswith("hang") or "\nhang" in txt: return {"s": "hang"}
    if "rc=" in txt: return {"s": "crash", "msg": txt[-200:]}
    m = re.search(r"ms_per_tick=([\d.]+)", txt)
    return {"s": "exit" if txt.find("\nexit ") >= 0 or txt.startswith("exit") else "ok", "ms": float(m.group(1)) if m else None}


def parse_psp(out):
    lr = open(f"{out}/lastrun.log", errors="replace").read() if os.path.exists(f"{out}/lastrun.log") else ""
    state = open(f"{out}/psp_state.txt").read() if os.path.exists(f"{out}/psp_state.txt") else "?"
    pl = open(f"{out}/ppsspp.log", errors="replace").read() if os.path.exists(f"{out}/ppsspp.log") else ""
    r = {"state": state}
    stats = re.findall(r"^stats=.*?ticks=([\d.]+).*?busy=(\d+)%", lr, re.M)
    if stats: r["tps"], r["busy"] = float(stats[-1][0]), int(stats[-1][1])
    m = re.search(r"^(error|oom)=(.*)", lr, re.M)
    if m:
        r["s"], r["msg"] = ("oom" if m.group(1) == "oom" else "error"), m.group(2)[:300]
        # the error screen text continues on following lines (psp_fatal writes the message once)
        return r
    if "bench_done" in lr:
        r["s"] = "ok"; return r
    if re.search(r"^exit=", lr, re.M) and "first_frame" in lr:
        r["s"] = "exit"; return r
    crash = re.search(r"(Bad execution access|Bad memory access|Invalid memory access|MemFault|Break instruction hit|Crash!).{0,160}", pl, re.I)
    if crash: r["s"], r["msg"] = "crash", crash.group(0)[:200]; return r
    ms = re.findall(r"^milestone=(\w+)", lr, re.M)
    r["s"] = "hang"; r["msg"] = "last milestone " + (ms[-1] if ms else "none") + ("" if stats else ", no stats")
    return r


def classify(c):
    p, hp = c["psp"], c["host_pristine"]
    if p["s"] in ("error", "oom"):
        return "error"
    if p["s"] == "crash": return "crash"
    if p["s"] == "hang": return "hang"
    inp = c["input"]
    if not inp["pad"] and (inp["mouse"] or inp["kbd"]): return "needs mouse/kbd"
    if p.get("tps") is not None and p["tps"] < 45: return "slow"
    return "works"


def run(tag, ids):
    R = f"{B}/results/{tag}"
    os.makedirs(R, exist_ok=True)
    idx = {e["id"]: e for e in json.load(open(f"{CARTS}/index.json"))} if os.path.exists(f"{CARTS}/index.json") else {}
    ids = ids or sorted(f[:-4] for f in os.listdir(CARTS) if f.endswith(".tic"))
    for cid in ids: os.makedirs(f"{R}/{cid}", exist_ok=True)
    with cf.ThreadPoolExecutor(6) as ex:
        list(ex.map(lambda a: host(*a), [(b, cid, f"{R}/{cid}") for cid in ids for b in ("host-pristine", "host-ours")
                                          if os.environ.get("HOST", "1") == "1" or not os.path.exists(f"{R}/{cid}/{b}.txt")]))
    print("host runs done", flush=True)
    slots, xs = [], []
    for n in range(SLOTS):
        disp = f":{96 + n}"
        xs.append(subprocess.Popen(["Xvfb", disp, "-screen", "0", "640x480x24"], stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL))
        h, g = psp_slot_setup(n)
        slots.append({"home": h, "game": g, "disp": disp})
    time.sleep(1)
    import queue
    q = queue.Queue()
    for s in slots: q.put(s)

    def job(cid):
        s = q.get()
        try: psp(s, cid, f"{R}/{cid}")
        finally: q.put(s)
        print("psp", cid, flush=True)
    try:
        with cf.ThreadPoolExecutor(SLOTS) as ex: list(ex.map(job, ids))
    finally:
        for x in xs: x.terminate()
    summary = []
    for cid in ids:
        out = f"{R}/{cid}"
        c = {"id": cid, "name": idx.get(cid, {}).get("name", cid), "src": idx.get(cid, {}).get("src", ""),
             "input": input_needs(code_of(f"{CARTS}/{cid}.tic")),
             "host_pristine": parse_host(open(f"{out}/host-pristine.txt").read()),
             "host_ours": parse_host(open(f"{out}/host-ours.txt").read()), "psp": parse_psp(out)}
        c["class"] = classify(c)
        summary.append(c)
    json.dump(summary, open(f"{R}/summary.json", "w"), indent=1)
    report(tag)


def report(tag, old=None):
    S = json.load(open(f"{B}/results/{tag}/summary.json"))
    print(f"{'id':28} {'class':16} {'psp':6} {'tps':>5} {'pristine':9} {'ours':6} msg")
    for c in S:
        p = c["psp"]
        print(f"{c['id'][:28]:28} {c['class']:16} {p['s']:6} {p.get('tps', ''):>5} {c['host_pristine']['s']:9} "
              f"{c['host_ours']['s']:6} {(p.get('msg') or c['host_ours'].get('msg') or '')[:110]}")
    cnt = Counter(c["class"] for c in S)
    both = sum(1 for c in S if c["class"] == "error" and c["host_pristine"]["s"] == "error")
    print("\nCOUNTS", tag, dict(cnt), f"(errors also on desktop: {both})")
    if old:
        O = {c["id"]: c for c in json.load(open(f"{B}/results/{old}/summary.json"))}
        print("BEFORE", old, dict(Counter(c["class"] for c in O.values())))
        for c in S:
            if c["id"] in O and O[c["id"]]["class"] != c["class"]:
                print(f"  {c['id']}: {O[c['id']]['class']} -> {c['class']}")


if __name__ == "__main__":
    if sys.argv[1] == "run": run(sys.argv[2], sys.argv[3:])
    else: report(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
