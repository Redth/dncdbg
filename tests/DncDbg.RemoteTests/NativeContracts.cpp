// Host contract fakes only: no CoreCLR, DBI, DAC, or private export is loaded.
#include "../../src/DncDbg.Remote.Target/Bootstrap.cpp"
#include <thread>
#include <iostream>
#include <cmath>
#include <limits>
#include <type_traits>

namespace {
int checks = 0;
void Check(bool valid, const char* name) {
    if (!valid) throw std::runtime_error(name);
    ++checks;
    std::cout << "PASS: " << name << '\n';
}
struct Fake final : Controller {
    uint32_t refs = 1;
    std::atomic<int> continues{0};
    std::atomic<int> stops{0}, detaches{0};
    Bool running = 0, queued = 0;
    HResult threadResult = 0;
    Enum* runtimeThreads = nullptr;
    HResult QueryInterface(const Guid&, void**) override { return Fail; }
    uint32_t AddRef() override { return ++refs; }
    uint32_t Release() override { return --refs; }
    HResult Stop(uint32_t) override { ++stops; return 0; }
    HResult Continue(Bool) override { ++continues; return 0; }
    HResult IsRunning(Bool* value) override { *value = running; return 0; }
    HResult HasQueuedCallbacks(void*, Bool* value) override { *value = queued; return 0; }
    HResult EnumerateThreads(void** value) override {
        if (threadResult != 0) return threadResult;
        if (runtimeThreads) { runtimeThreads->Reset(); runtimeThreads->AddRef(); }
        *value = runtimeThreads; return 0;
    }
    HResult SetAllThreadsDebugState(uint32_t, void*) override { return 0; }
    HResult Detach() override { ++detaches; return 0; }
    HResult Terminate(uint32_t) override { return 0; }
    HResult CanCommitChanges(uint32_t, Unknown**, Unknown**) override { return 0; }
    HResult CommitChanges(uint32_t, Unknown**, Unknown**) override { return 0; }
};
template<class T> struct FakeRef : T {
    uint32_t refs = 1;
    HResult QueryInterface(const Guid&, void**) override { return Fail; }
    uint32_t AddRef() override { return ++refs; }
    uint32_t Release() override { return --refs; }
};
struct Debugger final : FakeRef<CorDebug> {
    HResult Initialize() override { return 0; }
    HResult Terminate() override { return 0; }
    HResult SetManagedHandler(Unknown*) override { return Fail; }
    HResult SetUnmanagedHandler(Unknown*) override { return Fail; }
    HResult CreateProcess(const char16_t*, char16_t*, void*, void*, Bool, uint32_t, void*, const char16_t*, void*, void*, uint32_t, Controller**) override { return Fail; }
    HResult DebugActiveProcess(uint32_t, Bool, Controller**) override { return Fail; }
};
struct Primitive final : FakeRef<GenericValue> {
    uint32_t type, size;
    uint64_t bits = 0;
    template<class T> Primitive(uint32_t type, T value) : type(type), size(sizeof(T)) { std::memcpy(&bits, &value, sizeof(T)); }
    HResult QueryInterface(const Guid& id, void** result) override {
        if (std::memcmp(&id, &GenericValueId, sizeof(id))) return Fail;
        *result = this; AddRef(); return 0;
    }
    HResult GetType(uint32_t* result) override { *result = type; return 0; }
    HResult GetSize(uint32_t* result) override { *result = size; return 0; }
    HResult GetAddress(uint64_t*) override { return Fail; }
    HResult CreateBreakpoint(Unknown**) override { return Fail; }
    HResult GetValue(void* result) override { std::memcpy(result, &bits, size); return 0; }
    HResult SetValue(void*) override { return Fail; }
};
struct Array final : FakeRef<ArrayValue> {
    uint32_t count = 150;
    uint32_t rank = 1, lower = 0, elementReads = 0;
    Primitive child{8, int32_t{0}};
    HResult QueryInterface(const Guid& id, void** result) override {
        if (std::memcmp(&id, &ArrayValueId, sizeof(id))) return Fail;
        *result = this; AddRef(); return 0;
    }
    HResult GetType(uint32_t* result) override { *result = 0x1d; return 0; }
    HResult GetSize(uint32_t* result) override { *result = 8; return 0; }
    HResult GetAddress(uint64_t*) override { return Fail; }
    HResult CreateBreakpoint(Unknown**) override { return Fail; }
    HResult IsValid(Bool* result) override { *result = 1; return 0; }
    HResult CreateRelocBreakpoint(Unknown**) override { return Fail; }
    HResult GetElementType(uint32_t* result) override { *result = 8; return 0; }
    HResult GetRank(uint32_t* result) override { *result = rank; return 0; }
    HResult GetCount(uint32_t* result) override { *result = count; return 0; }
    HResult GetDimensions(uint32_t, uint32_t*) override { return Fail; }
    HResult HasBaseIndicies(Bool* result) override { *result = lower != 0; return 0; }
    HResult GetBaseIndicies(uint32_t size, uint32_t* result) override {
        std::fill(result, result + size, lower); return 0;
    }
    HResult GetElement(uint32_t, uint32_t*, Value**) override { return Fail; }
    HResult GetElementAtPosition(uint32_t index, Value** result) override {
        ++elementReads;
        if (index >= count) return Fail;
        child.bits = index; child.AddRef(); *result = &child; return 0;
    }
};
struct ExceptionMetadata final : FakeRef<MetadataImport> {
    std::u16string name = u"System.InvalidOperationException";
    void CloseEnum(void*) override {}
    HResult CountEnum(void*, uint32_t*) override { return Fail; }
    HResult ResetEnum(void*, uint32_t) override { return Fail; }
    HResult EnumTypeDefs(void**, uint32_t*, uint32_t, uint32_t*) override { return Fail; }
    HResult EnumInterfaceImpls(void**, uint32_t, uint32_t*, uint32_t, uint32_t*) override { return Fail; }
    HResult EnumTypeRefs(void**, uint32_t*, uint32_t, uint32_t*) override { return Fail; }
    HResult FindTypeDefByName(const char16_t*, uint32_t, uint32_t*) override { return Fail; }
    HResult GetScopeProps(char16_t*, uint32_t, uint32_t* count, Guid* mvid) override {
        *count = 0; *mvid = {}; return 0;
    }
    HResult GetModuleFromScope(uint32_t*) override { return Fail; }
    HResult GetTypeDefProps(uint32_t, char16_t* result, uint32_t capacity, uint32_t* count, uint32_t*, uint32_t*) override {
        if (capacity <= name.size()) return Fail;
        std::copy(name.begin(), name.end(), result); result[name.size()] = 0;
        *count = static_cast<uint32_t>(name.size() + 1); return 0;
    }
};
struct ExceptionModule : FakeRef<Module> {
    ExceptionMetadata metadata;
    HResult GetProcess(Controller**) override { return Fail; }
    HResult GetBaseAddress(uint64_t*) override { return Fail; }
    HResult GetAssembly(Unknown**) override { return Fail; }
    HResult GetName(uint32_t, uint32_t*, char16_t*) override { return Fail; }
    HResult EnableJITDebugging(Bool, Bool) override { return Fail; }
    HResult EnableClassLoadCallbacks(Bool) override { return Fail; }
    HResult GetFunctionFromToken(uint32_t, Function**) override { return Fail; }
    HResult GetFunctionFromRVA(uint64_t, Function**) override { return Fail; }
    HResult GetClassFromToken(uint32_t, Unknown**) override { return Fail; }
    HResult CreateBreakpoint(Unknown**) override { return Fail; }
    HResult GetEditAndContinueSnapshot(Unknown**) override { return Fail; }
    HResult GetMetaDataInterface(const Guid&, Unknown** result) override { metadata.AddRef(); *result = &metadata; return 0; }
};
struct ExceptionClass final : FakeRef<Class> {
    ExceptionModule module;
    HResult GetModule(Module** result) override { module.AddRef(); *result = &module; return 0; }
    HResult GetToken(uint32_t* result) override { *result = 0x02000001; return 0; }
    HResult GetStaticFieldValue(uint32_t, Frame*, Value**) override { return Fail; }
};
struct ExceptionValue final : FakeRef<ObjectValue> {
    ExceptionClass klass;
    HResult QueryInterface(const Guid& id, void** result) override {
        if (std::memcmp(&id, &ObjectValueId, sizeof(id))) return Fail;
        *result = this; AddRef(); return 0;
    }
    HResult GetType(uint32_t* result) override { *result = 0x12; return 0; }
    HResult GetSize(uint32_t* result) override { *result = 8; return 0; }
    HResult GetAddress(uint64_t*) override { return Fail; }
    HResult CreateBreakpoint(Unknown**) override { return Fail; }
    HResult GetClass(Class** result) override { klass.AddRef(); *result = &klass; return 0; }
    HResult GetFieldValue(Class*, uint32_t, Value**) override { return Fail; }
};
struct ExceptionThread : FakeRef<Thread> {
    ExceptionValue exception;
    HResult GetProcess(Controller**) override { return Fail; }
    HResult GetID(uint32_t* result) override { *result = 7; return 0; }
    HResult GetHandle(void**) override { return Fail; }
    HResult GetAppDomain(AppDomain**) override { return Fail; }
    HResult SetDebugState(uint32_t) override { return Fail; }
    HResult GetDebugState(uint32_t*) override { return Fail; }
    HResult GetUserState(uint32_t*) override { return Fail; }
    HResult GetCurrentException(Value** result) override { exception.AddRef(); *result = &exception; return 0; }
    HResult ClearCurrentException() override { return Fail; }
    HResult CreateStepper(Unknown**) override { return Fail; }
    HResult EnumerateChains(Unknown**) override { return Fail; }
    HResult GetActiveChain(Unknown**) override { return Fail; }
    HResult GetActiveFrame(Frame**) override { return Fail; }
};
struct NativeBreakpoint final : FakeRef<Breakpoint> {
    int activations = 0, deactivations = 0;
    HResult QueryInterface(const Guid& id, void** result) override {
        if (std::memcmp(&id, &UnknownId, sizeof(id))) return Fail;
        *result = this; AddRef(); return 0;
    }
    HResult Activate(Bool active) override { active ? ++activations : ++deactivations; return 0; }
    HResult IsActive(Bool* result) override { *result = activations > deactivations; return 0; }
};
struct BreakpointCode final : FakeRef<Code> {
    std::deque<NativeBreakpoint> created;
    uint32_t version = 1;
    HResult IsIL(Bool*) override { return Fail; }
    HResult GetFunction(Function**) override { return Fail; }
    HResult GetAddress(uint64_t*) override { return Fail; }
    HResult GetSize(uint32_t*) override { return Fail; }
    HResult GetCode(uint32_t, uint32_t, uint32_t, uint8_t*, uint32_t*) override { return Fail; }
    HResult GetVersionNumber(uint32_t* result) override { *result = version; return 0; }
    HResult CreateBreakpoint(uint32_t offset, Breakpoint** result) override {
        if (offset != 3) return Fail;
        created.emplace_back(); created.back().AddRef(); *result = &created.back(); return 0;
    }
};
struct BreakpointFunction final : FakeRef<Function> {
    BreakpointCode code;
    HResult GetModule(Module**) override { return Fail; }
    HResult GetClass(Unknown**) override { return Fail; }
    HResult GetToken(uint32_t*) override { return Fail; }
    HResult GetILCode(Code** result) override { code.AddRef(); *result = &code; return 0; }
    HResult GetNativeCode(Code**) override { return Fail; }
    HResult CreateBreakpoint(Breakpoint**) override { return Fail; }
    HResult GetLocalVarSigToken(uint32_t*) override { return Fail; }
    HResult GetCurrentVersionNumber(uint32_t*) override { return Fail; }
};
struct BreakpointModule : ExceptionModule {
    BreakpointFunction function;
    HResult QueryInterface(const Guid& id, void** result) override {
        if (std::memcmp(&id, &UnknownId, sizeof(id))) return Fail;
        *result = this; AddRef(); return 0;
    }
    HResult GetName(uint32_t size, uint32_t* count, char16_t* result) override {
        const std::u16string name = u"fixture.dll";
        if (size <= name.size()) return Fail;
        std::copy(name.begin(), name.end(), result); result[name.size()] = 0;
        *count = name.size() + 1; return 0;
    }
    HResult GetFunctionFromToken(uint32_t token, Function** result) override {
        if (token != 0x06000001) return Fail;
        function.AddRef(); *result = &function; return 0;
    }
};
Json BreakpointRequest() {
    Json point{{"Offset", 3}, {"Source", "fixture.cs"}, {"Line", 42}, {"Checksum", "AA"}, {"Algorithm", "SHA256"}};
    Json method{{"Token", 0x06000001}, {"Name", "Fixture.Run"}, {"Variables", Json::array()}, {"Points", Json::array({point})}};
    Json module{{"Mvid", std::string(32, '0')}, {"Name", "fixture"},
        {"Types", Json::array()}, {"Methods", Json::array({method})}};
    ModelConfigure({{"Modules", Json::array({module})}});
    return {{"Source", "fixture.cs"}, {"Lines", {42}}, {"Locations", Json::array({
        {{"Mvid", std::string(32, '0')}, {"MethodToken", 0x06000001}, {"IlOffset", 3}}})}};
}
void ModuleReloadChecks() {
    Fake controller;
    BreakpointModule module;
    Json request = BreakpointRequest();
    Check(!ModelSetBreakpoints(request)[0].at("Verified").get<bool>(), "source request is pending before its module loads");
    handler.LoadModule(&controller, &module); Pump();
    Json first = remoteEvents[0].at("Module");
    Check(module.function.code.created.size() == 1, "initial module load binds the existing source request");
    handler.UnloadModule(&controller, &module); Pump();
    Check(module.function.code.created[0].refs == 1, "module unload releases its native breakpoint without retaining a stale binding");
    Check(module.function.code.created[0].deactivations == 0, "module unload never calls a neutered native breakpoint");
    Check(remoteEvents.back().at("Kind") == "breakpoint" && !remoteEvents.back().at("Breakpoint").at("Verified").get<bool>(),
          "last matching module unload truthfully marks the retained source request pending");
    handler.LoadModule(&controller, &module); Pump();
    Check(module.function.code.created.size() == 2, "same module identity reloaded receives the existing source breakpoint");
    Json last;
    for (auto& event : remoteEvents) if (event.at("Kind") == "module") last = event.at("Module");
    Check(last.at("Id") != first.at("Id") && last.at("Generation") > first.at("Generation"),
          "reload publishes a fresh module identity/load generation");
    ModelDeactivateBreakpoints(); ModelCleanup();
    Check(module.refs == 1 && module.function.refs == 1 && module.function.code.refs == 1 &&
          module.function.code.created[1].refs == 1, "reload cleanup releases every module/function/code/breakpoint lease");
}
void ModuleContextChecks() {
    Fake controller;
    ExceptionThread thread;
    BreakpointModule first, second;
    Json request = BreakpointRequest();
    handler.LoadModule(&controller, &first); handler.LoadModule(&controller, &second); Pump();
    Check(ModelSetBreakpoints(request)[0].at("Verified") && first.function.code.created.size() == 1 &&
          second.function.code.created.size() == 1, "two already-loaded instances with the same MVID each get a native breakpoint");
    for (auto* module : {&first, &second}) {
        handler.Breakpoint(&controller, &thread, &module->function.code.created[0]); Pump();
        Check(StopDescription().at("HitBreakpoints")[0].at("Source") == "fixture.cs" &&
              StopDescription().at("HitBreakpoints")[0].at("Line") == 42,
              "both simultaneous module instances report the same source-request stop identity");
        ContinueStop();
    }
    handler.LoadModule(&controller, &first); Pump();
    Check(first.function.code.created.size() == 1 && modelModules.size() == 2,
          "duplicate load callbacks create neither duplicate module events nor native bindings");
    size_t before = remoteEvents.size();
    handler.UnloadModule(&controller, &first); handler.UnloadModule(&controller, &first); Pump();
    Check(first.function.code.created[0].refs == 1 && second.function.code.created[0].refs == 2,
          "unloading one context releases only that context's binding");
    handler.Breakpoint(&controller, &thread, &second.function.code.created[0]); Pump();
    Check(stoppedController && StopDescription().at("HitBreakpoints")[0].at("Line") == 42,
          "the surviving context still stops after its sibling unloads");
    ContinueStop();
    Check(remoteEvents.size() == before + 1 && remoteEvents.back().at("Kind") == "moduleRemoved",
          "unload leaves the surviving request verified and duplicate unload emits no stale event");
    handler.LoadModule(&controller, &first); Pump();
    Check(first.function.code.created.size() == 2 && second.function.code.created.size() == 1,
          "later reload binds again without duplicating a surviving context");
    ModelDeactivateBreakpoints(); ModelCleanup();
    Check(first.refs == 1 && second.refs == 1 && second.function.code.created[0].refs == 1,
          "multiple-context cleanup releases each binding exactly once");
}
void ModuleCallbackChecks() {
    Fake controller;
    ExceptionThread thread;
    BreakpointModule module;
    Json request = BreakpointRequest();
    ModelSetBreakpoints(request);
    handler.LoadModule(&controller, &module); Pump();
    NativeBreakpoint& old = module.function.code.created.front();
    handler.UnloadModule(&controller, &module);
    handler.Breakpoint(&controller, &thread, &old); Pump();
    Check(!stoppedController && old.refs == 1, "late breakpoint callback after unload cannot create a stale stop");
    handler.LoadModule(&controller, &module); Pump();
    NativeBreakpoint& active = module.function.code.created.back();
    handler.Breakpoint(&controller, &thread, &active); Pump();
    Json description = StopDescription();
    Check(description.contains("HitBreakpoints") && description.at("HitBreakpoints").size() == 1 &&
          description.at("HitBreakpoints")[0].at("Source") == "fixture.cs" &&
          description.at("HitBreakpoints")[0].at("Line") == 42,
          "native stop identifies the stable source request rather than a module or native binding");
    ContinueStop();
    ModelSetBreakpoints(request);
    handler.Breakpoint(&controller, &thread, &active); Pump();
    Check(!stoppedController, "replaced binding callbacks cannot stop a later source request");
    ModelDeactivateBreakpoints(); ModelCleanup();
    Check(controller.refs == 1 && thread.refs == 1 && old.refs == 1 && active.refs == 1,
          "stale and active callback breakpoint references are consumed exactly once");
}
struct StackFunction final : FakeRef<Function> {
    ExceptionModule module;
    Module* actualModule = nullptr;
    HResult GetModule(Module** result) override {
        *result = actualModule ? actualModule : &module;
        (*result)->AddRef(); return 0;
    }
    HResult GetClass(Unknown**) override { return Fail; }
    HResult GetToken(uint32_t* result) override { *result = 0x06000001; return 0; }
    HResult GetILCode(Code**) override { return Fail; }
    HResult GetNativeCode(Code**) override { return Fail; }
    HResult CreateBreakpoint(Breakpoint**) override { return Fail; }
    HResult GetLocalVarSigToken(uint32_t*) override { return Fail; }
    HResult GetCurrentVersionNumber(uint32_t*) override { return Fail; }
};
struct StackMarker final : FakeRef<InternalFrame> {
    uint32_t kind = 1;
    HResult kindResult = 0;
    HResult GetChain(Unknown**) override { return Fail; }
    HResult GetCode(Code**) override { return Fail; }
    HResult GetFunction(Function**) override { return Fail; }
    HResult GetFunctionToken(uint32_t*) override { return Fail; }
    HResult GetStackRange(uint64_t*, uint64_t*) override { return Fail; }
    HResult GetCaller(Frame**) override { return Fail; }
    HResult GetCallee(Frame**) override { return Fail; }
    HResult CreateStepper(Unknown**) override { return Fail; }
    HResult GetFrameType(uint32_t* result) override { *result = kind; return kindResult; }
};
struct StackFrame final : FakeRef<ILFrame> {
    StackFunction function;
    StackMarker marker;
    Array array;
    uint32_t offset = 0, token = 0x06000001;
    HResult tokenResult = 0, functionResult = 0;
    bool ilAvailable = true, markerAvailable = false;
    HResult QueryInterface(const Guid& id, void** result) override {
        if (!std::memcmp(&id, &ILFrameId, sizeof(id)) && ilAvailable) {
            *result = this; AddRef(); return 0;
        }
        if (!std::memcmp(&id, &InternalFrameId, sizeof(id)) && markerAvailable) {
            marker.AddRef(); *result = &marker; return 0;
        }
        *result = nullptr; return static_cast<HResult>(0x80004002);
    }
    HResult GetChain(Unknown**) override { return Fail; }
    HResult GetCode(Code**) override { return Fail; }
    HResult GetFunction(Function** result) override {
        if (functionResult != 0) return functionResult;
        function.AddRef(); *result = &function; return 0;
    }
    HResult GetFunctionToken(uint32_t* result) override { *result = token; return tokenResult; }
    HResult GetStackRange(uint64_t*, uint64_t*) override { return Fail; }
    HResult GetCaller(Frame**) override { return Fail; }
    HResult GetCallee(Frame**) override { return Fail; }
    HResult CreateStepper(Unknown**) override { return Fail; }
    HResult GetIP(uint32_t* result, uint32_t* mapping) override { *result = offset; *mapping = 0; return 0; }
    HResult SetIP(uint32_t) override { return Fail; }
    HResult EnumerateLocalVariables(Unknown**) override { return Fail; }
    HResult GetLocalVariable(uint32_t, Value** result) override { array.AddRef(); *result = &array; return 0; }
    HResult EnumerateArguments(Unknown**) override { return Fail; }
    HResult GetArgument(uint32_t, Value**) override { return Fail; }
};
template<class T, class Item> struct StackEnum final : FakeRef<T> {
    Item* item = nullptr;
    uint32_t count = 1, cursor = 0;
    bool fail = false;
    HResult endResult = 1;
    HResult Skip(uint32_t) override { return Fail; }
    HResult Reset() override { cursor = 0; return 0; }
    HResult Clone(Unknown**) override { return Fail; }
    HResult GetCount(uint32_t*) override { return Fail; }
    HResult Next(uint32_t, Item** result, uint32_t* fetched) override {
        if (fail && cursor == 140) return Fail;
        *fetched = cursor < count ? 1 : 0;
        if (*fetched) {
            if constexpr (std::is_same_v<Item, Frame>) static_cast<StackFrame*>(item)->offset = cursor;
            ++cursor; item->AddRef(); *result = item;
        }
        return *fetched ? 0 : endResult;
    }
};
struct StackChain final : FakeRef<Chain> {
    StackFrame frame;
    StackEnum<FrameEnum, Frame> entries;
    StackChain() { entries.item = &frame; entries.count = 150; }
    HResult GetThread(Unknown**) override { return Fail; }
    HResult GetStackRange(uint64_t*, uint64_t*) override { return Fail; }
    HResult GetContext(Unknown**) override { return Fail; }
    HResult GetCaller(Chain**) override { return Fail; }
    HResult GetCallee(Chain**) override { return Fail; }
    HResult GetPrevious(Chain**) override { return Fail; }
    HResult GetNext(Chain**) override { return Fail; }
    HResult IsManaged(Bool* result) override { *result = 1; return 0; }
    HResult EnumerateFrames(FrameEnum** result) override { entries.Reset(); entries.AddRef(); *result = &entries; return 0; }
    HResult GetActiveFrame(Frame**) override { return Fail; }
    HResult GetRegisterSet(Unknown**) override { return Fail; }
    HResult GetReason(uint32_t*) override { return Fail; }
};
struct StackThread final : ExceptionThread {
    StackChain chain;
    StackEnum<ChainEnum, Chain> chains;
    HResult enumerateResult = 0;
    StackThread() { chains.item = &chain; }
    HResult EnumerateChains(Unknown** result) override {
        if (enumerateResult != 0) return enumerateResult;
        chains.Reset(); chains.AddRef(); *result = &chains; return 0;
    }
};
void StackChecks() {
    Fake controller;
    StackThread thread;
    catalog = Json::array({{{"Mvid", std::string(32, '0')}, {"Methods", Json::array()}}});
    Enqueue(&controller, &thread, CallbackKind::Pause); Pump();
    for (Json request : {Json::object(), Json{{"Count", 0}}, Json{{"Start", 128}},
                         Json{{"Start", 128}, {"Count", 0}}, Json{{"Start", 128}, {"Count", 10}},
                         Json{{"Start", 149}, {"Count", 10}}, Json{{"Start", 150}}, Json{{"Start", 200}}}) {
        Json result = Stack(request);
        int remaining = std::max(0, 150 - request.value("Start", 0)), count = request.value("Count", 0);
        Check(result.at("TotalFrames") == 150 && result.at("Complete") == true &&
              result.at("Frames").size() == static_cast<size_t>(count ? std::min(count, remaining) : remaining) &&
              (result.at("Frames").empty() || result.at("Frames")[0].at("IlOffset") == request.value("Start", 0)),
              "native omitted/zero/explicit deep stack pages enumerate beyond 128 with truthful totals");
    }
    size_t before = frames.size();
    thread.chain.entries.fail = true;
    bool rejected = false;
    try { Stack({{"Count", 2}}); } catch (const std::runtime_error&) { rejected = true; }
    Check(rejected && frames.size() == before, "late stack enumeration errors never return a partial page or leak handles");
    thread.chain.entries.fail = false;
    thread.chain.entries.count = 5000;
    Json large = Stack({{"Start", 4096}, {"Count", 2}});
    Check(large.at("TotalFrames") == 5000 && large.at("Frames").size() == 2 && large.at("Complete") == true,
          "bounded pages count stacks larger than the handle budget without leasing skipped frames");
    before = frames.size();
    rejected = false;
    try { Stack(Json::object()); }
    catch (const std::runtime_error& error) { rejected = std::strcmp(error.what(), "HandleLimit") == 0; }
    Check(rejected && frames.size() == before, "all-frame requests beyond the handle budget explicitly fail without partial handles");
    thread.chain.entries.count = 16385;
    rejected = false;
    try { Stack({{"Count", 2}}); }
    catch (const std::runtime_error& error) { rejected = std::strcmp(error.what(), "StackLimit") == 0; }
    Check(rejected && frames.size() == before, "runtime stacks beyond the scan limit explicitly fail instead of claiming completeness");
    thread.chain.entries.count = 1;
    thread.chains.count = 150;
    Check(Stack({{"Start", 128}, {"Count", 2}}).at("TotalFrames") == 150,
          "native chain enumeration also continues beyond 128 chains");
    ContinueStop(); ModelCleanup();
    Check(thread.chain.frame.refs == 1 && thread.chain.entries.refs == 1 && thread.chains.refs == 1,
          "deep stack releases frame, chain and enumerator references");
}
void BoundsChecks() {
    Fake controller;
    StackThread thread;
    auto& frame = thread.chain.frame;
    frame.array.lower = 5;
    catalog = Json::array({{{"Mvid", std::string(32, '0')}, {"Methods", Json::array({
        {{"Token", 0x06000001}, {"Name", "DeepScenario"}, {"Points", Json::array()},
         {"Variables", Json::array({{{"Name", "shifted"}, {"Index", 0}, {"Parameter", false}}})}}
    })}}});
    Enqueue(&controller, &thread, CallbackKind::Pause); Pump();
    frame.AddRef(); frames.emplace(9001, &frame);
    for (const char* expression : {"shifted", "shifted[0]", "shifted[5]", "shifted[149]", "shifted[150]"}) {
        bool rejected = false;
        try { ModelEvaluate({{"Frame", 9001}, {"Expression", expression}}); }
        catch (const std::runtime_error& error) { rejected = std::strcmp(error.what(), "UnsupportedArrayBounds") == 0; }
        Check(rejected, "native root and every indexed expression reject lower-bound-five arrays consistently");
    }
    int64_t handle = Lease(&frame.array);
    bool rejected = false;
    try { ModelVariables({{"Handle", handle}, {"Start", 0}, {"Count", 2}}); }
    catch (const std::runtime_error& error) { rejected = std::strcmp(error.what(), "UnsupportedArrayBounds") == 0; }
    Check(rejected && frame.array.elementReads == 0, "native array pages reject bounds before any element read");
    frame.array.lower = 0;
    Check(ModelEvaluate({{"Frame", 9001}, {"Expression", "shifted[5]"}}).at("Value") == "5",
          "native zero-based indexed evaluation remains supported");
    frame.array.rank = 2;
    rejected = false;
    try { ModelEvaluate({{"Frame", 9001}, {"Expression", "shifted[0]"}}); }
    catch (const std::runtime_error& error) { rejected = std::strcmp(error.what(), "UnsupportedArrayRank") == 0; }
    Check(rejected, "native indexed evaluation validates rank before positional access");
    ContinueStop(); ModelCleanup();
    Check(frame.refs == 1 && frame.array.refs == 1 && frame.array.child.refs == 1,
          "bounds rejection releases all frame, array and element references");
}
void FloatingChecks() {
    for (double input : {1e-10, 1.23456789012345, -0.0, std::numeric_limits<double>::infinity(),
                         -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
        Primitive value{13, input};
        std::string text = Describe(&value).at("Value");
        double actual = std::stod(text);
        Check(std::isnan(input) ? std::isnan(actual) : actual == input && std::signbit(actual) == std::signbit(input),
              "native double formatting round-trips magnitude, precision, NaN, infinity and signed zero");
    }
    for (float input : {1e-10f, 1.2345678f, -0.0f, std::numeric_limits<float>::infinity(),
                        -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        Primitive value{12, input};
        std::string text = Describe(&value).at("Value");
        float actual = std::stof(text);
        Check(std::isnan(input) ? std::isnan(actual) : actual == input && std::signbit(actual) == std::signbit(input),
              "native float formatting round-trips magnitude, precision, NaN, infinity and signed zero");
    }
}
void VariableChecks() {
    Fake controller, thread;
    Array array;
    Enqueue(&controller, &thread, CallbackKind::Breakpoint); Pump();
    int64_t handle = Lease(&array);
    for (Json request : {Json{{"Handle", handle}}, Json{{"Handle", handle}, {"Count", 0}}}) {
        Json result = ModelVariables(request);
        Check(result.size() == 150 && result[149].at("Value") == "149",
              "native omitted/zero variable count returns every element of a 150-element array");
    }
    Json result = ModelVariables({{"Handle", handle}, {"Start", 141}, {"Count", 4}});
    Check(result.size() == 4 && result[0].at("Value") == "141" && result[3].at("Value") == "144",
          "native explicit variable pages remain bounded");
    array.count = 1001;
    bool limited = false;
    try { ModelVariables({{"Handle", handle}}); }
    catch (const std::runtime_error& error) { limited = std::strcmp(error.what(), "VariableLimit") == 0; }
    Check(limited, "an all-variables request exceeding the provider limit returns an explicit error, never a partial array");
    Check(ModelVariables({{"Handle", handle}, {"Start", 999}, {"Count", 2}}).size() == 2,
          "large arrays remain accessible through explicit bounded pages");
    ContinueStop();
    Check(array.refs == 1 && array.child.refs == 1, "native array inspection releases all element and array references");
}
int Connect() {
    listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(listener, 1)) throw std::runtime_error("listen");
    socklen_t size = sizeof(address);
    getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size);
    int client = socket(AF_INET, SOCK_STREAM, 0);
    if (connect(client, reinterpret_cast<sockaddr*>(&address), size)) throw std::runtime_error("connect");
    sessionToken = std::string(64, 'a');
    capabilities = R"({"Runtime":"contract","Platform":"test","ManagedDebugging":false,"Blocker":"fake"})";
    state.store(1); cancel.store(false); exited.store(false); ownerFinished.store(false); cleaning = false;
    return client;
}
void Send(Wire& wire, int64_t sequence, int operation, Json body, int version = 1) {
    Json request{{"Version", version}, {"Sequence", sequence}, {"Operation", operation}, {"Body", body}};
    std::string text = request.dump();
    uint32_t header[]{0x31434e44, static_cast<uint32_t>(text.size())};
    wire.Transfer(header, 8, true);
    wire.Transfer(text.data(), text.size(), true);
}
void ExceptionChecks() {
    Fake controller;
    ExceptionThread thread;
    Debugger debugger;
    int fd = Connect();
    debugger.AddRef(); debug = &debugger;
    std::thread owner(Run, nullptr);
    Wire wire{fd, [] {}, Clock::now() + std::chrono::seconds(5)};
    Send(wire, 1, 1, {{"Token", std::string(64, 'a')}}); wire.Read();
    Send(wire, 2, 18, {{"Rules", Json::array({
        {{"Filter", "all"}, {"Type", "System.ArgumentException"}},
        {{"Filter", "unhandled"}, {"Type", "System.InvalidOperationException"}}})}});
    wire.Read();
    Enqueue(&controller, &thread, CallbackKind::ExceptionThrown);
    Send(wire, 3, 11, Json::object());
    Json response = wire.Read();
    bool caughtInvalidOperationIgnored = response.at("Error").is_null() && response.at("Body").is_array() && response.at("Body").empty();
    close(fd); owner.join();
    cleaning = false;
    Check(caughtInvalidOperationIgnored,
          "caught first-chance InvalidOperationException does not match all:ArgumentException plus unhandled:InvalidOperationException");
    auto callback = [&](CallbackKind stage, const char16_t* type, bool expected, const char* name) {
        thread.exception.klass.module.metadata.name = type;
        Enqueue(&controller, &thread, stage); Pump();
        bool stopped = stoppedController != nullptr;
        std::string mode = stopped ? ModelException(stopId).at("BreakMode").get<std::string>() : "";
        if (stopped) ContinueStop();
        Check(stopped == expected, name);
        if (stopped) Check(mode == (stage == CallbackKind::ExceptionThrown ? "always" : "unhandled"),
                           "exceptionInfo breakMode reflects the matched callback stage");
    };
    callback(CallbackKind::ExceptionThrown, u"System.ArgumentException", true, "conditional all matches its own first-chance type");
    callback(CallbackKind::ExceptionUnhandled, u"System.ArgumentException", false, "conditional all does not enable unrelated unhandled stages");
    callback(CallbackKind::ExceptionUnhandled, u"System.InvalidOperationException", true, "conditional unhandled matches its own terminal type");
    ModelExceptions({{"Rules", Json::array({{{"Filter", "all"}}})}});
    callback(CallbackKind::ExceptionThrown, u"System.InvalidOperationException", true, "unconditional all matches first-chance exceptions");
    callback(CallbackKind::ExceptionUnhandled, u"System.InvalidOperationException", false, "all alone retains first-chance-only semantics");
    ModelExceptions({{"Rules", Json::array({{{"Filter", "unhandled"}}})}});
    callback(CallbackKind::ExceptionThrown, u"System.InvalidOperationException", false, "unhandled alone ignores caught first-chance exceptions");
    callback(CallbackKind::ExceptionUnhandled, u"System.InvalidOperationException", true, "unhandled alone stops terminal exceptions");
    ModelExceptions({{"Rules", Json::array({{{"Filter", "all"}}, {{"Filter", "unhandled"}}})}});
    callback(CallbackKind::ExceptionThrown, u"System.ArgumentException", true, "combined unconditional filters preserve thrown stage");
    callback(CallbackKind::ExceptionUnhandled, u"System.InvalidOperationException", true, "combined unconditional filters preserve unhandled stage");
    bool rejected = false;
    try { ModelExceptions({{"Rules", Json::array({{{"Filter", "user-unhandled"}}})}}); }
    catch (const std::runtime_error& error) { rejected = std::strcmp(error.what(), "UnsupportedOperation") == 0; }
    Check(rejected, "user-unhandled is explicitly unsupported rather than reinterpreted without Just My Code");
    ModelExceptions({{"Rules", Json::array()}});
    callback(CallbackKind::ExceptionThrown, u"System.ArgumentException", false, "empty filters ignore thrown exceptions");
    callback(CallbackKind::ExceptionUnhandled, u"System.InvalidOperationException", false, "empty filters ignore unhandled exceptions");
    Check(controller.refs == 1 && thread.refs == 1 && thread.exception.refs == 1 &&
          thread.exception.klass.refs == 1 && thread.exception.klass.module.refs == 1 &&
          thread.exception.klass.module.metadata.refs == 1, "exception filtering releases every callback/metadata/value reference");
}
}

struct EncModule final : BreakpointModule, Module2 {
    uint32_t flags = 7, requestedFlags = 0;
    int sets = 0, gets = 0, applies = 0;
    HResult setResult = 0, applyResult = 0;
    Fake* queueOnQuery = nullptr;
    bool cancelOnQuery = false, cancelAfterApply = false;
    HResult QueryInterface(const Guid& id, void** result) override {
        if (!std::memcmp(&id, &Module2Id, sizeof(id))) {
            if (queueOnQuery) queueOnQuery->queued = 1;
            if (cancelOnQuery) cancel.store(true);
            *result = static_cast<Module2*>(this); AddRef(); return 0;
        }
        return BreakpointModule::QueryInterface(id, result);
    }
    uint32_t AddRef() override { return ++refs; }
    uint32_t Release() override { return --refs; }
    HResult SetJMCStatus(Bool, uint32_t, uint32_t*) override { return Fail; }
    HResult ApplyChanges(uint32_t, const uint8_t*, uint32_t, const uint8_t*) override {
        ++applies;
        if (applyResult == 0) ++function.code.version;
        if (cancelAfterApply) cancel.store(true);
        return applyResult;
    }
    HResult SetJITCompilerFlags(uint32_t value) override { ++sets; requestedFlags = value; return setResult; }
    HResult GetJITCompilerFlags(uint32_t* value) override { ++gets; *value = flags; return 0; }
};
void HotReloadChecks() {
    Fake controller;
    StackThread thread;
    Debugger debugger;
    EncModule module;
    capabilities = R"({"Features":["hotReload-v1"]})";
    BreakpointRequest();
    HotReloadEnable({{"Version", 1}, {"Mvids", {std::string(32, '0')}}});
    handler.LoadModule(&controller, static_cast<Module*>(&module)); Pump();
    Json target = HotReloadStatus().at("Modules")[0];
    Check(module.sets == 1 && module.gets == 1 && module.requestedFlags == 7 &&
        target.at("Enabled") && target.at("JitFlags") == 7, "EnC is opt-in and Set/Get flags are verified at module load");
    handler.LoadModule(&controller, static_cast<Module*>(&module)); Pump();
    Check(module.sets == 1, "duplicate load notifications never reconfigure EnC after load");
    ModelThread(&thread, true);
    thread.chain.entries.count = 0;
    Enqueue(&controller, &thread, CallbackKind::Pause); Pump();
    debug = &debugger;
    Json method = catalog[0]["Methods"][0]; method["Version"] = 2;
    Json request{{"Version", 1}, {"Stop", stopId}, {"ModuleId", target.at("Id")}, {"LoadGeneration", target.at("LoadGeneration")},
        {"Mvid", target.at("Mvid")}, {"Generation", 0}, {"UpdateId", std::string(32, 'A')},
        {"Metadata", "AQ=="}, {"Il", "Ag=="}, {"Methods", Json::array({method})}};
    Json localRequest = request;
    localRequest["Methods"][0]["Variables"].push_back({{"Name", "increment"}, {"Index", 0}, {"Parameter", false},
        {"StartOffset", 0}, {"EndOffset", 51}});
    Json localRefusal = HotReloadApply(localRequest);
    Check(localRefusal.at("Disposition") == "Rejected" && localRefusal.at("Message") == "HotReloadLeaseRequiredForLocals" &&
        module.applies == 0 && !hotReloadInvalid, "primitive-local application requires a genuine native-owned module lease");
    for (const char* field : {"Version", "Stop", "LoadGeneration", "Generation"}) {
        Json invalid = request; invalid[field] = request[field].get<int64_t>() + 1;
        Check(HotReloadApply(invalid).at("Disposition") == "Rejected" && module.applies == 0 && !hotReloadInvalid,
            "stale protocol/stop/load/compiler generations reject before ApplyChanges");
    }
    auto leaseChecks = [] {
        Fake controller;
        Debugger debugger;
        EncModule module;
        StackThread thread;
        StackEnum<ThreadEnum, Thread> threads;
        threads.item = &thread;
        controller.runtimeThreads = &threads;
        const std::string supported = R"({"Platform":"Android","Features":["hotReload-v1","hotReload-lease-v1"]})";
        capabilities = supported;
        BreakpointRequest();
        catalog[0]["Methods"][0]["Variables"].push_back({{"Name", "increment"}, {"Index", 0}, {"Parameter", false},
            {"StartOffset", 0}, {"EndOffset", 51}});
        HotReloadEnable({{"Version", 1}, {"Mvids", {std::string(32, '0')}}});
        handler.LoadModule(&controller, static_cast<Module*>(&module)); Pump();
        Json target = HotReloadStatus().at("Modules")[0];
        Enqueue(&controller, &thread, CallbackKind::Pause); Pump();
        debug = &debugger; process = &controller;
        thread.chain.entries.count = 0;
        Json request{{"Version", 1}, {"Stop", stopId}, {"ModuleId", target.at("Id")},
            {"LoadGeneration", target.at("LoadGeneration")}, {"Mvid", target.at("Mvid")}, {"Generation", 0}};
        auto reject = [&](const char* message) {
            bool rejected = false;
            try { HotReloadAcquireLease(request); }
            catch (const std::runtime_error& error) { rejected = std::strcmp(error.what(), message) == 0; }
            Check(rejected && !hotReloadLeaseId && !hotReloadInvalid && module.applies == 0,
                "lease admission fails closed without owning a lease or changing the runtime");
            Check(threads.refs == 1 && thread.refs == 2 && thread.chains.refs == 1 &&
                thread.chain.refs == 1 && thread.chain.entries.refs == 1 && thread.chain.frame.refs == 1,
                "failed complete-stack lease admission releases every runtime enumeration reference");
        };
        capabilities = R"({"Features":["hotReload-v1"]})";
        reject("HotReloadLeaseUnsupported");
        capabilities = supported;
        controller.threadResult = Fail; reject("HotReloadEnumerateThreadsFailed (HRESULT 0x80004005)");
        controller.threadResult = 1; reject("HotReloadEnumerateThreadsFailed (HRESULT 0x00000001)");
        controller.threadResult = 0;
        controller.runtimeThreads = nullptr; reject("HotReloadStackUnavailable");
        controller.runtimeThreads = &threads;
        threads.count = 0; reject("HotReloadStackUnavailable");
        threads.count = 1; threads.endResult = 0; reject("HotReloadStackLimit");
        threads.endResult = 1;
        controller.running = 1; reject("HotReloadProcessNotQuiescent"); controller.running = 0;
        controller.queued = 1; reject("HotReloadProcessNotQuiescent"); controller.queued = 0;
        thread.chain.entries.count = 1;
        thread.chain.frame.token = 0x06000002;
        thread.chain.frame.function.actualModule = static_cast<Module*>(&module);
        reject("HotReloadModuleActive");
        thread.chain.frame.tokenResult = 1;
        reject("HotReloadFrameTokenFailed (HRESULT 0x00000001)");
        thread.chain.frame.tokenResult = Fail;
        reject("HotReloadFrameTokenFailed (HRESULT 0x80004005)");
        thread.chain.frame.tokenResult = 0;
        thread.chain.entries.count = 0;
        Check(modelThreads.empty(), "module lease inspection does not depend on a possibly partial callback thread catalog");
        Json lease = HotReloadAcquireLease(request);
        int64_t id = lease.at("Id");
        Check(id > 0 && lease.at("IsHeld") && lease.at("HasCompleteStackInformation") &&
            lease.at("ActiveMethodTokens").empty() && lease.at("Generation") == 0 &&
            HotReloadLeaseStatus(id) == lease, "complete empty runtime module stacks produce a held fixed-generation lease");
        bool blocked = false;
        try { ContinueStop(); } catch (const std::runtime_error& error) { blocked = std::strcmp(error.what(), "HotReloadLeaseHeld") == 0; }
        Check(blocked && stopId == request.at("Stop"), "holding the module lease excludes execution without losing the stop");
        Json method = catalog[0]["Methods"][0]; method["Version"] = 2;
        Json delta = request;
        delta.update({{"UpdateId", std::string(32, 'A')}, {"Metadata", "AQ=="}, {"Il", "Ag=="},
            {"Methods", Json::array({method})}});
        Check(HotReloadApply(delta).at("Disposition") == "Rejected" && module.applies == 0 && HotReloadLeaseStatus(id) == lease,
            "an unleased updater cannot bypass a held module lease");
        delta["LeaseId"] = id;
        // The full runtime inventory was scanned at acquisition, even though no
        // thread callback was used to populate the ordinary model catalog.
        ModelThread(&thread, true);
        Check(HotReloadApply(delta).at("Disposition") == "Applied" && module.applies == 1 &&
            HotReloadLeaseStatus(id) == lease && HotReloadStatus().at("Modules")[0].at("Generation") == 1,
            "Applied acknowledgment retains the lease acquisition generation through producer outcome reporting");
        delta["Generation"] = 1; delta["Methods"][0]["Version"] = 3;
        Check(HotReloadApply(delta).at("Disposition") == "Rejected" && module.applies == 1,
            "a held lease permits at most one applied compiler generation");
        HotReloadReleaseLease(id);
        blocked = false;
        try { HotReloadLeaseStatus(id); } catch (const std::runtime_error&) { blocked = true; }
        Check(blocked && !hotReloadLeaseId, "released lease identities cannot become held again");
        request["Generation"] = 1;
        lease = HotReloadAcquireLease(request);
        Check(lease.at("Id") != id, "the next update requires a distinct newly admitted lease");
        delta["LeaseId"] = lease.at("Id");
        Unknown* identity = modelModules.begin()->first;
        HotReloadModule saved = hotReloadModules.at(identity);
        for (int fault = 0; fault < 5; ++fault) {
            int before = module.applies;
            int continues = controller.continues;
            if (fault == 0) {
                controller.queued = 1;
                blocked = false;
                try { Pump(); } catch (const std::runtime_error&) { blocked = true; }
                Check(blocked && hotReloadInvalid && module.applies == before && controller.continues == continues,
                    "polling detects a lost lease without pumping callbacks or resuming");
            } else if (fault == 3) {
                HotReloadUnload(static_cast<Module*>(&module));
                blocked = false;
                try { HotReloadLeaseStatus(lease.at("Id")); } catch (const std::runtime_error&) { blocked = true; }
                Check(blocked && hotReloadInvalid && module.applies == before,
                    "module unload permanently invalidates its held lease");
            } else {
                module.queueOnQuery = fault == 1 ? &controller : nullptr;
                module.cancelOnQuery = fault == 2;
                module.cancelAfterApply = fault == 4;
                Json result = HotReloadApply(delta);
                Check(result.at("Disposition") == "RestartRequired" && hotReloadInvalid &&
                    module.applies == before + (fault == 4 ? 1 : 0) &&
                    catalog[0]["Methods"].size() == 2 && HotReloadStatus().at("Modules")[0].at("Generation") == 1,
                    "late quiescence loss or cancellation cannot apply unsafely or acknowledge a reusable rejection");
            }
            controller.queued = 0; cancel.store(false);
            module.queueOnQuery = nullptr; module.cancelOnQuery = false; module.cancelAfterApply = false;
            hotReloadModules[identity] = saved;
            blocked = false;
            try { HotReloadLeaseStatus(lease.at("Id")); } catch (const std::runtime_error&) { blocked = true; }
            Check(blocked && hotReloadInvalid, "repairing external conditions cannot revive a lost lease");
            // Only independent fake fault cases reset their controlled fixture.
            hotReloadInvalid = false;
        }
        hotReloadApplied = false;
        HotReloadCleanup(); debug = nullptr; process = nullptr;
        ContinueStop(); ModelCleanup();
        Check(controller.refs == 1 && thread.refs == 1 && module.refs == 1 && threads.refs == 1,
            "module lease cleanup releases every owned stop, module and runtime-thread reference");
    };
    Json invalid = request; invalid["Metadata"] = "AR==";
    Check(HotReloadApply(invalid).at("Disposition") == "Rejected" && module.applies == 0,
        "noncanonical base64 padding rejects before runtime mutation");
    auto stackRejected = [&](const char* message) {
        Json response = HotReloadApply(request);
        Check(response.at("Disposition") == "Rejected" && response.at("Message") == message &&
            response.at("Generation") == 0 && response.at("UpdateId") == request.at("UpdateId") &&
            module.applies == 0 && !hotReloadInvalid && stopId == request.at("Stop") &&
            catalog[0]["Methods"].size() == 1 && module.function.code.version == 1,
            "incomplete stack inspection reports its exact cause and preserves the stopped baseline without applying");
        Check(thread.chains.refs == 1 && thread.chain.refs == 1 && thread.chain.entries.refs == 1 &&
            thread.chain.frame.refs == 1 && thread.chain.frame.function.refs == 1 &&
            thread.chain.frame.function.module.refs == 1 && thread.chain.frame.marker.refs == 1,
            "rejected stack inspection releases every temporary chain, frame and function reference");
    };
    thread.enumerateResult = Fail;
    stackRejected("HotReloadEnumerateChainsFailed (HRESULT 0x80004005)");
    thread.enumerateResult = 0;
    thread.chain.entries.count = 1;
    thread.chain.frame.tokenResult = Fail;
    stackRejected("HotReloadFrameTokenFailed (HRESULT 0x80004005)");
    thread.chain.frame.tokenResult = static_cast<HResult>(0x80131309);
    stackRejected("HotReloadFrameTokenFailed (HRESULT 0x80131309)");
    thread.chain.frame.tokenResult = static_cast<HResult>(0x80004001);
    stackRejected("HotReloadFrameTokenFailed (HRESULT 0x80004001)");
    thread.chain.frame.tokenResult = 0;
    stackRejected("HotReloadFrameIdentityFailed (HRESULT 0x80004005)");
    thread.chain.frame.token = 0x06000002;
    thread.chain.entries.count = 150;
    thread.chain.entries.fail = true;
    stackRejected("HotReloadNextFrameFailed (HRESULT 0x80004005)");
    thread.chain.entries.fail = false;
    thread.chain.entries.count = 16385;
    stackRejected("HotReloadStackLimit");
    thread.chain.entries.count = 1;
    thread.chain.frame.ilAvailable = false;
    thread.chain.frame.tokenResult = static_cast<HResult>(0x80131309);
    stackRejected("HotReloadFrameTokenFailed (HRESULT 0x80131309)");
    thread.chain.frame.markerAvailable = true;
    thread.chain.frame.functionResult = static_cast<HResult>(0x80131309);
    for (uint32_t kind : {0, 3, 4, 5, 6, 7, 8, 9, 10, 99}) {
        thread.chain.frame.marker.kind = kind;
        stackRejected("HotReloadFrameTokenFailed (HRESULT 0x80131309)");
    }
    thread.chain.frame.marker.kind = 1;
    thread.chain.frame.marker.kindResult = 1;
    stackRejected("HotReloadFrameTokenFailed (HRESULT 0x80131309)");
    thread.chain.frame.marker.kindResult = 0;
    thread.chain.frame.functionResult = Fail;
    stackRejected("HotReloadFrameTokenFailed (HRESULT 0x80131309)");
    thread.chain.frame.functionResult = 0;
    stackRejected("HotReloadFrameTokenFailed (HRESULT 0x80131309)");
    thread.chain.frame.functionResult = static_cast<HResult>(0x80131309);
    for (uint32_t kind : {1, 2}) {
        thread.chain.frame.marker.kind = kind;
        Check(HotReloadTransitionWithoutMethod(&thread.chain.frame) && thread.chain.frame.marker.refs == 1,
            "only identified non-IL M2U/U2M markers with no function are classified as non-method transitions");
    }
    thread.chain.frame.ilAvailable = true;
    Check(!HotReloadTransitionWithoutMethod(&thread.chain.frame),
        "an IL frame cannot be exempted by also advertising a transition marker");
    thread.chain.frame.ilAvailable = false;
    Json applied = HotReloadApply(request);
    Check(applied.at("Disposition") == "Applied" && applied.at("Generation") == 1 &&
        module.applies == 1 && catalog[0]["Methods"].size() == 2 && module.function.code.version == 2,
        "Applied acknowledgment follows runtime and symbol/code-version commit");
    Check(HotReloadApply(request).at("Disposition") == "Rejected" && module.applies == 1,
        "replaying a committed update cannot apply twice");
    request["Generation"] = 1; request["Methods"][0]["Version"] = 3;
    module.applyResult = Fail;
    Check(HotReloadApply(request).at("Disposition") == "RestartRequired" && hotReloadInvalid && module.applies == 2,
        "ApplyChanges failure invalidates the session instead of discarding as a safe rejection");
    int continues = controller.continues;
    bool rejected = false;
    try { ContinueStop(); } catch (const std::runtime_error&) { rejected = true; }
    Check(rejected && controller.continues == continues, "an invalid EnC session can never resume");
    hotReloadInvalid = false; hotReloadApplied = false; debug = nullptr;
    ContinueStop(); ModelDeactivateBreakpoints(); ModelCleanup(); HotReloadCleanup();
    Check(module.refs == 1 && controller.refs == 1 && thread.refs == 1, "Hot Reload model cleanup releases module/stop/thread references");
    for (bool positiveButNotOk : {false, true}) {
        BreakpointRequest();
        EncModule disabled;
        disabled.flags = positiveButNotOk ? 7 : 3;
        disabled.setResult = positiveButNotOk ? 1 : 0;
        HotReloadEnable({{"Version", 1}, {"Mvids", {std::string(32, '0')}}});
        handler.LoadModule(&controller, static_cast<Module*>(&disabled)); Pump();
        Check(!HotReloadStatus().at("Modules")[0].at("Enabled").get<bool>(),
            "missing EnC bits or non-S_OK Set result cannot advertise an enabled module");
        ModelCleanup(); HotReloadCleanup();
    }
    leaseChecks();
}
int main(int argc, char** argv) {
    Check(dncdbg_contract_version() == ModelVersion, "native ABI export reports the generated model version");
    if (argc == 2) {
        if (std::strcmp(argv[1], "--floating") == 0) FloatingChecks();
        else if (std::strcmp(argv[1], "--variables") == 0) VariableChecks();
        else if (std::strcmp(argv[1], "--exceptions") == 0) ExceptionChecks();
        else if (std::strcmp(argv[1], "--stack") == 0) StackChecks();
        else if (std::strcmp(argv[1], "--bounds") == 0) BoundsChecks();
        else if (std::strcmp(argv[1], "--module-reload") == 0) ModuleReloadChecks();
        else if (std::strcmp(argv[1], "--module-contexts") == 0) ModuleContextChecks();
        else if (std::strcmp(argv[1], "--module-callbacks") == 0) ModuleCallbackChecks();
        else throw std::runtime_error("Unknown test selection");
        return 0;
    }
    FloatingChecks();
    VariableChecks();
    ExceptionChecks();
    StackChecks();
    BoundsChecks();
    ModuleReloadChecks();
    HotReloadChecks();
    ModuleContextChecks();
    ModuleCallbackChecks();
    {
        char16_t text[]{'A', 0xd83d, 0xde80, 0xd800};
        Check(Utf8(text, 4) == "A\xf0\x9f\x9a\x80\xef\xbf\xbd", "UTF-16 strings preserve surrogate pairs and replace isolated surrogates");
        bool rejected = false;
        try { ValidateRequest(static_cast<int>(Operation::Step), {{"Stop", 1}}); }
        catch (const std::exception&) { rejected = true; }
        Check(rejected, "generated native schema rejects a malformed typed step before execution");
        rejected = false;
        try { ValidateRequest(static_cast<int>(Operation::Variables), {{"Handle", 1}, {"Start", 1.5}, {"Count", 1}}); }
        catch (const std::exception&) { rejected = true; }
        Check(rejected, "generated schema rejects fractional optional indices before native integer conversion");
        Fake value;
        int64_t handle = Lease(&value);
        Check(value.refs == 2 && modelLeases.count(handle), "typed value lease retains exactly one native reference");
        ClearFrames();
        Check(value.refs == 1 && modelLeases.empty(), "stop invalidation releases typed values/scopes exactly once");
        rejected = false;
        try { ModelVariables({{"Handle", handle}}); }
        catch (const std::runtime_error& error) { rejected = std::strcmp(error.what(), "InvalidState") == 0; }
        Check(rejected && value.refs == 1, "stale typed value generation cannot read or release a new stop");
        rejected = false;
        try { ModelConfigure({{"Modules", Json::array({{{"Mvid", "bad"}}})}}); }
        catch (const std::exception&) { rejected = true; }
        Check(rejected && catalog.empty(), "invalid module catalog cannot partially configure the owner");
        Json point{{"Offset", 0}, {"Source", "fixture.cs"}, {"Line", 1}, {"Checksum", "AA"}, {"Algorithm", "SHA256"}};
        Json method{{"Token", 0x06000001}, {"Name", "Fixture.Main"}, {"Variables", Json::array()}, {"Points", Json::array({point})}};
        Json module{{"Mvid", std::string(32, 'A')}, {"Name", "fixture"}, {"Types", Json::array()}, {"Methods", Json::array({method})}};
        ModelConfigure({{"Modules", Json::array({module})}});
        module["Methods"][0]["Points"][0]["Offset"] = 1;
        ModelConfigure({{"Modules", Json::array({module})}, {"Append", true}});
        Check(catalog.size() == 1 && catalog[0]["Methods"].size() == 1 && catalog[0]["Methods"][0]["Points"].size() == 2,
            "bounded symbol fragments merge by exact MVID and method identity");
        Json original = catalog;
        rejected = false;
        try { ModelConfigure({{"Modules", Json::array({module})}, {"Append", true}}); }
        catch (const std::runtime_error&) { rejected = true; }
        Check(rejected && catalog == original, "duplicate symbol fragment fails without partially mutating the catalog");
        ModelCleanup();
    }
    Check(!PlatformAllowed() && dncdbg_runtime_path() == nullptr &&
        dncdbg_start("unused", std::string(64, 'a').c_str(), "{}") == 0, "host cannot activate target private ABI");
    {
        Fake controller, thread, frame;
        Enqueue(&controller, &thread, CallbackKind::Breakpoint);
        Pump();
        int64_t first = stopId;
        frame.AddRef(); frames.emplace(NewId(), &frame);
        Check(first > 0 && controller.continues == 0, "native callback transfers one stopped lease to its owner");
        ContinueStop();
        Check(controller.continues == 1 && controller.refs == 1 && thread.refs == 1 && frame.refs == 1 && frames.empty(),
            "native continue consumes callback, thread and frame handouts exactly once");
        try { ContinueStop(); Check(false, "duplicate continue accepted"); }
        catch (const std::runtime_error&) { Check(controller.continues == 1, "native duplicate continue rejected"); }
        Enqueue(&controller, &thread, CallbackKind::Breakpoint); Pump();
        Check(stopId > first, "native stop generations never reused");
        ContinueStop();
    }
    for (bool wrongVersion : {false, true}) {
        int fd = Connect();
        std::thread owner(Run, nullptr);
        Wire wire{fd, [] {}, Clock::now() + std::chrono::seconds(5)};
        Send(wire, 1, 1, {{"Token", std::string(64, 'b')}}, wrongVersion ? 99 : 1);
        Json response = wire.Read();
        Check(response.at("Error") == (wrongVersion ? "ProtocolMismatch" : "AuthenticationFailed"),
            wrongVersion ? "native wrong version rejected before activation" : "native stale/wrong token rejected before activation");
        close(fd); owner.join();
        Check(!debug && !process && ownerFinished.load(), "rejected native handshake cannot create a debugger");
    }
    {
        int fd = Connect();
        std::thread owner(Run, nullptr);
        Wire wire{fd, [] {}, Clock::now() + std::chrono::seconds(5)};
        Send(wire, 1, 1, {{"Token", std::string(64, 'a')}}); wire.Read();
        Send(wire, 1, 3, Json::object());
        bool rejected = false;
        try { wire.Read(); } catch (const std::runtime_error&) { rejected = true; }
        close(fd); owner.join();
        Check(rejected && !debug, "native replayed sequence closes connection before execution");
    }
    {
        Fake controller, thread, frame;
        int fd = Connect();
        Enqueue(&controller, &thread, CallbackKind::Breakpoint);
        Pump();
        frame.AddRef(); frames.emplace(NewId(), &frame);
        std::thread owner(Run, nullptr);
        Wire wire{fd, [] {}, Clock::now() + std::chrono::seconds(5)};
        Send(wire, 1, 1, {{"Token", std::string(64, 'a')}}); wire.Read();
        close(fd); owner.join();
        Check(controller.continues == 1 && controller.refs == 1 && thread.refs == 1 && frame.refs == 1 && frames.empty(),
            "native disconnect while stopped relinquishes every owned lease once");
    }
    bool malformedBounded = true;
    for (int malformedOperation : {8, 15}) for (bool stopped : {false, true}) {
        Fake controller, thread, frame, value;
        int fd = Connect();
        controller.AddRef(); process = &controller;
        if (stopped) {
            Enqueue(&controller, &thread, CallbackKind::Breakpoint); Pump();
            frame.AddRef(); frames.emplace(NewId(), &frame);
            Lease(&value);
        }
        std::thread owner(Run, nullptr);
        Wire wire{fd, [] {}, Clock::now() + std::chrono::seconds(5)};
        Send(wire, 1, 1, {{"Token", std::string(64, 'a')}}); wire.Read();
        wire.deadline = Clock::now() + std::chrono::seconds(1);
        Send(wire, 2, malformedOperation, malformedOperation == 8 ? Json::object() :
            Json{{"Handle", 1}, {"Start", 1.5}}); // Missing required field or fractional optional index.
        bool bounded = false;
        try {
            Json response = wire.Read();
            bounded = response.at("Version") == 1 && response.at("Sequence") == 2 &&
                response.at("Operation") == malformedOperation && response.at("Error") == "MalformedPayload";
        } catch (const std::runtime_error& error) {
            bounded = std::strcmp(error.what(), "Disconnected") == 0;
        }
        bool completedBeforeClientClose = false;
        while (Clock::now() < wire.deadline) {
            if (ownerFinished.load()) { completedBeforeClientClose = true; break; }
            usleep(1000);
        }
        close(fd); owner.join();
        malformedBounded &= bounded && completedBeforeClientClose;
        Check(controller.continues == 0 && controller.stops == (stopped ? 0 : 1) && controller.detaches == 1 &&
            controller.refs == 1 && thread.refs == 1 && frame.refs == 1 && value.refs == 1 && frames.empty() && modelLeases.empty() && !process &&
            !stoppedController && !stoppedThread && listener == -1 && ownerFinished.load(),
            stopped ? "malformed stopped typed request detaches without a resume/restop race" :
                      "malformed idle typed request cleans/detaches exactly once");
        std::cout << (bounded && completedBeforeClientClose ? "PASS" : "FAIL")
                  << ": malformed " << (stopped ? "stopped" : "idle") << " operation " << malformedOperation << " terminates within 1s\n";
    }
    Check(malformedBounded, "authenticated malformed typed requests get correlated MalformedPayload or EOF and cleanup within 1s");
    {
        Fake controller;
        int fd = Connect();
        controller.AddRef(); process = &controller;
        std::thread owner(Run, nullptr);
        Wire wire{fd, [] {}, Clock::now() + std::chrono::seconds(5)};
        Send(wire, 1, 1, {{"Token", std::string(64, 'a')}}); wire.Read();
        Send(wire, 2, 9, Json::object());
        Json response = wire.Read();
        bool detachedBeforeAck = controller.detaches == 1 && controller.stops == 1;
        close(fd); owner.join();
        Check(response.at("Error").is_null() && detachedBeforeAck && !process && controller.refs == 1,
            "native disconnect acknowledges only after owned detach and reference cleanup");
    }
    {
        state.store(-2);
        ownerFinished.store(false);
        std::thread finishing([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            ownerFinished.store(true);
        });
        int completed = dncdbg_complete(7);
        finishing.join();
        Check(completed == 1, "completion settles the owner-finished publication window without a false host failure");
    }
    std::cout << "Passed " << checks << " native contract checks (fakes, not mobile runtime proof).\n";
}
