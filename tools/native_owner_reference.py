"""Bind an upgrade fixture to the durable reader identity proved by a prior owner activation."""
import hashlib
import json
from pathlib import Path
import re


def load_reference(path, digest, runner):
    require = runner.require

    def check(test):
        require(test, "native-owner-reference", "prior accepted reader activation or its physical identity evidence differs")

    try:
        source = Path(path)
        raw = source.read_bytes()
        check(re.fullmatch(r"[0-9a-f]{64}", digest or "") and hashlib.sha256(raw).hexdigest() == digest)
        previous = json.loads(raw)
        run = previous["run"]
        check(re.fullmatch(r"[0-9a-f]{24}", run) and source.name == run + ".json" and
              previous.get("operation") == "activate-qualified-native" and previous.get("status") == "PASS" and
              previous.get("owner_activation") == "PASS" and previous.get("flash_verified") is True and
              previous.get("owner_restored") is True and previous["owner_reference"].get("status") == "PASS" and
              all(re.fullmatch(r"[0-9a-f]{64}", previous[k]) for k in ("app_sha256", "elf_sha256")))
        evidence = previous["activation_evidence"]
        check(all(evidence.get(k) == "PASS" for k in ("offline", "network", "native", "touch_loop")))
        events = previous["events"]
        actual = [(e["step"], e["status"], e["value"]) for e in events if e["boot"] == "nativeapply" and
                  e["step"] in ("identity", "native-activate")]
        check(actual == [("identity", "PASS", previous["elf_sha256"]),
                         ("native-activate", "READY", "-"), ("native-activate", "PASS", "-")])
        boots = previous["owner_reference"]["boots"]
        check([b["boot"] for b in boots[-2:]] == ["nativeapply", "owner"] and
              all(b.get("context_matches") is True and b.get("dispatcher") in ("library", "book") for b in boots))
        receipt = evidence["node_revocation"]
        for key in ("core_run", "node_run"):
            check(re.fullmatch(r"[0-9a-f]{24}", receipt[key]) and receipt[key] != run)
        from node_qualification import paired
        verified = paired(source.parent / (receipt["core_run"] + ".json"), source.parent / (receipt["node_run"] + ".json"),
                          receipt["node_report_sha256"], previous, runner)
        check(verified == receipt and evidence["native_run"] == verified["core_run"] and
              re.fullmatch(r"(?!0{16}$)[0-9a-f]{16}", verified["primary_node"]))
        result = dict(activation_run=run, activation_sha256=digest, app_sha256=previous["app_sha256"],
                      elf_sha256=previous["elf_sha256"], node=verified["primary_node"])
        from node_qualification import verified_file
        core = verified_file(source.parent / (verified["core_run"] + ".json"), verified["core_sha256"], require)
        from online_measurements import resource_interval
        # Exclude the fault/credential and duplicate exercises in cycle 1 and the
        # forced-relay cycle 2. These eight cycles used the ordinary reader path.
        clean = [resource_interval(core, "native", n) for n in range(3, 11)]
        if all(clean):
            result["prior_regular_cycles"] = clean
            result["prior_core_run"] = core["run"]
        return result
    except (OSError, ValueError, KeyError, TypeError, IndexError, AttributeError):
        check(False)


def send_binding(link):
    prior = link.report.get("native_owner_reference")
    if prior and link.stage in ("native", "nativeauto", "nativederp", "nativenode", "nativesleep"):
        link.send("NP2 " + prior["node"])


def check_binding(link, node, require):
    prior = link.report.get("native_owner_reference", {})
    require(link.matched_elf == link.report.get("elf_sha256") and node == prior.get("node") and
            link.run == link.fixture_nonce and link.stage in ("native", "nativeauto", "nativederp", "nativenode", "nativesleep"),
            "native-owner-reference", "matched fixture did not verify the existing owner identity and catalog peer")
    bindings = link.report.setdefault("native_owner_boots", {})
    require(link.stage not in bindings, "native-owner-reference", "duplicate owner identity binding on one fixture boot")
    bindings[link.stage] = dict(node=node, run=link.run, elf_sha256=link.matched_elf)


def verify_bindings(report, stages, require):
    prior = report.get("native_owner_reference")
    if prior is None:
        return
    node = prior["node"]
    require(re.fullmatch(r"(?!0{16}$)[0-9a-f]{16}", node) and re.fullmatch(r"[0-9a-f]{64}", prior["activation_sha256"]),
            "native-owner-reference", "missing prior activation identity")
    expected = {stage: dict(node=node, run=report["run"], elf_sha256=report["elf_sha256"]) for stage in stages}
    require(report.get("native_owner_boots") == expected, "native-owner-reference", "missing independent boot binding")
    for stage in stages:
        events = [e for e in report["events"] if e["boot"] == stage]
        ids = [i for i, e in enumerate(events) if e["step"] == "identity" and e["status"] == "PASS" and e["value"] == report["elf_sha256"]]
        bound = [i for i, e in enumerate(events) if e["step"] == "native-owner-bound" and e["status"] == "OBSERVED" and e["value"] == node]
        names = {"native": "native-node", "nativenode": "node-primary", "nativesleep": "native-sleep-live"}
        observations = [(i, e["value"]) for i, e in enumerate(events) if e["step"] == names.get(stage, "native-node") and e["status"] == "PASS"]
        require(len(ids) == len(bound) == 1 and ids[0] < bound[0] and observations and
                all(bound[0] < i and value == node for i, value in observations), "native-owner-reference",
                "accepted reader node did not match live peer traffic after the verified fixture boot")
        if stage == "native":
            maps = [e["value"] for e in events if e["step"] == "native-map-node" and e["status"] == "OBSERVED"]
            require(len(maps) >= 10 and all(value == node for value in maps), "native-owner-reference",
                    "primary control-map identity changed during upgrade qualification")
