using System.Collections.Immutable;
using System.Buffers.Binary;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Reflection.PortableExecutable;

namespace DncDbg.Remote;

/// <summary>
/// A session-owned portable-PDB generation chain. Preparing never changes the
/// live catalog; only the matching positive runtime acknowledgment commits it.
/// The compiler and its EmitBaseline remain the caller's responsibility.
/// </summary>
public sealed class RemoteHotReloadSymbols : IDisposable
{
    public const int Version = 1;
    public const int MaximumDeltaBytes = 96 * 1024;
    private readonly RemoteSymbols symbols;
    private readonly Dictionary<string, Module> modules = new(StringComparer.Ordinal);
    private bool disposed;

    public RemoteHotReloadSymbols(RemoteSymbols symbols, string assetsPath, string[] mvids)
    {
        this.symbols = symbols;
        if (mvids.Length is < 1 or > 16 || mvids.Distinct(StringComparer.Ordinal).Count() != mvids.Length)
            throw new ArgumentException("Select 1-16 unique Hot Reload module MVIDs.");
        try
        {
            foreach (string mvid in mvids)
            {
                RemoteModuleSymbols module = symbols.Modules.Single(m => m.Mvid == mvid);
                modules.Add(mvid, new Module(Path.Combine(assetsPath, module.Name + ".dll")));
            }
        }
        catch { Dispose(); throw; }
    }

    public Pending Prepare(RemoteHotReloadModule target, long stop, string updateId,
        byte[] metadata, byte[] il, byte[] pdb)
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        if (!Guid.TryParseExact(updateId, "N", out _) || stop <= 0 || !target.Enabled ||
            !modules.TryGetValue(target.Mvid, out Module? module))
            throw new ArgumentException("An enabled, stopped, session-owned Hot Reload module and unique update ID are required.");
        if (metadata.Length == 0 || il.Length == 0 || pdb.Length == 0 ||
            (long)metadata.Length + il.Length + pdb.Length > MaximumDeltaBytes)
            throw new ArgumentException("Metadata, IL and portable-PDB deltas must total 1-98304 bytes.");
        if (target.Generation != module.Generation || target.Generation >= 32 || module.Pending)
            throw new InvalidOperationException("Stale generation, pending update or Hot Reload generation limit.");
        var md = MetadataReaderProvider.FromMetadataImage(ImmutableArray.Create(metadata));
        MetadataReaderProvider? pp = null;
        try
        {
            pp = MetadataReaderProvider.FromPortablePdbImage(ImmutableArray.Create(pdb));
            MetadataReader delta = md.GetMetadataReader(), deltaPdb = pp.GetMetadataReader();
            MetadataReader[] metadataReaders = [module.Pe.GetMetadataReader(), .. module.Metadata.Select(p => p.GetMetadataReader()), delta];
            var aggregate = new MetadataAggregator(metadataReaders[0], metadataReaders.Skip(1).ToArray());
            ModuleDefinition definition = delta.GetModuleDefinition();
            Guid Resolve(GuidHandle handle)
            {
                GuidHandle local = (GuidHandle)aggregate.GetGenerationHandle(handle, out int generation);
                return metadataReaders[generation].GetGuid(local);
            }
            if (definition.Generation != module.Generation + 1 ||
                Resolve(definition.Mvid) != new Guid(Convert.FromHexString(target.Mvid)) ||
                Resolve(definition.BaseGenerationId) != module.EncId || Resolve(definition.GenerationId) == Guid.Empty)
                throw new InvalidDataException("Delta MVID or EnC generation chain does not match the live module.");
            // Metadata row additions/structural edits require richer symbol/type and
            // runtime update-handler support. Do not admit them as method-body edits.
            foreach (EditAndContinueLogEntry entry in delta.GetEditAndContinueLogEntries())
                if (entry.Operation != EditAndContinueOperation.Default ||
                    entry.Handle.Kind is not (HandleKind.ModuleDefinition or HandleKind.MethodDefinition or
                        HandleKind.StandaloneSignature or HandleKind.AssemblyReference or HandleKind.TypeReference or
                        HandleKind.MemberReference or HandleKind.TypeSpecification or HandleKind.MethodSpecification or
                        HandleKind.Parameter or HandleKind.CustomAttribute))
                    throw new NotSupportedException("Structural, async and state-machine edits are not supported.");
            int[] tokens = delta.GetEditAndContinueMapEntries().Where(h => h.Kind == HandleKind.MethodDefinition)
                .Select(MetadataTokens.GetToken).ToArray();
            RemoteModuleSymbols current = symbols.Modules.Single(m => m.Mvid == target.Mvid);
            if (tokens.Length is < 1 or > 64 || tokens.Distinct().Count() != tokens.Length ||
                tokens.Any(token => !current.Methods.Any(m => m.Token == token)))
                throw new NotSupportedException("Only updates of 1-64 existing methods are supported.");
            var ownedParameters = tokens.SelectMany(token => metadataReaders[0]
                .GetMethodDefinition((MethodDefinitionHandle)MetadataTokens.EntityHandle(token)).GetParameters()).ToHashSet();
            int parameterRow = 0;
            foreach (EntityHandle handle in delta.GetEditAndContinueMapEntries().Where(h => h.Kind == HandleKind.Parameter))
            {
                var originalHandle = (ParameterHandle)handle;
                if (!ownedParameters.Contains(originalHandle))
                    throw new NotSupportedException("Parameter rows must already belong to an updated baseline method.");
                Parameter original = metadataReaders[0].GetParameter(originalHandle);
                Parameter changed = delta.GetParameter(MetadataTokens.ParameterHandle(++parameterRow));
                StringHandle name = (StringHandle)aggregate.GetGenerationHandle(changed.Name, out int nameGeneration);
                if (changed.SequenceNumber != original.SequenceNumber || changed.Attributes != original.Attributes ||
                    metadataReaders[nameGeneration].GetString(name) != metadataReaders[0].GetString(original.Name) ||
                    !original.GetDefaultValue().IsNil || !changed.GetDefaultValue().IsNil ||
                    !original.GetMarshallingDescriptor().IsNil || !changed.GetMarshallingDescriptor().IsNil)
                    throw new NotSupportedException("Parameter identity, name and attributes must remain unchanged; defaults and marshalling are unsupported.");
            }
            var signatures = new RemoteHotReloadSignatures(metadataReaders, aggregate);
            var attributes = new HashSet<EntityHandle>();
            foreach (EntityHandle handle in delta.GetEditAndContinueMapEntries().Where(h => h.Kind == HandleKind.CustomAttribute))
            {
                int baselineRow = MetadataTokens.GetRowNumber(handle);
                if (baselineRow <= 0 || baselineRow > metadataReaders[0].CustomAttributes.Count || !attributes.Add(handle))
                    throw new NotSupportedException("Custom attributes must be unique existing baseline rows.");
                CustomAttribute original = metadataReaders[0].GetCustomAttribute((CustomAttributeHandle)handle);
                CustomAttribute changed = delta.GetCustomAttribute(MetadataTokens.CustomAttributeHandle(attributes.Count));
                bool owned = original.Parent.Kind == HandleKind.MethodDefinition && tokens.Contains(MetadataTokens.GetToken(original.Parent)) ||
                    original.Parent.Kind == HandleKind.Parameter && ownedParameters.Contains((ParameterHandle)original.Parent);
                BlobHandle value = (BlobHandle)aggregate.GetGenerationHandle(changed.Value, out int valueGeneration);
                if (!owned || changed.Parent != original.Parent || !signatures.EqualAttributeConstructor(original.Constructor, changed.Constructor) ||
                    !metadataReaders[valueGeneration].GetBlobBytes(value).SequenceEqual(metadataReaders[0].GetBlobBytes(original.Value)))
                    throw new NotSupportedException("Custom attribute parent, constructor and value must remain unchanged on an updated baseline method or parameter.");
            }
            if (attributes.Count != delta.CustomAttributes.Count)
                throw new InvalidDataException("Every custom-attribute row requires a unique EnC map entry.");
            int methodRow = 0;
            foreach (int token in tokens)
            {
                MethodDefinition changed = delta.GetMethodDefinition(MetadataTokens.MethodDefinitionHandle(++methodRow));
                MethodDefinition original = metadataReaders[0].GetMethodDefinition((MethodDefinitionHandle)MetadataTokens.EntityHandle(token));
                StringHandle name = (StringHandle)aggregate.GetGenerationHandle(changed.Name, out int nameGeneration);
                if (changed.Attributes != original.Attributes || changed.ImplAttributes != original.ImplAttributes ||
                    !signatures.Equal(original, changed) ||
                    metadataReaders[nameGeneration].GetString(name) != metadataReaders[0].GetString(original.Name))
                    throw new NotSupportedException("Method signature, attributes and identity must remain unchanged.");
            }
            var updates = new List<RemoteMethodSymbols>();
            var localLayouts = new Dictionary<int, byte[]>();
            int row = 0;
            foreach (EntityHandle handle in deltaPdb.GetEditAndContinueMapEntries().Where(h => h.Kind == HandleKind.MethodDebugInformation))
            {
                int token = 0x06000000 | MetadataTokens.GetRowNumber(handle);
                if (!tokens.Contains(token)) throw new NotSupportedException("Unpaired portable-PDB method update.");
                RemoteMethodSymbols previous = current.Methods.Single(m => m.Token == token);
                MethodDebugInformation info = deltaPdb.GetMethodDebugInformation(MetadataTokens.MethodDebugInformationHandle(++row));
                bool hasLocals = previous.Variables.Any(v => !v.Parameter);
                if (hasLocals)
                {
                    int methodIndex = Array.IndexOf(tokens, token);
                    localLayouts.Add(token, ValidateLocals(module, token, previous, metadataReaders, aggregate, deltaPdb,
                        row, info, delta.GetMethodDefinition(MetadataTokens.MethodDefinitionHandle(methodIndex + 1)), il));
                }
                else if (!info.LocalSignature.IsNil)
                    throw new NotSupportedException("Updated methods with local signatures are not supported.");
                var points = new List<RemoteSequencePoint>();
                foreach (SequencePoint point in info.GetSequencePoints().Where(p => !p.IsHidden))
                {
                    DocumentHandle documentHandle = point.Document.IsNil ? info.Document : point.Document;
                    MetadataReader documentReader = deltaPdb;
                    Document document = documentReader.GetDocument(documentHandle);
                    // Portable-PDB delta heaps are generation-local. Reading through
                    // the owning reader preserves their document/checksum identity.
                    Guid algorithm = documentReader.GetGuid(document.HashAlgorithm);
                    string algorithmName = algorithm == new Guid("8829d00f-11b8-4213-878b-770e8597ac16") ? "SHA256" :
                        algorithm == new Guid("ff1816ec-aa5e-4d10-87f7-6f4963833460") ? "SHA1" :
                        throw new InvalidDataException("Unsupported portable-PDB source checksum.");
                    points.Add(new(point.Offset, symbols.MapSource(documentReader.GetString(document.Name)), point.StartLine,
                        Convert.ToHexString(documentReader.GetBlobBytes(document.Hash)), algorithmName));
                }
                if (points.Count is < 1 or > 4096) throw new InvalidDataException("Updated methods require bounded visible sequence points.");
                updates.Add(previous with { Points = points.ToArray(), Version = previous.Version + 1 });
            }
            if (updates.Count != tokens.Length || updates.Select(m => m.Token).Distinct().Count() != tokens.Length)
                throw new InvalidDataException("Every updated method requires matching portable-PDB debug information.");
            var request = new RemoteHotReloadDelta(Version, stop, target.Id, target.LoadGeneration, target.Mvid,
                target.Generation, updateId, Convert.ToBase64String(metadata), Convert.ToBase64String(il), updates.ToArray());
            if (RemoteProtocol.Pack(request).GetRawText().Length > RemoteProtocol.MaximumPayload - 1024)
                throw new InvalidDataException("Hot Reload symbols and deltas exceed the wire frame limit.");
            module.Pending = true;
            var pending = new Pending(this, module, request, md, pp, Resolve(definition.GenerationId), localLayouts);
            pp = null;
            return pending;
        }
        catch { md.Dispose(); pp?.Dispose(); throw; }
    }

    private static byte[] ValidateLocals(Module module, int token, RemoteMethodSymbols previous,
        MetadataReader[] readers, MetadataAggregator aggregate, MetadataReader pdb, int row,
        MethodDebugInformation info, MethodDefinition changed, byte[] il)
    {
        static NotSupportedException Unsupported() => new(
            "Local updates require unchanged named primitive slots and whole-method scopes; existing storage may only gain unexposed primitive slots.");
        int debugMethods = pdb.GetEditAndContinueMapEntries().Count(handle => handle.Kind == HandleKind.MethodDebugInformation);
        if (pdb.MethodDebugInformation.Count != debugMethods || pdb.LocalScopes.Count > debugMethods ||
            pdb.LocalConstants.Count != 0) throw Unsupported();
        var scopeOwners = new HashSet<MethodDefinitionHandle>();
        var ownedLocals = new HashSet<LocalVariableHandle>();
        foreach (LocalScopeHandle handle in pdb.LocalScopes)
        {
            LocalScope scope = pdb.GetLocalScope(handle);
            int owner = MetadataTokens.GetRowNumber(scope.Method);
            if (owner < 1 || owner > debugMethods || !scopeOwners.Add(scope.Method)) throw Unsupported();
            foreach (LocalVariableHandle variable in scope.GetLocalVariables())
                if (!ownedLocals.Add(variable)) throw Unsupported();
        }
        if (ownedLocals.Count != pdb.LocalVariables.Count) throw Unsupported();
        MethodDefinitionHandle method = (MethodDefinitionHandle)MetadataTokens.EntityHandle(token);
        MethodBodyBlock baselineBody = module.Pe.GetMethodBody(readers[0].GetMethodDefinition(method).RelativeVirtualAddress);
        if (!baselineBody.LocalVariablesInitialized || baselineBody.ExceptionRegions.Length != 0 || baselineBody.LocalSignature.IsNil ||
            module.Pdb.GetMetadataReader().GetMethodDebugInformation(method).LocalSignature != baselineBody.LocalSignature)
            throw Unsupported();
        int offset = changed.RelativeVirtualAddress;
        if (offset < 0 || offset > il.Length - 12) throw new InvalidDataException("Invalid updated local method body.");
        ushort header = BinaryPrimitives.ReadUInt16LittleEndian(il.AsSpan(offset));
        int length = BinaryPrimitives.ReadInt32LittleEndian(il.AsSpan(offset + 4));
        int signatureToken = BinaryPrimitives.ReadInt32LittleEndian(il.AsSpan(offset + 8));
        if (header != 0x3013 || length <= 0 || length > il.Length - offset - 12 ||
            length != baselineBody.GetILContent().Length || (signatureToken & unchecked((int)0xFF000000)) != 0x11000000 ||
            (signatureToken & 0xFFFFFF) == 0 || MetadataTokens.GetToken(info.LocalSignature) != signatureToken)
            throw Unsupported();
        byte[] Signature(StandaloneSignatureHandle handle)
        {
            if (handle.IsNil) throw Unsupported();
            var local = (StandaloneSignatureHandle)aggregate.GetGenerationHandle(handle, out int generation);
            BlobHandle signature = readers[generation].GetStandaloneSignature(local).Signature;
            var blob = (BlobHandle)aggregate.GetGenerationHandle(signature, out int heapGeneration);
            BlobReader reader = readers[heapGeneration].GetBlobReader(blob);
            if (reader.ReadByte() != 0x07) throw Unsupported();
            int count = reader.ReadCompressedInteger();
            if (count is < 1 or > 256 || reader.RemainingBytes != count) throw Unsupported();
            byte[] types = reader.ReadBytes(count);
            if (types.Any(type => type is < 0x02 or > 0x0E)) throw Unsupported();
            return types;
        }
        int priorRows = readers.Take(readers.Length - 1).Sum(reader => reader.GetTableRowCount(TableIndex.StandAloneSig));
        EntityHandle[] mapped = readers[^1].GetEditAndContinueMapEntries()
            .Where(handle => handle.Kind == HandleKind.StandaloneSignature).ToArray();
        if (mapped.Length != readers[^1].GetTableRowCount(TableIndex.StandAloneSig) ||
            mapped.Distinct().Count() != mapped.Length || mapped.Any(handle => MetadataTokens.GetRowNumber(handle) <= priorRows))
            throw Unsupported();
        byte[] before = module.LocalLayouts.TryGetValue(token, out byte[]? committed)
            ? committed : Signature(baselineBody.LocalSignature);
        byte[] after = Signature((StandaloneSignatureHandle)MetadataTokens.EntityHandle(signatureToken));
        if (after.Length < before.Length || !after.AsSpan(0, before.Length).SequenceEqual(before)) throw Unsupported();
        RemoteManagedVariable[] Locals(MetadataReader reader, MethodDefinitionHandle owner)
        {
            LocalScopeHandle[] scopes = reader.GetLocalScopes(owner).ToArray();
            if (scopes.Length != 1) throw Unsupported();
            LocalScope scope = reader.GetLocalScope(scopes[0]);
            if (scope.Method != owner || scope.StartOffset != 0 || scope.EndOffset != length ||
                scope.GetLocalConstants().Count != 0) throw Unsupported();
            var variables = new List<RemoteManagedVariable>();
            foreach (LocalVariableHandle handle in scope.GetLocalVariables())
            {
                LocalVariable variable = reader.GetLocalVariable(handle);
                string name = reader.GetString(variable.Name);
                if (variable.Attributes != LocalVariableAttributes.None || variable.Index >= before.Length ||
                    string.IsNullOrEmpty(name) || name.Length > 8192 || reader.GetCustomDebugInformation(handle).Any())
                    throw Unsupported();
                variables.Add(new(name, variable.Index, false, scope.StartOffset, scope.EndOffset));
            }
            if (variables.Count is < 1 or > 256 || variables.Select(variable => variable.Index).Distinct().Count() != variables.Count ||
                variables.Select(variable => variable.Name).Distinct(StringComparer.Ordinal).Count() != variables.Count)
                throw Unsupported();
            return variables.OrderBy(variable => variable.Index).ToArray();
        }
        RemoteManagedVariable[] original = Locals(module.Pdb.GetMetadataReader(), method);
        // Delta PDB scope owners use generation-local method rows, unlike the
        // aggregate MethodDebugInformation identities in its EnC map.
        RemoteManagedVariable[] updated = Locals(pdb, MetadataTokens.MethodDefinitionHandle(row));
        if (!original.SequenceEqual(updated) ||
            !updated.SequenceEqual(previous.Variables.Where(variable => !variable.Parameter).OrderBy(variable => variable.Index)))
            throw Unsupported();
        if (info.GetSequencePoints().Any(point => point.Offset < 0 || point.Offset >= length)) throw Unsupported();
        return after;
    }

    public sealed class Pending : IDisposable
    {
        private readonly RemoteHotReloadSymbols owner;
        private readonly Module module;
        private MetadataReaderProvider? metadata, pdb;
        private readonly Guid encId;
        private readonly Dictionary<int, byte[]> localLayouts;
        public RemoteHotReloadDelta Request { get; }
        private bool completed;
        internal Pending(RemoteHotReloadSymbols owner, Module module, RemoteHotReloadDelta request,
            MetadataReaderProvider metadata, MetadataReaderProvider pdb, Guid encId, Dictionary<int, byte[]> localLayouts)
        {
            this.owner = owner; this.module = module; Request = request;
            this.metadata = metadata; this.pdb = pdb; this.encId = encId;
            this.localLayouts = localLayouts;
        }
        public void Acknowledge(RemoteHotReloadResult result)
        {
            ObjectDisposedException.ThrowIf(owner.disposed, owner);
            if (completed) throw new InvalidOperationException("The update acknowledgment has already been consumed.");
            if (result.UpdateId != Request.UpdateId ||
                result.Disposition is not ("Applied" or "Rejected" or "RestartRequired") ||
                result.Generation != Request.Generation + (result.Disposition == "Applied" ? 1 : 0))
                throw new InvalidDataException("Uncorrelated Hot Reload acknowledgment; restart the target and discard the compiler baseline.");
            if (result.Disposition == "Applied")
            {
                owner.symbols.Commit(Request.Mvid, Request.Methods);
                module.Metadata.Add(metadata!); module.PdbDeltas.Add(pdb!);
                metadata = null; pdb = null;
                module.EncId = encId;
                foreach (var (token, layout) in localLayouts) module.LocalLayouts[token] = layout;
                ++module.Generation;
            }
            completed = true;
            Dispose();
        }
        public void Dispose()
        {
            metadata?.Dispose(); pdb?.Dispose(); metadata = null; pdb = null;
            completed = true;
            module.Pending = false;
        }
    }

    internal sealed class Module : IDisposable
    {
        public PEReader Pe { get; }
        public MetadataReaderProvider Pdb { get; }
        public List<MetadataReaderProvider> Metadata { get; } = [];
        public List<MetadataReaderProvider> PdbDeltas { get; } = [];
        public Guid EncId { get; set; }
        public int Generation { get; set; }
        public bool Pending { get; set; }
        public Dictionary<int, byte[]> LocalLayouts { get; } = [];
        public Module(string path)
        {
            if (new FileInfo(path).Length + new FileInfo(Path.ChangeExtension(path, ".pdb")).Length > 64 * 1024 * 1024)
                throw new InvalidDataException("Hot Reload baseline PE/PDB exceeds 64 MiB.");
            Pe = new PEReader(ImmutableArray.Create(File.ReadAllBytes(path)));
            try { Pdb = MetadataReaderProvider.FromPortablePdbImage(ImmutableArray.Create(File.ReadAllBytes(Path.ChangeExtension(path, ".pdb")))); }
            catch { Pe.Dispose(); throw; }
        }
        public void Dispose()
        {
            foreach (var provider in Metadata) provider.Dispose();
            foreach (var provider in PdbDeltas) provider.Dispose();
            Pdb.Dispose(); Pe.Dispose();
        }
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        foreach (Module module in modules.Values) module.Dispose();
        modules.Clear();
    }
}
