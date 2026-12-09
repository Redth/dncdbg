using System.Collections.Immutable;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;

namespace DncDbg.Remote;

internal sealed class RemoteHotReloadSignatures(MetadataReader[] readers, MetadataAggregator aggregate)
    : ISignatureTypeProvider<string, object?>
{
    public bool Equal(MethodDefinition baseline, MethodDefinition changed)
    {
        BlobHandle signature = (BlobHandle)aggregate.GetGenerationHandle(changed.Signature, out int generation);
        if (readers[generation].GetBlobBytes(signature).SequenceEqual(readers[0].GetBlobBytes(baseline.Signature)))
            return true;
        // Roslyn may re-emit a TypeRef/AssemblyRef for the same parameter type.
        // Compare resolved identities, never just display names or token values.
        MethodSignature<string> before = baseline.DecodeSignature(this, null);
        BlobReader blob = readers[generation].GetBlobReader(signature);
        MethodSignature<string> after = new SignatureDecoder<string, object?>(this, readers[generation], null).DecodeMethodSignature(ref blob);
        return blob.RemainingBytes == 0 && before.Header.RawValue == after.Header.RawValue && before.GenericParameterCount == 0 &&
            after.GenericParameterCount == 0 && before.RequiredParameterCount == after.RequiredParameterCount &&
            before.ReturnType == after.ReturnType && before.ParameterTypes.SequenceEqual(after.ParameterTypes);
    }

    public bool EqualAttributeConstructor(EntityHandle baseline, EntityHandle changed)
    {
        if (baseline.Kind != HandleKind.MemberReference || changed.Kind != HandleKind.MemberReference)
            return false;
        MemberReference Member(EntityHandle handle)
        {
            var local = (MemberReferenceHandle)aggregate.GetGenerationHandle(handle, out int generation);
            return readers[generation].GetMemberReference(local);
        }
        MethodSignature<string> Signature(BlobHandle handle)
        {
            var local = (BlobHandle)aggregate.GetGenerationHandle(handle, out int generation);
            BlobReader blob = readers[generation].GetBlobReader(local);
            var signature = new SignatureDecoder<string, object?>(this, readers[generation], null).DecodeMethodSignature(ref blob);
            if (blob.RemainingBytes != 0) throw new BadImageFormatException("Trailing custom-attribute constructor signature data.");
            return signature;
        }
        MemberReference before = Member(baseline), after = Member(changed);
        if (before.Parent.Kind != HandleKind.TypeReference || after.Parent.Kind != HandleKind.TypeReference ||
            RawText(before.Name) != ".ctor" || RawText(after.Name) != ".ctor" ||
            Reference((TypeReferenceHandle)before.Parent, 0, 0) != Reference((TypeReferenceHandle)after.Parent, 0, 0))
            return false;
        MethodSignature<string> original = Signature(before.Signature), updated = Signature(after.Signature);
        return original.Header.RawValue == 0x20 && updated.Header.RawValue == 0x20 &&
            original.GenericParameterCount == 0 && updated.GenericParameterCount == 0 &&
            original.RequiredParameterCount == original.ParameterTypes.Length && updated.RequiredParameterCount == updated.ParameterTypes.Length &&
            original.ReturnType == GetPrimitiveType(PrimitiveTypeCode.Void) && original.ReturnType == updated.ReturnType &&
            original.ParameterTypes.SequenceEqual(updated.ParameterTypes);
    }

    private string Text(StringHandle handle)
    {
        string text = RawText(handle);
        return $"{text.Length}:{text}";
    }
    private string RawText(StringHandle handle)
    {
        var local = (StringHandle)aggregate.GetGenerationHandle(handle, out int generation);
        return readers[generation].GetString(local);
    }
    private string Bytes(BlobHandle handle)
    {
        if (handle.IsNil) return "";
        var local = (BlobHandle)aggregate.GetGenerationHandle(handle, out int generation);
        return Convert.ToHexString(readers[generation].GetBlobBytes(local));
    }
    private string Reference(TypeReferenceHandle handle, byte kind, int depth)
    {
        if (depth > 16) throw Unsupported();
        var local = (TypeReferenceHandle)aggregate.GetGenerationHandle(handle, out int generation);
        TypeReference type = readers[generation].GetTypeReference(local);
        string scope;
        switch (type.ResolutionScope.Kind)
        {
            case HandleKind.AssemblyReference:
                var assemblyHandle = (AssemblyReferenceHandle)aggregate.GetGenerationHandle(type.ResolutionScope, out int assemblyGeneration);
                AssemblyReference assembly = readers[assemblyGeneration].GetAssemblyReference(assemblyHandle);
                scope = $"assembly({Text(assembly.Name)}|{assembly.Version}|{Text(assembly.Culture)}|{(int)assembly.Flags}|{Bytes(assembly.PublicKeyOrToken)}|{Bytes(assembly.HashValue)})";
                break;
            case HandleKind.TypeReference:
                scope = Reference((TypeReferenceHandle)type.ResolutionScope, 0, depth + 1);
                break;
            default:
                throw Unsupported();
        }
        return $"type({kind}|{scope}|{Text(type.Namespace)}|{Text(type.Name)})";
    }
    private static NotSupportedException Unsupported() => new("Re-encoded signatures require unchanged nongeneric primitive or named types with verified assembly identities.");
    public string GetPrimitiveType(PrimitiveTypeCode typeCode) => $"primitive:{typeCode}";
    public string GetTypeFromReference(MetadataReader reader, TypeReferenceHandle handle, byte rawTypeKind) =>
        Reference(handle, rawTypeKind, 0);
    public string GetTypeFromDefinition(MetadataReader reader, TypeDefinitionHandle handle, byte rawTypeKind)
    {
        var local = (TypeDefinitionHandle)aggregate.GetGenerationHandle(handle, out int generation);
        if (generation != 0 || MetadataTokens.GetRowNumber(local) > readers[0].TypeDefinitions.Count) throw Unsupported();
        return $"definition:{rawTypeKind}:{MetadataTokens.GetToken(local)}";
    }
    public string GetArrayType(string elementType, ArrayShape shape) => throw Unsupported();
    public string GetByReferenceType(string elementType) => throw Unsupported();
    public string GetFunctionPointerType(MethodSignature<string> signature) => throw Unsupported();
    public string GetGenericInstantiation(string genericType, ImmutableArray<string> typeArguments) => throw Unsupported();
    public string GetGenericMethodParameter(object? context, int index) => throw Unsupported();
    public string GetGenericTypeParameter(object? context, int index) => throw Unsupported();
    public string GetModifiedType(string modifier, string unmodifiedType, bool isRequired) => throw Unsupported();
    public string GetPinnedType(string elementType) => throw Unsupported();
    public string GetPointerType(string elementType) => throw Unsupported();
    public string GetSZArrayType(string elementType) => throw Unsupported();
    public string GetTypeFromSpecification(MetadataReader reader, object? context, TypeSpecificationHandle handle, byte rawTypeKind) => throw Unsupported();
}
