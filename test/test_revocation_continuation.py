import copy
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import flash_and_test as runner
import native_qualification as native
import revocation_continuation as proof
from test_native_qualification import FixtureLink
from types import SimpleNamespace


def interrupted_report():
    """Synthetic original report with two actual protocol-shaped owner and native transcripts."""
    elf = "e" * 64
    saved = "1100aabb"
    primary, other = "1" * 16, "2" * 16
    def event(boot, name, status, value):
        return dict(boot=boot, step=name, status=status, value=value)
    def metric(ms):
        return "1,1,1,1,1,1,1," + str(ms)
    owner = [event("owner","identity","PASS",elf), event("owner","owner-context","PASS",saved)]
    phases = [("identity","PASS",elf),("native-params","READY","-"),("native-map","METRIC",metric(10)),
              ("native-map-node","OBSERVED",primary),("native-tls-start","METRIC",metric(20)),
              ("native-tls-rejected","METRIC",metric(30)),("native-fault","PASS","bad-certificate"),
              ("native-tls-start","METRIC",metric(50)),("native-tls","METRIC",metric(60)),
              ("revoke-node","OBSERVED",other),("revoke-before","OBSERVED","2,3,0,0"),
              ("revoke-after","OBSERVED","23,157,0,0"),("revoke-result","OBSERVED","same-keys-rejected")]
    events = (owner + [event("native",k,s,v) for k,s,v in phases] +
              [event("cleanup","identity","PASS",elf),event("cleanup","cleanup","PASS","-")] + owner)
    return dict(run="5"*24, operation="verify-installed", build="original-6plus-fixture", app_sha256="d"*64,
                elf_sha256=elf, status="FAIL", native="FAIL", owner_restored=True, flash_verified=True,
                cleanup="PASS",reason="reader restarted before the requested assertion",first_failing_step="native-fault",
                events=events, resources=[dict(boot="native",native_cycle=0,sample=k,boot_ms=int(v.split(",")[-1]),
                                                node_fingerprint=primary) for k,s,v in phases if s=="METRIC"],
                owner_reference=dict(status="INCOMPLETE",reference_build="prior",reference_run="6"*24,
                    expected_context=saved,boots=[dict(boot="owner",context_matches=True,observed_context=saved,
                        dispatcher="library",boot_ms=7000+i) for i in range(2)]),
                dispatcher_ready=[dict(boot="owner",controller="library",boot_ms=7000+i) for i in range(2)],
                native_qualification=dict(gates=dict(bad_certificate="PASS"), revocation_test=dict(node=other,
                    before=[2,3,0,0],after=[23,157,0,0],tunnel_bytes=dict(direct_tx=21,direct_rx=154,derp_tx=0,derp_rx=0),
                    outcome="same-keys-rejected")))


class ContinueLink(FixtureLink):
    def __init__(self, source, outcome="enrollment-unverified"):
        self.primary, _ = proof.wrong_certificate(source, runner.require)
        super().__init__({"native-node": self.primary, "native-sleep-live": self.primary})
        self.after = outcome
        self.report = copy.deepcopy(source)
        self.report["run"] = self.run
        for key in ("private_approval_displays", "native_qualification", "native_preflight", "native"):
            self.report.pop(key, None)
        cut = next(i for i, e in enumerate(self.report["events"])
                   if e["boot"] == "native" and e["step"] == "native-fault" and e["value"] == "bad-certificate")
        self.report["events"] = [e for i,e in enumerate(self.report["events"]) if e["boot"] != "native" or i <= cut]

    def wait(self, step, **kwargs):
        if step == "revoke-result":
            cleanup = next(i for i,e in enumerate(self.report["events"]) if e["boot"] == "cleanup")
            self.report["events"].insert(cleanup, dict(boot="native",step=step,status="OBSERVED",value=self.after))
            return self.after
        val = super().wait(step, **kwargs)
        if step == "native-after":
            for s in self.report["resources"]:
                if s.get("native_cycle") == self.cycle:
                    s["node_fingerprint"] = self.primary
                    s["boot"] = "native"
        return val


class Continuation(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.source = interrupted_report()
        self.source_path = Path(self.tmp.name) / (self.source["run"] + ".json")
        self.source_path.write_text(json.dumps(self.source))
        self.digest = hashlib.sha256(self.source_path.read_bytes()).hexdigest()
        file = Path(self.tmp.name) / "fixture"
        file.write_text(json.dumps(dict(https_origin="https://example.test", peer_ipv4="100.66.0.8",
                                        opds_path="/fixture")))
        file.chmod(0o600)
        self.args = SimpleNamespace(native_profile=file,nas_lan_address="192.168.1.99",travel_station=None,
                     native_auth_key_file=None,native_revocation_key_file=None,private_login_display=False,
                     native_revocation_report=self.source_path,native_revocation_sha256=self.digest)

    def test_hashed_archive_and_independently_unapproved_repeat(self):
        link = ContinueLink(self.source)
        native.qualify_preflight(link, self.source["elf_sha256"], self.args, runner)
        native.qualify(link, self.source["elf_sha256"], self.args, runner)
        result = link.report["native_qualification"]
        self.assertEqual(result["revocation_test"], {"outcome":"enrollment-unverified"})
        self.assertEqual(result["revocation_continuation"]["source_revocation"]["after"], [23,157,0,0])
        self.assertEqual(result["revocation_continuation"]["report_sha256"], self.digest)
        self.assertEqual(result["revocation_continuation"]["source_status"], "FAIL")
        self.assertEqual(result["gates"], dict.fromkeys(native.REQUIRED_GATES,"PASS"))
        self.assertEqual(len(result["cycles"]),10)
        receipt = result["revocation_continuation"]
        located = proof.archived_source_path(Path(self.tmp.name)/"new-run.json", receipt, runner.require)
        self.assertEqual(located,self.source_path)
        proof.verify_saved(link.report, located, None, runner.require)
        proof.verify_saved(link.report, self.source_path, self.digest, runner.require)
        with self.assertRaises(runner.Failure):
            proof.verify_saved(link.report, self.source_path, "0"*64, runner.require)
        with self.assertRaises(runner.Failure):
            proof.archived_source_path(self.source_path, {"source_run":"../outside"}, runner.require)
        for key in ("primary_node","report_sha256","source_run","registered_owner_reference","source_revocation"):
            live = copy.deepcopy(link.report)
            del live["native_qualification"]["revocation_continuation"][key]
            with self.subTest(key=key), self.assertRaises(runner.Failure):
                proof.verify_saved(live, self.source_path, self.digest, runner.require)
        with self.assertRaises(runner.Failure):
            proof.verify_saved(link.report, None, self.digest, runner.require)
        live=copy.deepcopy(link.report)
        live["resources"]=[s for s in live["resources"] if s.get("native_cycle") != 9]
        with self.assertRaises(runner.Failure):
            proof.verify_saved(live, self.source_path, self.digest, runner.require)

    def test_recovery_requires_both_hashes_owner_dispatcher_and_exact_pinned_report(self):
        for field in ("app_sha256","elf_sha256","build"):
            live = ContinueLink(self.source).report
            live[field] = "f"*64
            with self.subTest(field=field), self.assertRaises(runner.Failure):
                proof.load_source(self.source_path, self.digest, live, runner.require)
        for field in ("context_matches","observed_context","dispatcher","boot_ms"):
            live = ContinueLink(self.source).report
            del live["owner_reference"]["boots"][0][field]
            with self.subTest(field=field), self.assertRaises(runner.Failure):
                proof.load_source(self.source_path, self.digest, live, runner.require)
        modified=Path(self.tmp.name)/"altered.json"
        modified.write_bytes(self.source_path.read_bytes()+b" ")
        with self.assertRaises(runner.Failure):
            proof.load_source(modified, self.digest, ContinueLink(self.source).report, runner.require)
        for key,value in (("run","bad/name"),("run","a"*24),("first_failing_step","revocation"),
                          ("reason","unrelated failure")):
            changed = dict(self.source)
            changed[key]=value
            modified.write_text(json.dumps(changed))
            recomputed=hashlib.sha256(modified.read_bytes()).hexdigest()
            with self.subTest(source_key=key), self.assertRaises(runner.Failure):
                proof.load_source(modified, recomputed, ContinueLink(self.source).report, runner.require)

    def test_mismatched_primary_wrong_ca_and_non_enrollment_failure_remain_outstanding(self):
        link = ContinueLink(self.source,"expiry-unverified")
        native.qualify_preflight(link, self.source["elf_sha256"], self.args, runner)
        with self.assertRaises(runner.Failure):
            native.qualify(link, self.source["elf_sha256"], self.args, runner)
        self.assertEqual(link.report["native_qualification"]["gates"]["node_revocation"],"BLOCKED")
        self.assertNotIn("revocation_continuation",link.report["native_qualification"])
        for variation in ("other-node", "missing-tls-rejection", "login-display"):
            link = ContinueLink(self.source)
            if variation == "other-node":
                link.changed["native-node"] = "789abcde01234567"
            elif variation == "missing-tls-rejection":
                link.report["events"] = [e for e in link.report["events"] if e["step"] != "native-tls-rejected"]
            else:
                link.report["private_approval_displays"] = ["reader"]
            native.qualify_preflight(link, self.source["elf_sha256"], self.args, runner)
            with self.subTest(variation=variation), self.assertRaises(runner.Failure):
                native.qualify(link, self.source["elf_sha256"], self.args, runner)
            self.assertNotEqual(link.report["native"],"PASS")

    def test_revocation_rejects_missing_peer_traffic_or_same_device(self):
        primary, events = proof.wrong_certificate(self.source,runner.require)
        original = self.source["native_qualification"]["revocation_test"]
        for change in ("no-rx","no-tx","bad-peer","no-get","no-rejection"):
            data,receipt=copy.deepcopy(events),copy.deepcopy(original)
            if change in ("no-rx","no-tx"):
                counts = [7,0,0,0] if change=="no-rx" else [0,7,0,0]
                next(e for e in data if e["step"]=="revoke-after")["value"]=",".join(map(str,counts))
                receipt.update(after=counts,tunnel_bytes=dict(zip(proof.DIRECTIONS,counts)))
            elif change=="bad-peer":
                next(e for e in data if e["step"]=="revoke-node")["value"]=primary
                receipt["node"]=primary
            else:
                removed="native-tls" if change=="no-get" else "revoke-result"
                data=[e for e in data if e["step"] != removed]
            with self.subTest(change=change),self.assertRaises(runner.Failure):
                proof.revocation(data,receipt,primary,runner.require)

    def test_only_bounded_numeric_panel_events_enter_the_host_evidence(self):
        link = runner.Link(object(),"f"*24,{"events":[]})
        link.stage = "native"
        for n in range(14):
            link.diagnostic(f"RRTRACE app {n},7,1,-1".encode())
        link.diagnostic(b"RRTRACE app 2,7,1,private")
        self.assertEqual([entry["boot_ms"] for entry in link.report["recent_native_refresh"]],list(range(6,14)))
        self.assertNotIn("private",str(link.report))


if __name__ == "__main__":
    unittest.main()
