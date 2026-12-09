// Opt-in method-body updates on the sole native execution owner.
#pragma once

constexpr int HotReloadVersion = 1;
constexpr uint32_t HotReloadJitFlags = 7; // DISABLE_OPTIMIZATION | ENABLE_ENC
constexpr size_t HotReloadMaximumBytes = 96 * 1024;
struct HotReloadModule {
    int64_t load;
    int generation = 0;
    uint32_t flags = 0;
    bool enabled = false;
    std::string blocker;
};
std::set<std::string> hotReloadMvids;
std::unordered_map<Unknown*, HotReloadModule> hotReloadModules;
Json hotReloadLease = nullptr;
bool hotReloadLeaseApplied = false;

void HotReloadEnable(const Json& request) {
    if (debug || !hotReloadMvids.empty()) throw std::runtime_error("InvalidState");
    Json features = Json::parse(capabilities).value("Features", Json::array());
    if (std::find(features.begin(), features.end(), Json("hotReload-v1")) == features.end())
        throw std::runtime_error("HotReloadUnsupported");
    if (request.at("Version") != HotReloadVersion) throw std::runtime_error("HotReloadVersionMismatch");
    const auto& mvids = request.at("Mvids");
    if (mvids.empty() || mvids.size() > 16) throw std::runtime_error("HotReloadModuleLimit");
    std::set<std::string> selected;
    for (auto& mvid : mvids) {
        std::string value = mvid.get<std::string>();
        if (value.size() != 32 || !std::all_of(value.begin(), value.end(), [](unsigned char c) {
                return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
            }) || !selected.insert(value).second) throw std::runtime_error("InvalidState");
        if (std::none_of(catalog.begin(), catalog.end(), [&](const auto& module) { return module.at("Mvid") == value; }))
            throw std::runtime_error("SymbolsUnavailable");
    }
    hotReloadMvids = std::move(selected);
}
void HotReloadLoad(Unknown* value) {
    Ref<> identity;
    Require(value->QueryInterface(UnknownId, reinterpret_cast<void**>(&identity.value)));
    auto module = modelModules.find(identity.value);
    if (module == modelModules.end() || !hotReloadMvids.count(module->second.description.at("Mvid").get<std::string>()) ||
        hotReloadModules.count(identity.value)) return;
    HotReloadModule result{module->second.description.at("Generation").get<int64_t>(), 0, 0, false, ""};
    Ref<Module2> enc;
    HResult hr = value->QueryInterface(Module2Id, reinterpret_cast<void**>(&enc.value));
    if (hr == 0 && enc.value) {
        hr = enc.value->SetJITCompilerFlags(HotReloadJitFlags);
        Report("hot-reload-set-jit-flags", hr);
        if (hr == 0) {
            hr = enc.value->GetJITCompilerFlags(&result.flags);
            Report("hot-reload-get-jit-flags", hr);
            result.enabled = hr == 0 && result.flags == HotReloadJitFlags;
        }
    }
    if (!result.enabled) result.blocker = "Load-time EnC flags were not verified; restart with an eligible module.";
    hotReloadModules.emplace(identity.value, std::move(result));
}
void HotReloadUnload(Unknown* value) {
    Ref<> identity;
    Require(value->QueryInterface(UnknownId, reinterpret_cast<void**>(&identity.value)));
    hotReloadModules.erase(identity.value);
}
void HotReloadCleanup() {
    hotReloadModules.clear();
    hotReloadMvids.clear();
    hotReloadLeaseId = 0;
    hotReloadLease = nullptr;
    hotReloadLeaseApplied = false;
}
void HotReloadThrowIfCanceled() {
    if (!cancel.load()) return;
    if (hotReloadLeaseId) hotReloadInvalid = true;
    throw std::runtime_error("Canceled");
}
void HotReloadCall(HResult hr, const char* operation) {
    if (hr != 0) Report(operation, hr);
    HotReloadThrowIfCanceled();
    if (hr == 0) return;
    char message[160];
    std::snprintf(message, sizeof(message), "%s (HRESULT 0x%08X)", operation, static_cast<uint32_t>(hr));
    throw std::runtime_error(message);
}
Json HotReloadStatus() {
    Json modules = Json::array();
    for (auto& entry : hotReloadModules) {
        auto module = modelModules.find(entry.first);
        if (module == modelModules.end()) continue;
        modules.push_back({{"Id", module->second.description.at("Id")}, {"Mvid", module->second.description.at("Mvid")},
            {"LoadGeneration", entry.second.load}, {"Generation", entry.second.generation},
            {"JitFlags", entry.second.flags}, {"Enabled", entry.second.enabled},
            {"Blocker", entry.second.blocker.empty() ? Json(nullptr) : Json(entry.second.blocker)}});
    }
    return {{"Version", HotReloadVersion}, {"State", hotReloadInvalid ? "RestartRequired" :
        hotReloadMvids.empty() ? "Disabled" : "Enabled"}, {"Modules", modules}};
}
std::vector<uint8_t> HotReloadBytes(const std::string& text) {
    // Canonical base64 only, bounded before allocation and before any CLR call.
    if (text.empty() || text.size() % 4 || text.size() > (HotReloadMaximumBytes + 2) / 3 * 4)
        throw std::runtime_error("HotReloadDeltaLimit");
    std::vector<uint8_t> result;
    result.reserve(text.size() / 4 * 3);
    const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < text.size(); i += 4) {
        uint32_t value = 0;
        int padding = 0;
        for (size_t j = 0; j < 4; ++j) {
            char c = text[i + j];
            if (c == '=') {
                if (i + 4 != text.size() || j < 2) throw std::runtime_error("InvalidHotReloadBase64");
                ++padding; value <<= 6;
            } else {
                auto digit = alphabet.find(c);
                if (padding || digit == std::string::npos) throw std::runtime_error("InvalidHotReloadBase64");
                value = (value << 6) | static_cast<uint32_t>(digit);
            }
        }
        if (padding > 2 || (padding == 1 && (value & 0xff)) || (padding == 2 && (value & 0xffff)))
            throw std::runtime_error("InvalidHotReloadBase64");
        result.push_back(static_cast<uint8_t>(value >> 16));
        if (padding < 2) result.push_back(static_cast<uint8_t>(value >> 8));
        if (!padding) result.push_back(static_cast<uint8_t>(value));
    }
    if (result.size() > HotReloadMaximumBytes) throw std::runtime_error("HotReloadDeltaLimit");
    return result;
}
bool HotReloadTransitionWithoutMethod(Frame* frame) {
    constexpr HResult noInterface = static_cast<HResult>(0x80004002);
    constexpr HResult codeUnavailable = static_cast<HResult>(0x80131309);
    Ref<ILFrame> il;
    if (frame->QueryInterface(ILFrameId, reinterpret_cast<void**>(&il.value)) != noInterface || il.value)
        return false;
    Ref<InternalFrame> marker;
    if (frame->QueryInterface(InternalFrameId, reinterpret_cast<void**>(&marker.value)) != 0 || !marker.value)
        return false;
    uint32_t kind = 0;
    if (marker.value->GetFrameType(&kind) != 0 || (kind != 1 && kind != 2)) return false;
    Ref<Function> function;
    if (frame->GetFunction(&function.value) != codeUnavailable || function.value) return false;
    // Public M2U/U2M markers are not IL frames; the caller's managed frame is
    // still scanned. Never generalize this to unknown/internal method frames.
    Report(kind == 1 ? "hot-reload-nonmethod-m2u" : "hot-reload-nonmethod-u2m");
    return true;
}
void HotReloadCheckThread(Thread* thread, Unknown* identity, const std::set<uint32_t>* tokens, size_t& scanned) {
        Ref<ChainEnum> chains;
        HotReloadCall(thread->EnumerateChains(reinterpret_cast<Unknown**>(&chains.value)), "HotReloadEnumerateChainsFailed");
        if (!chains.value) throw std::runtime_error("HotReloadStackUnavailable");
        for (;;) {
            Ref<Chain> chain; uint32_t fetched = 0;
            HResult next = chains.value->Next(1, &chain.value, &fetched);
            if (next == 1 && fetched == 0 && !chain.value) break;
            HotReloadCall(next, "HotReloadNextChainFailed");
            if (fetched != 1 || !chain.value || ++scanned > 16384) throw std::runtime_error("HotReloadStackLimit");
            Bool managed = 0; HotReloadCall(chain.value->IsManaged(&managed), "HotReloadChainKindFailed");
            if (managed != 0 && managed != 1) throw std::runtime_error("HotReloadStackUnavailable");
            if (!managed) continue;
            Ref<FrameEnum> frames;
            HotReloadCall(chain.value->EnumerateFrames(&frames.value), "HotReloadEnumerateFramesFailed");
            if (!frames.value) throw std::runtime_error("HotReloadStackUnavailable");
            for (;;) {
                Ref<Frame> frame; fetched = 0;
                next = frames.value->Next(1, &frame.value, &fetched);
                if (next == 1 && fetched == 0 && !frame.value) break;
                HotReloadCall(next, "HotReloadNextFrameFailed");
                if (fetched != 1 || !frame.value || ++scanned > 16384) throw std::runtime_error("HotReloadStackLimit");
                uint32_t token = 0;
                HResult tokenResult = frame.value->GetFunctionToken(&token);
                if (tokenResult == static_cast<HResult>(0x80131309) && HotReloadTransitionWithoutMethod(frame.value))
                    continue;
                HotReloadCall(tokenResult, "HotReloadFrameTokenFailed");
                if ((token & 0xff000000) != 0x06000000 || !(token & 0x00ffffff))
                    throw std::runtime_error("HotReloadStackUnavailable");
                if (tokens && !tokens->count(token)) continue;
                Ref<Function> function; Ref<Module> module; Ref<> actual;
                HotReloadCall(frame.value->GetFunction(&function.value), "HotReloadFrameFunctionFailed");
                if (!function.value) throw std::runtime_error("HotReloadStackUnavailable");
                HotReloadCall(function.value->GetModule(&module.value), "HotReloadFrameModuleFailed");
                if (!module.value) throw std::runtime_error("HotReloadStackUnavailable");
                HotReloadCall(module.value->QueryInterface(UnknownId, reinterpret_cast<void**>(&actual.value)), "HotReloadFrameIdentityFailed");
                if (!actual.value) throw std::runtime_error("HotReloadStackUnavailable");
                if (actual.value == identity)
                    throw std::runtime_error(tokens ? "HotReloadActiveMethodUnsupported" : "HotReloadModuleActive");
            }
        }
}
void HotReloadCheckInactive(Unknown* identity, const std::set<uint32_t>& tokens) {
    size_t scanned = 0;
    if (modelThreads.empty()) throw std::runtime_error("HotReloadStackUnavailable");
    for (auto& thread : modelThreads) HotReloadCheckThread(thread.second, identity, &tokens, scanned);
}
void HotReloadCheckModuleInactive(Unknown* identity) {
    Ref<ThreadEnum> threads;
    HotReloadCall(process->EnumerateThreads(reinterpret_cast<void**>(&threads.value)), "HotReloadEnumerateThreadsFailed");
    if (!threads.value) throw std::runtime_error("HotReloadStackUnavailable");
    size_t scanned = 0;
    std::set<uint32_t> ids;
    for (;;) {
        Ref<Thread> thread; uint32_t fetched = 0;
        HResult next = threads.value->Next(1, &thread.value, &fetched);
        if (next == 1 && fetched == 0 && !thread.value) break;
        HotReloadCall(next, "HotReloadNextThreadFailed");
        if (fetched != 1 || !thread.value || ++scanned > 16384) throw std::runtime_error("HotReloadStackLimit");
        uint32_t id = 0;
        HotReloadCall(thread.value->GetID(&id), "HotReloadThreadIdentityFailed");
        if (!id || !ids.insert(id).second) throw std::runtime_error("HotReloadStackUnavailable");
        HotReloadCheckThread(thread.value, identity, nullptr, scanned);
    }
    if (ids.empty()) throw std::runtime_error("HotReloadStackUnavailable");
}
void HotReloadCheckStoppedProcess() {
    HotReloadThrowIfCanceled();
    if (!stopId || !stoppedController || !debug || !process || exited.load() || hotReloadInvalid)
        throw std::runtime_error("TargetMustBeStopped");
    Bool running = 1, queued = 1;
    HotReloadCall(process->IsRunning(&running), "HotReloadProcessStateFailed");
    HotReloadCall(process->HasQueuedCallbacks(nullptr, &queued), "HotReloadCallbackStateFailed");
    std::lock_guard<std::mutex> guard(queueMutex);
    if (running != 0 || queued != 0 || !callbacks.empty())
        throw std::runtime_error("HotReloadProcessNotQuiescent");
}
Json HotReloadAcquireLease(const Json& request) {
    Json features = Json::parse(capabilities).value("Features", Json::array());
    if (std::find(features.begin(), features.end(), Json("hotReload-lease-v1")) == features.end())
        throw std::runtime_error("HotReloadLeaseUnsupported");
    if (hotReloadLeaseId) throw std::runtime_error("HotReloadLeaseHeld");
    if (request.at("Version") != HotReloadVersion) throw std::runtime_error("HotReloadVersionMismatch");
    HotReloadCheckStoppedProcess();
    if (request.at("Stop") != stopId) throw std::runtime_error("HotReloadStaleStop");
    auto module = std::find_if(modelModules.begin(), modelModules.end(), [&](const auto& entry) {
        return entry.second.description.at("Id") == request.at("ModuleId");
    });
    if (module == modelModules.end() || module->second.description.at("Mvid") != request.at("Mvid") ||
        module->second.description.at("Generation") != request.at("LoadGeneration"))
        throw std::runtime_error("HotReloadStaleModule");
    auto state = hotReloadModules.find(module->first);
    if (state == hotReloadModules.end() || !state->second.enabled ||
        request.at("Generation") != state->second.generation || state->second.generation >= 32)
        throw std::runtime_error("HotReloadStaleGeneration");
    if (std::count_if(modelModules.begin(), modelModules.end(), [&](const auto& entry) {
            return entry.second.description.at("Mvid") == request.at("Mvid");
        }) != 1) throw std::runtime_error("HotReloadMultipleModuleInstancesUnsupported");
    HotReloadCheckModuleInactive(module->first);
    HotReloadCheckStoppedProcess();
    Json lease{{"Id", NewId()}, {"Stop", stopId}, {"ModuleId", request.at("ModuleId")},
        {"LoadGeneration", request.at("LoadGeneration")}, {"Mvid", request.at("Mvid")},
        {"Generation", request.at("Generation")}, {"IsHeld", true},
        {"HasCompleteStackInformation", true}, {"ActiveMethodTokens", Json::array()}};
    hotReloadLease = std::move(lease);
    hotReloadLeaseApplied = false;
    hotReloadLeaseId = hotReloadLease.at("Id").get<int64_t>();
    return hotReloadLease;
}
Json HotReloadLeaseStatus(int64_t id) {
    if (!id || id != hotReloadLeaseId) throw std::runtime_error("HotReloadStaleLease");
    try {
        HotReloadCheckStoppedProcess();
        if (hotReloadLease.at("Stop") != stopId) throw std::runtime_error("HotReloadStaleStop");
        auto module = std::find_if(modelModules.begin(), modelModules.end(), [&](const auto& entry) {
            return entry.second.description.at("Id") == hotReloadLease.at("ModuleId");
        });
        if (module == modelModules.end() || module->second.description.at("Mvid") != hotReloadLease.at("Mvid") ||
            module->second.description.at("Generation") != hotReloadLease.at("LoadGeneration"))
            throw std::runtime_error("HotReloadStaleModule");
        auto state = hotReloadModules.find(module->first);
        if (state == hotReloadModules.end() || !state->second.enabled ||
            state->second.generation != hotReloadLease.at("Generation").get<int>() + (hotReloadLeaseApplied ? 1 : 0))
            throw std::runtime_error("HotReloadStaleGeneration");
        return hotReloadLease;
    } catch (...) {
        hotReloadInvalid = true;
        throw;
    }
}
void HotReloadReleaseLease(int64_t id) {
    HotReloadLeaseStatus(id);
    hotReloadLeaseId = 0;
    hotReloadLease = nullptr;
    hotReloadLeaseApplied = false;
}
Json HotReloadApply(const Json& request) {
    std::string update = request.at("UpdateId").get<std::string>();
    int generation = request.at("Generation").get<int>();
    auto result = [&](const char* disposition, const char* message, int value) {
        return Json{{"UpdateId", update}, {"Disposition", disposition}, {"Generation", value},
            {"Message", message ? Json(message) : Json(nullptr)}};
    };
    if (hotReloadInvalid) return result("RestartRequired", "The debug session is invalid.", generation);
    try {
        if (request.at("Version") != HotReloadVersion) throw std::runtime_error("HotReloadVersionMismatch");
        if (update.size() != 32 || !std::all_of(update.begin(), update.end(), [](unsigned char c) { return std::isxdigit(c); }))
            throw std::runtime_error("InvalidHotReloadUpdateId");
        if (!stopId || request.at("Stop") != stopId || !stoppedController || !debug || exited.load())
            throw std::runtime_error("TargetMustBeStopped");
        int64_t lease = request.value("LeaseId", int64_t{0});
        if (lease || hotReloadLeaseId) {
            Json held = HotReloadLeaseStatus(lease);
            if (hotReloadLeaseApplied || held.at("ModuleId") != request.at("ModuleId") ||
                held.at("LoadGeneration") != request.at("LoadGeneration") || held.at("Mvid") != request.at("Mvid") ||
                held.at("Generation") != generation) throw std::runtime_error("HotReloadLeaseMismatch");
        }
        auto module = std::find_if(modelModules.begin(), modelModules.end(), [&](const auto& item) {
            return item.second.description.at("Id") == request.at("ModuleId");
        });
        if (module == modelModules.end() || module->second.description.at("Generation") != request.at("LoadGeneration") ||
            module->second.description.at("Mvid") != request.at("Mvid")) throw std::runtime_error("HotReloadStaleModule");
        auto state = hotReloadModules.find(module->first);
        if (state == hotReloadModules.end() || !state->second.enabled) throw std::runtime_error("HotReloadNotEnabledAtLoad");
        if (generation != state->second.generation || generation >= 32) throw std::runtime_error("HotReloadStaleGeneration");
        if (std::count_if(modelModules.begin(), modelModules.end(), [&](const auto& item) {
                return item.second.description.at("Mvid") == request.at("Mvid");
            }) != 1) throw std::runtime_error("HotReloadMultipleModuleInstancesUnsupported");
        std::vector<uint8_t> metadata = HotReloadBytes(request.at("Metadata").get<std::string>());
        std::vector<uint8_t> il = HotReloadBytes(request.at("Il").get<std::string>());
        if (metadata.size() + il.size() > HotReloadMaximumBytes) throw std::runtime_error("HotReloadDeltaLimit");
        const auto& methods = request.at("Methods");
        if (methods.empty() || methods.size() > 64) throw std::runtime_error("HotReloadMethodLimit");
        Json nextCatalog = catalog;
        Json* symbols = nullptr;
        for (auto& entry : nextCatalog) if (entry.at("Mvid") == request.at("Mvid")) symbols = &entry;
        if (!symbols) throw std::runtime_error("SymbolsUnavailable");
        std::set<uint32_t> tokens;
        for (const auto& method : methods) {
            if (!lease && std::any_of(method.at("Variables").begin(), method.at("Variables").end(),
                [](const auto& variable) { return !variable.at("Parameter").template get<bool>(); }))
                throw std::runtime_error("HotReloadLeaseRequiredForLocals");
            uint32_t token = method.at("Token").get<uint32_t>();
            if (!tokens.insert(token).second) throw std::runtime_error("DuplicateSymbolToken");
            const Json* previous = nullptr;
            for (const auto& old : symbols->at("Methods"))
                if (old.at("Token") == token && (!previous || old.value("Version", 1) > previous->value("Version", 1)))
                    previous = &old;
            if (!previous || method.at("Version") != previous->value("Version", 1) + 1 ||
                method.at("Name") != previous->at("Name") || method.at("Variables") != previous->at("Variables"))
                throw std::runtime_error("HotReloadStructuralEditUnsupported");
            if (method.at("Points").size() > 4096) throw std::runtime_error("SymbolLimit");
            for (const auto& point : method.at("Points"))
                if (point.at("Offset").get<int64_t>() < 0 || point.at("Offset").get<int64_t>() > UINT32_MAX ||
                    point.at("Line").get<int>() <= 0 || point.at("Source").get<std::string>().size() > 8192 ||
                    point.at("Checksum").get<std::string>().size() > 128 ||
                    (point.at("Algorithm") != "SHA256" && point.at("Algorithm") != "SHA1"))
                    throw std::runtime_error("InvalidHotReloadSymbols");
            Ref<Function> function; Ref<Code> code;
            HotReloadCall(module->second.value->GetFunctionFromToken(token, &function.value), "HotReloadFunctionLookupFailed");
            HotReloadCall(function.value->GetILCode(&code.value), "HotReloadILCodeLookupFailed");
            uint32_t version = 0; HotReloadCall(code.value->GetVersionNumber(&version), "HotReloadCodeVersionFailed");
            if (version != static_cast<uint32_t>(previous->value("Version", 1)))
                throw std::runtime_error("HotReloadCodeVersionMismatch");
            (*symbols)["Methods"].push_back(method);
        }
        if (nextCatalog.dump().size() > 16 * 1024 * 1024) throw std::runtime_error("SymbolLimit");
        HotReloadCheckInactive(module->first, tokens);
        Ref<Module2> enc;
        HotReloadCall(module->second.value->QueryInterface(Module2Id, reinterpret_cast<void**>(&enc.value)), "HotReloadModuleInterfaceFailed");
        if (lease) HotReloadLeaseStatus(lease);
        else HotReloadThrowIfCanceled();
        // From here, any failure is an invalid session, never a safe rejection.
        hotReloadInvalid = true;
        ModelDeactivateStepper();
        for (auto binding = modelBindings.begin(); binding != modelBindings.end();) {
            if (binding->module != module->first) { ++binding; continue; }
            Require(binding->breakpoint->Activate(0));
            binding->breakpoint->Release();
            binding = modelBindings.erase(binding);
        }
        ClearFrames();
        HotReloadThrowIfCanceled();
        HResult hr = enc.value->ApplyChanges(static_cast<uint32_t>(metadata.size()), metadata.data(),
            static_cast<uint32_t>(il.size()), il.data());
        Report("hot-reload-apply-changes", hr);
        HotReloadThrowIfCanceled();
        if (hr != 0) return result("RestartRequired", "ApplyChanges did not return S_OK; terminate and restart.", generation);
        hotReloadApplied = true;
        for (const auto& method : methods) {
            Ref<Function> function; Ref<Code> code; uint32_t version = 0;
            HotReloadCall(module->second.value->GetFunctionFromToken(method.at("Token").get<uint32_t>(), &function.value), "HotReloadUpdatedFunctionLookupFailed");
            HotReloadCall(function.value->GetILCode(&code.value), "HotReloadUpdatedILCodeLookupFailed");
            HotReloadCall(code.value->GetVersionNumber(&version), "HotReloadUpdatedCodeVersionFailed");
            if (version != method.at("Version").get<uint32_t>())
                return result("RestartRequired", "Updated IL code version was not verified.", generation);
        }
        catalog = std::move(nextCatalog);
        // A source line may have moved. Never silently bind its old IL offset.
        for (auto& breakpoint : modelBreakpoints) if (breakpoint.location.at("Mvid") == request.at("Mvid")) {
            breakpoint.location["Invalidated"] = true;
            ModelBreakpointChanged(breakpoint);
        }
        ++state->second.generation;
        if (hotReloadLeaseId) hotReloadLeaseApplied = true;
        hotReloadInvalid = false;
        return result("Applied", nullptr, state->second.generation);
    } catch (const std::exception& error) {
        return result(hotReloadInvalid ? "RestartRequired" : "Rejected", error.what(), generation);
    }
}
