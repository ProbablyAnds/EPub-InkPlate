"""Measure the catalog journey from real hit targets, visible states and original-panel waveform completions."""
import json
import re

SCOPES = {"lan", "native", "cancel", "short"}
PROGRESS = {"prepare", "connect", "resolve", "tls", "shelf", "transfer", "check", "index", "approval", "close"}
LABELS = {
    "begin": SCOPES, "end": SCOPES, "pause": {"checks"}, "resume": {"checks"},
    "tap": {"online", "library", "book", "edition", "page", "back", "download", "options", "catalog-sections", "cancel", "retry"},
    "view": {"libraries", "shelf", "editions", "details", "saved", "options", "sections", "empty", "error"},
    "work": PROGRESS, "paint": PROGRESS, "auto": {"catalog-libraries", "sole-folder", "sole-edition"},
}


def read_lan_observations(report, stats_path, require):
    """Keep only fixed counters from the HTTPS fixture for this reader's nonce."""
    run = report["run"]
    try:
        values = json.loads(stats_path.read_text())["ui_runs"][run]
    except (OSError, ValueError, TypeError, KeyError):
        require(False, "online-fixture", "missing current-run HTTPS server observations")
    counters = ("ui_root", "ui_libraries", "ui_other", "ui_retry_required", "ui_pond", "ui_editions", "ui_recent",
                "ui_quiet", "ui_slow_body", "body_delay_ms")
    require(isinstance(values, dict) and all(type(values.get(k, 0)) is int for k in counters),
            "online-fixture", "invalid current-run HTTPS server observations")
    report["online_lan_fixture"] = dict(run=run, **{key: values.get(key, 0) for key in counters})


def verify_lan_observations(report, first_shelf_ms, require):
    from lan_catalog import SLOW_SHELF_SECONDS
    observed = report.get("online_lan_fixture", {})
    require(isinstance(observed, dict) and "body_delay_ms" in observed, "online-fixture",
            "missing nonce-bound observation of the first libraries body from the server")
    positive = ("ui_root", "ui_libraries", "ui_pond", "ui_editions")
    require(re.fullmatch(r"[0-9a-f]{24}", str(report.get("run"))) and observed.get("run") == report["run"] and
            all(type(observed.get(k)) is int and observed[k] > 0 for k in positive) and
            observed.get("ui_other") == 2 and observed.get("ui_retry_required") == 1 and
            observed.get("ui_quiet") == 0 and observed.get("ui_recent") == 0 and observed.get("ui_slow_body") == 1 and
            type(observed.get("body_delay_ms")) is int and SLOW_SHELF_SECONDS * 1000 <= observed["body_delay_ms"] and
            observed["body_delay_ms"] <= first_shelf_ms,
            "online-fixture", "slow first bookshelf, selected branches or real 503 retry not observed for this run")


def stamp(value, require):
    match = re.fullmatch(r"([a-z]+),([a-z-]+),([0-9]{1,12})", value)
    require(match and match[1] in LABELS and match[2] in LABELS[match[1]], "online-journey", "invalid catalog measurement")
    return match[1], match[2], int(match[3])


def receive(link, value, require):
    kind, label, ms = stamp(value, require)
    current = getattr(link, "online_journey", None)
    if kind == "begin":
        allowed = label == "lan" if link.stage in ("network", "netstress") else (
            link.stage in ("native", "nativeauto", "nativederp") and label != "lan")
        require(current is None and allowed, "online-journey", "unexpected or overlapping catalog measurement")
        cycle = getattr(link, "native_cycle", 0) if label == "native" else 0
        current = dict(boot=link.stage, scope=label, cycle=cycle, start_ms=ms,
                       events=[], waves=[])
        link.report.setdefault("online_journeys", []).append(current)
        link.online_journey = current
        return
    require(current and len(current["events"]) < 256 and ms >= current["start_ms"] and
            (not current["events"] or current["events"][-1]["ms"] <= ms),
            "online-journey", "missing or out-of-order catalog measurement")
    if kind == "end":
        require(label == current["scope"], "online-journey", "catalog measurement scope changed")
        current["end_ms"] = ms
        link.online_journey = None
    else:
        current["events"].append(dict(kind=kind, label=label, ms=ms))


def record_wave(link, raw, require):
    current = getattr(link, "online_journey", None)
    if current is None:
        return
    match = re.fullmatch(rb"RRTRACE app ([0-9]{1,12}),7,([0-9]{1,2}),(-[12]|[0-9]{1,8})", raw.strip())
    if match:
        require(len(current["waves"]) < 256, "online-journey", "catalog waveform observation limit exceeded")
        ms, mode, detail = map(int, match.groups())
        current["waves"].append(dict(ms=ms, mode=mode, detail=detail))


def ordered(events, wanted, require):
    start = 0
    for kind, label in wanted:
        rest = events[start:]
        found = next((i for i, row in enumerate(rest) if (row["kind"], row["label"]) == (kind, label)), None)
        require(found is not None, "online-journey", "expected visible navigation or hit target missing")
        start += found + 1


def analyze(journey, require):
    events = journey["events"]
    scope = journey["scope"]
    require(scope in SCOPES and events and "end_ms" in journey and len(events) <= 256 and
            all(row["kind"] in LABELS and row["label"] in LABELS[row["kind"]] and
                type(row["ms"]) is int for row in events), "online-journey", "incomplete visible catalog measurement")
    times = [journey["start_ms"], *(row["ms"] for row in events), journey["end_ms"]]
    require(times == sorted(times), "online-journey", "catalog activity is out of chronological order")
    waves = journey["waves"]
    require(waves and len(waves) <= 256 and len(waves) % 2 == 0, "online-waves", "missing catalog refresh completion")
    completed = []
    for begin, end in zip(waves[::2], waves[1::2], strict=True):
        require(begin["detail"] == -1 and end["detail"] >= 0 and begin["mode"] == end["mode"] and
                journey["start_ms"] <= begin["ms"] <= end["ms"] <= journey["end_ms"] and
                (not completed or completed[-1]["ms"] <= begin["ms"]),
                "online-waves", "panel reported a failed or interleaved catalog waveform")
        completed.append(end)
    actions = [row for row in events if row["kind"] == "tap"]
    views = [row for row in events if row["kind"] == "view"]
    require(actions and actions[0]["label"] == "online" and views and views[0]["label"] == "libraries" and
            [r["label"] for r in actions if r["ms"] <= views[0]["ms"]] == ["online"],
            "online-entry", "saved Online tap must show the real library choices directly")
    # Each physical display claim consumes an actual completed waveform. Work
    # and paint may finish on different cores while the panel is scanning out.
    previous_presentation = journey["start_ms"]
    wave_cursor = 0
    work = set()
    work_history = []
    paints_for_action = {}
    paused_at = None
    pauses = []
    paints = []
    superseded = []
    for row in events:
        kind, label, ms = row["kind"], row["label"], row["ms"]
        if kind == "pause":
            require(paused_at is None, "online-journey", "nested diagnostic timing exclusion")
            paused_at = ms
        elif kind == "resume":
            require(paused_at is not None, "online-journey", "unmatched diagnostic timing exclusion")
            pauses.append((paused_at, ms))
            paused_at = None
        elif kind == "tap":
            work.clear()
            work_history.clear()
            paints_for_action.clear()
        elif kind == "work":
            work.add(label)
            work_history.append(row)
        if kind in ("paint", "view"):
            while wave_cursor < len(completed) and completed[wave_cursor]["ms"] < previous_presentation:
                wave_cursor += 1
            require(wave_cursor < len(completed) and completed[wave_cursor]["ms"] <= ms,
                    "online-waves", "displayed catalog state has no completed physical waveform")
            scan_started = waves[wave_cursor * 2]["ms"]
            wave_cursor += 1
            previous_presentation = ms
        if kind == "paint":
            require(label in work, "online-progress", "loading screen does not correspond to a measured operation")
            at_scan = next((r for r in reversed(work_history) if r["ms"] <= scan_started), None)
            if at_scan and at_scan["label"] != label:
                superseded.append(dict(shown=label, current=at_scan["label"]))
            # Opening and then receiving the small fixture can each change the
            # text once. Joining, validating and indexing have one useful state
            # apiece; this measured EPUB is below the 64 KiB progress increment.
            paints_for_action[label] = paints_for_action.get(label, 0) + 1
            limit = 2 if label in ("shelf", "transfer") else 1
            require(paints_for_action[label] <= limit, "online-progress", "repeated loading screens for the same reader action")
            paints.append(label)
            work.discard(label)
    require(paused_at is None and paints, "online-progress", "catalog progress or timing coverage is incomplete")
    if scope == "lan":
        ordered(events, [("view", "libraries"), ("tap", "library"), ("view", "error"), ("tap", "retry"),
                         ("view", "empty"), ("tap", "back"), ("view", "libraries"), ("tap", "library"),
                         ("view", "shelf"), ("tap", "book"), ("view", "editions"), ("tap", "back"),
                         ("view", "shelf"), ("tap", "book"), ("view", "editions"), ("tap", "edition"),
                         ("view", "details"), ("tap", "download"), ("view", "saved")], require)
        arrival = events[:events.index(views[0])]
        ordered(arrival, [("auto", "catalog-libraries"), ("work", "tls"), ("work", "shelf")], require)
        # The read-phase observation follows verified response headers. An
        # existing appropriate screen can explain the wait without re-painting.
        tls = max(i for i, row in enumerate(arrival) if row["kind"] == "work" and row["label"] == "tls")
        read = next((i for i in range(tls + 1, len(arrival))
                     if arrival[i]["kind"] == "work" and arrival[i]["label"] == "shelf"), None)
        require(read is not None, "online-progress", "final libraries response body is unobserved")
        prior_screen = next((row["label"] for row in reversed(arrival[:read]) if row["kind"] in ("view", "paint")), None)
        require(prior_screen == "shelf" or any(row["kind"] == "paint" and row["label"] == "shelf" for row in arrival[read:]),
                "online-progress", "slow first libraries body never had a visible bookshelf explanation")
    else:
        ordered(events, [("auto", "catalog-libraries"), ("view", "libraries"), ("tap", "library"),
                         ("auto", "sole-edition"), ("view", "details"), ("tap", "download")], require)
    if scope == "cancel":
        ordered(events, [("tap", "download"), ("tap", "cancel"), ("view", "error")], require)
    elif scope == "short":
        ordered(events, [("tap", "download"), ("view", "error")], require)
    if scope in ("cancel", "short"):
        require(all(row["label"] != "saved" for row in views), "online-journey", "failed transfer showed a saved receipt")
        target = views[-1]
    else:
        ordered(events, [("view", "details"), ("tap", "download"), ("view", "saved")], require)
        target = next(row for row in views if row["label"] == "saved")
        ordered(events, [("tap", "download"), ("work", "transfer"), ("paint", "transfer"),
                         ("work", "index"), ("view", "saved")], require)
    first = views[0]["ms"]
    first_title = next(row["ms"] for row in views if row["label"] in ("shelf", "editions", "details"))
    start = actions[0]["ms"]
    finish = target["ms"]
    def through(rows, time):
        return sum(start <= row["ms"] <= time for row in rows)
    excluded = sum(max(0, min(finish, b) - max(start, a)) for a, b in pauses)
    summary = dict(first_shelf_ms=first-start, actions_to_first_shelf=through(actions, first),
                   views_to_first_shelf=through(views, first), refreshes_to_first_shelf=through(completed, first),
                   loading_screens_to_first_shelf=through([e for e in events if e["kind"] == "paint"], first),
                   first_title_ms=first_title-start, actions_to_first_title=through(actions, first_title),
                   views_to_first_title=through(views, first_title), refreshes_to_first_title=through(completed, first_title),
                   actions_to_result=through(actions, finish), views_to_result=through(views, finish),
                   refreshes_to_result=through(completed, finish), progress_paints=paints, bench_excluded_ms=excluded,
                   loading_screens_to_result=through([e for e in events if e["kind"] == "paint"], finish),
                   superseded_at_scanout=superseded, elapsed_ms=finish-start-excluded, wall_ms=finish-start)
    if scope == "native":
        # The accepted C9 fixture entered Online, Private, Native, Verify, Browse,
        # All Libraries, fixture library, series, edition and Download (10 taps).
        require(summary["actions_to_result"] < 10 and all(r["label"] != "options" for r in views),
                "online-entry", "fresh book path retained the former setup/menu steps")
    return summary


def verify_suite(report, suite, require, archived=False):
    """Recompute every journey, including the forced relay, from the exact physical suite's recorded events."""
    journeys = [j for j in report.get("online_journeys", []) if (j["scope"] == "lan") == (suite == "lan")]
    expected = [("lan", 0)] if suite == "lan" else [("cancel", 0), ("short", 0)] + [("native", i) for i in range(1, 11)]
    if suite == "probe":
        requested = report["native_route_probe"]["requested"]
        require(requested in ("automatic", "derp"), "online-journey", "unexpected single-acquisition probe")
        expected = [("native", 2 if requested == "derp" else 1)]
    require([(j["scope"], j["cycle"]) for j in journeys] == expected,
            "online-journey", "missing or duplicate measured catalog journeys")
    wire = []
    for j in journeys:
        valid_boots = {"lan": ("network", "netstress"), "native": ("native",), "probe": ("nativeauto", "nativederp")}
        require(j["boot"] in valid_boots[suite],
                "online-journey", "catalog measurement came from the wrong boot")
        markers = [("begin", j["scope"], j["start_ms"]), *((e["kind"], e["label"], e["ms"]) for e in j["events"]),
                   ("end", j["scope"], j["end_ms"])]
        wire.extend((j["boot"], f"{kind},{label},{ms}") for kind, label, ms in markers)
    actual = [(e["boot"], e["value"]) for e in report["events"] if e["step"] == "online-journey" and
              e["boot"] in {j["boot"] for j in journeys} and e["status"] == "OBSERVED"]
    require(wire == actual, "online-journey", "stored catalog observations differ from run-bound serial records")
    summary = [dict(scope=j["scope"], cycle=j["cycle"], **analyze(j, require)) for j in journeys]
    if suite == "lan":
        verify_lan_observations(report, summary[0]["first_shelf_ms"], require)
    for j, row in zip(journeys, summary, strict=True):
        if j["scope"] != "native":
            continue
        pauses = [e["ms"] for e in j["events"] if e["kind"] == "pause"]
        resumes = [e["ms"] for e in j["events"] if e["kind"] == "resume"]
        excluded = list(zip(pauses, resumes, strict=True))
        measured = resource_interval(report, j["boot"], j["cycle"], j["start_ms"], j["end_ms"], excluded)
        require(measured is not None, "online-journey", "fresh reader connection, HTTPS or index timing missing")
        row.update(measured)
        prior = report.get("native_owner_reference", {}).get("prior_regular_cycles", [])
        if prior and j["cycle"] >= 3:
            source = next((p for p in prior if p["cycle"] == j["cycle"]), None)
            require(source, "online-journey", "missing accepted regular-cycle comparison")
            row["prior_https_requests"] = source["https_requests"]
            row["prior_station_to_index_ms"] = source["station_to_index_ms"]
    if archived:
        require(report.get("online_measurements", {}).get(suite) == summary, "online-journey",
                "archived catalog measurements differ from on-reader actions, display and timing")
    else:
        report.setdefault("online_measurements", {})[suite] = summary
    return summary


def resource_interval(report, boot, cycle, begin=0, end=2**63, excluded=()):
    resources = [s for s in report.get("resources", []) if s.get("boot") == boot and s.get("native_cycle") == cycle and
                 begin <= s.get("boot_ms", -1) <= end]
    def stamps(label):
        return [s["boot_ms"] for s in resources if s["sample"] == label]
    station, index = stamps("native-station"), stamps("native-index")
    if len(station) != 1 or len(index) != 1 or not station[0] < index[0]:
        return None
    mapped = [t for t in stamps("native-map") if station[0] <= t <= index[0]]
    # The native-tls observation follows successful opening and sending of the
    # HTTP request. Earlier http-ready only certifies local client allocation.
    requests = [t for t in stamps("native-tls") if station[0] <= t <= index[0] and
                not any(a <= t <= b for a, b in excluded)]
    if len(mapped) != 1 or not requests:
        return None
    bench = sum(max(0, min(index[0], b) - max(station[0], a)) for a, b in excluded)
    return dict(cycle=cycle, https_requests=len(requests), station_to_index_ms=index[0]-station[0]-bench)
