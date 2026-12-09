using System.Buffers.Binary;
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Reflection.PortableExecutable;
using System.Security.Cryptography;

namespace DncDbg.Remote;

/// <summary>Host portable-PDB catalog. Only tokens, MVIDs and source-checked sequence points cross the wire.</summary>
public sealed class RemoteSymbols
{
    private static readonly Guid Sha256 = new("8829d00f-11b8-4213-878b-770e8597ac16");
    private static readonly Guid Sha1 = new("ff1816ec-aa5e-4d10-87f7-6f4963833460");
    private readonly Func<string, string> mapSource;
    private readonly Dictionary<(string Mvid, int Token, int Version), RemoteMethodSymbols> history = [];
    public RemoteModuleSymbols[] Modules { get; private set; }
    public RemoteSymbols(string assetsPath, IReadOnlyDictionary<string, string>? sourceFileMap = null)
    {
        if (sourceFileMap?.Count > 64) throw new ArgumentException("Remote source maps are limited to 64 prefixes.");
        var mappings = (sourceFileMap ?? new Dictionary<string, string>()).Select(pair =>
        {
            string prefix = pair.Key.Replace('\\', '/').TrimEnd('/');
            if (string.IsNullOrWhiteSpace(prefix) || prefix.Split('/').Contains("..") ||
                !(prefix.StartsWith('/') || prefix.Length > 2 && char.IsAsciiLetter(prefix[0]) && prefix[1] == ':' && prefix[2] == '/') ||
                !Path.IsPathRooted(pair.Value))
                throw new ArgumentException("Source maps require absolute build prefixes and local source directories.");
            return (Prefix: prefix, Local: Path.GetFullPath(pair.Value));
        }).OrderByDescending(pair => pair.Prefix.Length).ToArray();
        mapSource = Map;
        Modules = Directory.EnumerateFiles(assetsPath, "*.dll").Order(StringComparer.Ordinal)
            .Where(path => File.Exists(Path.ChangeExtension(path, ".pdb"))).Take(257).Select(Read)
            .Select(module => module with { Methods = module.Methods.Select(method => method with
                { Points = method.Points.Select(point => point with { Source = Map(point.Source) }).ToArray() }).ToArray() }).ToArray();
        if (Modules.Length is 0 or > 256)
            throw new InvalidDataException("remote.assetsPath must contain 1–256 matching PE/portable-PDB pairs.");

        string Map(string source)
        {
            string normalized = source.Replace('\\', '/');
            foreach (var (prefix, local) in mappings)
            {
                StringComparison comparison = prefix.Length > 1 && prefix[1] == ':' ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal;
                if (!normalized.Equals(prefix, comparison) && !normalized.StartsWith(prefix + "/", comparison)) continue;
                string path = Path.GetFullPath(Path.Combine(local,
                    normalized[prefix.Length..].TrimStart('/').Replace('/', Path.DirectorySeparatorChar)));
                if (path != local && !path.StartsWith(Path.TrimEndingDirectorySeparator(local) + Path.DirectorySeparatorChar,
                    OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal))
                    throw new InvalidDataException("Mapped PDB source escapes its configured local prefix.");
                return path;
            }
            return source;
        }
    }

    public RemoteBreakpoints Bind(string source, int[] lines)
    {
        string full = Path.GetFullPath(source);
        var locations = new List<RemoteManagedLocation>();
        foreach (int line in lines)
        {
            var matches = Modules.SelectMany(module => module.Methods.SelectMany(method =>
                method.Points.Where(point => Path.GetFullPath(point.Source) == full && point.Line == line)
                    .Select(point => (module, method, point)))).ToArray();
            if (matches.Length != 1)
                throw new InvalidDataException($"No unique portable-PDB sequence point for {full}:{line}.");
            var (module, method, point) = matches[0];
            byte[] content = File.ReadAllBytes(full);
            byte[] hash = point.Algorithm switch
            {
                "SHA256" => SHA256.HashData(content),
                "SHA1" => SHA1.HashData(content),
                _ => throw new InvalidDataException("Unsupported portable-PDB source checksum."),
            };
            if (Convert.ToHexString(hash) != point.Checksum)
                throw new InvalidDataException($"The source checksum does not match the target portable PDB: {full}");
            locations.Add(new(module.Mvid, method.Token, point.Offset, method.Name,
                method.Variables.Where(v => point.Offset >= v.StartOffset && point.Offset < v.EndOffset).ToArray(), method.Version));
        }

        return new(full, lines, Locations: locations.ToArray());
    }

    internal string MapSource(string source) => mapSource(source);
    internal void Commit(string mvid, RemoteMethodSymbols[] methods)
    {
        foreach (RemoteMethodSymbols old in Modules.Single(m => m.Mvid == mvid).Methods.Where(m => methods.Any(n => n.Token == m.Token)))
            history.Add((mvid, old.Token, old.Version), old);
        Modules = Modules.Select(module => module.Mvid != mvid ? module : module with
        {
            Methods = module.Methods.Select(old => methods.SingleOrDefault(method => method.Token == old.Token) ?? old).ToArray(),
        }).ToArray();
    }

    public bool IsSourceCurrent(RemoteFrame frame)
    {
        RemoteMethodSymbols? method = Modules.FirstOrDefault(m => m.Mvid == frame.Mvid)?.Methods
            .FirstOrDefault(m => m.Token == frame.MethodToken && m.Version == frame.CodeVersion);
        if (method == null && frame.Mvid != null) history.TryGetValue((frame.Mvid, frame.MethodToken, frame.CodeVersion), out method);
        RemoteSequencePoint? point = method?.Points.FirstOrDefault(p => p.Source == frame.Source && p.Line == frame.Line);
        if (point == null || !File.Exists(point.Source) || new FileInfo(point.Source).Length > 16 * 1024 * 1024) return false;
        byte[] source = File.ReadAllBytes(point.Source);
        byte[] checksum = point.Algorithm switch
        {
            "SHA256" => SHA256.HashData(source),
            "SHA1" => SHA1.HashData(source),
            _ => throw new InvalidDataException("Unsupported portable-PDB source checksum."),
        };
        return Convert.ToHexString(checksum) == point.Checksum;
    }

    public IEnumerable<RemoteConfiguration> ConfigurationChunks()
    {
        bool append = false;
        foreach (RemoteModuleSymbols module in Modules)
        {
            foreach (RemoteTypeSymbols[] types in module.Types.Chunk(64))
            {
                yield return new([module with { Types = types, Methods = [] }], append);
                append = true;
            }
            foreach (RemoteMethodSymbols method in module.Methods)
            {
                var fragments = method.Points.Length == 0 ? new[] { Array.Empty<RemoteSequencePoint>() } : method.Points.Chunk(32);
                foreach (RemoteSequencePoint[] points in fragments)
                {
                    yield return new([module with { Types = [], Methods = [method with { Points = points }] }], append);
                    append = true;
                }
            }
        }
    }

    private static RemoteModuleSymbols Read(string path)
    {
        using FileStream assembly = File.OpenRead(path), pdbFile = File.OpenRead(Path.ChangeExtension(path, ".pdb"));
        using var pe = new PEReader(assembly);
        using var provider = MetadataReaderProvider.FromPortablePdbStream(pdbFile);
        MetadataReader metadata = pe.GetMetadataReader(), pdb = provider.GetMetadataReader();
        DebugDirectoryEntry entry = pe.ReadDebugDirectory().Single(x => x.Type == DebugDirectoryEntryType.CodeView);
        CodeViewDebugDirectoryData cv = pe.ReadCodeViewDebugDirectoryData(entry);
        var id = pdb.DebugMetadataHeader!.Id;
        if (id.Length != 20 || cv.Age != 1 || cv.Guid != new Guid(id.AsSpan(0, 16)) ||
            entry.Stamp != BinaryPrimitives.ReadUInt32LittleEndian(id.AsSpan(16, 4)))
            throw new InvalidDataException($"Portable PDB identity mismatch for {path}.");
        var methods = new List<RemoteMethodSymbols>();
        var types = new List<RemoteTypeSymbols>();
        foreach (TypeDefinitionHandle typeHandle in metadata.TypeDefinitions)
        {
            TypeDefinition type = metadata.GetTypeDefinition(typeHandle);
            string typeName = metadata.GetString(type.Namespace) + "." + metadata.GetString(type.Name);
            types.Add(new(MetadataTokens.GetToken(typeHandle), typeName,
                type.GetFields().Where(h => (metadata.GetFieldDefinition(h).Attributes & FieldAttributes.Static) == 0)
                    .Select(h => new RemoteFieldSymbols(MetadataTokens.GetToken(h), metadata.GetString(metadata.GetFieldDefinition(h).Name))).ToArray()));
            foreach (MethodDefinitionHandle methodHandle in type.GetMethods())
            {
                MethodDefinition method = metadata.GetMethodDefinition(methodHandle);
                MethodDebugInformation info = pdb.GetMethodDebugInformation(methodHandle);
                var points = new List<RemoteSequencePoint>();
                foreach (SequencePoint point in info.GetSequencePoints().Where(p => !p.IsHidden))
                {
                    Document document = pdb.GetDocument(point.Document.IsNil ? info.Document : point.Document);
                    Guid algorithm = pdb.GetGuid(document.HashAlgorithm);
                    points.Add(new(point.Offset, pdb.GetString(document.Name), point.StartLine,
                        Convert.ToHexString(pdb.GetBlobBytes(document.Hash)), algorithm == Sha256 ? "SHA256" : algorithm == Sha1 ? "SHA1" : "unsupported"));
                }
                var variables = new List<RemoteManagedVariable>();
                bool instance = (method.Attributes & MethodAttributes.Static) == 0;
                if (instance) variables.Add(new("this", 0, true));
                foreach (ParameterHandle parameterHandle in method.GetParameters())
                {
                    Parameter parameter = metadata.GetParameter(parameterHandle);
                    if (parameter.SequenceNumber > 0)
                        variables.Add(new(metadata.GetString(parameter.Name), parameter.SequenceNumber - 1 + (instance ? 1 : 0), true));
                }
                foreach (LocalScopeHandle scopeHandle in pdb.GetLocalScopes(methodHandle))
                {
                    LocalScope scope = pdb.GetLocalScope(scopeHandle);
                    foreach (LocalVariableHandle localHandle in scope.GetLocalVariables())
                    {
                        LocalVariable local = pdb.GetLocalVariable(localHandle);
                        if ((local.Attributes & LocalVariableAttributes.DebuggerHidden) == 0)
                            variables.Add(new(pdb.GetString(local.Name), local.Index, false, scope.StartOffset, scope.EndOffset));
                    }
                }
                methods.Add(new(MetadataTokens.GetToken(methodHandle), typeName + "." + metadata.GetString(method.Name),
                    points.ToArray(), variables.ToArray()));
            }
        }
        return new(Convert.ToHexString(metadata.GetGuid(metadata.GetModuleDefinition().Mvid).ToByteArray()),
            Path.GetFileNameWithoutExtension(path), methods.ToArray(), types.ToArray());
    }
}
