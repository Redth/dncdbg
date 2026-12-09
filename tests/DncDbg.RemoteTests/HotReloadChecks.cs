using System.Buffers.Binary;
using System.Collections.Immutable;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Text;
using System.Text.Json;
using DncDbg.Remote;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.Emit;
using Microsoft.CodeAnalysis.Text;

internal static class HotReloadChecks
{
    public static void Run(string output, Action<bool, string> check)
    {
        Directory.CreateDirectory(output);
        string source = Path.Combine(output, "Value.cs");
        var references = ((string)AppContext.GetData("TRUSTED_PLATFORM_ASSEMBLIES")!).Split(Path.PathSeparator)
            .Select(path => MetadataReference.CreateFromFile(path)).ToArray();
        CSharpCompilation Compilation(int value) => CSharpCompilation.Create("HotReloadValue",
            [CSharpSyntaxTree.ParseText(SourceText.From($$"""
                using System.Runtime.CompilerServices;
                public static class ValueProbe
                {
                    [MethodImpl(MethodImplOptions.NoInlining)]
                    {{(value == 43 ? "\n" : "")}}public static int Value() => {{value}};
                }
                """, Encoding.UTF8), path: source)],
            references, new(OutputKind.DynamicallyLinkedLibrary, optimizationLevel: OptimizationLevel.Debug));
        CSharpCompilation before = Compilation(41);
        using var pe = new MemoryStream();
        using var pdb = new MemoryStream();
        var emitted = before.Emit(pe, pdb, options: new(debugInformationFormat: DebugInformationFormat.PortablePdb));
        if (!emitted.Success) throw new InvalidOperationException(string.Join("\n", emitted.Diagnostics));
        File.WriteAllBytes(Path.Combine(output, "HotReloadValue.dll"), pe.ToArray());
        File.WriteAllBytes(Path.Combine(output, "HotReloadValue.pdb"), pdb.ToArray());
        File.WriteAllText(source, before.SyntaxTrees.Single().ToString(), Encoding.UTF8);
        File.WriteAllText(Path.Combine(output, "source-0.txt"), before.SyntaxTrees.Single().ToString(), Encoding.UTF8);
        using var metadata = ModuleMetadata.CreateFromImage(pe.ToArray());
        EmitBaseline baseline = EmitBaseline.CreateInitialBaseline(before, metadata, _ => default, _ => default, true);
        var symbols = new RemoteSymbols(output);
        string mvid = symbols.Modules.Single().Mvid;
        using var chain = new RemoteHotReloadSymbols(symbols, output, [mvid]);
        var target = new RemoteHotReloadModule("owned-module", mvid, 123, 0, 7, true);
        void Reject(Action action, string message)
        {
            try { action(); }
            catch (Exception error) when (error is ArgumentException or InvalidOperationException or InvalidDataException)
            {
                check(true, message);
                return;
            }
            throw new InvalidOperationException("Expected rejection: " + message);
        }
        for (int generation = 1; generation <= 2; ++generation)
        {
            CSharpCompilation after = Compilation(41 + generation);
            using var md = new MemoryStream();
            using var il = new MemoryStream();
            using var dp = new MemoryStream();
            var edit = new SemanticEdit(SemanticEditKind.Update,
                before.GetTypeByMetadataName("ValueProbe")!.GetMembers("Value").Single(),
                after.GetTypeByMetadataName("ValueProbe")!.GetMembers("Value").Single(),
                syntaxMap: null, runtimeRudeEdit: null, instrumentation: default);
            var delta = after.EmitDifference(baseline, [edit], _ => false, md, il, dp, CancellationToken.None);
            if (!delta.Success) throw new InvalidOperationException(string.Join("\n", delta.Diagnostics));
            string id = Guid.NewGuid().ToString("N");
            var bytes = (Metadata: md.ToArray(), Il: il.ToArray(), Pdb: dp.ToArray());
            Reject(() => chain.Prepare(target with { Generation = 99 }, 456, id, bytes.Metadata, bytes.Il, bytes.Pdb),
                "stale compiler generation rejects before creating a pending edit");
            Reject(() => chain.Prepare(target, 456, id, new byte[RemoteHotReloadSymbols.MaximumDeltaBytes], bytes.Il, bytes.Pdb),
                "oversized metadata/IL/PDB rejects before metadata parsing");
            using (var pending = chain.Prepare(target, 456, id, bytes.Metadata, bytes.Il, bytes.Pdb))
            {
                Reject(() => chain.Prepare(target, 456, id, bytes.Metadata, bytes.Il, bytes.Pdb),
                    "only one pending edit can own a module compiler generation");
                Reject(() => pending.Acknowledge(new(Guid.NewGuid().ToString("N"), "Applied", generation)),
                    "an uncorrelated acknowledgment cannot commit symbols");
                Reject(() => pending.Acknowledge(new(id, "Applied", generation + 1)),
                    "a wrong-generation acknowledgment cannot commit symbols");
            }
            using (var pending = chain.Prepare(target, 456, id, bytes.Metadata, bytes.Il, bytes.Pdb))
            {
                check(symbols.Modules.Single().Methods.Single().Version == generation,
                    "preparing a real Roslyn delta does not commit the symbol baseline");
                check(pending.Request.Methods.Single().Version == generation + 1 &&
                    pending.Request.Methods.Single().Points.Single().Line == 4 + generation,
                    "delta PDB maps its actual method token to the next code version and source line");
                pending.Acknowledge(new(id, "Rejected", target.Generation, "controlled rejection"));
            }
            check(symbols.Modules.Single().Methods.Single().Version == generation, "rejected runtime edit preserves the symbol baseline");
            using (var pending = chain.Prepare(target, 456, id, bytes.Metadata, bytes.Il, bytes.Pdb))
            {
                pending.Acknowledge(new(id, "Applied", generation));
            }
            check(symbols.Modules.Single().Methods.Single().Version == generation + 1, "only matching Applied acknowledgment commits the symbol generation");
            int methodToken = symbols.Modules.Single().Methods.Single().Token;
            var frame = new RemoteFrame(1, "ValueProbe.Value", source, 4 + generation, Mvid: mvid, MethodToken: methodToken, CodeVersion: generation + 1);
            check(!symbols.IsSourceCurrent(frame), "stack mapping refuses a source file that is older than its PDB generation");
            File.WriteAllText(source, after.SyntaxTrees.Single().ToString(), Encoding.UTF8);
            check(symbols.IsSourceCurrent(frame) && !symbols.IsSourceCurrent(frame with { CodeVersion = generation }),
                "stack source checks distinguish the current PDB from a retained old method generation");
            check(symbols.Bind(source, [4 + generation]).Locations!.Single().Version == generation + 1,
                "updated-source breakpoint uses the committed portable-PDB checksum and method version");
            File.WriteAllBytes(Path.Combine(output, $"metadata-{generation}.delta"), bytes.Metadata);
            File.WriteAllBytes(Path.Combine(output, $"il-{generation}.delta"), bytes.Il);
            File.WriteAllBytes(Path.Combine(output, $"pdb-{generation}.delta"), bytes.Pdb);
            File.WriteAllText(Path.Combine(output, $"source-{generation}.txt"), after.SyntaxTrees.Single().ToString(), Encoding.UTF8);
            File.WriteAllText(Path.Combine(output, $"request-{generation}.json"), JsonSerializer.Serialize(new
            {
                version = 1, mvid, generation = generation - 1, updateId = id,
                metadata = Convert.ToBase64String(bytes.Metadata), il = Convert.ToBase64String(bytes.Il),
                pdb = Convert.ToBase64String(bytes.Pdb),
            }));
            target = target with { Generation = generation };
            baseline = delta.Baseline!;
            before = after;
        }
        check(true, "two successive real compiler delta generations preserve the metadata/PDB chain");
        InstanceBoundaryChecks(Path.Combine(output, "instance-boundary"), references, check);
    }

    private static void InstanceBoundaryChecks(string output, IEnumerable<MetadataReference> references, Action<bool, string> check)
    {
        foreach (var (locals, nullable) in new[] { (false, false), (true, false), (false, true), (true, true) })
        {
            string directory = Path.Combine(output, (nullable ? "nullable-" : "") + (locals ? "primitive-locals" : "local-free"));
            Directory.CreateDirectory(directory);
            string path = Path.Combine(directory, "Handler.cs");
            CSharpCompilation Compilation(int increment) => CSharpCompilation.Create("HandlerValue",
                [CSharpSyntaxTree.ParseText(SourceText.From($$"""
                    using System;
                    public sealed class HandlerProbe
                    {
                        public int Count;
                        public string Text = "";
                        public void OnCounterClicked({{(nullable ? "object?" : "object")}} sender, EventArgs e)
                        {
                            {{(locals ? $"int increment = {increment};\n        Count += increment;\n        string prefix = \"tap:\";\n        Text = prefix + Count.ToString();" : $"Count += {increment};")}}
                        }
                    }
                    """, Encoding.UTF8), path: path)],
                references, new(OutputKind.DynamicallyLinkedLibrary, optimizationLevel: OptimizationLevel.Debug,
                    nullableContextOptions: nullable ? NullableContextOptions.Enable : NullableContextOptions.Disable));
            CSharpCompilation before = Compilation(1);
            using var pe = new MemoryStream();
            using var pdb = new MemoryStream();
            var emitted = before.Emit(pe, pdb, options: new(debugInformationFormat: DebugInformationFormat.PortablePdb));
            if (!emitted.Success) throw new InvalidOperationException(string.Join("\n", emitted.Diagnostics));
            File.WriteAllBytes(Path.Combine(directory, "HandlerValue.dll"), pe.ToArray());
            File.WriteAllBytes(Path.Combine(directory, "HandlerValue.pdb"), pdb.ToArray());
            File.WriteAllText(path, before.SyntaxTrees.Single().ToString(), Encoding.UTF8);
            File.WriteAllText(Path.Combine(directory, "source-0.txt"), before.SyntaxTrees.Single().ToString(), Encoding.UTF8);
            using var metadata = ModuleMetadata.CreateFromImage(pe.ToArray());
            EmitBaseline baseline = EmitBaseline.CreateInitialBaseline(before, metadata, _ => default, _ => default, true);
            CSharpCompilation initialCompilation = before;
            EmitBaseline initialBaseline = baseline;
            var symbols = new RemoteSymbols(directory);
            var target = new RemoteHotReloadModule("owned-instance-module", symbols.Modules.Single().Mvid, 1, 0, 7, true);
            using var chain = new RemoteHotReloadSymbols(symbols, directory, [target.Mvid]);
            for (int generation = 1; generation <= 2; ++generation)
            {
                CSharpCompilation after = Compilation(1 + generation);
                using var md = new MemoryStream();
                using var il = new MemoryStream();
                using var dp = new MemoryStream();
                var edit = new SemanticEdit(SemanticEditKind.Update,
                    before.GetTypeByMetadataName("HandlerProbe")!.GetMembers("OnCounterClicked").Single(),
                    after.GetTypeByMetadataName("HandlerProbe")!.GetMembers("OnCounterClicked").Single(),
                    syntaxMap: null, runtimeRudeEdit: null, instrumentation: default);
                var delta = after.EmitDifference(baseline, [edit], _ => false, md, il, dp, CancellationToken.None);
                if (!delta.Success) throw new InvalidOperationException(string.Join("\n", delta.Diagnostics));
                using var reader = MetadataReaderProvider.FromMetadataImage(System.Collections.Immutable.ImmutableArray.Create(md.ToArray()));
                string[] entries = reader.GetMetadataReader().GetEditAndContinueLogEntries()
                    .Select(entry => $"{entry.Handle.Kind}:{MetadataTokens.GetToken(entry.Handle):X8}:{entry.Operation}").ToArray();
                if (nullable)
                    check(entries.Any(entry => entry.StartsWith("CustomAttribute:", StringComparison.Ordinal)),
                        "nullable handler really re-emits an existing custom-attribute row");
                string id = Guid.NewGuid().ToString("N");
                string? refusal = null;
                bool admitted = false;
                if (!locals && nullable && generation == 1)
                    AttributeBoundaryChecks(metadata.GetMetadataReader(), reader.GetMetadataReader(), md.ToArray(),
                        il.ToArray(), dp.ToArray(), chain, target, symbols, check);
                if (locals && !nullable && generation == 1)
                    LocalBoundaryChecks(metadata.GetMetadataReader(), reader.GetMetadataReader(), md.ToArray(),
                        il.ToArray(), dp.ToArray(), chain, target, symbols, check);
                if (!locals && !nullable && generation == 1)
                {
                    foreach (var substitution in new[] { (Original: "EventArgs\0", Changed: "Attribute\0"),
                        (Original: "System.Private.CoreLib\0", Changed: "System.Private.CoreLix\0") })
                    {
                        byte[] altered = md.ToArray();
                        int offset = altered.AsSpan().IndexOf(Encoding.UTF8.GetBytes(substitution.Original));
                        if (offset < 0) throw new InvalidDataException("Expected re-emitted signature identity was not found.");
                        Encoding.UTF8.GetBytes(substitution.Changed).CopyTo(altered, offset);
                        bool rejected = false;
                        try { using var pending = chain.Prepare(target, 1, id, altered, il.ToArray(), dp.ToArray()); }
                        catch (NotSupportedException error) { rejected = error.Message == "Method signature, attributes and identity must remain unchanged."; }
                        check(rejected && symbols.Modules.Single().Methods.All(method => method.Version == 1),
                            "altered named-type or assembly identity cannot pass as a re-encoded unchanged signature");
                    }
                }
                try
                {
                    using var pending = chain.Prepare(target, 1, id, md.ToArray(), il.ToArray(), dp.ToArray());
                    check(pending.Request.Methods.Single().Variables.Any(variable => !variable.Parameter) == locals,
                        "unchanged parameter and proven primitive-local identities admit the matching handler profile");
                    if (locals)
                    {
                        pending.Acknowledge(new(id, "Rejected", generation - 1));
                        check(symbols.Modules.Single().Methods.Single(method => method.Name.EndsWith(".OnCounterClicked")).Version == generation,
                            "rejected primitive-local update does not commit its symbols or slot-layout generation");
                    }
                    else
                        pending.Acknowledge(new(id, "Applied", generation));
                    admitted = true;
                }
                catch (NotSupportedException error) { refusal = error.Message; }
                check(admitted,
                    $"instance admission ({(nullable ? "nullable-" : "")}{(locals ? "primitive-locals" : "local-free")}): {refusal ?? "admitted"}");
                File.WriteAllText(Path.Combine(directory, $"admission-{generation}.json"), JsonSerializer.Serialize(new
                {
                    locals, nullable, admitted, refusal, entries, runtimeApplicationAttempted = false,
                }, new JsonSerializerOptions { WriteIndented = true }));
                if (locals)
                {
                    using var pending = chain.Prepare(target, 1, id, md.ToArray(), il.ToArray(), dp.ToArray());
                    pending.Acknowledge(new(id, "Applied", generation));
                    check(symbols.Modules.Single().Methods.Single(method => method.Name.EndsWith(".OnCounterClicked")).Version == generation + 1,
                        "only correlated Applied commits the primitive-local method and storage generation");
                }
                File.WriteAllText(Path.Combine(directory, $"source-{generation}.txt"), after.SyntaxTrees.Single().ToString(), Encoding.UTF8);
                File.WriteAllText(Path.Combine(directory, $"request-{generation}.json"), JsonSerializer.Serialize(new
                {
                    version = 1, mvid = target.Mvid, generation = generation - 1, updateId = id,
                    metadata = Convert.ToBase64String(md.ToArray()), il = Convert.ToBase64String(il.ToArray()),
                    pdb = Convert.ToBase64String(dp.ToArray()),
                }));
                target = target with { Generation = generation };
                baseline = delta.Baseline!;
                before = after;
            }
            if (locals)
            {
                var unchangedSymbols = new RemoteSymbols(directory);
                using var structuralChain = new RemoteHotReloadSymbols(unchangedSymbols, directory, [target.Mvid]);
                string original = initialCompilation.SyntaxTrees.Single().ToString();
                foreach (string changedSource in new[]
                {
                    original.Replace("increment", "amount"),
                    original.Replace("int increment", "short increment"),
                    original.Replace("int increment = 1;", "").Replace("Count += increment;", "Count += 1;"),
                    original.Replace("Text = prefix + Count.ToString();", "Text = prefix + Count.ToString(); int added = 4; Count += added;"),
                    original.Replace("int increment = 1;", "{ int increment = 1;")
                        .Replace("Text = prefix + Count.ToString();", "Text = prefix + Count.ToString(); }"),
                })
                {
                    CSharpCompilation changed = initialCompilation.ReplaceSyntaxTree(initialCompilation.SyntaxTrees.Single(),
                        CSharpSyntaxTree.ParseText(SourceText.From(changedSource, Encoding.UTF8), path: path));
                    using var md = new MemoryStream();
                    using var il = new MemoryStream();
                    using var dp = new MemoryStream();
                    var edit = new SemanticEdit(SemanticEditKind.Update,
                        initialCompilation.GetTypeByMetadataName("HandlerProbe")!.GetMembers("OnCounterClicked").Single(),
                        changed.GetTypeByMetadataName("HandlerProbe")!.GetMembers("OnCounterClicked").Single(),
                        syntaxMap: null, runtimeRudeEdit: null, instrumentation: default);
                    var delta = changed.EmitDifference(initialBaseline, [edit], _ => false, md, il, dp, CancellationToken.None);
                    if (!delta.Success) throw new InvalidOperationException(string.Join("\n", delta.Diagnostics));
                    bool rejected = false;
                    try { using var pending = structuralChain.Prepare(target with { Generation = 0 }, 1,
                        Guid.NewGuid().ToString("N"), md.ToArray(), il.ToArray(), dp.ToArray()); }
                    catch (NotSupportedException) { rejected = true; }
                    check(rejected && unchangedSymbols.Modules.Single().Methods.All(method => method.Version == 1),
                        "real compiler local rename/type/removal/addition/nested-scope edits reject without committing");
                }
            }
            if (!locals)
            {
                var unchangedSymbols = new RemoteSymbols(directory);
                using var structuralChain = new RemoteHotReloadSymbols(unchangedSymbols, directory, [target.Mvid]);
                foreach (string changedParameters in new[] { "object source, EventArgs e",
                    "object sender, EventArgs e = null", "[System.Runtime.InteropServices.In] object sender, EventArgs e" })
                {
                    SyntaxTree originalTree = initialCompilation.SyntaxTrees.Single();
                    CSharpCompilation changed = initialCompilation.ReplaceSyntaxTree(originalTree, CSharpSyntaxTree.ParseText(
                        SourceText.From(originalTree.ToString().Replace($"{(nullable ? "object?" : "object")} sender, EventArgs e", changedParameters), Encoding.UTF8), path: path));
                    using var md = new MemoryStream();
                    using var il = new MemoryStream();
                    using var dp = new MemoryStream();
                    var edit = new SemanticEdit(SemanticEditKind.Update,
                        initialCompilation.GetTypeByMetadataName("HandlerProbe")!.GetMembers("OnCounterClicked").Single(),
                        changed.GetTypeByMetadataName("HandlerProbe")!.GetMembers("OnCounterClicked").Single(),
                        syntaxMap: null, runtimeRudeEdit: null, instrumentation: default);
                    var delta = changed.EmitDifference(initialBaseline, [edit], _ => false, md, il, dp, CancellationToken.None);
                    bool rejected = !delta.Success;
                    if (delta.Success)
                    {
                        try { using var pending = structuralChain.Prepare(target with { Generation = 0 }, 1, Guid.NewGuid().ToString("N"), md.ToArray(), il.ToArray(), dp.ToArray()); }
                        catch (NotSupportedException) { rejected = true; }
                    }
                    check(rejected && unchangedSymbols.Modules.Single().Methods.All(method => method.Version == 1) &&
                        symbols.Modules.Single().Methods.Single(method => method.Name.EndsWith(".OnCounterClicked")).Version == 3,
                        "renamed, defaulted or attributed parameters never pass as unchanged parameter rows");
                }
                if (nullable)
                {
                    string original = initialCompilation.SyntaxTrees.Single().ToString();
                    foreach (string changedSource in new[]
                    {
                        original.Replace("public void OnCounterClicked", "[System.Obsolete(\"new attribute\")] public void OnCounterClicked"),
                        original.Replace("object? sender", "object sender"),
                    })
                    {
                        CSharpCompilation changed = initialCompilation.ReplaceSyntaxTree(initialCompilation.SyntaxTrees.Single(),
                            CSharpSyntaxTree.ParseText(SourceText.From(changedSource, Encoding.UTF8), path: path));
                        using var md = new MemoryStream();
                        using var il = new MemoryStream();
                        using var dp = new MemoryStream();
                        var edit = new SemanticEdit(SemanticEditKind.Update,
                            initialCompilation.GetTypeByMetadataName("HandlerProbe")!.GetMembers("OnCounterClicked").Single(),
                            changed.GetTypeByMetadataName("HandlerProbe")!.GetMembers("OnCounterClicked").Single(),
                            syntaxMap: null, runtimeRudeEdit: null, instrumentation: default);
                        var delta = changed.EmitDifference(initialBaseline, [edit], _ => false, md, il, dp, CancellationToken.None);
                        if (!delta.Success) throw new InvalidOperationException(string.Join("\n", delta.Diagnostics));
                        bool rejected = false;
                        try { using var pending = structuralChain.Prepare(target with { Generation = 0 }, 1,
                            Guid.NewGuid().ToString("N"), md.ToArray(), il.ToArray(), dp.ToArray()); }
                        catch (NotSupportedException) { rejected = true; }
                        check(rejected && unchangedSymbols.Modules.Single().Methods.All(method => method.Version == 1),
                            "real compiler attribute addition or nullable-annotation removal rejects without committing");
                    }
                }
            }
        }
    }

    private static void LocalBoundaryChecks(MetadataReader baseline, MetadataReader delta, byte[] metadata,
        byte[] il, byte[] pdb, RemoteHotReloadSymbols chain, RemoteHotReloadModule target, RemoteSymbols symbols,
        Action<bool, string> check)
    {
        using var provider = MetadataReaderProvider.FromPortablePdbImage(ImmutableArray.Create(pdb));
        MetadataReader debug = provider.GetMetadataReader();
        MethodDefinition method = delta.GetMethodDefinition(MetadataTokens.MethodDefinitionHandle(1));
        int body = method.RelativeVirtualAddress;
        var signatureHandle = (StandaloneSignatureHandle)MetadataTokens.EntityHandle(
            BinaryPrimitives.ReadInt32LittleEndian(il.AsSpan(body + 8)));
        var aggregate = new MetadataAggregator(baseline, [delta]);
        var signature = (StandaloneSignatureHandle)aggregate.GetGenerationHandle(signatureHandle, out int generation);
        BlobHandle blob = delta.GetStandaloneSignature(signature).Signature;
        var localBlob = (BlobHandle)aggregate.GetGenerationHandle(blob, out int blobGeneration);
        if (generation != 1 || blobGeneration != 1) throw new InvalidDataException("Expected a delta local signature.");
        int blobLength = delta.GetBlobBytes(localBlob).Length;
        int signatureOffset = delta.GetHeapMetadataOffset(HeapIndex.Blob) + MetadataTokens.GetHeapOffset(localBlob) +
            (blobLength < 128 ? 1 : blobLength < 16384 ? 2 : 4);
        int variableOffset = debug.GetTableMetadataOffset(TableIndex.LocalVariable);
        int scopeOffset = debug.GetTableMetadataOffset(TableIndex.LocalScope);
        int scopeSize = debug.GetTableRowSize(TableIndex.LocalScope);
        int variableSize = debug.GetTableRowSize(TableIndex.LocalVariable);
        void Reject(string name, Action<byte[], byte[], byte[]> mutate)
        {
            byte[] md = metadata.ToArray(), bodyBytes = il.ToArray(), pp = pdb.ToArray();
            mutate(md, bodyBytes, pp);
            bool rejected = false;
            try { using var pending = chain.Prepare(target, 1, Guid.NewGuid().ToString("N"), md, bodyBytes, pp); }
            catch (Exception error) when (error is NotSupportedException or BadImageFormatException or ArgumentException or InvalidDataException)
            { rejected = true; }
            check(rejected && symbols.Modules.Single().Methods.All(method => method.Version == 1), name);
        }
        Reject("changed existing primitive slot type rejects", (md, _, _) => md[signatureOffset + 2] = 0x09);
        Reject("unproved reference local rejects", (md, _, _) => md[signatureOffset + 2] = 0x1C);
        Reject("malformed local slot count rejects", (md, _, _) => md[signatureOffset + 1]++);
        Reject("noncanonical local signature header rejects", (md, _, _) => md[signatureOffset] = 0x17);
        Reject("PDB/IL local-signature mismatch rejects", (_, bytes, _) =>
            BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(body + 8), MetadataTokens.GetToken(signatureHandle) + 1));
        Reject("uninitialized local storage rejects", (_, bytes, _) => bytes[body] &= 0xEF);
        Reject("changed method-body extent rejects", (_, bytes, _) =>
            BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(body + 4), BinaryPrimitives.ReadInt32LittleEndian(bytes.AsSpan(body + 4)) - 1));
        Reject("changed local index rejects", (_, _, pp) => BinaryPrimitives.WriteUInt16LittleEndian(pp.AsSpan(variableOffset + 2), 255));
        Reject("ambiguous local slots reject", (_, _, pp) => BinaryPrimitives.WriteUInt16LittleEndian(pp.AsSpan(variableOffset + variableSize + 2), 0));
        Reject("hidden local identity rejects", (_, _, pp) => BinaryPrimitives.WriteUInt16LittleEndian(pp.AsSpan(variableOffset), 1));
        Reject("changed scope start rejects", (_, _, pp) => BinaryPrimitives.WriteInt32LittleEndian(pp.AsSpan(scopeOffset + scopeSize - 8), 1));
        Reject("changed scope extent rejects", (_, _, pp) => BinaryPrimitives.WriteInt32LittleEndian(pp.AsSpan(scopeOffset + scopeSize - 4), 1));
        Reject("unmapped delta scope owner rejects", (_, _, pp) => BinaryPrimitives.WriteUInt16LittleEndian(pp.AsSpan(scopeOffset), 2));
        if (scopeSize is not (16 or 24)) throw new InvalidDataException("Unexpected portable-PDB scope indices.");
        Reject("orphaned local-variable rows reject", (_, _, pp) =>
        {
            if (scopeSize == 24) BinaryPrimitives.WriteInt32LittleEndian(pp.AsSpan(scopeOffset + 8), 2);
            else BinaryPrimitives.WriteUInt16LittleEndian(pp.AsSpan(scopeOffset + 4), 2);
        });
        LocalVariable first = debug.GetLocalVariable(MetadataTokens.LocalVariableHandle(1));
        int nameOffset = debug.GetHeapMetadataOffset(HeapIndex.String) + MetadataTokens.GetHeapOffset(first.Name);
        Reject("changed named-local identity rejects", (_, _, pp) => pp[nameOffset] = (byte)'X');
        EntityHandle[] map = delta.GetEditAndContinueMapEntries().ToArray();
        int mapOffset = delta.GetTableMetadataOffset(TableIndex.EncMap) +
            Array.FindIndex(map, handle => handle.Kind == HandleKind.StandaloneSignature) * 4;
        Reject("editing an existing standalone local signature rejects", (md, _, _) =>
            BinaryPrimitives.WriteInt32LittleEndian(md.AsSpan(mapOffset), 0x11000001));
    }

    private static void AttributeBoundaryChecks(MetadataReader baseline, MetadataReader delta, byte[] metadata,
        byte[] il, byte[] pdb, RemoteHotReloadSymbols chain, RemoteHotReloadModule target, RemoteSymbols symbols,
        Action<bool, string> check)
    {
        EntityHandle[] map = delta.GetEditAndContinueMapEntries().ToArray();
        int mapIndex = Array.FindIndex(map, handle => handle.Kind == HandleKind.CustomAttribute);
        CustomAttribute attribute = delta.GetCustomAttribute(MetadataTokens.CustomAttributeHandle(1));
        var aggregate = new MetadataAggregator(baseline, [delta]);
        int HeapOffset(BlobHandle handle)
        {
            var local = (BlobHandle)aggregate.GetGenerationHandle(handle, out int generation);
            if (generation != 1) throw new InvalidDataException("Expected a delta-owned attribute blob.");
            int length = delta.GetBlobBytes(local).Length;
            return delta.GetHeapMetadataOffset(HeapIndex.Blob) + MetadataTokens.GetHeapOffset(local) +
                (length < 0x80 ? 1 : length < 0x4000 ? 2 : 4);
        }
        MemberReference constructor = delta.GetMemberReference(
            (MemberReferenceHandle)aggregate.GetGenerationHandle(attribute.Constructor, out int constructorGeneration));
        if (constructorGeneration != 1 || delta.GetTableRowSize(TableIndex.CustomAttribute) != 12)
            throw new InvalidDataException("Expected minimal-delta attribute and constructor rows.");
        int rowOffset = delta.GetTableMetadataOffset(TableIndex.CustomAttribute);
        int mapOffset = delta.GetTableMetadataOffset(TableIndex.EncMap) + mapIndex * 4;
        int blobOffset = HeapOffset(attribute.Value), signatureOffset = HeapOffset(constructor.Signature);
        void Reject(string name, Action<byte[]> mutate)
        {
            byte[] altered = metadata.ToArray();
            mutate(altered);
            bool rejected = false;
            try { using var pending = chain.Prepare(target, 1, Guid.NewGuid().ToString("N"), altered, il, pdb); }
            catch (Exception error) when (error is NotSupportedException or BadImageFormatException or ArgumentException or InvalidDataException)
            { rejected = true; }
            check(rejected && symbols.Modules.Single().Methods.All(method => method.Version == 1), name);
        }
        Reject("changed custom-attribute value rejects", bytes => bytes[blobOffset + 2] ^= 1);
        Reject("changed custom-attribute constructor parameter rejects", bytes => bytes[signatureOffset + 3] ^= 1);
        Reject("static custom-attribute constructor rejects", bytes => bytes[signatureOffset] = 0);
        Reject("changed custom-attribute parent rejects", bytes => BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(rowOffset), (1 << 5) | 3));
        Reject("unproved MethodDef custom-attribute constructor rejects", bytes => BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(rowOffset + 4), (1 << 3) | 2));
        Reject("added custom-attribute row rejects", bytes => BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(mapOffset),
            MetadataTokens.GetToken(MetadataTokens.CustomAttributeHandle(baseline.CustomAttributes.Count + 1))));
        CustomAttributeHandle unowned = baseline.CustomAttributes.First(handle =>
            baseline.GetCustomAttribute(handle).Parent.Kind is not (HandleKind.MethodDefinition or HandleKind.Parameter));
        Reject("unowned baseline custom-attribute row rejects", bytes => BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(mapOffset),
            MetadataTokens.GetToken(unowned)));
        Reject("ambiguous duplicate custom-attribute map rejects", bytes => BinaryPrimitives.WriteInt32LittleEndian(
            bytes.AsSpan(delta.GetTableMetadataOffset(TableIndex.EncMap)), MetadataTokens.GetToken(map[mapIndex])));
        foreach (var substitution in new[] { (Original: "NullableAttribute\0", Changed: "NullableAttributx\0"),
            (Original: ".ctor\0", Changed: ".ctox\0"),
            (Original: "System.Private.CoreLib\0", Changed: "System.Private.CoreLix\0") })
        {
            Reject("changed custom-attribute constructor type/name/assembly rejects", bytes =>
            {
                int offset = bytes.AsSpan().IndexOf(Encoding.UTF8.GetBytes(substitution.Original));
                if (offset < 0) throw new InvalidDataException("Expected custom-attribute constructor identity was not found.");
                Encoding.UTF8.GetBytes(substitution.Changed).CopyTo(bytes, offset);
            });
        }
    }
}
