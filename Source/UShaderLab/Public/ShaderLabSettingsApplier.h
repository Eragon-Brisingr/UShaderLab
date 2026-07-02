// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UMaterial;

/**
 * Applies the long-tail (non-typed) ShaderLab settings onto a UMaterial, shared by the editor graph
 * builder and the cooked runtime shell builder so the same flags drive shader compilation
 * everywhere.
 *
 * Reflected settings: arbitrary `Key = Value` pairs resolved against an allowlist of UMaterial
 * properties and coerced by reflection (float/int/bool-bitfield/enum-by-name).
 *
 * (Material usage is intentionally NOT a ShaderLab concern: base materials are templates with no
 * usage flags. Usage is established per-instance on the UShaderLabMaterialInstanceConstant — the
 * editor auto-sets it on mesh assignment, or the author ticks it in the instance's Usage Flag
 * Overrides — so only the vertex-factory permutations actually used get compiled.)
 *
 * Contract: an unknown/disallowed key or an unresolvable value is collected into OutErrors (a hard
 * build failure / cook abort) — never silently skipped.
 */
struct USHADERLAB_API FShaderLabSettingsApplier
{
	/** Apply reflected settings. Returns false (and appends to OutErrors) on any rejected entry. */
	static bool ApplyReflectedSettings(
		UMaterial& Material,
		const TArray<TPair<FString, FString>>& RawSettings,
		TArray<FString>& OutErrors);
};
