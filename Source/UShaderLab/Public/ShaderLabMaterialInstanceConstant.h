// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/EngineVersionComparison.h"
#include "ShaderLabMaterialInstanceConstant.generated.h"

/**
 * A Material Instance Constant parented (directly or transitively) to a ShaderLab in-memory
 * /Script base material.
 *
 * ShaderLab base materials live as pure in-memory /Script objects with NO serialized shader map.
 * To render an instance of one without serializing the base's shader map (and the engine changes
 * that would require), this subclass forces a *self-contained* static permutation — i.e. flips
 * UMaterialInstance::bHasStaticPermutationResource to true so the instance compiles + cooks its OWN
 * shader map through the standard pipeline — but ONLY when its immediate parent is one of those
 * /Script base materials (a "root" instance).
 *
 * When the parent is another material instance (a "child"), it falls through to stock behavior so
 * the child DEFERS to and SHARES the root's shader map. That keeps the shader-map count bounded:
 * many color/parameter variants off one root share a single compiled map instead of each compiling
 * its own (no combinatorial explosion). See ShaderLabMICShaderMapSpikeTest for the proof.
 */
UCLASS()
class USHADERLAB_API UShaderLabMaterialInstanceConstant : public UMaterialInstanceConstant
{
	GENERATED_BODY()

public:
	//~ UMaterialInstance interface
	virtual bool HasOverridenBaseProperties() const override;
	//~ End UMaterialInstance interface

	//~ UObject interface
	virtual void PostLoad() override;
	//~ End UObject interface

#if UE_VERSION_OLDER_THAN(5, 8, 0)
	// --- Per-instance material usage (UE 5.7 backport of 5.8's per-instance UsageFlags) ------------------
	// UE 5.7 has no instance-level usage override: FMaterialResource::IsUsedWith*() reads the BASE material's
	// bUsedWith* only. Since a ShaderLab base is a transient /Script shell (usage=0, never cooked), per-instance
	// usage must live on THIS instance. UE 5.8 added exactly this (BasePropertyOverrides.UsageFlags + resource
	// reading MaterialInstance->GetUsageByFlag). We reproduce that here — entirely in the subclass, no engine
	// change — so the instance's own static-permutation shader map compiles only the vertex-factory permutations
	// its recorded usages need (on-demand, minimal variants). On 5.8 this whole block is compiled out and the
	// engine's native mechanism is used instead.
	//
	// CheckMaterialUsage records the requested usage into ShaderLabUsageMask (and recompiles); the custom
	// FShaderLabMaterialResource (returned from AllocatePermutationResource) reads the mask in its IsUsedWith*
	// overrides (compile-time gating) and folds it into GetShaderMapId (cache invalidation); CheckMaterialUsage_
	// Concurrent answers the runtime draw-time check from the mask.
	virtual bool CheckMaterialUsage(const EMaterialUsage Usage) override;
	virtual bool CheckMaterialUsage_Concurrent(const EMaterialUsage Usage) const override;
	virtual FMaterialResource* AllocatePermutationResource() override;

	/** True if the given usage bit is recorded on this instance. */
	bool HasShaderLabUsage(EMaterialUsage Usage) const { return (ShaderLabUsageMask & (1u << static_cast<uint32>(Usage))) != 0u; }
	uint32 GetShaderLabUsageMask() const { return ShaderLabUsageMask; }
#endif // UE_VERSION_OLDER_THAN(5, 8, 0)

#if WITH_EDITOR
	//~ UObject interface
	virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;
	//~ End UObject interface
#endif

	/** Asset-registry tag key exposing the source `.usl` virtual path for Content Browser filtering. */
	static const FName ShaderLabPathTagName;

	/**
	 * Resolve the source `.usl` virtual path for a material by walking up the parent chain to the
	 * ShaderLab base material and reading its UShaderLabMaterialAssetUserData. Empty if not a ShaderLab
	 * material. Works for any instance depth (child instances inherit the root's path).
	 */
	static FString GetShaderLabPath(const UMaterialInterface* Material);

#if WITH_EDITOR
	/**
	 * Re-derive this ROOT instance's cook-inclusion data (CachedExpressionData copy + profile overrides) from the
	 * CURRENT base graph. Called by the editor's `.usl` hot-reload path after the base material is rebuilt: the
	 * base graph's referenced assets may have changed (MPC/profile added/removed), but BuildSelfContainedCachedExpressionData
	 * early-outs on the existing copy and the anti-reset flag keeps stock UpdateCachedData from refreshing it — so
	 * the resident MIC would otherwise keep stale data (and an in-editor iterative cook would serialize it). Resets
	 * the derived state first, then rebuilds. No-op on non-root instances. (The packaged BuildCookRun path loads the
	 * MIC fresh → PostLoad re-derives, so the shipped pak is never stale; this only hardens the in-editor session.)
	 */
	void RefreshShaderLabDerivedData();

	/**
	 * Test/diagnostic: does this instance carry its OWN FMaterialCachedExpressionData (vs. falling back to the
	 * parent's via GetCachedExpressionData)? Only the own copy is serialized into the cook, so a regression that
	 * dropped it — or the anti-reset flag that keeps it alive — is only observable through this, not through
	 * GetCachedExpressionData() (which hides the distinction behind the parent fallback).
	 */
	bool HasOwnShaderLabCachedExpressionData() const { return CachedExpressionData != nullptr; }
#endif

private:
	/**
	 * Return this instance's immediate parent iff it is a ShaderLab /Script base material (i.e. this is a ROOT
	 * instance — see the class comment / HasOverridenBaseProperties); nullptr otherwise. The single source of truth
	 * for "am I a root", used by HasOverridenBaseProperties, the cook-data builders and the hot-reload refresh.
	 */
	const UMaterial* GetShaderLabRootBase() const;

#if WITH_EDITOR
	/**
	 * Give this ROOT instance its OWN FMaterialCachedExpressionData (a copy of the /Script base material's).
	 * Stock UMaterialInstanceConstant only builds its own for layered instances; otherwise it defers to the
	 * parent's. Our parent is the MEMORY-ONLY /Script base material, whose cached data is never serialized —
	 * so the /Game assets the base graph references (Material Parameter Collections, texture assets, functions)
	 * would be invisible to the cook's reference gathering AND never loaded at runtime (e.g. an MPC's uniform
	 * buffer → fatal "Failed to find parameter collection buffer"). Copying the base's cached data onto this
	 * instance makes the engine's standard UMaterialInterface::Serialize harvest + serialize those hard refs.
	 * FMaterialCachedExpressionData is serialized ONLY under a cooking archive (MaterialInterface.cpp), so a
	 * plain in-editor save does NOT persist it — it is re-derived each load/cook, keeping the memory base
	 * resource-transparent (editing the .usl needs no MIC re-save).
	 */
	void BuildSelfContainedCachedExpressionData();

	/**
	 * Set this ROOT instance's Subsurface/Specular/Toon profile overrides from the source `.usl` model's profile
	 * paths. Unlike Material Parameter Collections, Substrate profiles are not part of FMaterialCachedExpressionData;
	 * they live on the memory-only /Script base and resolve via the parent chain, so they are never cooked. Setting
	 * them as this instance's own hard-ref overrides makes the cook include them and the runtime apply them.
	 *
	 * NOTE: unlike CachedExpressionData, the override fields (bOverride*Profile / *ProfileOverride) are ordinary
	 * UPROPERTYs — a plain in-editor save DOES persist them. That is harmless: PostLoad re-derives them every load
	 * (self-healing if the .usl's profile path later changes), and the generating commandlet does not save after
	 * PostLoad, so the checked-in demo .uassets carry no override. It is NOT cook-only-serialized the way the
	 * cached-expression copy is.
	 */
	void ApplyShaderLabProfileOverrides();
#endif

#if UE_VERSION_OLDER_THAN(5, 8, 0)
	/**
	 * Per-instance material-usage bitmask (bit i = 1<<EMaterialUsage). Backports UE 5.8's per-instance usage to
	 * 5.7. A UPROPERTY (tagged serialization) so it persists across save/cook AND upgrades safely: on a later
	 * 5.8 the `#if` drops this property, and the engine's tagged property serialization simply skips the unknown
	 * tag when loading a 5.7-authored asset (a raw FArchive append here instead corrupted the export serial size
	 * — "Serial size mismatch" — and was NOT upgrade-safe). On 5.8 the whole block is excluded (zero footprint).
	 */
	UPROPERTY()
	uint32 ShaderLabUsageMask = 0;
#endif
};
