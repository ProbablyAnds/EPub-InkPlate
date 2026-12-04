import copy
import hashlib
import json
import http.client
from pathlib import Path
import ssl
import sys
import tempfile
from types import SimpleNamespace
import unittest
from xml.etree import ElementTree
from urllib.parse import urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import flash_and_test as runner
import lan_catalog
import native_owner_reference as owner
import online_measurements as ux
from test_split_node_qualification import core_report, event, node_receipt, write_receipt


def measure(scope="native", cycle=3):
    link = SimpleNamespace(stage="netstress" if scope == "lan" else "native", native_cycle=cycle,
                           report={"events": [], "run": "1" * 24})
    if scope == "lan":
        link.report["online_lan_fixture"] = dict(run=link.report["run"], ui_root=1, ui_libraries=1, ui_other=2,
            ui_retry_required=1, ui_pond=1, ui_editions=1, ui_quiet=0, ui_recent=0, ui_slow_body=1, body_delay_ms=3501)
    marks = []
    def add(kind, label):
        marks.append((kind, label))
    def display(label):
        add("view", label)
    def work(label):
        add("work", label)
        add("paint", label)
    add("begin", scope)
    add("tap", "online")
    work("connect")
    add("auto", "catalog-libraries")
    if scope == "lan":
        add("work", "tls")
    work("shelf")
    display("libraries")
    add("tap", "library")
    if scope == "lan":
        display("error")
        add("tap", "retry")
        display("empty")
        add("tap", "back")
        display("libraries")
        add("tap", "library")
        display("shelf")
        add("tap", "book")
        display("editions")
        add("tap", "back")
        display("shelf")
        add("tap", "book")
        display("editions")
        add("tap", "edition")
    else:
        add("auto", "sole-edition")
    display("details")
    if scope == "lan" or cycle == 1:
        add("pause", "checks")
        add("resume", "checks")
    add("tap", "download")
    work("transfer")
    if scope in ("short", "cancel"):
        if scope == "cancel":
            add("tap", "cancel")
        display("error")
    else:
        work("index")
        display("saved")
    add("end", scope)
    for i, (kind, label) in enumerate(marks, 1):
        ms = i * 1000
        if kind in ("paint", "view"):
            for t, detail in ((ms - 140, -1), (ms - 2, 138)):
                ux.record_wave(link, f"RRTRACE app {t},7,1,{detail}".encode(), runner.require)
        value = f"{kind},{label},{ms}"
        ux.receive(link, value, runner.require)
        link.report["events"].append(event(link.stage, "online-journey", value, "OBSERVED"))
    return link.report


class OnlineJourneys(unittest.TestCase):
    def test_actual_hits_explain_progress_and_account_for_all_panel_updates(self):
        for scope in ("native", "cancel", "short", "lan"):
            journey = measure(scope)["online_journeys"][0]
            metrics = ux.analyze(journey, runner.require)
            self.assertEqual(metrics["actions_to_first_shelf"], 1)
            self.assertIn("shelf", metrics["progress_paints"])
            self.assertGreater(metrics["refreshes_to_result"], metrics["views_to_result"])
            if scope == "native":
                self.assertEqual(metrics["actions_to_result"], 3)
                self.assertEqual(metrics["actions_to_first_title"], 2)
                self.assertEqual(metrics["superseded_at_scanout"], [])
            if scope == "lan":
                self.assertEqual(metrics["wall_ms"] - metrics["elapsed_ms"], 1000)

    def test_missing_retry_choice_wave_or_false_loading_reason_is_rejected(self):
        for change in ("tap", "view", "work", "wave", "failed", "count", "early"):
            j = measure("lan")["online_journeys"][0]
            if change == "tap": j["events"] = [e for e in j["events"] if e["label"] != "retry"]
            if change == "view": j["events"] = [e for e in j["events"] if e["label"] != "editions"]
            if change == "work": next(e for e in j["events"] if e["kind"] == "work")["label"] = "check"
            if change == "wave": j["waves"] = j["waves"][2:]
            if change == "failed": j["waves"][1]["detail"] = -2
            if change == "count": j["waves"].append(j["waves"][-1])
            if change == "early": j["events"].insert(3, dict(kind="view", label="options", ms=j["events"][2]["ms"]))
            with self.subTest(change=change), self.assertRaises(runner.Failure):
                ux.analyze(j, runner.require)

    def test_archive_recomputes_every_journey_including_the_real_lan_retry(self):
        report = measure("lan", 0)
        ux.verify_suite(report, "lan", runner.require)
        ux.verify_suite(report, "lan", runner.require, archived=True)
        for field in ("scope", "cycle", "wire", "timing"):
            altered = copy.deepcopy(report)
            if field == "scope": altered["online_journeys"][0]["scope"] = "native"
            if field == "cycle": altered["online_journeys"][0]["cycle"] = 9
            if field == "wire": altered["events"].pop(4)
            if field == "timing": altered["online_measurements"]["lan"][0]["first_shelf_ms"] = 1
            with self.subTest(field=field), self.assertRaises(runner.Failure):
                ux.verify_suite(altered, "lan", runner.require, archived=True)
        with self.assertRaises(runner.Failure):
            ux.stamp("view,secret-user-book,1", runner.require)

    def test_lan_advertises_real_distinct_libraries_and_epub_editions(self):
        ns = {"f": lan_catalog.ATOM}
        run = "a" * 24
        for name, expected in (("root", ["Recently Added", "All Libraries"]),
                               ("libraries", ["Other library", "Pond stories"]),
                               ("pond", ["Quiet Water", "Lantern Pond"]),
                               ("editions", ["Reading edition", "Illustrated edition"])):
            feed = ElementTree.fromstring(lan_catalog.online_feed(name, run))
            self.assertEqual([e.text for e in feed.findall("f:entry/f:title", ns)], expected)
            if name == "editions":
                acquisitions = [e.get("href") for e in feed.findall("f:entry/f:link", ns) if e.get("type") == "application/epub+zip"]
                self.assertEqual(acquisitions, ["../files/a", "../files/b"])
            else:
                self.assertTrue(all(e.get("href").endswith("?run=" + run) for e in feed.findall("f:entry/f:link", ns)))

    def test_slow_feedback_is_bound_to_the_actual_first_chooser_and_current_server_run(self):
        original = measure("lan", 0)
        self.assertIs(runner.online_measurements, ux)
        self.assertIs(runner.lan_catalog, lan_catalog)
        for key, altered in (("run", "9" * 24), ("body_delay_ms", 1490), ("ui_other", 1), ("ui_quiet", 1)):
            report = copy.deepcopy(original)
            report["online_lan_fixture"][key] = altered
            with self.subTest(key=key), self.assertRaises(runner.Failure):
                ux.verify_suite(report, "lan", runner.require)
        journey = original["online_journeys"][0]
        # Later shelf feedback cannot substitute for the slow first libraries body.
        first_slow = next(r for r in journey["events"] if r["kind"] == "paint" and r["label"] == "shelf")
        journey["events"].remove(first_slow)
        with self.assertRaises(runner.Failure):
            ux.analyze(journey, runner.require)
        with self.assertRaisesRegex(runner.Failure, "missing nonce-bound"):
            ux.verify_lan_observations({"run": original["run"]}, 10000, runner.require)

    def test_quick_index_can_complete_without_a_progress_refresh_and_stale_work_is_measurable(self):
        journey = measure()["online_journeys"][0]
        index_paint = next(r for r in journey["events"] if (r["kind"], r["label"]) == ("paint", "index"))
        journey["events"].remove(index_paint)
        journey["waves"] = [w for w in journey["waves"] if w["ms"] not in (index_paint["ms"]-140, index_paint["ms"]-2)]
        transfer = next(r for r in journey["events"] if (r["kind"], r["label"]) == ("paint", "transfer"))
        journey["events"].insert(journey["events"].index(transfer), dict(kind="work", label="check", ms=transfer["ms"]-175))
        metrics = ux.analyze(journey, runner.require)
        self.assertEqual(metrics["superseded_at_scanout"], [dict(shown="transfer", current="check")])
        self.assertNotIn("index", metrics["progress_paints"])

    def test_real_https_fixture_retries_once_per_run_and_serves_the_selected_bytes(self):
        with tempfile.TemporaryDirectory() as folder, lan_catalog.serve("127.0.0.1", Path(folder)) as fixture:
            url = urlsplit(fixture.url)
            context = ssl.create_default_context(cadata=fixture.ca_pem)
            def get(tail):
                client = http.client.HTTPSConnection(url.hostname, url.port, context=context, timeout=12)
                try:
                    client.request("GET", lan_catalog.PREFIX + tail)
                    response = client.getresponse()
                    return response.status, response.read()
                finally:
                    client.close()
            for run in ("1" * 24, "2" * 24):
                self.assertEqual(get("ui/other?run=" + run)[0], 503)
                status, feed = get("ui/other?run=" + run)
                self.assertEqual(status, 200)
                self.assertEqual(ElementTree.fromstring(feed).findall("{*}entry"), [])
            run = "1" * 24
            for _ in range(2):
                status, body = get("ui/libraries?run=" + run)
                self.assertEqual((status, body), (200, lan_catalog.online_feed("libraries", run)))
            observed = dict(run=run)
            ux.read_lan_observations(observed, Path(folder) / "stats.json", runner.require)
            stats = observed["online_lan_fixture"]
            self.assertEqual((stats["ui_libraries"], stats["ui_slow_body"], stats["ui_other"], stats["ui_retry_required"]), (2, 1, 2, 1))
            self.assertGreaterEqual(stats["body_delay_ms"], 3500)
            self.assertEqual(get("ui/root?run=invalid")[0], 404)
            self.assertEqual(hashlib.sha256(get("files/b")[1]).hexdigest(), fixture.sha256)

    def test_short_route_probe_reports_the_physical_journey_without_qualifying_the_full_suite(self):
        for requested, boot, cycle in (("automatic", "nativeauto", 1), ("derp", "nativederp", 2)):
            report = measure("native", cycle)
            report["native_route_probe"] = dict(requested=requested)
            for row in report["events"] + report["online_journeys"]:
                row["boot"] = boot
            report["resources"] = [dict(boot=boot, native_cycle=cycle, sample=name, boot_ms=ms) for name, ms in
                (("native-station", 2100), ("native-map", 3600), ("native-http-ready", 5100),
                 ("native-tls", 5200), ("native-http-ready", 5500), ("native-index", 17500))]
            metrics = ux.verify_suite(report, "probe", runner.require)
            self.assertEqual(metrics[0]["https_requests"], 1)
            with self.assertRaises(runner.Failure):
                ux.verify_suite(report, "native", runner.require)

    def test_hashed_prior_activation_requires_real_matching_receipts_and_deliberate_boot_scope(self):
        core = core_report()
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            core_path, core_hash = write_receipt(folder, core)
            node = node_receipt(core, core_hash)
            node_path, node_hash = write_receipt(folder, node)
            from node_qualification import paired
            accepted = copy.deepcopy(core)
            accepted.update(run="c" * 24, operation="activate-qualified-native", owner_activation="PASS")
            elf = accepted["elf_sha256"]
            owners = [row for row in accepted["events"] if row["boot"] == "owner"]
            accepted["events"] = owners[:2] + [event("nativeapply", "identity", elf),
                event("nativeapply", "native-activate", status="READY"), event("nativeapply", "native-activate")] + owners[2:]
            accepted["owner_reference"]["boots"].insert(1, dict(boot="nativeapply", context_matches=True, dispatcher="library"))
            receipt = paired(core_path, node_path, node_hash, accepted, runner)
            accepted["activation_evidence"] = dict(offline="PASS", network="PASS", native="PASS", touch_loop="PASS",
                                                  node_revocation=receipt, native_run=core["run"])
            path, digest = write_receipt(folder, accepted)
            saved = owner.load_reference(path, digest, runner)
            sent = []
            link = SimpleNamespace(report={"native_owner_reference": saved}, send=sent.append)
            for link.stage in ("nativeprep", "native", "nativenode", "nativesleep", "owner", "nativeres"):
                owner.send_binding(link)
            self.assertEqual(sent, ["NP2 " + saved["node"]] * 3)
            with self.assertRaises(runner.Failure):
                owner.load_reference(path, "0" * 64, runner)
            accepted["activation_evidence"]["node_revocation"]["primary_node"] = "f" * 16
            data = json.dumps(accepted).encode()
            path.write_bytes(data)
            with self.assertRaises(runner.Failure):
                owner.load_reference(path, hashlib.sha256(data).hexdigest(), runner)


if __name__ == "__main__":
    unittest.main()
