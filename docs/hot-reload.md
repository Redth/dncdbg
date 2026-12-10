# Experimental debugger-driven Hot Reload

This is a **remote CoreCLR debugger-side boundary**, not a compiler/watch
service, general Edit and Continue implementation, or desktop-engine feature.
The host remains responsible for generating legal matching metadata/IL/portable
PDB deltas, retaining its compiler baseline, detecting compilation/rude-edit
failures, and consuming the runtime acknowledgment before committing that
baseline. No file polling, private control export or other debugger backend is
used to apply an edit.

The generated remote model is version **7** (framing remains version 1). Rebuild
and redeploy the adapter, target managed library, native agent and integrity
manifest together. An incompatible model is rejected, not silently upgraded.
Model 7 alone does not distinguish every experimental increment: use matching
rebuilt artifacts, not an earlier model-7 native agent with a newer adapter.
`hotReload-v1` negotiates the experimental subprotocol; absence means unsupported.
It is offered on the exact native-host (including macOS arm64 .NET 11.0.0 GA),
Android CoreCLR and Mac Catalyst arm64 .NET 11.0.0 GA profiles, not iOS, Mono,
NativeAOT or the local desktop engine. A provider advertising the protocol
does not prove an arbitrary runtime/module is eligible.

## Deliberate first-version limits

- Opt in to 1-16 exact, uppercase byte-order MVIDs through
  `remote.hotReloadModules` **before** `configurationDone`. Each must have an
  admitted PE/portable-PDB pair in `assetsPath`.
- Only a genuine module-load stop may enable EnC. The native execution owner
  requires `S_OK` from Set/Get JIT flags and verifies the returned flags are
  `DISABLE_OPTIMIZATION | ENABLE_ENC` (7). An attached, already-JITted module may
  refuse this; status retains the blocker instead of claiming support.
- Explicitly stop the target first (normal breakpoint or pause); applying an
  edit never implicitly pauses or resumes it. A delta targets one exact loaded
  module ID/load generation and one compiler generation, not merely an MVID.
- Source breakpoints can be configured before execution. Once a remote target
  is running, explicitly pause and wait for `stopped` before changing them.
  The adapter does not hide a pause/resume sequence inside `setBreakpoints`.
  Multiple loaded instances sharing that MVID are unsupported.
- Update 1-64 existing methods with unchanged signature, attributes and parameters.
  Local-free methods and the narrow primitive-local profile below are supported.
  Re-emitted existing parameter rows must
  belong to an updated baseline method and retain their sequence, name and
  attributes; defaults and marshalling remain unsupported. Re-encoded signatures
  may resolve to the same nongeneric primitive/named types only when their full
  type and assembly identities match. Generic, array, pointer, byref, modifier
  and TypeSpec signature changes are not inferred. Structural, async/state-machine and local
  lifetime edits are unsupported. Metadata generation/MVID/EnC IDs and matching
  portable-PDB method maps are checked. The caller must not submit compilation
  failures or rude edits as deltas.
- A re-emitted custom-attribute row must already exist in the baseline and
  retain its exact parent and serialized value. Its parent must be an updated
  existing method or one of that method's baseline parameters. Constructor
  MemberRefs may be re-encoded only when their full declaring type/assembly
  identity, `.ctor` name and instance `void` signature resolve equivalently
  through the owning metadata generations. Added, removed, changed, unowned
  or ambiguously mapped rows reject. Local MethodDef constructors, TypeSpec
  parents and unproved constructor signature forms remain unsupported. This
  admits the compiler's unchanged nullable-parameter annotation, not arbitrary
  attribute edits or nullable declaration changes.
- Primitive-local updates require an actual held module-wide lease, including
  when the method signature and named locals are unchanged. Both adapter and
  native owner reject an unleased application with
  `HotReloadLeaseRequiredForLocals`. `Prepare` alone establishes no execution
  exclusion. There are no new wire fields or acquire/status/release shapes.
  Producers must use the matching increment, not infer this admission profile
  merely from `hotReload-v1` or `hotReload-lease-v1`.
- For this profile, retain the exact existing primitive storage-slot/type prefix
  and unique named local indices/names in one unchanged whole-method scope.
  Canonical CLI primitive signatures (Boolean through Double, plus String) are
  supported, with 1-256 slots. New storage may only append primitive slots that
  are not exposed as named locals; absence of a name does not prove a slot is
  compiler-generated. No live local is remapped: acquisition proves the entire
  module inactive before application. Added/removed/renamed named locals,
  changed existing types/indices, nested/changed scopes, local constants,
  hidden/custom-debug local identities, unowned/ambiguous PDB rows and complex
  signatures are outside this profile. Baseline and updated bodies must
  initialize locals, have unchanged IL extent and contain no exception sections.
  The updated IL and PDB must identify the same new local-signature row.
  Delta PDB scope owners are resolved as generation-local method rows, not
  aggregate method tokens. Storage-layout generations, like symbols, commit only
  after a correlated `Applied`; rejection/disposal cannot advance them.
- Every thread's complete managed chains/frames must be inspectable within the
  16,384-entry scan bound. If an updated method is active, reject the edit
  **before** `ApplyChanges`: active-statement/function remapping is unsupported.
  Failed inspection reports the failing operation and HRESULT; an uninspectable
  managed frame is not silently skipped or treated as an inactive method.
  The only non-method exception is a public `ICorDebugInternalFrame` M2U/U2M
  transition marker that does not implement `ICorDebugILFrame` and whose token
  and function lookups both report `CORDBG_E_CODE_NOT_AVAILABLE`. Its managed
  caller is still scanned. Other marker kinds and unknown frames reject.
- Metadata + IL + delta PDB are at most 96 KiB, encoded as canonical base64.
  The complete native request, including symbols, must fit the existing
  256 KiB frame limit. There are at most 32 committed generations per module;
  start a fresh process for further updates.
- The runtime must report the actual expected `ICorDebugCode` version before
  and after application. Version numbers are never spoofed. Older symbol
  generations remain distinct; frames use their own code version.
- Existing source requests in the edited module become unverified. Reissue
  `setBreakpoints` against the new source; old IL offsets are never reused.
  Source checksums must match the selected PDB generation. Stack output omits
  a source/line and labels it changed/unavailable when the file no longer
  matches, rather than presenting a misleading old mapping.
- CoreCLR refuses detach after EnC (`CORDBG_E_DETACH_FAILED_ON_ENC`).
  After a successful edit, `detach` and `disconnect` with
  `terminateDebuggee: false` are refused. Terminating/disconnecting/losing the
  connection exits the owned updated target; it does not pretend to detach.
  This also means an edited embedded application is not left running after its
  debugger owner closes.

No runtime metadata-update handlers are invoked. Apps requiring cache refresh,
UI reconstruction or other `MetadataUpdateHandler` behavior are outside this
boundary. DevFlow and UI update effects require separate actual-app evidence.
Any future handler-notification integration must report notification failures
separately: they cannot turn an already applied debugger delta into a safe
rejection or justify retaining its old compiler baseline.

## DAP extension requests

After `launch.remote` connects, `dotnet/info` reports `sessionId`,
`framingVersion` (1), `remote.modelVersion` (7), and the authenticated
`remote.features`. Require both `hotReload-v1` and `hotReload-lease-v1` before
using a held lease. The pinned Android RC1 and arm64 `11.0.0` GA profiles,
Mac Catalyst arm64 `11.0.0` GA, and the pinned native hosts (macOS arm64 RC1
and GA, Linux RC1) can advertise both. Ordinary desktop `launch`/`attach`
do not expose this handshake. Use the matching model-7 agent and exact
runtime, DBI, and DAC assets.

`dotnet/hotReloadStatus` returns:

```json
{
  "sessionId": "<current non-secret session generation>",
  "status": {
    "version": 1,
    "state": "Enabled",
    "modules": [{
      "id": "<loaded module id>",
      "mvid": "<32 uppercase hexadecimal characters in GUID byte order>",
      "loadGeneration": 4294967297,
      "generation": 0,
      "jitFlags": 7,
      "enabled": true,
      "blocker": null
    }]
  }
}
```

`Disabled` means launch did not opt in. `Enabled` is configuration state, not a
promise every module loaded or passed its individual EnC checks.
`RestartRequired` is terminal; no continue, step or further apply is allowed.

Submit `dotnet/applyHotReload` with:

```json
{
  "version": 1,
  "sessionId": "<status sessionId>",
  "moduleId": "<status module id>",
  "loadGeneration": 4294967297,
  "mvid": "<status mvid>",
  "generation": 0,
  "updateId": "<32 hexadecimal digits identifying this edit>",
  "metadata": "<base64 metadata delta>",
  "il": "<base64 IL delta>",
  "pdb": "<base64 portable-PDB delta>"
}
```

The response echoes `updateId`, `disposition`, `generation`, and an optional
`message`. DAP success means the operation produced an acknowledgment, **not**
that the edit was applied:

| Disposition | Compiler baseline action | Runtime |
| --- | --- | --- |
| `Applied` | Commit exactly this pending baseline; generation increments by one. | Still stopped; symbols and actual code version were verified. Explicit continue is separate. |
| `Rejected` | Discard the pending edit; retain the previous baseline/generation. | No application was attempted; still stopped. |
| `RestartRequired` | Discard the entire compiler chain; restart with a fresh baseline/process. | May be partially changed/invalid; never resume. Target is terminated. |

Validation errors before native submission return an ordinary DAP error: no
application was attempted. A missing, canceled, mismatched or unusable runtime
acknowledgment is **uncertain**, never equivalent to `Rejected`. The adapter
returns `RestartRequired` where possible and closes/terminates that generation.
Never retry an uncertain edit or infer commit from a later status call.

The internal native request sends only bounded metadata/IL bytes and the
host-parsed, versioned symbol descriptors. PDB parsing and pending symbol chains
live on the host. Native application, stack validation, breakpoint invalidation
and acknowledgment run on the existing sole execution owner.

## Held execution/update lease

The additional `hotReload-lease-v1` capability is offered on the exact
native-host and Android CoreCLR profiles. It is intended for a producer that must exclude
all execution and competing updates of one module from before opening or
preparing its compiler session through acknowledgment or discard.

At an ordinary synchronized stop, call `dotnet/acquireHotReloadLease`:

```json
{
  "version": 1,
  "sessionId": "<status sessionId>",
  "moduleId": "<status module id>",
  "loadGeneration": 4294967297,
  "mvid": "<status mvid>",
  "generation": 0
}
```

The adapter supplies the current native stop. The response is:

```json
{
  "sessionId": "<same sessionId>",
  "lease": {
    "id": 4294967300,
    "stop": 4294967299,
    "moduleId": "<same module id>",
    "loadGeneration": 4294967297,
    "mvid": "<same mvid>",
    "generation": 0,
    "isHeld": true,
    "hasCompleteStackInformation": true,
    "activeMethodTokens": []
  }
}
```

Acquisition enumerates the runtime's complete thread inventory, not merely
threads previously observed in callbacks or DAP's selected thread. It inspects
all managed chains/frames within the shared scan bound and rejects **any**
frame in the module, including an unedited method. Unknown/partial enumeration
or a non-quiescent process refuses admission. The sole execution owner then
holds a process-wide stop, stronger than module-only execution exclusion.
Continue, step, configuration changes, another acquisition and a competing
unleased update are refused; callback pumping cannot resume the process.
The existing Android provider, authenticated target endpoint and generated
model carry the same operations; no separate Android update socket or
diagnostic application control export is introduced.

Add `"leaseId": <lease.id>` to `dotnet/applyHotReload`. There is at most one
successful application per lease. A rejected edit has not consumed it.
`dotnet/hotReloadLeaseStatus` takes
`{ "sessionId": "<same sessionId>", "leaseId": <lease.id> }` and returns
the same `{ sessionId, lease }` shape. After `Applied`, `lease.generation`
remains the **acquisition** generation; ordinary module status has advanced.
Finish the producer's commit/discard or terminal outcome reporting while the
lease is held, then call `dotnet/releaseHotReloadLease` with the same arguments.
Release returns null and **never resumes**. Continue is a separate operation.
Released/lost IDs cannot reacquire; release a valid lease before a fresh
acquisition. Stale identity or uncertain/lost status is not evidence of a held
lease. Loss of quiescence invalidates the session; transport loss, cancellation
or owned termination while held cannot detach/resume the target.
Polling revalidates the held stop/module/generation instead of pumping runtime
callbacks. Application rechecks the held lease at the mutation edge and observes
cancellation around native calls, before application and after its return.
Cancellation after possible mutation is terminal uncertainty, never a reusable
rejection. A lost lease stays lost even if external conditions later look valid.
The existing 20-second native-owner watchdog terminates the owned target if a
runtime call stalls; this is not a promise of cancellable private CLR calls.

The Android lifecycle requires an owned, exclusively controlled application
installation. Its existing provider uses package-level stop/uninstall and owned
ADB routes, not an atomic PID-bound concurrent-package shutdown protocol.
After an abrupt adapter crash, native held-lease loss still exits the owning
app, but an external owner must clean its abandoned installation/routes.
Neither the capability nor the fixture proves arbitrary concurrent device
or package ownership safe.

The lease binds the session/runtime instance, exact module/load generation,
MVID, stop and acquisition generation. It does **not** hash loaded memory or
attest the loaded PE bytes. A producer requiring a PE SHA-256 must separately
establish a trusted exact-artifact/deployment boundary; catalog or on-disk
hashes must not be presented as observed loaded-image hashes.

## Validation and evidence boundaries

```sh
dotnet run --project tests/DncDbg.RemoteTests -c Release -- \
  --hot-reload-contracts build/hot-reload-contracts
python3 src/DncDbg.Remote.Target/build.py --test-host
dotnet run --project tests/DncDbg.NativeHostTests -c Release -- --case hot-reload
```

The first creates two genuine Roslyn delta generations and tests symbol
prepare/commit/discard, correlation, bounds and source checksums. It also
admits two local-free instance-handler generations with unchanged parameters,
rejects renamed/defaulted/attributed parameter rows and altered signature type
or assembly identities. Primitive-local fixtures exercise two generations,
rejected versus applied layout commits, real compiler local
rename/type/removal/addition/nested-scope edits and adversarial signature,
scope, slot, name, initialization, extent and PDB/IL-identity mutations.
Nullable-handler fixtures additionally re-emit unchanged attributes over two
generations. Genuine compiler attribute addition/annotation removal and
adversarial parent, constructor, value, membership, assembly and map changes
reject without committing symbols.
These compiler/symbol checks do not claim the separate SDK producer ran.
Native fakes
cover load flags, stale protocol/stop/module generations, replay and invalid
session control. They also cover missing lease negotiation, poll-detected
quiescence loss, unload, cancellation/queued callbacks arriving after preflight,
cancellation after actual application and permanent refusal after loss.
Faults injected into these fakes are not real-runtime cancellation evidence.

The native-host gate uses the ordinary agent and Release DAP adapter on direct
and real TCP-proxy paths. It executes 41 -> 42 -> 43 in the same attached process,
verifies real code versions, new-source breakpoint hits and stack locations,
rejects an active-method edit, rejects stale handles/session IDs, and verifies
owned termination without an unsupported detach. Both routes also exercise
two generations under actual held leases, execution/competing-update exclusion,
fixed acquisition generation after apply, and real owned termination or tunnel
loss while held. Cleanup verifies that no owned target or credentials remain.
It is also included in the
full native-host suite. The exact macOS arm64 RC1 and `11.0.0` GA runtimes were
exercised. A GA run selects `--runtime-directory PATH/11.0.0 --case hot-reload`
in the native-host runner. On the GA iOS simulator, a real module-load callback
set and read back flags 7, but the held-lease check returned
`HotReloadStackUnavailable` at a MAUI source breakpoint. No update was applied;
the Simulator profile does not advertise either Hot Reload feature.
The signed GA Mac Catalyst MAUI fixture hit the same source breakpoint, read
back flags 7, acquired a held lease and applied a delta that changed the
running app's result from 41 to 42 without changing its PID. Both features
are advertised for that exact Catalyst profile.

`--case primitive-locals` selects the two-generation nullable instance-handler
gate on both routes. It retains the page, executes 1/tap:1 -> 3/tap:3 ->
6/tap:6, checks updated breakpoints/stacks and actual primitive/string values at
two IL offsets, and refuses unleased/active updates and stale handles. The
test-only `--primitive-local-deltas DIRECTORY` accepts an explicitly supplied
owned fixture bundle instead of generating it; it does not compile an arbitrary
project or add a product delta producer.

A separate macOS arm64 RC1 run used the exact baseline PE/PDB and first delta
from an SDK-built nullable handler with ordinary analyzers and System.Text.Json
generators retained, without rewriting metadata, PDB or source. Both routes
executed 1/tap:1 -> 3/tap:3 with `increment == 2`, new-generation breakpoints,
stacks/scopes and stale-handle refusals. Its existing primitive storage grew
from two to three slots while retaining the named slot. An actual SDK/XAML MAUI
payload with an unchanged primitive local also passed offline admission, but
was not executed on Android in this increment. These are controlled staged-file
deployment proofs, not observed loaded-image hashes, general local remapping,
automatic UI notification or complete producer integration.

For the explicit Android test fixture only, pass
`-p:DncDbgHotReloadAssets=/absolute/generated/fixture/directory` when building
`DncDbg.MauiTestApp`. This embeds the generated baseline module and copies its
matching PE/PDB into the host symbol assets. Its authenticated `snapshot`
scenario then executes the module and reports the value and attached state.
This is test scenario control, never a delta-application side channel.
The Android arm64 GA DAP contract test verifies authenticated capability
discovery over the normal provider using an isolated fake. Actual lease
acquisition, delta execution, and DevFlow effects on that profile still
require a real Android run; neither the fake nor the native-host gate qualifies
them.

A historical **model-6** isolated real Android qualification exercised the exact
`11.0.0-rc.1.26425.128` CoreCLR runtime on Android arm64, API 37.1 with 16 KiB
pages. The ordinary model-6 DAP adapter and native agent applied two genuine
compiler delta generations: the same attached process executed 41 -> 42 -> 43.
Load-time EnC flags were verified as 7. Reissued breakpoints hit the updated
method and stacks mapped its portable-PDB source at line 5, then moved line 6.
An active-method edit was rejected before mutation; stale physical source and
stale frame/session handles were refused. Nonterminating disconnect after EnC
was refused, and owned termination removed the app and its routes.

The first Android attempt exposed `CORDBG_E_CODE_NOT_AVAILABLE` while checking
an internal transition frame's method token. The narrow public M2U/U2M
non-method classification described above resolved that rejection; unrelated
inspection failures still reject rather than skipping managed evidence.

In that same qualification, an independently supplied DevFlow
`0.1.0-preview.12.26421.1` agent/broker and real CLI read the exact updated result
label at all three values, with registration tied to the attached app PID.
The fixture explicitly invokes the changed method and refreshes the label:
this is **not** automatic metadata-update-handler or UI-reconstruction support.
The qualification used session-owned copies, a private ADB server and the
broker's Host-rewriting loopback relay; it did not use a delta-application
diagnostic export. These results qualify this exact fixture/profile only.

A separate **model-7** qualification rebuilt matching native/managed agents,
adapter, APK and integrity manifests on that exact Android profile. Two fresh
processes each executed 41 -> 42 -> 43 through real native-owner leases. Complete
runtime module-stack admission, continue/next/restart and competing-update
refusals, correlated Applied acknowledgments, fixed acquisition generations,
explicit non-resuming release, active-module acquire refusal, source-checksum
and stale-handle refusals, new-source breakpoints/stacks at lines 5/6 and actual
DevFlow labels were exercised. An additional lease in the second process was
held when only its adapter was abruptly killed. The native owner logged its
held-lease exit and the target died before external stop/cleanup. Owned
installation/routes/helpers were subsequently cleaned and reaped.

These are controlled precompiled no-local fixture deltas in a real MAUI shell,
not proof that an arbitrary MAUI project can produce an admitted compiler delta,
that a native device producer prepares under the lease, or that a loaded-image
PE hash was measured. Android x64 remains unqualified by these arm64 runs.
They do not establish arbitrary Android, MAUI or host-CLI integration, and
DevFlow is not a dependency of this debugger protocol. Runtime application
does not imply automatic metadata-handler notification or UI reconstruction.

The contribution was also applied cleanly to upstream
`03d53e42106342cc33e1336a7d368abb041f9e5c` in a separate source snapshot. Adapter
build, managed transport/profile, genuine compiler/symbol and native fake
contracts passed there. The real runtime/device proofs above retain the
prototype base `aae6894abb5813294c95f98b7227a280ecdab28e`; source/build
compatibility does not device-qualify the newer upstream revision.
