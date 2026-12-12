import csv, glob, json, os, re, statistics, sys

d = sys.argv[1]
rows = []
for f in sorted(glob.glob(os.path.join(d, "*_r*.ctxt"))):
    lab = os.path.basename(f)[:-5]
    cfg, rep = lab.rsplit("_r", 1)
    r = {"cfg": cfg, "rep": int(rep)}
    for line in open(f):
        k, _, v = line.strip().partition("=")
        r[k] = v

    p = os.path.join(d, lab + ".sch.txt")
    if os.path.exists(p):
        txt = open(p, errors="replace").read()
        blocks = txt.split("Wakeup Latencies")
        if len(blocks) > 1:
            b = blocks[-1].split("Request Latencies")[0]
            for pct, key in (("50.0", "p50"), ("90.0", "p90"), ("99.0", "p99"), ("99.9", "p999")):
                m = re.search(r"\*?\s*%sth:\s*(\d+)" % re.escape(pct), b)
                if m:
                    r[key] = int(m.group(1))
            m = re.search(r"max=(\d+)", b)
            if m:
                r["max"] = int(m.group(1))
        rq = txt.split("Request Latencies")
        if len(rq) > 1:
            m = re.search(r"99\.0th:\s*(\d+)", rq[-1])
            if m:
                r["req_p99"] = int(m.group(1))
        m = re.findall(r"average rps:\s*([\d.]+)", txt)
        if m:
            r["rps"] = float(m[-1])

    p = os.path.join(d, lab + ".stress.txt")
    if os.path.exists(p):
        for line in open(p, errors="replace"):
            if re.search(r"\bcpu\s+\d+", line) and "metrc" in line:
                parts = line.split()

                try:
                    i = parts.index("cpu")
                    r["bogo_s"] = float(parts[i + 5])
                except (ValueError, IndexError):
                    pass
    p = os.path.join(d, lab + ".build_time")
    if os.path.exists(p):
        r["build_s"] = float(open(p).read().split("=")[1])

    p = os.path.join(d, lab + ".sched.log")
    if os.path.exists(p):
        last = [l for l in open(p, errors="replace") if l.startswith("enq_inter=")]
        if last:
            for kv in last[-1].split():
                k, _, v = kv.partition("=")
                r[k] = int(v)

    p = os.path.join(d, lab + ".bpf.json")
    if os.path.exists(p):
        try:
            tot_ns = tot_cnt = 0
            for prog in json.load(open(p)):
                if prog.get("name", "").startswith("interactive_") and prog.get("run_cnt"):
                    tot_ns += prog["run_time_ns"]; tot_cnt += prog["run_cnt"]
                    r["ns_" + prog["name"].replace("interactive_", "")] = round(prog["run_time_ns"] / prog["run_cnt"])
            if tot_cnt:
                r["bpf_ns_per_call"] = round(tot_ns / tot_cnt)
        except Exception:
            pass
    rows.append(r)

keys = sorted({k for r in rows for k in r}, key=lambda k: (k not in ("cfg", "rep"), k))
with open(os.path.join(d, "results.csv"), "w", newline="") as fh:
    w = csv.DictWriter(fh, fieldnames=keys)
    w.writeheader(); w.writerows(rows)

metrics = ["p50", "p90", "p99", "p999", "max", "req_p99", "rps", "hog_work_s", "build_s", "ctxt_per_s", "host_stalls",
           "bpf_ns_per_call", "promote", "demote", "age_disp", "kicks", "idle_kicks", "slice_kicks",
           "enq_inter", "enq_batch"]
cfgs = list(dict.fromkeys(r["cfg"] for r in rows))
summary = {}
print("%-14s n " % "cfg" + " ".join("%22s" % m for m in metrics if any(r.get(m) not in (None, "") for r in rows)))
for c in cfgs:
    rs = [r for r in rows if r["cfg"] == c]
    summary[c] = {}
    out = []
    for m in metrics:
        if not any(r.get(m) not in (None, "") for r in rows):
            continue
        v = [float(r[m]) for r in rs if r.get(m) not in (None, "")]
        if v:
            med = statistics.median(v)
            summary[c][m] = {"median": med, "min": min(v), "max": max(v), "n": len(v)}
            fmt = "%.2f [%.2f-%.2f]" if m == "hog_work_s" else "%.0f [%.0f-%.0f]"
            out.append("%22s" % (fmt % (med, min(v), max(v))))
        else:
            out.append("%22s" % "-")
    print("%-14s %d " % (c, len(rs)) + " ".join(out))
json.dump(summary, open(os.path.join(d, "summary.json"), "w"), indent=1)
