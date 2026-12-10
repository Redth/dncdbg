"""Canonical real native-agent/DAP architecture proof. No MAUI workloads or devices."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import signal
import socket
import subprocess
import sys
import time
import traceback
import uuid

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "tests/DncDbg.RemoteTests"))
from process_tools import run_owned
from test_dap import Dap
from install_runtime import LOCK, install


def require(condition, name):
    if not condition:
        raise AssertionError(name)
    print("PASS:", name, flush=True)


def wait_for(predicate, name, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.02)
    raise TimeoutError(name)


def alive(pid):
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False


def closed(port):
    with socket.socket() as connection:
        connection.settimeout(0.1)
        return connection.connect_ex(("127.0.0.1", port)) != 0


class Proof:
    def __init__(self, args):
        self.args = args
        self.output = args.output.resolve()
        if not self.output.is_relative_to((ROOT / "build").resolve()) or self.output.exists() and not args.cleanup:
            raise RuntimeError("Choose a fresh output directory below this checkout's build/.")
        self.output.mkdir(parents=True, exist_ok=args.cleanup)
        self.rid = ("osx-" if platform.system() == "Darwin" else "linux-") + (
            "arm64" if platform.machine() in ("arm64", "aarch64") else "x64")
        self.number = 0
        self.checks = []
        self.env = dict(os.environ)
        scratch = self.output / "scratch"
        scratch.mkdir(exist_ok=args.cleanup)
        self.env["TMPDIR"] = str(scratch) + "/"
        self.adapter = ROOT / "src/DncDbg.Dap/bin/Release/net10.0/dncdbg-dap.dll"
        self.fault_adapter = self.output / "fault-adapter/dncdbg-dap.dll"
        self.source = HERE / "Payload/Entry.cs"
        self.payload = HERE / "Payload/bin/Debug/net10.0"
        self.bin = self.output / "bin"
        self.bin.mkdir(exist_ok=args.cleanup)
        self.host = self.bin / "native-host"
        self.agent = self.bin / ("libdncdbg_target.dylib" if self.rid.startswith("osx") else "libdncdbg_target.so")

    def run(self, *command, timeout=240):
        self.number += 1
        print("RUN:", " ".join(str(c) for c in command), flush=True)
        return run_owned(*(str(c) for c in command), env=self.env, cwd=ROOT, timeout=timeout,
                         log=self.output / f"{self.number:03d}-{Path(str(command[0])).name}.log").stdout

    def build(self):
        if self.rid not in LOCK["archives"]:
            raise RuntimeError("Native architecture proof requires macOS arm64 or Linux x64/arm64.")
        if self.args.runtime_directory:
            self.runtime = self.args.runtime_directory.resolve()
        else:
            metadata = json.loads(self.run("dotnet", "msbuild", HERE / "Payload/Payload.csproj",
                                          "-getProperty:NetCoreRoot,NETCoreSdkVersion"))
            root = Path(metadata["Properties"]["NetCoreRoot"])
            candidate = root / "shared/Microsoft.NETCore.App" / LOCK["version"]
            self.runtime = candidate if candidate.is_dir() else install(self.rid, ROOT / "build/native-runtime")
        self.runtime_version = self.runtime.name
        self.run("dotnet", "tests/DncDbg.RemoteTests/bin/Release/net10.0/DncDbg.RemoteTests.dll",
                 "--native-host-capabilities", self.runtime)
        self.run("dotnet", "build", HERE / "Payload/Payload.csproj", "-c", "Debug", "--nologo", "-v:q")
        self.component_config = self.bin / "Payload.runtimeconfig.json"
        runtime_config = {"runtimeOptions": {"tfm": "net11.0", "rollForward": "Disable",
                          "framework": {"name": "Microsoft.NETCore.App", "version": self.runtime_version}}}
        self.component_config.write_text(json.dumps(runtime_config))
        self.deltas = self.output / "hot-reload-deltas"
        self.run("dotnet", "tests/DncDbg.RemoteTests/bin/Release/net10.0/DncDbg.RemoteTests.dll",
                 "--hot-reload-contracts", self.deltas)
        for name in ("HotReloadValue.dll", "HotReloadValue.pdb"):
            shutil.copy2(self.deltas / name, self.payload / name)
        self.local_deltas = self.args.primitive_local_deltas or self.deltas / "instance-boundary/nullable-primitive-locals"
        for name in ("HandlerValue.dll", "HandlerValue.pdb"):
            shutil.copy2(self.local_deltas / name, self.payload / name)
        native = self.payload / "runtimes" / self.rid / "native"
        native.mkdir(parents=True, exist_ok=True)
        self.run("c++", "-dynamiclib" if self.rid.startswith("osx") else "-shared", "-fPIC",
                 HERE / "Payload/closure.cpp", "-o",
                 native / ("libclosure_probe.dylib" if self.rid.startswith("osx") else "libclosure_probe.so"))
        application = self.bin / "application"
        self.run("dotnet", "publish", ROOT / "tests/RemoteBreakpointApp", "-c", "Debug",
                 "--artifacts-path", self.output / "application-compilation", "-o", application, "--nologo", "-v:q")
        (application / "RemoteBreakpointApp.runtimeconfig.json").write_text(json.dumps(runtime_config))
        metadata = json.loads(self.run("dotnet", "msbuild", HERE / "Payload/Payload.csproj",
                                      "-getProperty:NetCoreRoot", "-getItem:KnownAppHostPack"))
        pack = next(item for item in metadata["Items"]["KnownAppHostPack"] if item["TargetFramework"] == "net10.0")
        headers = Path(metadata["Properties"]["NetCoreRoot"]) / "packs" / pack["AppHostPackNamePattern"].replace(
            "**RID**", self.rid) / pack["AppHostPackVersion"] / "runtimes" / self.rid / "native"
        require((headers / "nethost.h").is_file() and (headers / "libnethost.a").is_file(),
                "public nethost/hostfxr SDK headers and static library are available")
        self.run(sys.executable, "src/DncDbg.Remote.Target/build.py", self.rid)
        shutil.copy2(ROOT / "build/native-private" / self.rid / self.agent.name, self.agent)
        shutil.copy2(ROOT / "build/native-private" / self.rid / "dncdbg-agent.json", self.bin / "dncdbg-agent.json")
        require(b"dncdbg_test_stall_owner" not in self.agent.read_bytes(), "ordinary native host agent excludes watchdog fault export")
        command = ["c++", "-std=c++17", "-O0", "-g", "-Wall", "-Wextra", "-Werror",
                   "-I", headers, "-I", ROOT / "build/native-private/deps",
                   HERE / "Host.cpp", headers / "libnethost.a", "-pthread", "-o", self.host]
        command += ["-framework", "Security", "-framework", "CoreFoundation"] if self.rid.startswith("osx") else ["-ldl"]
        self.run(*command)
        self.adapter = self.bin / "release-adapter/dncdbg-dap.dll"
        self.run("dotnet", "publish", ROOT / "src/DncDbg.Dap", "-c", "Release",
                 "-p:DncDbgTestHooks=true", "--artifacts-path", self.output / "release-compilation",
                 "-o", self.adapter.parent, "--nologo", "-v:q")
        self.run(sys.executable, "tests/DncDbg.RemoteTests/assert_artifacts.py", self.adapter.parent)
        self.run("dotnet", "publish", ROOT / "src/DncDbg.Dap", "-c", "Debug",
                 "-p:DncDbgTestHooks=true", "--artifacts-path", self.output / "compilation",
                 "-o", self.fault_adapter.parent, "--nologo", "-v:q")
        if self.args.case not in ("hot-reload", "primitive-locals"):
            self.run("dotnet", "tests/DncDbg.RemoteTests/bin/Release/net10.0/DncDbg.RemoteTests.dll", "--tunnel-contracts")
            self.checks.append("real-tcp-provider-contracts")
            self.run("dotnet", "tests/DncDbg.RemoteTests/bin/Release/net10.0/DncDbg.RemoteTests.dll")
            self.run(sys.executable, "src/DncDbg.Remote.Target/build.py", "--test-host")

    def options(self, directory, provider, gate=None, listen=0):
        tunnel = {"provider": "proxy" if provider == "localTcpProxy" else "loopback",
                  "writeChunkBytes": 3 if provider == "localTcpProxy" else 4096}
        if listen:
            tunnel["listenPort"] = listen
        if gate:
            tunnel["testGateDirectory"] = str(gate)
        return {"assetsPath": str(self.payload), "outputPath": str(directory / "targets"), "tunnel": tunnel,
                "startupTimeoutSeconds": 30, "target": {"provider": "nativeHost", "nativeHost": {
                    "hostPath": str(self.host), "agentPath": str(self.agent), "assemblyPath": str(self.payload / "Payload.dll"),
                    "runtimeDirectory": str(self.runtime), "runtimeConfigPath": str(self.component_config),
                    "entryPointType": "NativeHostPayload.Entry, Payload", "mode": "component"}}}

    def dap(self, directory, adapter):
        result = Dap(self.env | {"DNCDBG_LOG_DIR": str(directory)}, timeout=30, adapter=adapter,
                     arguments=["--log=" + str(directory / "remote-session.log")])
        (directory / "adapter-process.json").write_text(json.dumps({"pid": result.process.pid}))
        return result

    def start(self, dap, options):
        dap.request("initialize", {"adapterID": "dncdbg"})
        pending = dap.send("launch", {"remote": options})
        line = next(i + 1 for i, row in enumerate(self.source.read_text().splitlines()) if "// NATIVE_HOST_BREAKPOINT" in row)
        breakpoint = dap.request("setBreakpoints", {"source": {"path": str(self.source)}, "breakpoints": [{"line": line}]})["breakpoints"][0]
        dap.request("setExceptionBreakpoints", {"filters": []})
        dap.request("configurationDone")
        dap.response(pending)
        info = dap.request("dotnet/info")
        wait_for(lambda: (self.session(info) / "managed-ready").exists(), "managed payload never started")
        require(json.loads((self.session(info) / "payload-closure.json").read_text()) ==
                {"Native": 42, "Resource": "closure-fr", "Content": "closure-content"},
                "deployed target executes nested native library, satellite resource and content closure")
        require(info["remote"]["provider"] == "coreclr" and info["framingVersion"] == 1 and
                info["remote"]["modelVersion"] == 7 and
                {"hotReload-v1", "hotReload-lease-v1"}.issubset(info["remote"]["features"]),
                "actual native host advertises the authenticated framing, model and held-lease features")
        return breakpoint, info, line

    def session(self, info):
        return Path(info["artifactsPath"])

    def application_options(self, directory, provider):
        options = self.options(directory, provider)
        options["assetsPath"] = str(self.bin / "application")
        options["target"]["nativeHost"].update({
            "assemblyPath": str(self.bin / "application/RemoteBreakpointApp.dll"),
            "runtimeConfigPath": str(self.bin / "application/RemoteBreakpointApp.runtimeconfig.json"),
            "mode": "application", "entryPointType": None, "arguments": [str(directory / "application-result")]})
        return options

    def application(self, provider):
        directory = self.output / ("application-" + provider)
        directory.mkdir()
        dap = self.dap(directory, self.adapter)
        source = ROOT / "tests/RemoteBreakpointApp/Program.cs"
        line = next(i + 1 for i, row in enumerate(source.read_text().splitlines()) if "// REMOTE_BREAKPOINT" in row)
        try:
            dap.request("initialize", {"adapterID": "dncdbg"})
            launch = dap.send("launch", {"remote": self.application_options(directory, provider)})
            dap.request("setBreakpoints", {"source": {"path": str(source)}, "breakpoints": [{"line": line}]})
            dap.request("configurationDone")
            dap.response(launch)
            info = dap.request("dotnet/info")
            event, frame = self.stack(dap)
            require(event["reason"] == "breakpoint" and frame["line"] == line,
                    provider + " ordinary console Main runs under public hostfxr application hosting")
            require(dap.request("evaluate", {"frameId": frame["id"], "expression": "answer + 1"})["result"] == "43",
                    "ordinary application uses the same breakpoint and inspection controller")
            dap.request("continue", {"threadId": event["threadId"]})
            require(dap.event("exited")["exitCode"] == 0, "ordinary managed Main publishes its actual natural exit code")
            dap.event("terminated")
            wait_for(lambda: not self.process_alive(info["debuggeeProcessId"]), "ordinary application host did not exit")
            self.native_cleanup(self.session(info))
            self.checks.append("application-" + provider)
        finally:
            dap.close()
            (directory / "dap.json").write_text(json.dumps(dap.transcript, indent=2))
            (directory / "adapter-stderr.log").write_text(dap.stderr)

    def process_alive(self, pid):
        return alive(pid)

    def crash_target(self, pid):
        os.kill(pid, signal.SIGKILL)

    def command(self, session, sequence, command):
        staging = session / f"command-{sequence}.staging"
        staging.write_text(command)
        staging.rename(session / f"command-{sequence}")

    def result(self, session, sequence):
        path = session / f"result-{sequence}"
        wait_for(path.exists, "managed payload did not finish its native-hosted command")
        return path.read_text()

    def stack(self, dap):
        event = dap.event("stopped")
        frame = dap.request("stackTrace", {"threadId": event["threadId"]})["stackFrames"][0]
        return event, frame

    def native_cleanup(self, session):
        path = session / "native-report.jsonl"
        wait_for(lambda: path.exists() and '"Phase":"owner-finished"' in path.read_text(), "native owner did not finish")
        phases = [json.loads(row) for row in path.read_text().splitlines()]
        for phase in ("cleanup-detach-return", "terminate-return", "owner-finished"):
            matches = [row for row in phases if row["Phase"] == phase]
            require(len(matches) == 1 and matches[0]["HResult"] == "0x00000000", "native exact-once " + phase)
        require(not (session / "endpoint.json").exists(), "owned native-host endpoint credential removed")

    def environment(self, provider):
        directory = self.output / ("environment-" + provider)
        directory.mkdir()
        dap = self.dap(directory, self.adapter)
        try:
            options = self.options(directory, provider)
            expected = 'literal value; $HOME "quoted" 🚀'
            options["target"]["nativeHost"]["environment"] = {"VENDOR_DEVICE_CONFIG": expected}
            _, info, _ = self.start(dap, options)
            session = self.session(info)
            self.command(session, 1, "environment")
            require(self.result(session, 1) == expected, provider + " preserves validated literal application environment")
            dap.request("terminate")
            dap.event("terminated")
            self.native_cleanup(session)
            wait_for(lambda: not self.process_alive(info["debuggeeProcessId"]), "environment target was not reaped")
            self.checks.append(provider + "-environment")
        finally:
            dap.close()
            (directory / "dap.json").write_text(json.dumps(dap.transcript, indent=2))

    def hot_reload(self, provider, leased=False):
        directory = self.output / ("hot-reload-" + provider + ("-lease" if leased else ""))
        directory.mkdir()
        dap = self.dap(directory, self.adapter)
        source = self.deltas / "Value.cs"
        source.write_bytes((self.deltas / "source-0.txt").read_bytes())
        first = json.loads((self.deltas / "request-1.json").read_text())
        try:
            options = self.options(directory, provider)
            options["hotReloadModules"] = [first["mvid"]]
            _, info, _ = self.start(dap, options)
            session = self.session(info)
            self.command(session, 1, "hotreload")
            require(self.result(session, 1) == "41", "real attached module executes its original method body")
            self.command(session, 2, "scenario")
            stopped, old_frame = self.stack(dap)
            status = dap.request("dotnet/hotReloadStatus")
            require(status["sessionId"] == info["sessionId"] and status["status"]["version"] == 1,
                    "Hot Reload has explicit session and protocol negotiation")
            module = next(m for m in status["status"]["modules"] if m["mvid"] == first["mvid"])
            require(module["enabled"] and module["jitFlags"] == 7 and module["generation"] == 0,
                    "true load callback verified all required EnC JIT flags")

            def request(generation):
                result = json.loads((self.deltas / f"request-{generation}.json").read_text())
                result.update({"sessionId": info["sessionId"], "moduleId": module["id"],
                               "loadGeneration": module["loadGeneration"]})
                return result

            for generation in (1, 2):
                delta = request(generation)
                source.write_bytes((self.deltas / f"source-{generation}.txt").read_bytes())
                lease = None
                if leased:
                    lease_request = {key: delta[key] for key in
                                     ("version", "sessionId", "moduleId", "loadGeneration", "mvid", "generation")}
                    lease = dap.request("dotnet/acquireHotReloadLease", lease_request)["lease"]
                    lease_identity = {"sessionId": info["sessionId"], "leaseId": lease["id"]}
                    require(lease["isHeld"] and lease["hasCompleteStackInformation"] and
                            lease["activeMethodTokens"] == [] and lease["generation"] == generation - 1,
                            "complete runtime module stacks admit an explicit held acquisition-generation lease")
                    dap.request("dotnet/acquireHotReloadLease", lease_request, success=False)
                    dap.request("continue", {"threadId": stopped["threadId"]}, success=False)
                    dap.request("next", {"threadId": stopped["threadId"]}, success=False)
                    dap.request("restart", success=False)
                    dap.request("disconnect", {"terminateDebuggee": False}, success=False)
                    rejected = dap.request("dotnet/applyHotReload", delta)
                    require(rejected["disposition"] == "Rejected" and rejected["generation"] == generation - 1,
                            "another updater without the held lease cannot mutate the module")
                    delta["leaseId"] = lease["id"]
                result = dap.request("dotnet/applyHotReload", delta)
                require(result["disposition"] == "Applied" and result["generation"] == generation and
                        result["updateId"] == delta["updateId"], "real CLR ApplyChanges and code-version acknowledgment")
                dap.request("scopes", {"frameId": old_frame["id"]}, success=False)
                updated_line = 4 + generation
                bp = dap.request("setBreakpoints", {"source": {"path": str(source)},
                                                  "breakpoints": [{"line": updated_line}]})["breakpoints"][0]
                require(bp["verified"], "new portable-PDB generation rebinds an updated-source breakpoint")
                if leased:
                    require(dap.request("dotnet/hotReloadLeaseStatus", lease_identity)["lease"] == lease,
                            "Applied keeps the lease held with its original generation for producer outcome commit")
                    dap.request("continue", {"threadId": stopped["threadId"]}, success=False)
                    dap.request("dotnet/releaseHotReloadLease", lease_identity)
                    dap.request("dotnet/hotReloadLeaseStatus", lease_identity, success=False)
                dap.request("continue", {"threadId": stopped["threadId"]})
                require(self.result(session, generation * 2) == "42", "unmodified caller completes after the update")
                self.command(session, generation * 2 + 1, "hotreload")
                stopped, frame = self.stack(dap)
                require(frame["source"]["path"] == str(source) and frame["line"] == updated_line and
                        stopped["hitBreakpointIds"] == [bp["id"]],
                        "updated IL hits the real source breakpoint and stack maps the correct code generation")
                if generation == 1:
                    rejected = dap.request("dotnet/applyHotReload", request(2))
                    require(rejected["disposition"] == "Rejected" and rejected["generation"] == 1 and
                            rejected["message"] == "HotReloadActiveMethodUnsupported",
                            "an active updated method rejects remapping before runtime mutation")
                    if leased:
                        active_request = {key: request(2)[key] for key in
                                          ("version", "sessionId", "moduleId", "loadGeneration", "mvid", "generation")}
                        dap.request("dotnet/acquireHotReloadLease", active_request, success=False)
                dap.request("continue", {"threadId": stopped["threadId"]})
                require(self.result(session, generation * 2 + 1) == str(41 + generation),
                        "same attached process executes the actual changed method body")
                if generation == 1:
                    self.command(session, 4, "scenario")
                    stopped, old_frame = self.stack(dap)
            current = dap.request("dotnet/info")
            require(current["debuggeeProcessId"] == info["debuggeeProcessId"] and current["sessionId"] == info["sessionId"],
                    "two updates preserve the actual target PID and attached session")
            dap.request("dotnet/applyHotReload", first | {"sessionId": "stale", "moduleId": module["id"],
                                                        "loadGeneration": module["loadGeneration"]}, success=False)
            dap.request("disconnect", {"terminateDebuggee": False}, success=False)
            dap.request("terminate")
            dap.event("terminated")
            wait_for(lambda: not self.process_alive(info["debuggeeProcessId"]), "Hot Reload target was not reaped")
            phases = [json.loads(row) for row in (session / "native-report.jsonl").read_text().splitlines()]
            require(sum(row["Phase"] == "hot-reload-session-exit" for row in phases) == 1 and
                    not any(row["Phase"] == "cleanup-detach-return" for row in phases),
                    "updated CoreCLR target terminates once without attempting unsupported EnC detach")
            require(not (session / "endpoint.json").exists(), "updated target credentials are removed")
            self.checks.append(provider + "-hot-reload" + ("-lease" if leased else ""))
        finally:
            dap.close()
            (directory / "dap.json").write_text(json.dumps(dap.transcript, indent=2))
            (directory / "adapter-stderr.log").write_text(dap.stderr)

    def primitive_locals(self, provider):
        directory = self.output / ("primitive-locals-" + provider)
        directory.mkdir()
        dap = self.dap(directory, self.adapter)
        source = self.local_deltas / "Handler.cs"
        source.write_bytes((self.local_deltas / "source-0.txt").read_bytes())
        first = json.loads((self.local_deltas / "request-1.json").read_text())
        try:
            options = self.options(directory, provider)
            options["hotReloadModules"] = [first["mvid"]]
            mapping = self.local_deltas / "source-map.json"
            if mapping.exists():
                options["sourceFileMap"] = json.loads(mapping.read_text())
            _, info, _ = self.start(dap, options)
            session = self.session(info)
            self.command(session, 1, "handlerlocals")
            require(self.result(session, 1) == "1/tap:1", "actual attached instance handler executes its primitive-local baseline")
            module = next(item for item in dap.request("dotnet/hotReloadStatus")["status"]["modules"]
                          if item["mvid"] == first["mvid"])
            count = 1
            for generation in (1, 2):
                path = self.local_deltas / f"request-{generation}.json"
                if not path.exists():
                    break
                self.command(session, generation * 2, "scenario")
                stopped, frame = self.stack(dap)
                old_scope = dap.request("scopes", {"frameId": frame["id"]})["scopes"][0]["variablesReference"]
                delta = json.loads(path.read_text()) | {"sessionId": info["sessionId"], "moduleId": module["id"],
                    "loadGeneration": module["loadGeneration"]}
                source.write_bytes((self.local_deltas / f"source-{generation}.txt").read_bytes())
                refused = dap.request("dotnet/applyHotReload", delta)
                require(refused["disposition"] == "Rejected" and refused["message"] == "HotReloadLeaseRequiredForLocals",
                        "admitted primitive locals still require the genuine native-owned module lease")
                acquire = {key: delta[key] for key in ("version", "sessionId", "moduleId", "loadGeneration", "mvid", "generation")}
                lease = dap.request("dotnet/acquireHotReloadLease", acquire)["lease"]
                identity = {"sessionId": info["sessionId"], "leaseId": lease["id"]}
                require(lease["isHeld"] and lease["hasCompleteStackInformation"] and lease["activeMethodTokens"] == [],
                        "complete module inactivity is proven before a primitive-local update")
                dap.request("continue", {"threadId": stopped["threadId"]}, success=False)
                result = dap.request("dotnet/applyHotReload", delta | {"leaseId": lease["id"]})
                require(result["disposition"] == "Applied" and result["generation"] == generation and result["updateId"] == delta["updateId"],
                        "real primitive-local application returns correlated Applied with verified code version")
                dap.request("scopes", {"frameId": frame["id"]}, success=False)
                dap.request("variables", {"variablesReference": old_scope}, success=False)
                line = next(i for i, text in enumerate(source.read_text().splitlines(), 1) if "Count +=" in text)
                bp = dap.request("setBreakpoints", {"source": {"path": str(source)}, "breakpoints": [{"line": line}]})["breakpoints"][0]
                require(bp["verified"] and dap.request("dotnet/hotReloadLeaseStatus", identity)["lease"] == lease,
                        "updated local PDB breakpoint binds while the original acquisition generation stays held")
                dap.request("dotnet/releaseHotReloadLease", identity)
                dap.request("dotnet/hotReloadLeaseStatus", identity, success=False)
                dap.request("continue", {"threadId": stopped["threadId"]})
                require(self.result(session, generation * 2) == "42", "unmodified external caller completes after local update")
                self.command(session, generation * 2 + 1, "handlerlocals")
                event, updated = self.stack(dap)
                require(updated["line"] == line and updated["source"]["path"] == str(source) and
                        event["hitBreakpointIds"] == [bp["id"]], "updated instance-handler stack uses its own PDB generation")
                scopes = dap.request("scopes", {"frameId": updated["id"]})["scopes"]
                variables = dap.request("variables", {"variablesReference": scopes[0]["variablesReference"]})["variables"]
                value = next(variable for variable in variables if variable["name"] == "increment")
                require(value["value"] == str(generation + 1) and
                        dap.request("evaluate", {"frameId": updated["id"], "expression": "increment"})["result"] == str(generation + 1),
                        "updated-generation scopes and safe evaluation read the real preserved primitive slot")
                dap.request("dotnet/acquireHotReloadLease", acquire | {"generation": generation}, success=False)
                text_line = next(i for i, text in enumerate(source.read_text().splitlines(), 1) if text.strip().startswith("Text ="))
                text_bp = dap.request("setBreakpoints", {"source": {"path": str(source)},
                    "breakpoints": [{"line": text_line}]})["breakpoints"][0]
                dap.request("continue", {"threadId": event["threadId"]})
                dap.request("variables", {"variablesReference": scopes[0]["variablesReference"]}, success=False)
                event, text_frame = self.stack(dap)
                require(text_frame["line"] == text_line and event["hitBreakpointIds"] == [text_bp["id"]],
                        "another updated IL offset keeps its correct source and local scope")
                text_scope = dap.request("scopes", {"frameId": text_frame["id"]})["scopes"][0]["variablesReference"]
                named = {v["name"]: v for v in dap.request("variables", {"variablesReference": text_scope})["variables"]}
                require(named["increment"]["value"] == str(generation + 1) and
                        ("prefix" not in named or named["prefix"]["value"] == '"tap:"'),
                        "primitive and string slot values remain truthful after executing within the updated scope")
                dap.request("setBreakpoints", {"source": {"path": str(source)}, "breakpoints": []})
                dap.request("continue", {"threadId": event["threadId"]})
                dap.request("variables", {"variablesReference": text_scope}, success=False)
                count += generation + 1
                require(self.result(session, generation * 2 + 1) == f"{count}/tap:{count}",
                        "same attached handler retains instance state and executes changed primitive-local IL")
            require(dap.request("dotnet/info")["debuggeeProcessId"] == info["debuggeeProcessId"],
                    "primitive-local updates preserve the actual target process")
            dap.request("terminate")
            dap.event("terminated")
            wait_for(lambda: not self.process_alive(info["debuggeeProcessId"]), "Primitive-local target was not reaped")
            require(not (session / "endpoint.json").exists(), "primitive-local target credentials are removed")
            self.checks.append(provider + "-primitive-locals")
        finally:
            dap.close()
            (directory / "dap.json").write_text(json.dumps(dap.transcript, indent=2))
            (directory / "adapter-stderr.log").write_text(dap.stderr)

    def lease_disconnect(self, provider):
        directory = self.output / ("held-lease-disconnect-" + provider)
        directory.mkdir()
        dap = self.dap(directory, self.fault_adapter)
        first = json.loads((self.deltas / "request-1.json").read_text())
        try:
            options = self.options(directory, provider)
            options["hotReloadModules"] = [first["mvid"]]
            _, info, _ = self.start(dap, options)
            session = self.session(info)
            self.command(session, 1, "hotreload")
            require(self.result(session, 1) == "41", "held-lease loss test executes the real baseline first")
            self.command(session, 2, "scenario")
            self.stack(dap)
            status = dap.request("dotnet/hotReloadStatus")
            module = next(m for m in status["status"]["modules"] if m["mvid"] == first["mvid"])
            lease_request = {"version": 1, "sessionId": info["sessionId"], "moduleId": module["id"],
                             "loadGeneration": module["loadGeneration"], "mvid": module["mvid"], "generation": 0}
            dap.request("dotnet/acquireHotReloadLease", lease_request)
            dap.request("terminate" if provider == "directLoopback" else "dotnet/testCloseTunnel")
            dap.event("terminated")
            wait_for(lambda: not self.process_alive(info["debuggeeProcessId"]), "Lost-lease target was not reaped")
            phases = [json.loads(row) for row in (session / "native-report.jsonl").read_text().splitlines()]
            require(any(row["Phase"] == "hot-reload-held-lease-exiting" for row in phases) and
                    not any(row["Phase"] == "cleanup-detach-return" for row in phases),
                    "lost held lease terminates the real target without detaching or resuming")
            require(not (session / "endpoint.json").exists(), "lost-lease target credentials are removed")
            self.checks.append(provider + "-held-lease-disconnect")
        finally:
            dap.close()
            (directory / "dap.json").write_text(json.dumps(dap.transcript, indent=2))
            (directory / "adapter-stderr.log").write_text(dap.stderr)

    def complete(self, provider):
        directory = self.output / ("direct" if provider == "directLoopback" else "proxy")
        directory.mkdir()
        dap = self.dap(directory, self.adapter)
        sessions = []
        try:
            breakpoint, info, line = self.start(dap, self.options(directory, provider))
            session = self.session(info)
            sessions.append(session)
            host = (session / "host.log").read_text()
            require(host.index("agent-loaded-before-runtime") < host.index("hostfxr-initialize") <
                    host.index("native-host-calls-managed-entry"), "C++ host loads the exact agent before runtime and calls the managed payload")
            self.command(session, 1, "scenario")
            stopped, frame = self.stack(dap)
            require(stopped["reason"] == "breakpoint" and frame["line"] == line and frame["source"]["path"] == str(self.source),
                    provider + " real managed source breakpoint through dncdbg-dap")
            require(stopped["hitBreakpointIds"] == [breakpoint["id"]], "stable DAP breakpoint identity from actual native callback")
            scope = dap.request("scopes", {"frameId": frame["id"]})["scopes"][0]["variablesReference"]
            values = dap.request("variables", {"variablesReference": scope})["variables"]
            by_name = {v["name"]: v for v in values}
            require(by_name["input"]["value"] == "1" and by_name["answer"]["value"] == "42", "native-host primitive/argument inspection")
            require("native hosted" in by_name["message"]["value"] and "🚀" in by_name["message"]["value"], "native-host UTF-16 string inspection")
            array = dap.request("variables", {"variablesReference": by_name["numbers"]["variablesReference"]})["variables"]
            require([v["value"] for v in array] == ["1", "42", "150"], "native-host actual array inspection")
            fields = dap.request("variables", {"variablesReference": by_name["sample"]["variablesReference"]})["variables"]
            require(any(v["name"] == "Number" and v["value"] == "42" for v in fields), "native-host actual object fields")
            for expression, expected in (("answer + 1", "43"), ("numbers[1]", "42"), ("sample.Number", "42")):
                require(dap.request("evaluate", {"frameId": frame["id"], "expression": expression})["result"] == expected,
                        "same safe remote evaluator: " + expression)
            dap.request("evaluate", {"frameId": frame["id"], "expression": "sample.ToString()"}, success=False)
            for command in ("stepIn", "next", "stepOut"):
                dap.request(command, {"threadId": stopped["threadId"]})
                stopped, step_frame = self.stack(dap)
                require(stopped["reason"] == "step", provider + " actual managed " + command)
            dap.request("scopes", {"frameId": frame["id"]}, success=False)
            dap.request("continue", {"threadId": stopped["threadId"]})
            require(self.result(session, 1) == "42", "C++-invoked managed payload resumes and completes")
            dap.request("setExceptionBreakpoints", {"filters": [], "filterOptions": [
                {"filterId": "all", "condition": "System.InvalidOperationException"}]})
            self.command(session, 2, "throw")
            stopped, frame = self.stack(dap)
            require(stopped["reason"] == "exception" and dap.request("exceptionInfo", {"threadId": stopped["threadId"]})[
                "exceptionId"] == "System.InvalidOperationException", "native-host real CLR exception")
            dap.request("setExceptionBreakpoints", {"filters": []})
            dap.request("continue", {"threadId": stopped["threadId"]})
            require(self.result(session, 2) == "handled", "native-host exception resumes into actual catch")
            dap.request("pause")
            stopped, _ = self.stack(dap)
            require(stopped["reason"] == "pause", "independent native owner pauses and resumes managed execution")
            dap.request("continue", {"threadId": stopped["threadId"]})
            require(dap.request("modules")["totalModules"] > 0 and dap.request("threads")["threads"], "actual module/thread model")
            old_pid, old_port, old_generation = info["debuggeeProcessId"], info["route"]["hostPort"], info["sessionId"]
            old_credential = json.loads((session / "endpoint.json").read_text())["Endpoint"]["Token"]
            dap.request("restart")
            info = dap.request("dotnet/info")
            session = self.session(info)
            sessions.append(session)
            wait_for(lambda: (session / "managed-ready").exists(), "restart did not enter managed payload")
            require(info["sessionId"] != old_generation and info["debuggeeProcessId"] != old_pid and not self.process_alive(old_pid),
                    "restart owns a new target/endpoint/tunnel generation")
            require(json.loads((session / "endpoint.json").read_text())["Endpoint"]["Token"] != old_credential,
                    "restart rotates the real native agent credential rather than reusing a stale client session")
            wait_for(lambda: closed(old_port), "old host route remains after restart")
            dap.request("variables", {"variablesReference": scope}, success=False)
            self.command(session, 1, "scenario")
            stopped, frame = self.stack(dap)
            require(stopped["hitBreakpointIds"] == [breakpoint["id"]] and dap.request("evaluate", {
                "frameId": frame["id"], "expression": "answer + 1"})["result"] == "43",
                "restart rejects stale handles and restores stable source requests on a fresh native agent")
            dap.request("dotnet/testCloseTunnel", success=False)
            dap.request("disconnect", {"terminateDebuggee": False})
            dap.event("terminated")
            require(self.result(session, 1) == "42", "stopped detach relinquishes native callback and managed payload stays usable")
            for owned in sessions:
                self.native_cleanup(owned)
            self.command(session, 2, "exit")
            wait_for(lambda: not self.process_alive(info["debuggeeProcessId"]), "detached native host did not exit/reap")
            require("managed-entry-returned-to-native-host" in (session / "host.log").read_text(),
                    "managed entrypoint actually returns into the native caller")
            self.checks.append(provider + "-complete")
        finally:
            dap.close()
            (directory / "dap.json").write_text(json.dumps(dap.transcript, indent=2))
            (directory / "adapter-stderr.log").write_text(dap.stderr)

    def natural_completion(self, provider, exit_code, attempt):
        directory = self.output / f"natural-{provider}-{exit_code}-{attempt}"
        directory.mkdir()
        dap = self.dap(directory, self.adapter)
        try:
            _, info, _ = self.start(dap, self.options(directory, provider))
            session = self.session(info)
            self.command(session, 1, "scenario")
            stopped, frame = self.stack(dap)
            require(dap.request("evaluate", {"frameId": frame["id"], "expression": "answer + 1"})["result"] == "43",
                    "natural completion is attached to the real native agent, not a detached process")
            dap.request("continue", {"threadId": stopped["threadId"]})
            require(self.result(session, 1) == "42", "attached scenario completes before natural exit")
            self.command(session, 2, "exit" if exit_code == 0 else "exit7")
            dap.timeout = 5
            require(dap.event("exited")["exitCode"] == exit_code, "attached natural completion reports the actual exit code")
            dap.event("terminated")
            wait_for(lambda: not self.process_alive(info["debuggeeProcessId"]), "naturally completed native host did not exit/reap")
            self.native_cleanup(session)
            wait_for(lambda: closed(info["route"]["hostPort"]), "natural exit left an owned route")
            time.sleep(0.1)
            events = [m["event"] for m in dap.transcript if m.get("event") in ("exited", "terminated")]
            require(events == ["exited", "terminated"], "natural exit emits exited then terminated exactly once")
            require(not any(m.get("event") == "output" and any(word in m.get("body", {}).get("output", "").lower()
                            for word in ("disconnected", "cleanup failed")) for m in dap.transcript),
                    "natural completion is not reported as transport/debugger failure")
            require("managed-entry-returned-to-native-host" in (session / "host.log").read_text(),
                    "attached completion actually returns through the native host")
            dap.request("scopes", {"frameId": frame["id"]}, success=False)
            self.checks.append(f"natural-{provider}-{exit_code}-{attempt}")
        finally:
            dap.close()
            (directory / "dap.json").write_text(json.dumps(dap.transcript, indent=2))
            (directory / "adapter-stderr.log").write_text(dap.stderr)

    def failure(self, name, stopped=False, delayed=False, collision=False, timeout=False, terminate=False, target_death=False,
                reconnect=False):
        directory = self.output / name
        directory.mkdir()
        dap = self.dap(directory, self.adapter if terminate or target_death else self.fault_adapter)
        reserve = socket.socket()
        reserve.bind(("127.0.0.1", 0))
        reserve.listen()
        unrelated = reserve.getsockname()[1]
        try:
            if delayed or collision or timeout:
                dap.request("initialize", {"adapterID": "dncdbg"})
                gate = directory / "targets/gate" if delayed or timeout else None
                options = self.options(directory, "localTcpProxy", gate=gate, listen=unrelated if collision else 0)
                if timeout:
                    options["startupTimeoutSeconds"] = 1
                pending = dap.send("launch", {"remote": options})
                port = None
                if gate:
                    allocated = gate / "allocated.json"
                    wait_for(allocated.exists, "delayed tunnel never allocated its listener")
                    port = json.loads(allocated.read_text())["port"]
                    require(not closed(port), "real tunnel listener allocated before publication")
                if delayed:
                    dap.request("terminate")
                    dap.event("terminated")
                dap.response(pending, success=False)
                if port:
                    wait_for(lambda: closed(port), "canceled/unpublished listener survived")
                require(not closed(unrelated), "rollback/collision/timeout preserves an unrelated listener")
                for session in (directory / "targets").glob("*/process.json"):
                    wait_for(lambda: not alive(json.loads(session.read_text())["pid"]), "failed acquisition left native host alive")
                    require(not (session.parent / "endpoint.json").exists() and not (session.parent / "endpoint.staging").exists(),
                            "failed acquisition removes published and unpublished native endpoint credentials")
                    host = session.parent / "host.log"
                    require("native-host-calls-managed-entry" not in host.read_text(), "no managed execution after canceled/unpublished acquisition")
            else:
                breakpoint, info, _ = self.start(dap, self.options(directory, "directLoopback" if terminate else "localTcpProxy"))
                session = self.session(info)
                if stopped:
                    self.command(session, 1, "scenario")
                    event, old_frame = self.stack(dap)
                    require(event["reason"] == "breakpoint", "tunnel-death fixture owns a real outstanding native stop")
                if target_death:
                    self.crash_target(info["debuggeeProcessId"])
                else:
                    dap.request("terminate" if terminate else "dotnet/testCloseTunnel")
                dap.event("terminated")
                wait_for(lambda: not self.process_alive(info["debuggeeProcessId"]), "tunnel failure did not clean target")
                if not target_death:
                    self.native_cleanup(session)
                else:
                    require(not (session / "endpoint.json").exists(), "abrupt target EOF removes its owned endpoint credential")
                wait_for(lambda: closed(info["route"]["hostPort"]), "dead tunnel listener survived")
                if stopped and not target_death:
                    require(self.result(session, 1) == "42", "tunnel death releases the stopped managed command before native host exit")
                if reconnect:
                    old_generation = info["sessionId"]
                    dap.request("restart")
                    info = dap.request("dotnet/info")
                    session = self.session(info)
                    wait_for(lambda: (session / "managed-ready").exists(), "reconnect did not start a fresh native target")
                    require(info["sessionId"] != old_generation, "reconnect replaces the dead target/tunnel generation")
                    dap.request("scopes", {"frameId": old_frame["id"]}, success=False)
                    self.command(session, 1, "scenario")
                    event, fresh_frame = self.stack(dap)
                    require(event["hitBreakpointIds"] == [breakpoint["id"]] and fresh_frame["id"] != old_frame["id"],
                            "reconnect restores source identity without reusing stale DAP handles")
                    dap.request("terminate")
                    dap.event("terminated")
                    wait_for(lambda: not self.process_alive(info["debuggeeProcessId"]), "reconnected native host did not terminate")
                    self.native_cleanup(session)
            self.checks.append(name)
        finally:
            reserve.close()
            dap.close()
            (directory / "dap.json").write_text(json.dumps(dap.transcript, indent=2))
            (directory / "adapter-stderr.log").write_text(dap.stderr)

    def emergency_cleanup(self, recovery=False):
        leaked = []
        journals = sorted(self.output.rglob("adapter-process.json")) + sorted(self.output.rglob("process.json"))
        for file in journals:
            pid = json.loads(file.read_text())["pid"]
            if not alive(pid):
                continue
            command = subprocess.run(["ps", "-p", str(pid), "-o", "args="], capture_output=True, text=True, timeout=5).stdout
            if str(file.parent) not in command:
                continue
            leaked.append(pid)
            os.kill(pid, signal.SIGTERM)
            try:
                wait_for(lambda: not alive(pid), "owned process did not terminate", timeout=2)
            except TimeoutError:
                os.kill(pid, signal.SIGKILL)
                wait_for(lambda: not alive(pid), "owned process survived bounded SIGKILL", timeout=3)
        leftover_credentials = []
        for file in self.output.rglob("process.json"):
            for name in ("endpoint.json", "endpoint.staging"):
                path = file.parent / name
                if path.exists():
                    leftover_credentials.append(str(path.relative_to(self.output)))
                    path.unlink()
        if not recovery:
            require(not leaked, "no leaked native-host processes (emergency cleanup must not make a failed gate green)")
            require(not leftover_credentials, "no leftover native credentials (recovery must not make a failed gate green)")
        return leaked + leftover_credentials

    def evidence(self, passed, error):
        destination = self.output / "evidence"
        destination.mkdir(exist_ok=True)
        head = self.env.get("DNCDBG_SOURCE_HEAD") or subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
        manifest = {"head": head, "rid": self.rid, "runtime": getattr(self, "runtime_version", LOCK["version"]), "passed": passed,
                    "error": error, "gates": self.checks, "files": {}}
        status = subprocess.run(["git", "status", "--porcelain"], cwd=ROOT, capture_output=True, text=True)
        manifest["dirty"] = bool(status.stdout.strip()) if status.returncode == 0 else self.env.get("DNCDBG_SOURCE_DIRTY") == "true"
        manifest["binaries"] = {
            str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest()
            for path in (self.host, self.agent, self.payload / "Payload.dll", self.payload / "Payload.pdb",
                         self.adapter, self.fault_adapter) if path.is_file()
        }
        manifest["managedResults"] = {}
        for path in sorted(self.output.glob("*/targets/*/result-*")):
            if path.stat().st_size > 4096:
                raise RuntimeError("Managed fixture result exceeds the bounded evidence contract.")
            manifest["managedResults"][str(path.relative_to(self.output))] = path.read_text()
        total = 0
        for path in sorted(self.output.rglob("*")):
            relative = path.relative_to(self.output)
            if not path.is_file() or any(p in relative.parts for p in ("evidence", "compilation", "release-compilation", "application-compilation", "fault-adapter", "bin", "scratch")):
                continue
            if path.name.startswith("endpoint") or path.suffix not in (".log", ".json", ".jsonl"):
                continue
            data = path.read_bytes()
            total += len(data)
            if len(data) > 8 * 1024 * 1024 or total > 100 * 1024 * 1024:
                raise RuntimeError("Native-host evidence exceeds the 8 MiB/file or 100 MiB/run bound.")
            if b'"Token"' in data or b'"token"' in data:
                raise RuntimeError("Endpoint credential-shaped native-host evidence refused.")
            target = destination / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
            manifest["files"][str(relative)] = hashlib.sha256(data).hexdigest()
        (destination / "manifest.json").write_text(json.dumps(manifest, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "build/native-host" / uuid.uuid4().hex)
    parser.add_argument("--runtime-directory", type=Path)
    parser.add_argument("--cleanup", action="store_true", help="Recover only this run's journaled processes/listeners/credentials")
    parser.add_argument("--case", choices=["all", "natural-completion", "application", "environment", "hot-reload", "primitive-locals"], default="all")
    parser.add_argument("--primitive-local-deltas", type=Path,
                        help="Explicit owned precompiled primitive-handler fixture in the compiler-contract output format")
    args = parser.parse_args()
    if args.cleanup and not args.output.exists():
        return 0
    proof = Proof(args)
    if args.cleanup:
        recovered = proof.emergency_cleanup(recovery=True)
        if recovered or not (proof.output / "evidence/manifest.json").exists():
            proof.evidence(False, "Interrupted native suite recovered; full proof must be rerun.")
        shutil.rmtree(proof.output / "scratch", ignore_errors=True)
        return 0
    passed, error = False, None
    def interrupted(_signal, _frame):
        raise KeyboardInterrupt("Native-host architecture run interrupted")
    signal.signal(signal.SIGTERM, interrupted)
    try:
        proof.build()
        if args.case in ("all", "hot-reload"):
            for provider in ("directLoopback", "localTcpProxy"):
                proof.hot_reload(provider)
                proof.hot_reload(provider, leased=True)
                proof.lease_disconnect(provider)
        if args.case in ("all", "hot-reload", "primitive-locals"):
            for provider in ("directLoopback", "localTcpProxy"):
                proof.primitive_locals(provider)
        if args.case in ("all", "environment"):
            for provider in ("directLoopback", "localTcpProxy"):
                proof.environment(provider)
        if args.case in ("all", "application"):
            for provider in ("directLoopback", "localTcpProxy"):
                proof.application(provider)
        if args.case in ("all", "natural-completion"):
            for provider in ("directLoopback", "localTcpProxy"):
                for exit_code in (0, 7):
                    for attempt in range(3):
                        proof.natural_completion(provider, exit_code, attempt)
        if args.case == "all":
            proof.complete("directLoopback")
            proof.complete("localTcpProxy")
            proof.failure("cancel-unpublished-listener", delayed=True)
            proof.failure("unpublished-listener-timeout", timeout=True)
            proof.failure("listener-collision", collision=True)
            proof.failure("tunnel-dies-running")
            proof.failure("tunnel-dies-stopped", stopped=True)
            proof.failure("terminate-running", terminate=True)
            proof.failure("terminate-stopped", terminate=True, stopped=True)
            proof.failure("target-eof-running", target_death=True)
            proof.failure("target-eof-stopped", target_death=True, stopped=True)
            proof.failure("reconnect-after-tunnel-death", stopped=True, reconnect=True)
        passed = True
    except BaseException as failure:
        error = repr(failure)
        (proof.output / "failure.log").write_text(traceback.format_exc())
        print(error, file=sys.stderr, flush=True)
    finally:
        try:
            proof.emergency_cleanup()
        except Exception as failure:
            passed, error = False, f"{error or ''}; cleanup: {failure!r}"
        try:
            proof.evidence(passed, error)
        except Exception as failure:
            passed = False
            destination = proof.output / "evidence"
            destination.mkdir(exist_ok=True)
            (destination / "manifest.json").write_text(json.dumps({
                "passed": False, "error": f"{error or ''}; evidence: {failure!r}"}, indent=2))
        shutil.rmtree(proof.output / "scratch", ignore_errors=True)
    print(f"{'PASS' if passed else 'FAIL'}: native-host architecture; evidence: {proof.output}/evidence")
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
