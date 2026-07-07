// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UMaterial;

/**
 * Applies the long-tail (non-typed) ShaderLab settings onto a UMaterial, shared by the editor graph
 * builder and the cooked runtime shell builder so the same flags drive shader compilation
 * everywhere.
 *
 * Reflected settings: arbitrary `Key = Value` pairs resolved by reflection against ANY editable
 * (CPF_Edit) UMaterial property and coerced via the engine's own text importer (FProperty::ImportText —
 * bool / numeric / enum-by-name / FName / FString / object-ref-by-asset-path / struct literal). This
 * means the DSL tracks the full set of material settings automatically, with no hand-maintained
 * allowlist. Struct settings use dotted sub-field keys, e.g. `DisplacementScaling.Magnitude = 2.0`.
 *
 * A small deny set covers properties ShaderLab controls itself (MaterialDomain — use the first-class
 * `Domain` key; ShadingModel(s) — from the entry; bUseMaterialAttributes; bUsedWith* — per-instance
 * usage) and non-config internals. Arrays are not settable (SL_SETTINGS splits on commas).
 *
 * (Material usage is intentionally NOT a ShaderLab concern: base materials are templates with no
 * usage flags. Usage is established per-instance on the UShaderLabMaterialInstanceConstant.)
 *
 * Contract: at cook / in the editor an unknown key, a denied key, or an unresolvable value is collected
 * into OutErrors (a hard build failure / cook abort). At cooked runtime a "not found" key is an
 * editor-only property already baked into the shader map at cook, so it is skipped silently.
 */
struct USHADERLAB_API FShaderLabSettingsApplier
{
	/** Apply reflected settings. Returns false (and appends to OutErrors) on any rejected entry. */
	static bool ApplyReflectedSettings(
		UMaterial& Material,
		const TArray<TPair<FString, FString>>& RawSettings,
		TArray<FString>& OutErrors);

	/**
	 * If the given top-level UMaterial property name is one ShaderLab controls itself (and so cannot be set
	 * via SL_SETTINGS), returns a human-readable reason; otherwise nullptr. Shared single source of truth for
	 * both the apply path and IDE completion generation (so "what completes" == "what is accepted").
	 */
	static const TCHAR* GetControlledSettingReason(const FString& TopLevelName);
};
