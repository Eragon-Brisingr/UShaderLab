// Copyright FlecsProj. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ShaderLabModel.h"

class UPackage;
class UMaterial;

/**
 * Broadcast when a base material shell has been created/located and needs its contents filled:
 * in the editor the graph builder rebuilds the expression graph; at cooked runtime the shell
 * builder applies settings + attaches the precompiled shader map.
 */
DECLARE_MULTICAST_DELEGATE_TwoParams(FOnShaderLabBuildMaterial, UMaterial& /*Material*/, const FShaderLabModel& /*Model*/);

/**
 * Owns the in-memory base materials. They live in a compiled-in package named "/Script/UShaderLab"
 * so that saved assets (MICs) can hard-reference them by object path and have that import resolve
 * via FindObject in editor, cook AND cooked runtime without any .uasset on disk — the same trick
 * the engine uses for all native /Script packages. Materials must be created before any referencing
 * asset is resolved (cook start / early runtime).
 */
class USHADERLAB_API FShaderLabMaterialRegistry
{
public:
	static FShaderLabMaterialRegistry& Get();

	/** The compiled-in "/Script/UShaderLab" package (created on first use, kept rooted). */
	UPackage* GetPackage();

	/** Deterministic, UObject-safe object name for a shader name like "ShaderLab/RustyMetal". */
	static FString MakeObjectName(const FString& ShaderName);

	/** Full object path, e.g. "/Script/UShaderLab.ShaderLab_RustyMetal". */
	static FString MakeObjectPath(const FString& ShaderName);

	/** Find an already-created base material by shader name (nullptr if absent). */
	UMaterial* FindMaterial(const FString& ShaderName) const;

	/**
	 * Find-or-create the base material for `Model`, register it for path resolution, and
	 * broadcast OnBuildMaterial so a bound builder fills it in. Idempotent per shader name.
	 */
	UMaterial* RegisterFromModel(const FShaderLabModel& Model);

	FOnShaderLabBuildMaterial& OnBuildMaterial() { return BuildMaterialDelegate; }

	/** Models registered so far, keyed by object name (used by the instance factory picker and the example/validation commandlets). */
	const TMap<FString, FShaderLabModel>& GetRegisteredModels() const { return RegisteredModels; }

private:
	UPackage* Package = nullptr;
	FOnShaderLabBuildMaterial BuildMaterialDelegate;
	TMap<FString, FShaderLabModel> RegisteredModels;
};
