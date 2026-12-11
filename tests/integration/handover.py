#!/usr/bin/env python3
"""An update without interruption, end to end (src/app/handover.hpp).

Scope A runs on a real MXL pattern flow, routed over IS-05, registered in a stand-in registry.
Scope B starts as a standby on the same output domain, seed and state directory (as the
orchestrator starts the new version, on ports of its own), takes over A's state and A's output
flow at a grain, and A stops; B registers. mxl-scopes-grab reads every output grain meanwhile:
none may be missing or invalid. Then B hands over to C the same way, and so on, once per case:

- static picture (bars), afterglow 160 ms: every grain after the switch is the picture A drew;
- moving picture (a level stepping through 25 pictures, each for 2 grains, so that an update at
  25 Hz takes the same pictures whichever grain of a pair it reads), afterglow off, RGB parade:
  every grain after the switch is one of the pictures A drew in the cycles before;
- moving picture, afterglow 160 ms: informative (the afterglow fades by the wall clock, so no
  two processes, nor two cycles of one, draw bit-identical pictures);
- an aborted handover: the running scope writes on, no grain missing.

Before that, the start-up check (mxl-handover v0.3.0 Handover::start): a standby with nobody
running starts active; next to a process that only holds the presence lock in the state
directory, or next to a scope that writes no output flow yet (nothing routed, just started), it
is a standby, and stopping it leaves the running scope's output domain alone.

    python3 tests/integration/handover.py BUILD_DIR [WORK_DIR]

BUILD_DIR has mxl-scopes, mxl-scopes-writer and mxl-scopes-grab; LD_LIBRARY_PATH finds libmxl.
Exit status 0 when every check passes.
"""
import fcntl, json, os, shutil, signal, socket, subprocess, sys, time, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = sys.argv[1] if len(sys.argv) > 1 else "build"
ROOT = sys.argv[2] if len(sys.argv) > 2 else "/tmp/scopes-handover"
DOMAIN_ID = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"
FLOW_ID = "bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb"
REG_PORT = 13219
PORTS = [(18181, 13341), (18182, 13343)]
procs, failures = [], []


def host_address():
    """A non-loopback IPv4 address of this host (NMOS_HOST_ADDRESS must be one)."""
    if os.environ.get("NMOS_HOST_ADDRESS"):
        return os.environ["NMOS_HOST_ADDRESS"]
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("192.0.2.1", 9))
        return s.getsockname()[0]
    finally:
        s.close()


def call(method, url, body=None, ok=(200,)):
    data = None if body is None else (body if isinstance(body, bytes) else json.dumps(body).encode())
    req = urllib.request.Request(url, data, {"content-type": "application/json"}, method=method)
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            raw = r.read()
            return r.status, (json.loads(raw) if raw[:1] in (b"{", b"[") else raw.decode())
    except urllib.error.HTTPError as e:
        raw = e.read().decode()
        if e.code in ok:
            return e.code, json.loads(raw) if raw[:1] == "{" else raw
        raise RuntimeError(f"{method} {url}: {e.code} {raw}")


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + (f"  ({detail})" if detail != "" else ""), flush=True)
    if not ok:
        failures.append(name)


def wait(what, f, timeout=20):
    end = time.time() + timeout
    while time.time() < end:
        try:
            v = f()
            if v:
                return v
        except Exception:
            pass
        time.sleep(0.05)
    raise RuntimeError(f"timed out waiting for {what}")


class Scope:
    def __init__(self, name, ports, env, extra=None, started=None):
        self.name, (self.web, self.nmos) = name, ports
        e = dict(env)
        e.update({"WEB_PORT": str(self.web), "NMOS_PORT": str(self.nmos)})
        e.update(extra or {})
        self.log = f"{ROOT}/{name}.log"
        self.p = subprocess.Popen([f"{BUILD}/mxl-scopes"], env=e, stdout=open(self.log, "w"), stderr=subprocess.STDOUT)
        procs.append(self.p)
        if started:
            started(self.p)
        wait(f"scope {name}", lambda: call("GET", self.api("/handover"))[0] == 200)

    def api(self, path):
        return f"http://127.0.0.1:{self.web}/api/v1{path}"

    def node(self, path):
        return f"http://127.0.0.1:{self.nmos}/x-nmos{path}"

    def handover(self):
        return call("GET", self.api("/handover"))[1]

    def stop(self):
        self.p.send_signal(signal.SIGTERM)
        self.p.wait(20)
        procs.remove(self.p)


def writer(args):
    p = subprocess.Popen([f"{BUILD}/mxl-scopes-writer", "--domain", f"{ROOT}/src", "--flow", FLOW_ID, "--width", "1280", "--height", "720",
                          "--rate", "50", "--label", "Handover"] + args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    procs.append(p)
    return p


def grab(flow, seconds):
    p = subprocess.Popen([f"{BUILD}/mxl-scopes-grab", "--domain", f"{ROOT}/scopes", "--flow", flow, "--seconds", str(seconds)],
                         stdout=subprocess.PIPE, text=True)
    procs.append(p)
    return p


def rows_of(p):
    out, _ = p.communicate(timeout=60)
    procs.remove(p)
    return [line.split() for line in out.splitlines() if line.strip()]


def written_flows(domain):
    """The flows of `domain` some process writes (holds libmxl's writer lock on the data file)."""
    held = []
    for name in os.listdir(domain) if os.path.isdir(domain) else []:
        if not name.endswith(".mxl-flow"):
            continue
        try:
            fd = os.open(f"{domain}/{name}/data", os.O_RDONLY)
        except OSError:
            continue
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            held.append(name[:-len(".mxl-flow")])
        finally:
            os.close(fd)
    return held


def holds_presence(pid, path):
    """Process `pid` holds a shared flock on `path` (the "lock:" lines of /proc/PID/fdinfo)."""
    try:
        fds = os.listdir(f"/proc/{pid}/fd")
    except OSError:
        return False
    for fd in fds:
        try:
            if os.readlink(f"/proc/{pid}/fd/{fd}") != path:
                continue
            with open(f"/proc/{pid}/fdinfo/{fd}") as f:
                if any(line.startswith("lock:") and "FLOCK" in line and "READ" in line for line in f):
                    return True
        except OSError:
            continue
    return False


def fresh_state():
    """An empty state directory and output domain (a new instance)."""
    shutil.rmtree(f"{ROOT}/config", ignore_errors=True)
    shutil.rmtree(f"{ROOT}/scopes", ignore_errors=True)
    os.makedirs(f"{ROOT}/config")


def route(scope):
    rx = call("GET", scope.api("/info"))[1]["receiver_id"]
    call("PATCH", scope.node(f"/connection/v1.2/single/receivers/{rx}/staged"), {
        "sender_id": None, "master_enable": True, "activation": {"mode": "activate_immediate"},
        "transport_params": [{"mxl_domain_id": DOMAIN_ID, "mxl_flow_id": FLOW_ID}]})
    wait("input running", lambda: call("GET", scope.api("/input"))[1]["state"] == "running")


def check_grains(rows, at, label):
    idx = [int(r[0]) for r in rows]
    gaps = [(p, n) for p, n in zip(idx, idx[1:]) if n != p + 1]
    missing = [r for r in rows if r[1] == "missing"]
    bad = [r for r in rows if r[1] != "missing" and r[2] != "0"]
    check(f"{label}: output grains around the switch", idx and idx[0] < at - 50 and idx[-1] > at + 100, f"{idx[:1]}..{idx[-1:]} at {at}")
    check(f"{label}: no output grain missing", not gaps and not missing, (gaps + missing)[:5])
    check(f"{label}: no output grain invalid", not bad, bad[:5])
    print(f"     {label}: {len(rows)} grains, {len(missing)} missing, {len(bad)} invalid")
    return {int(r[0]): r[1] for r in rows if r[1] != "missing"}


def switch(old, new, label):
    """Freeze old, load new, switch at a grain about a second ahead, stop old, register new."""
    t0 = time.time()
    frozen = wait("freeze", lambda: call("POST", old.api("/handover/freeze"), {"timeout_ms": 20000})[1])
    code, _ = call("PATCH", old.api("/scope"), {"intensity": 120}, ok=(503,))
    check(f"{label}: a frozen scope refuses control", code == 503, code)
    rx = call("GET", old.api("/info"))[1]["receiver_id"]
    code, body = call("PATCH", old.node(f"/connection/v1.2/single/receivers/{rx}/staged"), {"master_enable": False}, ok=(400, 500))
    check(f"{label}: a frozen scope refuses IS-05", code in (400, 500), code)
    loaded = call("POST", new.api("/handover/load"), json.dumps(frozen["snapshot"]).encode())[1]
    check(f"{label}: state loaded without warnings", loaded["warnings"] == [], loaded["warnings"])
    wait("the standby ready", lambda: new.handover()["ready"], 30)
    st = old.handover()
    at = st["index"] + st["grain_rate"]["numerator"] // st["grain_rate"]["denominator"]
    call("POST", old.api("/handover/release"), {"at": at})
    call("POST", new.api("/handover/activate"), {"at": at})
    wait("the new scope writes", lambda: new.handover()["last_written"] >= at, 10)
    st_old = wait("the old scope released", lambda: (lambda s: s if s["phase"] == "released" else None)(old.handover()), 5)
    check(f"{label}: the old scope wrote up to the grain", st_old["last_written"] == at - 1, st_old)
    switched = time.time() - t0
    old.stop()
    log = open(old.log).read()
    check(f"{label}: the old scope left the state and the output domain", "leaving the state and the output domain" in log)
    check(f"{label}: the output domain stayed", os.path.isfile(f"{ROOT}/scopes/domain_def.json"))
    call("POST", new.api("/handover/register"), {})
    took = time.time() - t0
    late = [l for l in call("GET", f"http://127.0.0.1:{new.web}/metrics")[1].splitlines() if l.startswith("mxl_scopes_output_frames_late_total")]
    print(f"     {label}: the new scope's {late[0] if late else 'late counter missing'}")
    st = new.handover()
    check(f"{label}: the new scope is active and registered", st["phase"] == "active" and st["registered"], st)
    print(f"     {label}: switch at grain {at}, {switched:.2f} s freeze to switch, {took:.2f} s freeze to register")
    return at


def main():
    shutil.rmtree(ROOT, ignore_errors=True)
    os.makedirs(f"{ROOT}/src")
    os.makedirs(f"{ROOT}/config")
    with open(f"{ROOT}/src/domain_def.json", "w") as f:
        json.dump({"id": DOMAIN_ID, "label": "src", "description": "handover test source", "tags": {}}, f)
    with open(f"{ROOT}/src/options.json", "w") as f:
        json.dump({"urn:x-mxl:option:history_duration/v1.0": 200000000}, f)
    reg = subprocess.Popen([sys.executable, f"{HERE}/registry_stub.py", str(REG_PORT)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    procs.append(reg)
    env = dict(os.environ)
    env.pop("LM_HANDOVER", None)
    env.update({
        "MXL_DOMAIN_SCAN_PATH": ROOT, "MXL_OUTPUT_DOMAIN_DIR": f"{ROOT}/scopes", "MXL_CLEANUP_ON_EXIT": "true",
        "SCOPES_STATE_DIR": f"{ROOT}/config", "SCOPES_PREVIEW_MODE": "off", "SCOPES_OUTPUT_FORMAT": "1280x720",
        "NMOS_ENABLE": "true", "NMOS_REGISTRY_ADDRESS": "127.0.0.1", "NMOS_REGISTRY_PORT": str(REG_PORT),
        "NMOS_QUERY_ADDRESS": "127.0.0.1", "NMOS_QUERY_PORT": str(REG_PORT), "NMOS_SEED": "scopes-handover",
        "NMOS_HOST_ADDRESS": host_address(), "LOG_LEVEL": "info",
    })
    standby = {"LM_HANDOVER": "standby"}

    # A standby with nobody writing its output domain starts active.
    lonely = Scope("lonely", PORTS[1], env, standby)
    check("a standby without another writer starts active", lonely.handover()["phase"] in ("active", "activating"))
    lonely.stop()
    fresh_state()

    # A standby next to a process that only holds the presence lock (writes no flow at all).
    lock = os.open(f"{ROOT}/config/.mxl-handover.lock", os.O_RDWR | os.O_CREAT, 0o664)
    fcntl.flock(lock, fcntl.LOCK_SH)
    held = Scope("presence", PORTS[1], env, standby)
    check("a standby next to a process holding the presence lock is a standby", held.handover()["phase"] == "standby", held.handover())
    check("  (that process writes no flow)", written_flows(f"{ROOT}/scopes") == [])
    held.stop()
    os.close(lock)
    fresh_state()

    # A standby started before the running scope writes any output flow (as one just started,
    # nothing routed): the running scope is held (SIGSTOP) as soon as it holds its presence
    # lock, before its writer opens the output flow. The standby is still a standby, and stopping
    # it (the orchestrator's undo) leaves the running scope's output domain alone.
    def hold_when_present(p):
        end = time.time() + 20
        while time.time() < end and not holds_presence(p.pid, f"{ROOT}/config/.mxl-handover.lock"):
            time.sleep(0.0005)
        p.send_signal(signal.SIGSTOP)
        paused["waited"] = round(20 - (end - time.time()), 3)

    paused = {}

    def started_early(p):
        hold_when_present(p)
        paused["flows"] = written_flows(f"{ROOT}/scopes")
        paused["late"] = Scope("late", PORTS[1], env, standby)
        p.send_signal(signal.SIGCONT)
    early = Scope("early", PORTS[0], env, started=started_early)
    late = paused["late"]
    check("  (the running scope held its presence lock and wrote no output flow when the standby started)",
          holds_presence(early.p.pid, f"{ROOT}/config/.mxl-handover.lock") and paused["flows"] == [],
          f"flows {paused['flows']}, held after {paused['waited']} s")
    st = late.handover()
    check("a standby started before the running scope writes any output flow is a standby", st["phase"] == "standby" and not st["registered"], st)
    try:
        call("GET", late.node("/node/v1.3/self"))
        check("  it has no NMOS node", False)
    except Exception:
        check("  it has no NMOS node", True)
    flows = wait("the running scope's output flow", lambda: written_flows(f"{ROOT}/scopes"), 10)
    late.stop()
    time.sleep(1.5)
    check("stopping that standby leaves the running scope's output domain",
          os.path.exists(f"{ROOT}/scopes/domain_def.json") and written_flows(f"{ROOT}/scopes") == flows, written_flows(f"{ROOT}/scopes"))
    check("  and the running scope active", early.handover()["phase"] == "active", early.handover())
    early.stop()
    fresh_state()

    src = writer(["--pattern", "bars75"])
    a = Scope("a", PORTS[0], env)
    route(a)
    node_id = call("GET", a.api("/info"))[1]["node_id"]
    wait("A registered", lambda: call("GET", f"http://127.0.0.1:{REG_PORT}/x-nmos/query/v1.3/nodes/{node_id}", ok=(404,))[0] == 200)
    flow = call("GET", a.api("/output"))[1]["flow_id"]
    time.sleep(1.5)

    # A standby: refuses control, no NMOS node, writes nothing.
    b = Scope("b", PORTS[1], env, standby)
    st = b.handover()
    check("B is a standby", st["phase"] == "standby" and not st["registered"], st)
    code, _ = call("PATCH", b.api("/scope"), {"intensity": 120}, ok=(503,))
    check("a standby refuses control", code == 503, code)
    try:
        call("GET", b.node("/node/v1.3/self"))
        check("a standby has no NMOS node", False)
    except Exception:
        check("a standby has no NMOS node", True)

    # Aborted: A writes on, takes control again; no grain missing.
    g = grab(flow, 6)
    time.sleep(1.5)
    frozen = call("POST", a.api("/handover/freeze"), {"timeout_ms": 20000})[1]
    call("POST", b.api("/handover/load"), json.dumps(frozen["snapshot"]).encode())
    wait("B ready", lambda: b.handover()["ready"], 30)
    st = a.handover()
    at = st["index"] + 50
    call("POST", a.api("/handover/release"), {"at": at})
    call("POST", a.api("/handover/abort"), {})
    call("POST", b.api("/handover/abort"), {})
    check("aborted: A takes control again", call("PATCH", a.api("/scope"), {"intensity": 100})[0] == 200)
    check("aborted: B is a standby again", b.handover()["phase"] == "standby")
    check_grains(rows_of(g), at, "aborted")
    b.stop()

    # 1: a still picture, afterglow 160 ms: what A drew, bit for bit.
    b = Scope("b", PORTS[1], env, standby)
    g = grab(flow, 8)
    time.sleep(2)
    at = switch(a, b, "still")
    h = check_grains(rows_of(g), at, "still")
    before = h.get(at - 1)
    same = sum(1 for i in range(at, at + 100) if h.get(i) == before)
    check("still: the new scope's first 100 grains are A's picture", same == 100, f"{same}/100")
    rx = call("GET", b.api("/info"))[1]["receiver_id"]
    active = wait("B's NMOS node", lambda: call("GET", b.node(f"/connection/v1.2/single/receivers/{rx}/active"))[1])
    check("still: B has A's IS-05 connection", active["master_enable"] and active["transport_params"][0]["mxl_flow_id"] == FLOW_ID, active)
    wait("B registered", lambda: call("GET", f"http://127.0.0.1:{REG_PORT}/x-nmos/query/v1.3/nodes/{node_id}", ok=(404,))[0] == 200)
    check("still: B is registered with the same node id", call("GET", b.api("/info"))[1]["node_id"] == node_id)
    check("still: B takes control", call("PATCH", b.api("/scope"), {"intensity": 100})[0] == 200)

    # 2: a moving picture, no afterglow, RGB parade: every grain is one A drew.
    src.send_signal(signal.SIGTERM)
    src.wait(5)
    procs.remove(src)
    src = writer(["--pattern", "flat", "--cycle", "25", "--hold", "2"])
    call("PATCH", b.api("/scope"), {"mode": "rgb-parade", "afterglow_ms": 0})
    wait("input running", lambda: call("GET", b.api("/input"))[1]["state"] == "running")
    time.sleep(2)
    scope_b = call("GET", b.api("/scope"))[1]
    c = Scope("c", PORTS[0], env, standby)
    g = grab(flow, 10)
    time.sleep(4)
    at = switch(b, c, "moving")
    h = check_grains(rows_of(g), at, "moving")
    drawn = {h[i] for i in h if i < at}
    after = [h[i] for i in range(at, at + 100) if i in h]
    known = sum(1 for x in after if x in drawn)
    print(f"     moving: {len(drawn)} different pictures from B before the switch")
    check("moving: every grain of the new scope is a picture the old one drew", known == len(after) == 100, f"{known}/{len(after)}")
    check("moving: C has B's settings", call("GET", c.api("/scope"))[1] == scope_b)

    # 3: a moving picture with afterglow: informative.
    call("PATCH", c.api("/scope"), {"mode": "luma", "afterglow_ms": 160})
    time.sleep(2)
    d = Scope("d", PORTS[1], env, standby)
    g = grab(flow, 10)
    time.sleep(4)
    at = switch(c, d, "afterglow")
    h = check_grains(rows_of(g), at, "afterglow")
    drawn = {h[i] for i in h if i < at}
    early = [h[i] for i in h if i < at - 50]
    self_repeat = sum(1 for i in h if at - 50 <= i < at and h[i] in set(early))
    known = sum(1 for i in range(at, at + 100) if h.get(i) in drawn)
    print(f"     afterglow: the old scope repeated its own earlier pictures in {self_repeat}/50 grains of its last cycle; "
          f"the new one drew an old picture in {known}/100 (informative: the afterglow follows the wall clock)")
    d.stop()


if __name__ == "__main__":
    try:
        main()
    except Exception as e:
        failures.append(str(e))
        print(f"FAIL {e}")
    finally:
        for p in procs:
            if p.poll() is None:
                p.send_signal(signal.SIGTERM)
        for p in procs:
            try:
                p.wait(10)
            except Exception:
                p.kill()
    print(f"{len(failures)} failure(s)" if failures else "all passed")
    sys.exit(1 if failures else 0)
