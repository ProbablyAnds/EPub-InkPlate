import copy
import hashlib
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
import flash_and_test as runner
import native_qualification as native
import node_qualification as split
from native_activation import check_saved_reports
from test_native_qualification import FixtureLink
from test_revocation_continuation import interrupted_report

PRIMARY="1"*16
DISPOSABLE="2"*16


def event(stage,step,value="-",status="PASS"):
    return dict(boot=stage,step=step,status=status,value=value)


def write_receipt(folder,report):
    dest=folder/(report["run"]+".json")
    data=json.dumps(report,sort_keys=True).encode()
    dest.write_bytes(data)
    return dest,hashlib.sha256(data).hexdigest()


def core_report():
    core=interrupted_report()
    elf=core["elf_sha256"]
    core.update(status="PASS",native=split.PENDING,run="a"*24)
    core["owner_reference"]["status"]="PASS"
    core.pop("private_approval_displays",None)
    e=[v for v in core["events"] if v["boot"]=="owner"][:2]
    scenarios=["real-challenge-cancel-radio-off","reader-ttl-expired-radio-off"]
    core["native_preflight"]={"status":"PASS","scenarios":scenarios}
    e+=[event("nativeprep","preflight-result",s) for s in scenarios]
    at=next(i for i,v in enumerate(core["events"]) if v["step"]=="native-fault")
    e.extend(v for v in core["events"][:at+1] if v["boot"]=="native")
    def emit(name,value="-",status="PASS"): e.append(event("native",name,value,status))
    emit("revoke-result","deferred","OBSERVED")
    emit("native-fault","cancel")
    emit("native-fault","interruption")
    result=core["native_qualification"]
    result.update(gates={s:("DEFERRED" if s=="node_revocation" else "PASS") for s in native.REQUIRED_GATES},
                  outstanding_gates=["node_revocation"],revocation_test={"outcome":"deferred"},core_completed_unix_ns=100,
                  node=PRIMARY,embedded_catalog_revocation="revoked-original-works",cycles=[])
    for i in range(1,11):
        forced=i==2
        delta=[0,0,24,3200] if forced else [24,3200,0,0]
        emit("native-cycle",str(i))
        emit("native-underlay","err-rte")
        if i==1:
            for k,allowed in native.CATALOG_HTTP.items(): emit(k,str(allowed[0]),"OBSERVED")
            emit("native-key-revocation","revoked-original-works","OBSERVED")
        emit("native-node",PRIMARY)
        emit("native-before","0,0,0,0")
        emit("native-after",",".join(map(str,delta)))
        emit("native-worker","1000")
        emit("native-off","radio-and-tunnel-off")
        emit("native-card",native.KNOWN_SHA256)
        if i==1: emit("native-duplicate",native.KNOWN_SHA256)
        result["cycles"].append(dict(cycle=i,route="derp" if forced else "direct",radio_off=True,
              tunnel_bytes=dict(zip(native.DIRECTIONS,delta)),card_sha256=native.KNOWN_SHA256,
              worker_stack_low_water_bytes=1000,relay_forced=forced))
        for sample in ("native-station","native-map","native-tls","native-body","native-validate","native-index","native-stopped"):
            core["resources"].append(dict(boot="native",native_cycle=i,sample=sample,node_fingerprint=PRIMARY,
            internal_low_water=100,internal_largest=100,psram_low_water=100,stack_low_water=100))
    result["catalog_http"]=native.catalog_http(e,runner.require)
    emit("download-save","1,0,1862a91d")
    for stage,name,value,status in (("nativeres","identity",elf,"PASS"),("nativeres","download-resume-sha256",native.KNOWN_SHA256,"OBSERVED"),
            ("nativeres","native-shelf-reopen","same-passage-radio-off","PASS"),("nativeres","download-resume","1,0,1862a91d","PASS"),
            ("nativesleep","identity",elf,"PASS"),("nativesleep","native-sleep-live",PRIMARY,"PASS"),
            ("nativesleep","native-sleep-quiet","radio-and-tunnel-off","PASS"),("nativewake","identity",elf,"PASS"),
            ("nativewake","native-sleep-wake","timer-radio-off","PASS"),("cleanup","cleanup","-","PASS")):
        e.append(event(stage,name,value,status))
    core["events"]=e+e[:2]
    proof=dict(source_run=core["run"],matched_run=core["run"],source_elf=elf,matched_elf=elf,
               park_to_en_us=4100000,en_hold_us=150000,events=[dict(event="sdk",reason=1,after_en_us=2500000),
                                                               dict(event="wait",after_en_us=2500050)])
    page=dict(page="1,0,1862a91d",fnv1a="1862a91d",sha256="c"*64)
    result["download_verification"]=dict(card_before_reset_sha256=native.KNOWN_SHA256,card_after_reset_sha256=native.KNOWN_SHA256,
            library_reopen="same-passage-radio-off",offline_passage="PASS",passage_frames={"download-source":page,"download-restored":page},
            cold_boot_evidence=proof,cold_reset="power-on",isolated_sdk_reason=1)
    return core


def node_receipt(core,core_sha):
    report=copy.deepcopy(core)
    report.pop("native_qualification")
    report.update(run="b"*24,native="NOT RUN",private_approval_displays=["desktop and reader"],resources=[])
    elf=core["elf_sha256"]
    stage=split.STAGE
    events=report["events"][:2]
    def emit(step,value="-",status="PASS"): events.append(event(stage,step,value,status))
    emit("identity",elf)
    def tls(phase,node):
        for n,(key,status) in enumerate((("native-map","METRIC"),("native-map-node","OBSERVED"),("native-tls-start","METRIC"),("native-tls","METRIC"))):
            if status=="OBSERVED": emit(key,node,status); continue
            ms=100+phase*100+n
            emit(key,"1,1,1,1,1,1,1,"+str(ms),status)
            report["resources"].append(dict(boot=stage,native_cycle=phase,sample=key,node_fingerprint=node,boot_ms=ms))
    tls(0,PRIMARY)
    emit("node-primary",PRIMARY)
    emit("node-primary-off","radio-and-tunnel-off")
    emit("node-disposable-underlay","err-rte")
    tls(1,DISPOSABLE)
    emit("revoke-node",DISPOSABLE,"OBSERVED")
    emit("revoke-before","1,0,0,0","OBSERVED")
    emit("revoke-after","24,100,0,0","OBSERVED")
    emit("revoke-result","same-keys-rejected","OBSERVED")
    emit("node-complete","radio-and-tunnel-off")
    emit("reset-ready","-","READY")
    report["events"]=events+[event("cleanup","cleanup")]+events[:2]
    report["native_node_revocation"]=dict(status="PASS",core_run=core["run"],core_sha256=core_sha,
            primary_node=PRIMARY,completed_unix_ns=200,authorization="private-display",
            revocation_test=dict(node=DISPOSABLE,outcome="same-keys-rejected",
            before=[1,0,0,0],after=[24,100,0,0],tunnel_bytes=dict(zip(native.DIRECTIONS,[23,100,0,0]))))
    return report


class SplitNodeQualification(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root=Path(self.temp.name)
        self.core=core_report()
        self.cp,self.cs=write_receipt(self.root,self.core)
        self.node=node_receipt(self.core,self.cs)
        self.np,self.ns=write_receipt(self.root,self.node)
        self.inst=dict(copy.deepcopy(self.core),run="c"*24)

    def test_real_protocol_order_two_immutable_receipts_required(self):
        before=self.cp.read_bytes(),self.np.read_bytes()
        receipt=split.paired(self.cp,self.np,self.ns,self.inst,runner)
        self.assertEqual((receipt["primary_node"],receipt["expired_node"]),(PRIMARY,DISPOSABLE))
        self.assertEqual(receipt["tunnel_bytes"]["direct_rx"],100)
        applied=check_saved_reports(self.inst,[self.inst,self.inst,self.core],runner,core_path=self.cp,
                                    node_source=self.np,node_sha256=self.ns)
        self.assertEqual(applied,receipt)
        self.assertEqual((self.cp.read_bytes(),self.np.read_bytes()),before)
        self.assertEqual(self.core["native"],"PENDING REVOCATION")
        with self.assertRaises(runner.Failure):
            check_saved_reports(self.inst,[self.inst,self.inst,self.core], runner)

    def test_missing_or_incorrect_gates_never_unlock_disposable_enrollment(self):
        for case in ("bad-elf","wrong-owner","missing-cycle","manufactured-delta","foreign-map","bad-route","unknown-cert",
                     "fake-denial","absent-duplicate","wrong-after-hash","missing-cold","missing-wake","claimed-revocation",
                     "core-displayed-login"):
            with self.subTest(case=case):
                core=copy.deepcopy(self.core)
                result=core["native_qualification"]
                if case=="bad-elf": core["elf_sha256"]="9"*64
                if case=="wrong-owner": core["owner_reference"]["expected_context"]="abcd1234"
                if case=="missing-cycle": result["cycles"].pop()
                if case=="manufactured-delta": result["cycles"][3]["tunnel_bytes"]["direct_rx"]+=1
                if case=="foreign-map": next(s for s in core["resources"] if s.get("native_cycle")==9 and s["sample"]=="native-map")["node_fingerprint"]=DISPOSABLE
                if case=="bad-route": result["cycles"][1]["route"]="direct"
                if case=="unknown-cert": core["events"]=[e for e in core["events"] if e["step"]!="native-tls-rejected"]
                if case=="fake-denial": next(e for e in core["events"] if e["step"]=="catalog-key-after")["value"]="403"
                if case=="absent-duplicate": core["events"]=[e for e in core["events"] if e["step"]!="native-duplicate"]
                if case=="wrong-after-hash": result["download_verification"]["card_after_reset_sha256"]="9"*64
                if case=="missing-cold": result["download_verification"]["cold_boot_evidence"]["events"].pop(0)
                if case=="missing-wake": core["events"]=[e for e in core["events"] if e["step"]!="native-sleep-wake"]
                if case=="claimed-revocation": result["gates"]["node_revocation"]="PASS"
                if case=="core-displayed-login": core["private_approval_displays"]=["reader"]
                path,digest=write_receipt(self.root,core)
                with self.assertRaises(runner.Failure): split.read_core(path,digest,self.inst,runner)

    def test_different_firmware_owner_run_traffic_tls_or_expiry_is_rejected(self):
        for case in ("wrong-app","wrong-elf","same-run","bad-hash","other-core","future-core","scope","no-traffic",
                     "no-expiry","same-node","map-mismatch","no-tls","unclean","spurious-display","no-park"):
            with self.subTest(case=case):
                node=copy.deepcopy(self.node)
                out=node["native_node_revocation"]
                if case=="wrong-app": node["app_sha256"]="0"*64
                if case=="wrong-elf": node["elf_sha256"]="0"*64
                if case=="bad-hash": out["core_sha256"]="0"*64
                if case=="same-run": node["run"]=self.inst["run"]
                if case=="other-core": out["core_run"]="d"*24
                if case=="future-core": out["completed_unix_ns"]=99
                if case=="scope": out["primary_node"]="f"*16
                if case=="no-traffic": out["revocation_test"]["tunnel_bytes"]["direct_rx"]=0
                if case=="no-expiry": next(e for e in node["events"] if e["step"]=="revoke-result")["value"]="expiry-unverified"
                if case=="same-node": out["revocation_test"]["node"]=PRIMARY
                if case=="map-mismatch": next(s for s in node["resources"] if s["native_cycle"]==1)["node_fingerprint"]=PRIMARY
                if case=="no-tls": node["events"]=[e for e in node["events"] if e["step"]!="native-tls"]
                if case=="unclean": node["cleanup"]="FAIL"
                if case=="spurious-display": out["authorization"]="scoped-key"
                if case=="no-park": node["events"]=[e for e in node["events"] if e["step"]!="reset-ready"]
                path,sha=write_receipt(self.root,node)
                with self.assertRaises(runner.Failure): split.paired(self.cp,path,sha,self.inst,runner)

    def test_core_runs_full_native_and_suppresses_all_approvals(self):
        sample=self.root/"profile"
        sample.write_text(json.dumps(dict(https_origin="https://catalog.test",peer_ipv4="100.64.1.1",opds_path="/opds/x")))
        sample.chmod(0o600)
        args=SimpleNamespace(native_profile=sample,nas_lan_address="192.168.2.1",travel_station=None,
                native_auth_key_file=None,native_revocation_key_file=None,private_login_display=False,defer_node_revocation=True)
        link=FixtureLink()
        native.qualify_preflight(link,"a"*64,args,runner)
        native.qualify(link,"a"*64,args,runner)
        self.assertEqual(link.report["native"],split.PENDING)
        q=link.report["native_qualification"]
        self.assertEqual(len(q["cycles"]),10)
        self.assertEqual(q["gates"]["sleep"],"PASS")
        self.assertEqual(q["gates"]["offline_resume"],"PASS")
        self.assertEqual(q["gates"]["node_revocation"],"DEFERRED")
        self.assertEqual(q["outstanding_gates"],["node_revocation"])
        self.assertFalse(link.private_login_display)

    def test_scoped_protocol_conditions_approval_on_the_same_primary(self):
        profile=self.root/"profile.json"
        profile.write_text(json.dumps(dict(https_origin="https://catalog.test",peer_ipv4="100.64.1.1",opds_path="/opds/x")))
        profile.chmod(0o600)
        args=SimpleNamespace(native_node_revocation=self.cp,native_core_sha256=self.cs,native_profile=profile,
            nas_lan_address="192.168.2.1",travel_station=None,native_revocation_key_file=None,private_login_display=True)
        original=self.node
        class Model:
            def __init__(self,primary):
                self.primary=primary
                self.report=copy.deepcopy(original)
                self.run=original["run"]
                self.overall=0
                self.commands=[]
            def boot(self,stage,elf): self.stage=stage
            def ready(self): pass
            def send(self,command): self.commands.append(command)
            def wait(self,step,**kwargs):
                values={"native-params":"-","node-primary":self.primary,"node-primary-off":"radio-and-tunnel-off",
                        "node-disposable-underlay":"err-rte","revoke-result":"same-keys-rejected",
                        "node-complete":"radio-and-tunnel-off"}
                if step=="revoke-result":
                    for key,value in (("node",DISPOSABLE),("before","1,0,0,0"),("after","24,100,0,0")):
                        native.observe_revocation(self.report["native_node_revocation"],"revoke-"+key,value,runner.require)
                return values[step]
        good=Model(PRIMARY)
        split.qualify_node(good,self.core["elf_sha256"],args,runner)
        self.assertEqual(good.stage,"nativenode")
        self.assertEqual(good.commands[-1],"NODE "+good.run+" "+PRIMARY)
        self.assertFalse(good.node_authorized)
        self.assertEqual(good.report["native_node_revocation"]["status"],"PASS")
        wrong=Model(DISPOSABLE)
        with self.assertRaises(runner.Failure): split.qualify_node(wrong,self.core["elf_sha256"],args,runner)
        self.assertFalse(any(c.startswith("NODE ") for c in wrong.commands))
        args.native_core_sha256="0"*64
        no_usb=Model(PRIMARY)
        with self.assertRaises(runner.Failure): split.qualify_node(no_usb,self.core["elf_sha256"],args,runner)
        self.assertFalse(no_usb.commands)

if __name__=="__main__": unittest.main()
