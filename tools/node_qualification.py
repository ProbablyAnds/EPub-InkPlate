"""Join one complete reader-native core with a later independent on-reader node self-expiry."""
import hashlib
import json
from pathlib import Path
import re
import time

from native_qualification import (CATALOG_HTTP, FIXTURE, KNOWN_SHA256, REQUIRED_GATES, acquisition_route,
                                  catalog_http, counters, inputs, read_auth_key)
from revocation_continuation import one, owner_binding, revocation, wrong_certificate

PENDING = "PENDING REVOCATION"
STAGE = "nativenode"


def check(value, require):
    require(value,"native-node-receipt","standalone node or native core physical evidence differs")


def verified_file(path, digest, require):
    raw=Path(path).read_bytes()
    check(isinstance(digest,str) and re.fullmatch("[0-9a-f]{64}",digest) and
          hashlib.sha256(raw).hexdigest()==digest,require)
    report=json.loads(raw)
    run=report.get("run","")
    check(re.fullmatch("[0-9a-f]{24}",run) and Path(path).name==run+".json",require)
    return report


def same_reader(report, installed, require):
    check(report.get("native_owner_reference") == installed.get("native_owner_reference"), require)
    check(report.get("operation")=="verify-installed" and report.get("status")=="PASS" and
          report.get("flash_verified") is True and installed.get("flash_verified") is True and
          report.get("owner_restored") is True and report.get("cleanup")=="PASS" and
          re.fullmatch("[0-9a-f]{24}",installed.get("run","")) and report["run"]!=installed["run"] and
          all(re.fullmatch("[0-9a-f]{64}",report[key]) and report[key]==installed[key]
              for key in ("app_sha256","elf_sha256")) and report["build"]==installed["build"] and
          report["owner_reference"].get("status")=="PASS" and
          owner_binding(report,require,complete=False)==owner_binding(installed,require,complete=False),require)


def check_core_cycles(core,require):
    result=core["native_qualification"]
    primary=result["node"]
    events=[e for e in core["events"] if e["boot"]=="native"]
    starts=[i for i,e in enumerate(events) if e["step"]=="native-cycle"]
    cycles=result["cycles"]
    check(len(starts)==len(cycles)==10,require)
    for i,(start,end,cycle) in enumerate(zip(starts,starts[1:]+[len(events)],cycles,strict=True),1):
        block=events[start:end]
        names=(("native-cycle",str(i)),("native-underlay","err-rte"),("native-node",primary),
               ("native-before",None),("native-after",None),("native-worker",None),
               ("native-off","radio-and-tunnel-off"),("native-card",KNOWN_SHA256))
        points=[one(block,name,"PASS",require,value) for name,value in names]
        check(all(a[0]<b[0] for a,b in zip(points,points[1:])) and points[5][1].isdecimal() and
              int(points[5][1])==cycle["worker_stack_low_water_bytes"]>0,require)
        route,delta=acquisition_route(counters(points[3][1],require),counters(points[4][1],require),
                                      i,FIXTURE.stat().st_size,require)
        check(cycle["route"]==route and cycle["tunnel_bytes"]==delta,require)
        samples=[s for s in core["resources"] if s.get("boot")=="native" and s.get("native_cycle")==i]
        needed={"native-station","native-map","native-tls","native-body","native-validate","native-index","native-stopped"}
        check(needed<={s["sample"] for s in samples} and all(s.get("node_fingerprint")==primary
              for s in samples if s["sample"]=="native-map") and
              all(all(type(s.get(k)) is int and s[k]>0 for k in
                      ("internal_low_water","internal_largest","psram_low_water","stack_low_water")) for s in samples),require)
        if i==1:
            key=one(block,"native-key-revocation","OBSERVED",require,"revoked-original-works")[0]
            req=[one(block,name,"OBSERVED",require)[0] for name in CATALOG_HTTP]
            check(points[1][0]<req[0] and req[-1]<key<points[2][0] and
                  one(block,"native-duplicate","PASS",require,KNOWN_SHA256)[0]>points[-1][0],require)
    from native_activation import check_acquisitions
    check_acquisitions(core,require)


def core_contents(core,installed,runner):
    req=runner.require
    same_reader(core,installed,req)
    owner_binding(core,req,complete=True)
    result=core["native_qualification"]
    expected={k:"PASS" for k in REQUIRED_GATES}
    expected["node_revocation"]="DEFERRED"
    check(core.get("native")==PENDING and not core.get("private_approval_displays") and result.get("gates")==expected and
          result.get("outstanding_gates")==["node_revocation"] and result.get("revocation_test")=={"outcome":"deferred"} and
          not ({"revocation_continuation","catalog_key_evidence"} & result.keys()) and
          type(result.get("core_completed_unix_ns")) is int and 0<result["core_completed_unix_ns"]<2**63 and
          result.get("embedded_catalog_revocation")=="revoked-original-works" and
          result.get("catalog_http")==catalog_http(core["events"],req),req)
    primary,post=wrong_certificate(core,req)
    check(primary==result.get("node") and one(post,"revoke-result","OBSERVED",req,"deferred")[0]==0 and
          not any(e["step"] in ("revoke-node","revoke-before","revoke-after") for e in post) and
          [e["value"] for e in post if e["step"]=="native-fault" and e["status"]=="PASS"]==["cancel","interruption"],req)
    challenges=[e["value"] for e in core["events"] if e["boot"]=="nativeprep" and
                e["step"]=="preflight-result" and e["status"]=="PASS"]
    check(challenges==["real-challenge-cancel-radio-off","reader-ttl-expired-radio-off"] and
          core["native_preflight"].get("status")=="PASS" and core["native_preflight"].get("scenarios")==challenges,req)
    check_core_cycles(core,req)
    if core.get("native_owner_reference"):
        from native_owner_reference import verify_bindings
        from online_measurements import verify_suite
        verify_bindings(core, ("native", "nativesleep"), req)
        verify_suite(core, "native", req, archived=True)
    order=[]
    for stage,name,value in (("native","download-save",None),("nativeres","identity",core["elf_sha256"]),
            ("nativeres","download-resume-sha256",KNOWN_SHA256),("nativeres","native-shelf-reopen","same-passage-radio-off"),
            ("nativeres","download-resume",None),("nativesleep","identity",core["elf_sha256"]),
            ("nativesleep","native-sleep-live",primary),("nativesleep","native-sleep-quiet","radio-and-tunnel-off"),
            ("nativewake","identity",core["elf_sha256"]),("nativewake","native-sleep-wake","timer-radio-off"),
            ("cleanup","cleanup","-")):
        matches=[i for i,e in enumerate(core["events"]) if e["boot"]==stage and e["step"]==name and
                 e["status"]==("OBSERVED" if name=="download-resume-sha256" else "PASS") and
                 (value is None or e["value"]==value)]
        check(len(matches)==1,req)
        order.append(matches[0])
    check(all(a<b for a,b in zip(order,order[1:])),req)
    return primary


def read_core(path,digest,installed,runner):
    try:
        core=verified_file(path,digest,runner.require)
        core_contents(core,installed,runner)
        return core
    except (OSError,TypeError,KeyError,ValueError,IndexError,AttributeError):
        check(False,runner.require)


def qualify_node(link,elf,args,runner):
    req=runner.require
    core=read_core(args.native_node_revocation,args.native_core_sha256,link.report,runner)
    primary=core["native_qualification"]["node"]
    out={"status":"IN PROGRESS","core_run":core["run"],"core_sha256":args.native_core_sha256,
         "primary_node":primary,"authorization":"private-display" if args.private_login_display else "scoped-key"}
    link.report["native_node_revocation"]=out
    profile,nas,station=inputs(args,runner)
    key=read_auth_key(args.native_revocation_key_file)
    link.private_login_display=args.private_login_display
    check(bool(args.private_login_display)==(key=="-"),req)
    link.native_cycle=0
    link.overall+=650
    link.boot(STAGE,elf)
    link.ready()
    link.wait("native-params",status="READY")
    from native_owner_reference import send_binding
    send_binding(link)
    for field in (str(int(time.time())),profile.url,profile.peer,str(nas),station.get("ssid","").encode().hex() or "-",
                  station.get("password","").encode().hex() or "-","-",key,"1" if args.private_login_display else "0"):
        link.send(field)
    del profile,station,key
    check(link.wait("node-primary",timeout=240)==primary and link.wait("node-primary-off")=="radio-and-tunnel-off",req)
    link.native_cycle=1
    link.node_authorized=True
    try:
        link.send("NODE "+link.run+" "+primary)
        check(link.wait("node-disposable-underlay")=="err-rte",req)
        outcome=link.wait("revoke-result",status="OBSERVED",timeout=600)
    finally:
        link.node_authorized=False
    data=out.setdefault("revocation_test",{})
    data["outcome"]=outcome
    check(outcome=="same-keys-rejected" and {"node","before","after"}<=data.keys(),req)
    _,data["tunnel_bytes"]=acquisition_route(data["before"],data["after"],0,1,req)
    check(link.wait("node-complete")=="radio-and-tunnel-off",req)
    evidence(node_report=link.report,core=core,require=req,finished=False)
    out.update(status="PASS",completed_unix_ns=time.time_ns())


def evidence(*,node_report,core,require,finished):
    if finished:
        from native_owner_reference import verify_bindings
        verify_bindings(node_report, ("nativenode",), require)
    out=node_report["native_node_revocation"]
    primary=core["native_qualification"]["node"]
    events=[e for e in node_report["events"] if e["boot"]==STAGE]
    ordered=[one(events,name,status,require,value)[0] for name,status,value in
             (("identity","PASS",core["elf_sha256"]),("node-primary","PASS",primary),
              ("node-primary-off","PASS","radio-and-tunnel-off"),("node-disposable-underlay","PASS","err-rte"),
              ("revoke-result","OBSERVED","same-keys-rejected"),("node-complete","PASS","radio-and-tunnel-off"))]
    check(all(a<b for a,b in zip(ordered,ordered[1:])) and out["primary_node"]==primary,require)
    proof=revocation(events[ordered[3]+1:ordered[-1]],out["revocation_test"],primary,require)
    for phase,chunk,node in ((0,events[:ordered[1]],primary),(1,events[ordered[3]+1:ordered[4]],proof["node"])):
        maps=[i for i,e in enumerate(chunk) if e["step"]=="native-map" and e["status"]=="METRIC"]
        nodes=[i for i,e in enumerate(chunk) if e["step"]=="native-map-node" and e["status"]=="OBSERVED"]
        starts=[i for i,e in enumerate(chunk) if e["step"]=="native-tls-start" and e["status"]=="METRIC"]
        verified=[i for i,e in enumerate(chunk) if e["step"]=="native-tls" and e["status"]=="METRIC"]
        check(len(maps)==len(nodes)==1 and starts and verified and maps[0]<nodes[0]<starts[0]<verified[0] and
              chunk[nodes[0]]["value"]==node,require)
        for idx in (maps[0],starts[0],verified[0]):
            e=chunk[idx]
            values=e["value"].split(",")
            check(len(values)==8 and all(v.isdecimal() and len(v)<=12 for v in values),require)
            matches=[s for s in node_report["resources"] if s.get("boot")==STAGE and s.get("native_cycle")==phase and
                     s["sample"]==e["step"] and s["boot_ms"]==int(values[-1])]
            check(len(matches)==1 and (idx!=maps[0] or matches[0].get("node_fingerprint")==node),require)
    if finished:
        check(out["status"]=="PASS" and type(out.get("completed_unix_ns")) is int and
              core["native_qualification"]["core_completed_unix_ns"]<out["completed_unix_ns"]<2**63,require)
        all_events=node_report["events"]
        owner=[i for i,e in enumerate(all_events) if e["boot"]=="owner" and e["step"]=="owner-context" and e["status"]=="PASS"]
        cleanup=[i for i,e in enumerate(all_events) if e["boot"]=="cleanup" and e["step"]=="cleanup" and e["status"]=="PASS"]
        displays=node_report.get("private_approval_displays",[])
        check(len(owner)>=2 and len(cleanup)==1 and owner[0]<all_events.index(events[ordered[0]]) and
              isinstance(displays,list) and len(displays)<=1 and all(d in ("desktop and reader","reader") for d in displays) and
              out.get("authorization") in ("scoped-key","private-display") and
              (out["authorization"]=="private-display" or not displays),require)
        park=one(events,"reset-ready","READY",require,"-")[0]
        check(park==ordered[-1]+1 and all_events.index(events[park])<cleanup[0]<owner[-1],require)
    return proof


def paired(core_path,node_path,node_sha,installed,runner):
    req=runner.require
    try:
        node=verified_file(node_path,node_sha,req)
        same_reader(node,installed,req)
        stored=node["native_node_revocation"]
        core=read_core(core_path,stored["core_sha256"],installed,runner)
        check(core["run"]==stored["core_run"] and node["run"]!=core["run"] and
              owner_binding(node,req,complete=False)==owner_binding(core,req,complete=True),req)
        proof=evidence(node_report=node,core=core,require=req,finished=True)
        return {"core_run":core["run"],"core_sha256":stored["core_sha256"],"node_run":node["run"],
                "node_report_sha256":node_sha,"primary_node":stored["primary_node"],"expired_node":proof["node"],
                "tunnel_bytes":proof["tunnel_bytes"],"outcome":proof["outcome"]}
    except (OSError,StopIteration,TypeError,KeyError,ValueError,IndexError,AttributeError):
        check(False,req)
