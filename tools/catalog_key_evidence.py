"""Bind disposable Kavita credentials to five independent physical reader receipts."""
import argparse
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import stat

from revocation_continuation import owner_binding

ROLES = ("register", "disposable_before", "rotate", "disposable_after", "primary_after")
UNAUTHORIZED = "native.ui_verify.auth.h401.e0.t0.f0.s0"
# Public SHA-256 of each archived app and its embedded, independently hashed ELF.
HANDOFF_IMAGE = (
    "e25c73314c85f807f7c9c3752f3cd3ce44b2029a39ebb56a9bcd87fd8bcc1aa8",
    "ede99cf14f4c06e09555c63b7a2937da5b3a26674d924cf9cb6433c739ad5ed6",
)
ORIGINAL_BENCH = (
    "fb49965f0c0fb2598c5c064d0f29eb86c9bbbf2c7b75a29370a85f26dfaae015",
    "481b0239ae9f7278d5d8a4a73606acdcc48e0d5b2e2f825f0dbdd40eae832f08",
)
ROTATION_BENCH = (
    "90a0dc77dfefb35d8066e49b5a39488f99548bbffd82ab0977103793ab2effb1",
    "9b99bffe2f4d2eb8051c25365bb2bcdcbbbf65ff24cb2029e0c13d67c1010587",
)


def credential_binding(binding_file, origin, peer, url):
    flags = os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK
    with os.fdopen(os.open(binding_file, flags), "rb") as stream:
        info = os.fstat(stream.fileno())
        if not (stat.S_ISREG(info.st_mode) and info.st_uid == os.getuid() and
                stat.S_IMODE(info.st_mode) == 0o600 and info.st_size == 32):
            raise ValueError("Expected a private, owner-only 32-byte catalog binding key")
        key = stream.read(33)
    if len(key) != 32:
        raise ValueError("Invalid private catalog binding key")
    parts = [b"RibbitReader catalog credential v1", *(x.encode("ascii") for x in (origin,peer,url))]
    if any(b"\0" in x for x in parts):
        raise ValueError("Invalid catalog credential fields")
    return hmac.digest(key, b"\0".join(parts), "sha256").hex()


def check(value, require):
    require(value,"catalog-key-evidence","physical catalog credential receipts or reader/owner binding differ")


def hashed(path, digest, require):
    data = path.read_bytes()
    check(re.fullmatch("[0-9a-f]{64}", digest) and hashlib.sha256(data).hexdigest() == digest, require)
    return json.loads(data)


def scoped_events(report, stage):
    return [e for e in report["events"] if e.get("boot") == stage]


def point(events, name, status, require, value=None):
    matches = [(i, e["value"]) for i, e in enumerate(events) if e["step"] == name and e["status"] == status
               and (value is None or e["value"] == value)]
    check(len(matches) == 1, require)
    return matches[0]


def reader(report, stage, require):
    check(report.get("status") == "PASS" and report.get("flash_verified") is True and
          report.get("owner_restored") is True and report.get("cleanup") == "PASS" and
          report["owner_reference"].get("status") == "PASS" and
          len([b for b in report["owner_reference"]["boots"] if b["boot"] == "owner"]) >= 2 and
          all(re.fullmatch("[0-9a-f]{64}",report[k]) for k in ("app_sha256","elf_sha256")) and
          not report.get("private_approval_displays"), require)
    binding = owner_binding(report, require, complete=False)
    ordered=report["events"]
    owners=[i for i,e in enumerate(ordered) if e["boot"]=="owner" and e["step"]=="owner-context" and e["status"]=="PASS"]
    probe=[i for i,e in enumerate(ordered) if e["boot"]==stage and e["step"]=="identity" and
           e["status"]=="PASS" and e["value"]==report["elf_sha256"]]
    clean=[i for i,e in enumerate(ordered) if e["boot"]=="cleanup" and e["step"]=="cleanup" and e["status"]=="PASS"]
    check(len(probe)==len(clean)==1 and owners[0] < probe[0] < clean[0] < owners[-1], require)
    return binding


def mapped_tls(report, require, *, stage="nativeauto"):
    events = scoped_events(report,stage)
    _, node=point(events,"native-map-node","OBSERVED",require)
    check(re.fullmatch("(?!0{16}$)[0-9a-f]{16}",node),require)
    points = [(i,e) for i,e in enumerate(events) if e["step"] in ("native-map","native-tls-start","native-tls") and e["status"]=="METRIC"]
    check([e["step"] for _,e in points[:3]] == ["native-map","native-tls-start","native-tls"],require)
    times=[]
    for _,e in points[:3]:
        numbers=e["value"].split(",")
        check(len(numbers)==8 and all(n.isdecimal() and len(n)<=12 for n in numbers),require)
        ms=int(numbers[-1]);times.append(ms)
        matches=[s for s in report["resources"] if s.get("boot")==stage and s.get("sample")==e["step"] and
                 s.get("native_cycle")==1 and s.get("boot_ms")==ms]
        check(len(matches)==1 and (e["step"]!="native-map" or matches[0].get("node_fingerprint")==node),require)
    check(0<times[0]<times[1]<times[2],require)
    return events, node, points[2][0]


def positive(report, require, *, stage="nativeauto"):
    from native_qualification import acquisition_route, counters, FIXTURE, KNOWN_SHA256
    events,node,tls=mapped_tls(report,require,stage=stage)
    result=report["native_route_probe"]
    check(result.get("requested")=="automatic" and result.get("status")=="PASS" and result.get("node")==node and
          len(result["cycles"])==1 and result["download_verification"].get("card_sha256")==KNOWN_SHA256,require)
    selected=point(events,"native-underlay","PASS",require,"err-rte")[0]
    mapped=point(events,"native-node","PASS",require,node)[0]
    start,before=point(events,"native-before","PASS",require)
    end,after=point(events,"native-after","PASS",require)
    off=point(events,"native-off","PASS",require,"radio-and-tunnel-off")[0]
    card=point(events,"native-card","PASS",require,KNOWN_SHA256)[0]
    done=point(events,"native-probe-complete","PASS",require)[0]
    check(tls<selected<mapped<start<end<off<card<done,require)
    route,delta=acquisition_route(counters(before,require), counters(after,require), 1,FIXTURE.stat().st_size,require)
    item=result["cycles"][0]
    check(item.get("cycle")==1 and item.get("relay_forced") is False and item.get("route")==route and
          item.get("tunnel_bytes")==delta and item.get("radio_off") is True and item.get("card_sha256")==KNOWN_SHA256,require)
    return node


def rejected(report, require, *, require_inventory):
    events,node,tls=mapped_tls(report,require)
    failure,_=point(events,"native-operation","FAIL",require,UNAUTHORIZED)
    following=[(e["step"],e["status"],e["value"]) for e in events[failure+1:]]
    park=[("reset-ready","READY","-")]
    check(tls < failure and [i for i,e in enumerate(events) if e["status"]=="FAIL"]==[failure] and
          (following==park or (not require_inventory and not following)) and
          not any(e["step"] in ("native-before","native-after","native-card",
          "native-body","native-index","native-validate","native-tls-rejected") for e in events),require)
    start=scoped_events(report,"start")
    original_count=point(start,"fixture-count","PASS",require,"2")[0]
    if require_inventory:
        storage=scoped_events(report,"storage")
        verified_storage=[storage[point(storage,name,"PASS",require,value)[0]] for name,value in (
            ("identity",report["elf_sha256"]),("storage-ui","-"),("display-mode-cycles","1,4"),("display-ui","-"))]
        clean=scoped_events(report,"cleanup")
        cleaned=clean[point(clean,"cleanup","PASS",require,"-")[0]]
        ordering=[report["events"].index(e) for e in
                  (start[original_count],events[tls],events[failure],events[failure+1],*verified_storage,cleaned)]
        check(all(a<b for a,b in zip(ordering,ordering[1:])),require)
        result=report["native_route_probe"]
        check(result.get("status")=="PASS" and result.get("requested")=="revoked" and result.get("cycles")==[] and
              result.get("node")==node and result.get("storage_after_rejection")=="two-original-books-radio-off",require)
    return node


def bench_http(report, operation, stage, require, *, measure_ttl=False):
    events=scoped_events(report,stage)
    steps=[("bench-"+operation,"READY","-")]
    if operation=="register":
        steps.extend([("bench-create-http","OBSERVED","200"),("bench-old-before","OBSERVED","200"),
                      ("bench-private","READY","-")])
    else:
        if measure_ttl:
            steps.append(("bench-stored-ttl","OBSERVED",None))
        steps.extend([("bench-old-before","OBSERVED","200"),("bench-rotate-http","OBSERVED","200")])
        if measure_ttl:
            steps.append(("bench-rotated-ttl","OBSERVED",None))
        steps.extend([("bench-old-after","OBSERVED","401"),("bench-primary-after","OBSERVED","200"),
                      ("bench-delete-http","OBSERVED",None)])
    steps.append(("bench-"+operation,"PASS","-"))
    transcript=[(i,e) for i,e in enumerate(events) if e["step"].startswith("bench-")]
    check(len(transcript)==len(steps),require)
    ttl={}
    for (_,event),(name,status,value) in zip(transcript,steps,strict=True):
        observed=event["value"]
        check((event["step"],event["status"])==(name,status) and (value is None or observed==value),require)
        if name=="bench-delete-http":
            check(observed in ("200","204"),require)
        elif name in ("bench-stored-ttl","bench-rotated-ttl"):
            check(isinstance(observed,str) and re.fullmatch("[1-9][0-9]{3,4}",observed),require)
            seconds=int(observed)
            key="stored_ttl_s" if name=="bench-stored-ttl" else "rotated_ttl_s"
            check((7080<=seconds<=7320 or 14280<=seconds<=14520) and
                  type(report["bench_key"].get(key)) is int and report["bench_key"][key]==seconds,require)
            ttl[key]=seconds
    check(point(events,"native-underlay","PASS",require,"err-rte")[0] < transcript[0][0] and
          transcript[-1][0] < point(events,"native-node","PASS",require)[0],require)
    if measure_ttl:
        check(abs(ttl["stored_ttl_s"]-ttl["rotated_ttl_s"])<=120,require)
    return ttl


def catalog_proof(path, expected, current, primary_binding, require):
    try:
        manifest=hashed(path,expected,require)
        check(manifest.get("schema")=="ribbit-kavita-physical-v1" and set(manifest["receipts"])==set(ROLES),require)
        records={}
        for role in ROLES:
            entry=manifest["receipts"][role]
            run=entry["run"]
            check(re.fullmatch("[0-9a-f]{24}",run) and set(entry)=={"run","sha256"},require)
            source=hashed(path.parent/(run+".json"),entry["sha256"],require)
            check(source["run"]==run and current["run"]!=run,require)
            records[role]=source
        check(len({r["run"] for r in records.values()})==5,require)
        owner=owner_binding(current,require,complete=False)
        stages={"register":"nativekreg","rotate":"nativekrot"}
        check(current.get("flash_verified") is True and all(reader(r,stages.get(role,"nativeauto"),require)==owner
                                                            for role,r in records.items()),require)
        start,rotate=(records[role] for role in ("register","rotate"))
        def image(report):
            return report["app_sha256"],report["elf_sha256"]
        check(image(current)==HANDOFF_IMAGE and all(image(records[role])==HANDOFF_IMAGE
              for role in ("disposable_before","disposable_after","primary_after")),require)
        images=image(start),image(rotate)
        check(images in ((ORIGINAL_BENCH,ORIGINAL_BENCH),(ORIGINAL_BENCH,ROTATION_BENCH),
                         (ROTATION_BENCH,ROTATION_BENCH)),require)
        states=[start["bench_key"],rotate["bench_key"]]
        nodes=[positive(start,require,stage="nativekreg"),positive(rotate,require,stage="nativekrot"),positive(records["disposable_before"],require),
               rejected(records["disposable_after"],require,require_inventory=True),positive(records["primary_after"],require)]
        check(len(set(nodes))==1,require)
        rotation_ttl={}
        for state,operation in zip(states,("register","rotate"),strict=True):
            ttl=bench_http(records[operation],operation,stages[operation],require,
                           measure_ttl=operation=="rotate" and images[1]==ROTATION_BENCH)
            if ttl:
                rotation_ttl=ttl
            check(state.get("status")=="PASS" and state.get("operation")==operation and
                  state.get("registered_node")==nodes[0] and state.get("old_before")==200,require)
        check(states[0].get("record_nonce")==start["run"]==states[1].get("record_nonce") and
              states[1].get("old_after")==401 and states[1].get("primary_after")==200 and
              states[1].get("rotated") is True and states[1].get("deleted") is True,require)
        disposable=states[0].get("credential_binding","")
        check(re.fullmatch("[0-9a-f]{64}",disposable) and re.fullmatch("[0-9a-f]{64}",primary_binding) and
              disposable!=primary_binding and states[1].get("credential_binding")==disposable and
              all(s.get("primary_binding")==primary_binding for s in states),require)
        c8=[records[role]["native_route_probe"]["catalog_credential"] for role in ("disposable_before","disposable_after","primary_after")]
        check([x["binding"] for x in c8]==[disposable,disposable,primary_binding] and
              [x["outcome"] for x in c8]==["fresh-epub","http-401-verified","fresh-epub"],require)
        times=[s["observed_unix_ns"] for s in (states[0],c8[0],states[1],c8[1],c8[2])]
        check(all(type(t) is int and 0<t<2**63 for t in times) and all(a<b for a,b in zip(times,times[1:])),require)
        proof={"manifest_sha256":expected,"receipts":manifest["receipts"],"primary_node":nodes[0],
               "primary_binding":primary_binding,"credential_binding":disposable,"record_nonce":start["run"],
               "outcome":"disposable-acquired-then-401-primary-acquired"}
        if rotation_ttl:
            proof["bench_images"]={operation:{"app_sha256":app,"elf_sha256":elf}
                                   for operation,(app,elf) in zip(("register","rotate"),images,strict=True)}
            proof["rotation_ttl"]=rotation_ttl
        return proof
    except (OSError, ValueError, TypeError, KeyError, IndexError, AttributeError):
        check(False,require)


def manifest(bundle, paths):
    entries={}
    reports={}
    for role,path in zip(ROLES,paths,strict=True):
        data=path.read_bytes()
        report=json.loads(data)
        run=report["run"]
        if (not re.fullmatch("[0-9a-f]{24}",run) or report.get("status")!="PASS" or
                report.get("flash_verified") is not True or report.get("owner_restored") is not True or
                report.get("cleanup")!="PASS" or not isinstance(report.get("events"),list) or
                not isinstance(report.get("native_route_probe"),dict) or
                (role in ("register","rotate") and not isinstance(report.get("bench_key"),dict)) or
                any(token in data for token in (b"https://", b"RRPRIVATE ", b"tskey-auth-"))):
            raise ValueError("expected a completed, sanitized public device report")
        entries[role]={"run":run,"sha256":hashlib.sha256(data).hexdigest()}
        reports[run]=data
    if len(reports) != len(ROLES):
        raise ValueError("five distinct runs are required")
    for run,data in reports.items():
        dest=bundle/(run+".json")
        if dest.exists() and dest.read_bytes()!=data:
            raise ValueError("different report bytes for this run")
    bundle.mkdir(mode=0o700,parents=True,exist_ok=True)
    for run,data in reports.items():
        dest=bundle/(run+".json")
        if dest.exists():
            if dest.read_bytes()!=data:
                raise ValueError("different report bytes for this run")
        else:
            with dest.open("xb") as out:
                out.write(data)
    data=(json.dumps({"schema":"ribbit-kavita-physical-v1","receipts":entries},sort_keys=True,indent=2)+"\n").encode()
    sha=hashlib.sha256(data).hexdigest()
    dest=bundle/("kavita-"+sha+".json")
    if dest.exists():
        if dest.read_bytes()!=data:
            raise ValueError("manifest already exists with different bytes")
    else:
        with dest.open("xb") as out:
            out.write(data)
    return dest,sha


def archived_manifest_path(native_report_path, receipt, require):
    sha = receipt.get("manifest_sha256","") if isinstance(receipt,dict) else ""
    check(isinstance(sha,str) and re.fullmatch("[0-9a-f]{64}",sha),require)
    return native_report_path.with_name("kavita-"+sha+".json")


def verify_saved(live, path, expected, require):
    native=live["native_qualification"]
    _,on_reader=point(scoped_events(live,"native"),"native-key-revocation","OBSERVED",require)
    check(on_reader==native.get("embedded_catalog_revocation",on_reader),require)
    if on_reader=="revoked-original-works":
        check("catalog_key_evidence" not in native,require)
        return
    saved=native.get("catalog_key_evidence",{})
    sha=saved.get("manifest_sha256","")
    check(on_reader=="unverified" and path is not None and re.fullmatch("[0-9a-f]{64}",sha) and
          (expected is None or expected==sha),require)
    observed=catalog_proof(path,sha,live,native.get("catalog_credential_binding",""),require)
    check(observed==saved and observed["primary_node"]==native.get("node"),require)


if __name__=="__main__":
    p=argparse.ArgumentParser(description="Bundle five completed public catalog-key receipts in chronological order")
    p.add_argument("--out-dir",type=Path,required=True)
    for role in ROLES:
        p.add_argument("--"+role.replace("_","-"),type=Path,required=True)
    a=p.parse_args()
    try:
        dest,sha=manifest(a.out_dir,[getattr(a,r) for r in ROLES])
    except (OSError,ValueError,KeyError,TypeError):
        p.error("could not bundle the five public device reports")
    print(dest,sha)
