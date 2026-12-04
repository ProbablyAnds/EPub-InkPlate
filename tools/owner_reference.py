"""Compare the owner context on the required device boots with the accepted pre-flash observation."""
import json
import re


class OwnerReference:
    def __init__(self, path, require):
        baseline = json.loads(path.read_text())
        observations = {event["value"] for event in baseline.get("events", [])
                        if event.get("boot") == "owner" and event.get("step") == "owner-context" and
                        event.get("status") == "PASS"}
        require(baseline.get("status") == "PASS" and baseline.get("flash_verified") is True and
                baseline.get("owner_restored") is True and re.fullmatch("[0-9a-f]{24}", baseline.get("run", "")) and
                len(observations) == 1 and re.fullmatch("[0-9a-f]{8}", next(iter(observations))),
                "owner-reference", "no verified, repeatable owner context in the pre-flash report")
        self.fingerprint = observations.pop()
        self.nonce = baseline["run"]
        self.current = None
        self.result = {"status": "INCOMPLETE", "reference_build": baseline["build"], "reference_run": self.nonce,
                       "expected_context": self.fingerprint, "boots": []}

    def begin(self, stage, fixture_nonce):
        self.current = None
        if stage in ("owner", "demo", "nativeapply"):
            self.current = {"boot": stage}
            self.result["boots"].append(self.current)
            return self.nonce
        return fixture_nonce

    def compare(self, value, require):
        if self.current is None:
            return
        matches = value == self.fingerprint
        self.current["context_matches"] = matches
        if re.fullmatch("[0-9a-f]{8}", value):
            self.current["observed_context"] = value
        if not matches:
            self.result["status"] = "FAIL"
        require(matches, "owner-reference", "pre-flash reading context differs")

    def dispatcher(self, observed, require):
        if self.current is None:
            return
        require(self.current.get("context_matches") and self.current["boot"] == observed["boot"],
                "owner-reference", "dispatcher lacks a matching context on this boot")
        self.current.update(dispatcher=observed["controller"], boot_ms=observed["boot_ms"])

    def finish(self, link, require):
        boots = self.result["boots"]
        require(link.report.get("owner_restored") is True and boots and self.current is boots[-1] and
                boots[0]["boot"] == "owner" and self.current["boot"] == link.stage and
                link.stage in ("owner", "demo") and
                all(boot.get("context_matches") and boot.get("dispatcher") in ("library", "book") for boot in boots),
                "owner-reference", "matching pre-flash context and live final owner dispatcher are required")
        if link.report.get("owner_activation") == "PASS":
            require([boot["boot"] for boot in boots[-2:]] == ["nativeapply", "owner"],
                    "owner-reference", "missing owner-context and dispatcher after activation")
        self.result["status"] = "PASS"
