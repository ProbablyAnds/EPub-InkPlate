import copy
import hashlib
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
import catalog_key_evidence as evidence
import flash_and_test as runner
import native_qualification as native
from test_native_qualification import FixtureLink
from test_revocation_continuation import interrupted_report


def physical(role, run, nonce, when, bindings):
    original=interrupted_report()
    stage={"register":"nativekreg","rotate":"nativekrot"}.get(role,"nativeauto")
    bench=role in ("register","rotate")
    rejected=role=="disposable_after"
    app,elf=evidence.ORIGINAL_BENCH if bench else evidence.HANDOFF_IMAGE
    node="0123456789abcdef"
    def event(boot,k,s,v="-"):
        return dict(boot=boot,step=k,status=s,value=v)
    def metric(ms):
        return "1,1,1,1,1,1,1,"+str(ms)
    def e(k,s,v="-"):
        return event(stage,k,s,v)
    owner=[event("owner","identity","PASS",elf),event("owner","owner-context","PASS","1100aabb")]
    pre=[e("identity","PASS",elf),e("native-params","READY"),e("native-cycle","PASS","1"),
         e("native-map","METRIC",metric(10)),e("native-map-node","OBSERVED",node),
         e("native-tls-start","METRIC",metric(12)),e("native-tls","METRIC",metric(16))]
    other=[event("start","fixture-count","PASS","2")]
    clean=[event("cleanup","identity","PASS",elf),event("cleanup","cleanup","PASS")]
    report=dict(run=run,status="PASS",build="fixture",owner_reference=copy.deepcopy(original["owner_reference"]),
                dispatcher_ready=copy.deepcopy(original["dispatcher_ready"]),owner_restored=True,cleanup="PASS",
                flash_verified=True,app_sha256=app,elf_sha256=elf,
                resources=[dict(boot=stage,sample=x["step"],native_cycle=1,node_fingerprint=node,
                    boot_ms=int(x["value"].split(",")[-1])) for x in pre if x["status"]=="METRIC"])
    report["owner_reference"]["status"]="PASS"
    old,primary=bindings
    if rejected:
        transcript=pre+[e("native-path","OBSERVED","1,1,4,0"),e("native-operation","FAIL",evidence.UNAUTHORIZED),
                        e("reset-ready","READY")]
        storage=[event("storage","identity","PASS",elf),event("storage","storage-ui","PASS"),
                 event("storage","display-mode-cycles","PASS","1,4"),event("storage","display-ui","PASS")]
        result=dict(status="PASS",requested="revoked",node=node,cycles=[],storage_after_rejection="two-original-books-radio-off")
    else:
        storage=[]
        transcript=pre+[e("native-underlay","PASS","err-rte")]
        if bench:
            transcript.append(e("bench-"+role,"READY"))
            if role=="register":
                transcript.append(e("bench-create-http","OBSERVED","200"))
            transcript.append(e("bench-old-before","OBSERVED","200"))
            if role=="register":
                transcript.append(e("bench-private","READY"))
            if role=="rotate":
                for key,code in (("rotate-http","200"),("old-after","401"),("primary-after","200"),("delete-http","204")):
                    transcript.append(e("bench-"+key,"OBSERVED",code))
            transcript.append(e("bench-"+role,"PASS"))
            state=dict(operation=role,status="PASS",record_nonce=nonce,registered_node=node,
                       credential_binding=old,primary_binding=primary,old_before=200,observed_unix_ns=when)
            if role=="rotate":
                state.update(old_after=401,primary_after=200,rotated=True,deleted=True)
            report["bench_key"]=state
        transcript += [e("native-node","PASS",node),e("native-before","PASS","0,0,0,0"),
            e("native-after","PASS","45,3400,0,0"),e("native-off","PASS","radio-and-tunnel-off"),
            e("native-card","PASS",native.KNOWN_SHA256),e("native-probe-complete","PASS")]
        result=dict(status="PASS",requested="automatic",node=node,download_verification={"card_sha256":native.KNOWN_SHA256},
                    cycles=[dict(cycle=1,route="direct",radio_off=True,relay_forced=False,card_sha256=native.KNOWN_SHA256,
                                 tunnel_bytes=dict(direct_tx=45,direct_rx=3400,derp_tx=0,derp_rx=0))])
    if not bench:
        result["catalog_credential"]=dict(binding=primary if role=="primary_after" else old,
            outcome="http-401-verified" if rejected else "fresh-epub",observed_unix_ns=when)
    report.update(events=owner+other+transcript+storage+clean+owner,native_route_probe=result)
    return report


class CatalogKeyEvidence(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root=Path(self.tmp.name)
        self.key=self.root/"binding"
        self.key.write_bytes(bytes(range(32)))
        self.key.chmod(0o600)
        self.profile=self.root/"profile"
        self.profile.write_text(json.dumps(dict(https_origin="https://test.example",peer_ipv4="100.70.1.9",opds_path="/opds/x")))
        self.profile.chmod(0o600)
        self.args=SimpleNamespace(catalog_binding_file=self.key,native_profile=self.profile,nas_lan_address="192.168.1.22",
            travel_station=None,native_auth_key_file=None,native_revocation_key_file=None,private_login_display=False)
        self.primary=evidence.credential_binding(self.key,"https://test.example","100.70.1.9","https://test.example/opds/x")
        self.old=evidence.credential_binding(self.key,"https://test.example","100.70.1.9","https://test.example/opds/older")
        self.records={role:physical(role,format(i+1,"x")*24,"1"*24,1_800_000_000_000_000_000+i,(self.old,self.primary))
                      for i,role in enumerate(evidence.ROLES)}
        self.current=copy.deepcopy(self.records["primary_after"])
        self.current["run"]="9"*24

    def bundle(self, records=None):
        records=records or self.records
        paths=[]
        for role in evidence.ROLES:
            path=self.root/(role+".json")
            path.write_text(json.dumps(records[role]))
            paths.append(path)
        return evidence.manifest(Path(tempfile.mkdtemp(dir=self.root)),paths)

    def test_binding_exact_bytes_permissions_and_separation(self):
        import hmac
        content=b"RibbitReader catalog credential v1\0https://test.example\0"+"100.70.1.9".encode()+b"\0https://test.example/opds/x"
        self.assertEqual(self.primary,hmac.digest(bytes(range(32)),content,"sha256").hex())
        self.assertNotEqual(self.primary,self.old)
        self.key.chmod(0o644)
        with self.assertRaises(ValueError):
            evidence.credential_binding(self.key,"x","y","z")

    def test_five_raw_independent_receipts_and_deferred_validation(self):
        path,sha=self.bundle()
        proof=evidence.catalog_proof(path,sha,self.current,self.primary,runner.require)
        self.assertEqual(proof["primary_node"],"0123456789abcdef")
        self.assertEqual(proof["outcome"],"disposable-acquired-then-401-primary-acquired")
        self.assertEqual(len({v["run"] for v in proof["receipts"].values()}),5)
        live=copy.deepcopy(self.current)
        live.update(native_qualification=dict(node=proof["primary_node"],catalog_key_evidence=proof,
                    embedded_catalog_revocation="unverified",catalog_credential_binding=self.primary))
        live["events"].append(dict(boot="native",step="native-key-revocation",status="OBSERVED",value="unverified"))
        evidence.verify_saved(live,path,sha,runner.require)
        self.assertEqual(evidence.archived_manifest_path(path,proof,runner.require),path)
        (path.parent/(self.records["rotate"]["run"]+".json")).write_text("{}")
        with self.assertRaises(runner.Failure):
            evidence.verify_saved(live,path,sha,runner.require)

    @staticmethod
    def image(record,pair):
        record["app_sha256"],record["elf_sha256"]=pair
        for event in record["events"]:
            if event["step"]=="identity":
                event["value"]=pair[1]

    def measured_rotation(self, stored, rotated):
        records=copy.deepcopy(self.records)
        record=records["rotate"]
        self.image(record,evidence.ROTATION_BENCH)
        for name,before,key,value in (("bench-stored-ttl","bench-old-before","stored_ttl_s",stored),
                                      ("bench-rotated-ttl","bench-old-after","rotated_ttl_s",rotated)):
            events=record["events"]
            at=next(i for i,e in enumerate(events) if e["step"]==before)
            events.insert(at,dict(boot="nativekrot",step=name,status="OBSERVED",value=str(value)))
            record["bench_key"][key]=value
        return records

    def test_attested_rotation_ttl_and_offline_replay(self):
        for reg_image,stored,rotated in ((evidence.ORIGINAL_BENCH,14395,14402),
                                        (evidence.ROTATION_BENCH,7080,7200)):
            with self.subTest(stored=stored):
                records=self.measured_rotation(stored,rotated)
                self.image(records["register"],reg_image)
                path,sha=self.bundle(records)
                proof=evidence.catalog_proof(path,sha,self.current,self.primary,runner.require)
                self.assertEqual(proof["bench_images"]["register"]["elf_sha256"],reg_image[1])
                self.assertEqual(proof["bench_images"]["rotate"]["app_sha256"],evidence.ROTATION_BENCH[0])
                self.assertEqual(proof["rotation_ttl"],dict(stored_ttl_s=stored,rotated_ttl_s=rotated))
                native=dict(node=proof["primary_node"],catalog_key_evidence=proof,
                            embedded_catalog_revocation="unverified",catalog_credential_binding=self.primary)
                live=dict(copy.deepcopy(self.current),native_qualification=native)
                live["events"].append(dict(boot="native",step="native-key-revocation",status="OBSERVED",value="unverified"))
                evidence.verify_saved(live,path,sha,runner.require)
                proof["rotation_ttl"]["stored_ttl_s"]+=1
                with self.assertRaises(runner.Failure):
                    evidence.verify_saved(live,path,sha,runner.require)

    def test_unapproved_pairs_invalid_ttl_and_wrong_physical_chronology(self):
        for issue in ("wrong-register","wrong-rotate-elf","wrong-rotate-app","reverse","unapproved-same",
                      "foreign-handoff","missing-ttl","wrong-ttl-order","ttl-summary","boolean","duplicate-http",
                      "before-tls","after-acquisition","ttl-mismatch","never-expires","window-boundary"):
            with self.subTest(issue=issue):
                stored,rotated={"ttl-mismatch":(7080,7201),"never-expires":(0,0),
                                "window-boundary":(7320,7321)}.get(issue,(14400,14400))
                reports=self.measured_rotation(stored,rotated)
                current=copy.deepcopy(self.current)
                reg,rot=reports["register"],reports["rotate"]
                events=rot["events"]
                if issue=="wrong-register": self.image(reg,("c"*64,evidence.ORIGINAL_BENCH[1]))
                if issue=="wrong-rotate-elf": self.image(rot,(evidence.ROTATION_BENCH[0],evidence.ORIGINAL_BENCH[1]))
                if issue=="wrong-rotate-app": self.image(rot,(evidence.ORIGINAL_BENCH[0],evidence.ROTATION_BENCH[1]))
                if issue=="reverse":
                    self.image(reg,evidence.ROTATION_BENCH)
                    self.image(rot,evidence.ORIGINAL_BENCH)
                if issue=="unapproved-same":
                    for record in (reg,rot): self.image(record,("e"*64,"f"*64))
                if issue=="foreign-handoff":
                    for record in (current,reports["disposable_before"],reports["disposable_after"],reports["primary_after"]):
                        self.image(record,("a"*64,"b"*64))
                if issue=="missing-ttl": events.remove(next(e for e in events if e["step"]=="bench-stored-ttl"))
                if issue=="wrong-ttl-order":
                    index=next(i for i,e in enumerate(events) if e["step"]=="bench-rotated-ttl")
                    events[index-1],events[index]=events[index],events[index-1]
                if issue=="ttl-summary": rot["bench_key"]["rotated_ttl_s"]+=1
                if issue=="boolean": rot["bench_key"]["stored_ttl_s"]=True
                if issue=="duplicate-http":
                    index=next(i for i,e in enumerate(events) if e["step"]=="bench-old-after")
                    events.insert(index,dict(events[index],value="403"))
                if issue in ("before-tls","after-acquisition"):
                    block=[e for e in events if e["step"].startswith("bench-")]
                    events[:]=[e for e in events if e not in block]
                    name="native-tls" if issue=="before-tls" else "native-after"
                    index=next(i for i,e in enumerate(events) if e["step"]==name)
                    events[index:index]=block
                path,sha=self.bundle(reports)
                with self.assertRaises(runner.Failure):
                    evidence.catalog_proof(path,sha,current,self.primary,runner.require)

    def test_credential_scope_chronology_registration_cleanup_and_card_are_mandatory(self):
        for issue in ("key","order","different-owner","wrong-app","no-rotation","substitute-failure","no-card-scan",
                      "changed-card","same-node-missing","no-verified-tls"):
            with self.subTest(issue=issue):
                reports=copy.deepcopy(self.records)
                old=reports["disposable_after"]
                if issue=="key": old["native_route_probe"]["catalog_credential"]["binding"]=self.primary
                if issue=="order": old["native_route_probe"]["catalog_credential"]["observed_unix_ns"]=12
                if issue=="different-owner": reports["register"]["owner_reference"]["expected_context"]="deaddead"
                if issue=="wrong-app": old["app_sha256"]="0"*64
                if issue=="no-rotation": reports["rotate"]["events"]=[e for e in reports["rotate"]["events"] if e["step"]!="bench-rotate-http"]
                if issue=="substitute-failure":
                    next(e for e in old["events"] if e["step"]=="native-operation")["value"]="native.ui_verify.auth.h403.e0.t0.f0.s0"
                if issue=="no-card-scan": old["events"]=[e for e in old["events"] if e["step"]!="storage-ui"]
                if issue=="changed-card": reports["primary_after"]["native_route_probe"]["cycles"][0]["card_sha256"]="0"*64
                if issue=="same-node-missing": reports["rotate"]["resources"][0]["node_fingerprint"]="3"*16
                if issue=="no-verified-tls": old["events"]=[e for e in old["events"] if e["step"]!="native-tls"]
                path,sha=self.bundle(reports)
                with self.assertRaises(runner.Failure):
                    evidence.catalog_proof(path,sha,self.current,self.primary,runner.require)

    def test_expected_401_runs_real_storage_protocol_and_other_device_failure_propagates(self):
        self.args.native_probe="revoked"
        report=self.records["disposable_after"]
        class Probe(FixtureLink):
            def __init__(self, cause):
                super().__init__()
                self.report=copy.deepcopy(report)
                self.cause=cause
                self.storage=[]
            def wait(self,step,**opts):
                if step=="native-underlay":
                    raise runner.Failure("native-operation",self.cause)
                if self.stage=="storage":
                    self.storage.append(step)
                    return "1,4" if step=="display-mode-cycles" else "-"
                return super().wait(step,**opts)
        link=Probe(evidence.UNAUTHORIZED)
        native.qualify(link,report["elf_sha256"],self.args,runner)
        self.assertEqual(link.storage,["storage-ui","display-mode-cycles","display-ui"])
        self.assertEqual(link.report["native_route_probe"]["catalog_credential"]["outcome"],"http-401-verified")
        link=Probe("native.ui_verify.transport.h0.e2.t0.f0.s0")
        with self.assertRaises(runner.Failure) as failed:
            native.qualify(link,report["elf_sha256"],self.args,runner)
        self.assertEqual(failed.exception.reason,link.cause)
        self.assertFalse(link.storage)
        accepted=FixtureLink()
        with self.assertRaises(runner.Failure) as accepted_error:
            native.qualify(accepted,report["elf_sha256"],self.args,runner)
        self.assertEqual(accepted_error.exception.step,"native-revoked")
        self.assertNotEqual(accepted.report["native_route_probe"]["status"],"PASS")

    def test_401_only_allows_one_clean_park_and_a_subsequent_inventory(self):
        for issue in ("live-no-park","saved-no-park","after-401","failed-park","double-park","wrong-park",
                      "earlier-failure","storage-before-rejection","display-unverified"):
            with self.subTest(issue=issue):
                report=copy.deepcopy(self.records["disposable_after"])
                events=report["events"]
                park=next(i for i,e in enumerate(events) if e["boot"]=="nativeauto" and e["step"]=="reset-ready")
                if issue in ("live-no-park","saved-no-park"): del events[park]
                if issue=="after-401": events.insert(park,dict(events[park],step="native-cycle",status="PASS",value="2"))
                if issue=="failed-park": events[park]["status"]="FAIL"
                if issue=="double-park": events.insert(park,events[park].copy())
                if issue=="wrong-park": events[park]["value"]="sd-pad-isolation"
                if issue=="earlier-failure": events.insert(park-1,dict(events[park-1],value="native.ui_verify.auth.h403"))
                if issue=="storage-before-rejection":
                    storage=[e for e in events if e["boot"]=="storage"]
                    events[:]=[e for e in events if e["boot"]!="storage"]
                    events[park-1:park-1]=storage
                if issue=="display-unverified": next(e for e in events if e["step"]=="display-mode-cycles")["value"]="0,4"
                if issue=="live-no-park":
                    self.assertEqual(evidence.rejected(report,runner.require,require_inventory=False),"0123456789abcdef")
                else:
                    with self.assertRaises(runner.Failure):
                        evidence.rejected(report,runner.require,require_inventory=True)

    def test_complete_native_retains_embedded_unverified_and_binds_supplemental_outcome(self):
        path,sha=self.bundle()
        self.args.catalog_key_evidence=path
        self.args.catalog_key_evidence_sha256=sha
        link=FixtureLink({"native-key-revocation":"unverified"})
        link.report=copy.deepcopy(self.current)
        link.report["run"]=link.run
        link.report["resources"]=[]
        native.qualify_preflight(link,self.current["elf_sha256"],self.args,runner)
        native.qualify(link,self.current["elf_sha256"],self.args,runner)
        result=link.report["native_qualification"]
        self.assertEqual(link.report["native"],"PASS")
        self.assertEqual(result["embedded_catalog_revocation"],"unverified")
        self.assertEqual(result["catalog_key_evidence"]["manifest_sha256"],sha)
        self.assertEqual(len(result["cycles"]),10)
        self.assertEqual(result["download_verification"]["offline_passage"],"PASS")


if __name__=="__main__":
    unittest.main()
