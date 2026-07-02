// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ShaderLabModel.h"

/**
 * Resolves the transitive `.uslfunc` import closure of a shader (or library) model: loads + parses each
 * imported library, detects cycles / namespace conflicts / duplicate function names, and promotes every
 * library's properties onto the consuming material (namespaced so same-named properties across libraries
 * stay distinct).
 *
 * Pure model logic (no Engine/GPU dependency): the file bytes come in through an injected source loader,
 * so this is unit-testable with in-memory sources and reused by the editor graph builder with a
 * disk-backed loader. Promotion is an editor/cook-build concern (the cooked runtime never resolves
 * imports — the MIC's baked shader map already carries the promoted parameters).
 */

/** One library in the resolved closure. */
struct USHADERLAB_API FShaderLabResolvedLibrary
{
	/** Canonical (lower-cased, forward-slashed) virtual path, used as the dedup key. */
	FString CanonicalPath;
	/** Virtual path as first imported (for diagnostics / #line paths). */
	FString VirtualPath;
	/** Effective promotion namespace ("" = merge promoted properties by bare name). */
	FString Namespace;
	/** The parsed library model (its Functions/Includes/LocalCode are emitted by the graph builder). */
	FShaderLabModel Model;

	/**
	 * For every property visible in THIS library file (its own + all transitively imported libraries'),
	 * maps the bare in-HLSL identifier to the promoted material-parameter name that a function body's
	 * reference must be rewritten to. Texture properties also map the `<Name>Sampler` alias. StaticBool
	 * properties map to their bare name (they promote by name and reach bodies via the global `#define`).
	 */
	TMap<FName, FName> PropRewrite;
};

struct USHADERLAB_API FShaderLabResolvedProgram
{
	/**
	 * Final material-parameter set: the root shader's own properties first, then every library's promoted
	 * properties (namespaced, deduped by promoted name). This replaces Model.Properties for parameter-node
	 * creation in the graph builder.
	 */
	TArray<FShaderLabProperty> Properties;

	/** Libraries in dependency order (a library appears before any library that imports it). */
	TArray<FShaderLabResolvedLibrary> Libraries;

	/** Promoted-property name -> the source library index it came from (INDEX_NONE = the root shader). */
	TMap<FName, int32> PropertyOwner;

	/** Function name -> owning library index (functions are unique across the whole closure). */
	TMap<FName, int32> FunctionOwnerLibrary;

	/** Find a library function by name across the closure; returns nullptr (and INDEX_NONE) if absent. */
	const FShaderLabFunction* FindFunction(FName Name, int32& OutLibraryIndex) const;
};

class USHADERLAB_API FShaderLabImportResolver
{
public:
	/**
	 * Load the source text for a virtual `.uslfunc` path. Returns true and fills OutSource (and OutDiskPath,
	 * the absolute on-disk path used for `#line` error mapping) on success; on failure returns false and
	 * fills OutError. In tests the disk path may simply echo the virtual path.
	 */
	using FSourceLoader = TFunction<bool(const FString& /*VirtualPath*/, FString& /*OutSource*/, FString& /*OutDiskPath*/, FString& /*OutError*/)>;

	/**
	 * Resolve RootModel's transitive import closure. Returns true on success; on failure OutErrors is
	 * non-empty (each message is already prefixed for the shader-compile error path where relevant).
	 */
	static bool Resolve(
		const FShaderLabModel& RootModel,
		const FSourceLoader& Loader,
		FShaderLabResolvedProgram& OutProgram,
		TArray<FString>& OutErrors);

	/** The promoted material-parameter name for a property under a namespace (StaticBool ignores namespace). */
	static FName PromoteName(const FString& Namespace, const FShaderLabProperty& Prop);
};
