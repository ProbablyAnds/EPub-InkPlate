"""Verify one completed sacrificial-node expiry on the same reader and installed image."""
import hashlib
import json
import re


DIRECTIONS = ("direct_tx", "direct_rx", "derp_tx", "derp_rx")


def checked(value, require):
    require(value, "native-revocation-source", "physical revocation evidence or registered reader binding differs")


def one(events, name, status, require, value=None):
    found = [(i, e.get("value")) for i, e in enumerate(events)
             if e.get("step") == name and e.get("status") == status and (value is None or e.get("value") == value)]
    checked(len(found) == 1, require)
    return found[0]


def owner_binding(report, require, *, complete):
    owner = report["owner_reference"]
    accepted = owner["expected_context"]
    checked(re.fullmatch("[0-9a-f]{24}", owner["reference_run"]) and re.fullmatch("[0-9a-f]{8}", accepted), require)
    boots = [b for b in owner["boots"] if b.get("boot") == "owner"]
    trace = [e for e in report["events"] if e.get("boot") == "owner" and e.get("step") in ("identity","owner-context")]
    dispatch = [d for d in report["dispatcher_ready"] if d.get("boot") == "owner"]
    checked(len(boots) >= (2 if complete else 1) and len(dispatch) == len(boots) and len(trace) == 2 * len(boots), require)
    for i, (boot, ready) in enumerate(zip(boots, dispatch, strict=True)):
        checked(boot.get("context_matches") is True and boot.get("observed_context") == accepted and
                boot.get("dispatcher") == ready.get("controller") and ready["controller"] in ("library","book") and
                boot.get("boot_ms") == ready.get("boot_ms") and type(ready["boot_ms"]) is int and ready["boot_ms"] > 0 and
                [(e["step"], e["status"], e["value"]) for e in trace[2*i:2*i+2]] ==
                [("identity","PASS",report["elf_sha256"]),("owner-context","PASS",accepted)], require)
    if complete:
        events = report["events"]
        owners = [i for i,e in enumerate(events) if e.get("boot") == "owner" and e.get("step") == "owner-context"]
        native_boot = [i for i,e in enumerate(events) if e.get("boot") == "native" and e.get("step") == "identity"]
        revoked = [i for i,e in enumerate(events) if e.get("boot") == "native" and e.get("step") == "revoke-result"]
        cleanup = [i for i,e in enumerate(events) if e.get("boot") == "cleanup" and e.get("step") == "cleanup" and
                   e.get("status") == "PASS"]
        checked(report.get("owner_restored") is True and report.get("cleanup") == "PASS" and
                len(native_boot) == len(revoked) == len(cleanup) == 1 and
                owners[0] < native_boot[0] < revoked[0] < cleanup[0] < owners[-1], require)
    return {k: owner[k] for k in ("reference_build","reference_run","expected_context")}


def wrong_certificate(report, require):
    events = [e for e in report["events"] if e.get("boot") == "native"]
    at, _ = one(events, "native-fault", "PASS", require, "bad-certificate")
    before = events[:at]
    chain = [e for e in before if e["step"] in ("identity","native-params","native-map","native-map-node","native-tls-start",
                                                "native-tls-rejected","native-tls")]
    checked([(e["step"],e["status"]) for e in chain] == [
        ("identity","PASS"),("native-params","READY"),("native-map","METRIC"),("native-map-node","OBSERVED"),
        ("native-tls-start","METRIC"),("native-tls-rejected","METRIC")], require)
    primary = chain[3]["value"]
    checked(chain[0]["value"] == report["elf_sha256"] and re.fullmatch("(?!0{16}$)[0-9a-f]{16}", primary), require)
    times = []
    for event in (chain[2], chain[4], chain[5]):
        fields = event["value"].split(",")
        checked(len(fields) == 8 and all(f.isdecimal() and len(f) <= 12 for f in fields), require)
        boot_ms = int(fields[-1])
        samples = [s for s in report["resources"] if s.get("boot") == "native" and s.get("native_cycle") == 0 and
                   s.get("sample") == event["step"] and s.get("boot_ms") == boot_ms]
        checked(len(samples) == 1 and (event is not chain[2] or samples[0].get("node_fingerprint") == primary), require)
        times.append(boot_ms)
    checked(0 < times[0] < times[1] < times[2], require)
    following = events[at+1:]
    resolved = next((i for i,e in enumerate(following) if e["step"] == "revoke-result"), len(following))
    authorized = [e for e in following[:resolved] if e["step"] in ("native-tls-start","native-tls")]
    if authorized:
        checked([(e["step"],e["status"]) for e in authorized] ==
                [("native-tls-start","METRIC"),("native-tls","METRIC")], require)
        for event in authorized:
            fields = event["value"].split(",")
            checked(len(fields) == 8 and all(f.isdecimal() and len(f) <= 12 for f in fields), require)
            at_ms = int(fields[-1])
            checked(at_ms > times[-1] and any(s.get("boot") == "native" and s.get("native_cycle") == 0 and
                    s.get("sample") == event["step"] and s.get("boot_ms") == at_ms for s in report["resources"]), require)
            times.append(at_ms)
    return primary, following


def revocation(events, result, primary, require):
    until, outcome = one(events, "revoke-result", "OBSERVED", require)
    checked(outcome == "same-keys-rejected", require)
    seq = [e for e in events[:until] if e["step"] in ("native-tls-start","native-tls","revoke-node","revoke-before","revoke-after")]
    checked([(e["step"], e["status"]) for e in seq] == [
        ("native-tls-start","METRIC"),("native-tls","METRIC"),("revoke-node","OBSERVED"),
        ("revoke-before","OBSERVED"),("revoke-after","OBSERVED")], require)
    node = seq[2]["value"]
    checked(re.fullmatch("(?!0{16}$)[0-9a-f]{16}", node) and node != primary and result.get("node") == node and
            result.get("outcome") == "same-keys-rejected", require)
    vectors = []
    for raw, name in ((seq[3]["value"],"before"),(seq[4]["value"],"after")):
        checked(re.fullmatch(r"[0-9]{1,20}(?:,[0-9]{1,20}){3}", raw), require)
        counts = [int(n) for n in raw.split(",")]
        recorded = result.get(name)
        checked(isinstance(recorded, list) and all(type(n) is int and 0 <= n < 2**64 for n in recorded) and
                recorded == counts, require)
        vectors.append(counts)
    delta = [b - a for a, b in zip(*vectors, strict=True)]
    checked(min(delta) >= 0 and delta[0]+delta[2] > 0 and delta[1]+delta[3] > 0 and
            dict(zip(DIRECTIONS,delta)) == result.get("tunnel_bytes"), require)
    return dict(node=node, before=vectors[0], after=vectors[1], tunnel_bytes=dict(zip(DIRECTIONS,delta)),
                outcome="same-keys-rejected")


def load_source(path, expected_sha256, current, require):
    try:
        raw = path.read_bytes()
        digest = hashlib.sha256(raw).hexdigest()
        checked(re.fullmatch("[0-9a-f]{64}", expected_sha256) and digest == expected_sha256, require)
        source = json.loads(raw)
        checked(re.fullmatch("[0-9a-f]{24}", source["run"]) and re.fullmatch("[0-9a-f]{24}", current["run"]) and
                current["run"] != source["run"] and
                source.get("operation") == "verify-installed" and source.get("status") == source.get("native") == "FAIL" and
                source.get("first_failing_step") in ("native-fault","native-cycle","native-underlay","native-node",
                      "native-before","native-after","native-worker","native-off","native-card","native-sleep-live",
                      "native-key-revocation","native-duplicate","download-save") and
                source.get("reason") == "reader restarted before the requested assertion" and
                source.get("flash_verified") is True and current.get("flash_verified") is True and
                all(re.fullmatch("[0-9a-f]{64}", source[k]) and source[k] == current[k]
                    for k in ("app_sha256","elf_sha256")) and source["build"] == current["build"], require)
        binding = owner_binding(source, require, complete=True)
        checked(binding == owner_binding(current, require, complete=False), require)
        primary, events = wrong_certificate(source, require)
        result = revocation(events, source["native_qualification"]["revocation_test"], primary, require)
        checked(source["native_qualification"]["gates"].get("bad_certificate") == "PASS" and
                "revocation_continuation" not in source["native_qualification"], require)
        return {"source_run": source["run"], "report_sha256": digest, "source_status": source["status"],
                "source_failure": source["first_failing_step"], "source_reason": source["reason"],
                "app_sha256": source["app_sha256"], "elf_sha256": source["elf_sha256"],
                "registered_owner_reference": binding, "primary_node": primary,
                "source_wrong_certificate": "verified TLS rejection", "source_revocation": result}
    except (OSError, ValueError, TypeError, KeyError, IndexError, AttributeError):
        checked(False, require)


def verify_repeat(live, first_cycle_node, proof, require):
    primary, events = wrong_certificate(live, require)
    checked(primary == first_cycle_node == proof["primary_node"] and
            proof["source_revocation"]["node"] != first_cycle_node, require)
    index, observed = one(events,"revoke-result","OBSERVED",require)
    checked(observed == "enrollment-unverified", require)
    checked(not any(e["step"] in ("revoke-node","revoke-before","revoke-after") for e in events[:index]) and
            live["native_qualification"].get("revocation_test") == {"outcome":"enrollment-unverified"} and
            not live.get("private_approval_displays"), require)


def archived_source_path(native_report_path, receipt, require):
    run = receipt.get("source_run", "") if isinstance(receipt, dict) else ""
    checked(isinstance(run, str) and re.fullmatch("[0-9a-f]{24}", run), require)
    return native_report_path.with_name(run + ".json")


def verify_saved(live, path, expected_sha256, require):
    try:
        _verify_saved(live, path, expected_sha256, require)
    except (ValueError, TypeError, KeyError, IndexError, AttributeError):
        checked(False, require)


def _verify_saved(live, path, expected_sha256, require):
    result = live["native_qualification"]
    primary, events = wrong_certificate(live, require)
    checked(primary == result.get("node"), require)
    if result.get("revocation_test", {}).get("outcome") == "same-keys-rejected":
        revocation(events, result["revocation_test"], primary, require)
        checked("revocation_continuation" not in result, require)
        return
    receipt = result.get("revocation_continuation", {})
    claimed_hash = receipt.get("report_sha256", "")
    checked(path is not None and re.fullmatch("[0-9a-f]{64}", claimed_hash) and
            (expected_sha256 is None or expected_sha256 == claimed_hash), require)
    proof = load_source(path, claimed_hash, live, require)
    checked(receipt == proof, require)
    owner_binding(live, require, complete=True)
    verify_repeat(live, primary, proof, require)
    for cycle in range(1, 11):
        checked(any(s.get("boot") == "native" and s.get("native_cycle") == cycle and s.get("sample") == "native-map" and
                    s.get("node_fingerprint") == primary for s in live["resources"]), require)
