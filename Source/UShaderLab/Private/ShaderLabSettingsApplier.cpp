// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabSettingsApplier.h"

#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Misc/StringOutputDevice.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"

namespace ShaderLabSettings_Private
{
	// Resolve a (possibly dotted) key such as "DisplacementScaling.Magnitude" to the leaf property + the
	// address of its value. OutTop is the top-level UMaterial property (used for the deny/editable checks).
	// bOutNotFound = a segment does not exist (a typo at cook, or an editor-only member stripped from the
	// cooked class at runtime) — distinguished from a structural error (dotting into a non-struct).
	bool ResolveKeyPath(UMaterial& Material, const FString& Key,
		FProperty*& OutTop, FProperty*& OutLeaf, void*& OutValuePtr, bool& bOutNotFound, FString& OutReason)
	{
		bOutNotFound = false;
		OutTop = OutLeaf = nullptr;
		OutValuePtr = nullptr;

		TArray<FString> Segments;
		Key.ParseIntoArray(Segments, TEXT("."));
		if (Segments.Num() == 0)
		{
			OutReason = TEXT("empty setting key");
			return false;
		}

		FProperty* Prop = UMaterial::StaticClass()->FindPropertyByName(FName(*Segments[0]));
		if (!Prop)
		{
			bOutNotFound = true;
			return false;
		}
		OutTop = Prop;
		void* ValuePtr = Prop->ContainerPtrToValuePtr<void>(&Material);

		for (int32 i = 1; i < Segments.Num(); ++i)
		{
			FStructProperty* StructProp = CastField<FStructProperty>(Prop);
			if (!StructProp)
			{
				OutReason = FString::Printf(TEXT("'%s' is not a struct; cannot access sub-field '%s'"), *Segments[i - 1], *Segments[i]);
				return false;
			}
			FProperty* Sub = StructProp->Struct->FindPropertyByName(FName(*Segments[i]));
			if (!Sub)
			{
				bOutNotFound = true; // unknown sub-field (typo) or editor-only member stripped at runtime
				return false;
			}
			ValuePtr = Sub->ContainerPtrToValuePtr<void>(ValuePtr);
			Prop = Sub;
		}

		OutLeaf = Prop;
		OutValuePtr = ValuePtr;
		return true;
	}

	// Accept only user-facing material configuration: the property must be editable in the material editor
	// (CPF_Edit) and not read-only/deprecated. This is what "all the settings a UMaterial exposes" means,
	// while filtering out transient/derived/internal members.
	bool IsAcceptableTopProperty(const FProperty* Top, FString& OutReason)
	{
		if (!Top->HasAnyPropertyFlags(CPF_Edit))
		{
			OutReason = TEXT("not an editable material property");
			return false;
		}
		if (Top->HasAnyPropertyFlags(CPF_EditConst | CPF_Deprecated))
		{
			OutReason = TEXT("read-only or deprecated property");
			return false;
		}
		return true;
	}

	// Coerce `Value` into the leaf property via the engine's own text importer, which handles every leaf
	// type uniformly (bool / numeric / enum-by-name / FName / FString / object reference by asset path /
	// struct literal), matching the format UE uses in .ini and copy/paste. Arrays are rejected explicitly
	// (SL_SETTINGS splits on commas, so a list value cannot be expressed).
	bool CoerceLeaf(UMaterial& Material, FProperty* Leaf, void* ValuePtr, const FString& Value, FString& OutReason)
	{
		if (CastField<FArrayProperty>(Leaf))
		{
			OutReason = TEXT("array properties are not settable via SL_SETTINGS");
			return false;
		}

		FStringOutputDevice ImportErrors;
		const TCHAR* Consumed = Leaf->ImportText_Direct(*Value, ValuePtr, &Material, PPF_None, &ImportErrors);
		if (Consumed == nullptr)
		{
			const FString Detail = ImportErrors.TrimStartAndEnd();
			OutReason = Detail.IsEmpty()
				? FString::Printf(TEXT("cannot parse '%s' as %s"), *Value, *Leaf->GetClass()->GetName())
				: Detail;
			return false;
		}
		return true;
	}
}

const TCHAR* FShaderLabSettingsApplier::GetControlledSettingReason(const FString& TopName)
{
	// Properties ShaderLab controls itself, or that are not "material configuration" — NOT settable via
	// SL_SETTINGS. (Domain/BlendMode/TwoSided are consumed as first-class keys and never reach here.)
	// Everything else that is an editable UMaterial property is accepted by reflection, so the DSL tracks
	// the engine's material settings automatically without a hand-maintained allowlist.
	if (TopName == TEXT("MaterialDomain"))         { return TEXT("use the first-class `Domain` key"); }
	if (TopName == TEXT("BlendMode"))              { return TEXT("use the first-class `BlendMode` key"); }
	if (TopName == TEXT("TwoSided"))               { return TEXT("use the first-class `TwoSided` key"); }
	if (TopName == TEXT("ShadingModel") ||
		TopName == TEXT("ShadingModels"))          { return TEXT("the shading model is derived from the material's entry (SL_SURFACE / SL_UNLIT / SL_SLAB BSDF)"); }
	if (TopName == TEXT("bUseMaterialAttributes")) { return TEXT("ShaderLab wires individual material pins, not a MaterialAttributes struct"); }
	if (TopName == TEXT("bEnableNewHLSLGenerator") ||
		TopName == TEXT("bEnableExecWire"))        { return TEXT("experimental translator toggle not supported by ShaderLab"); }
	if (TopName.StartsWith(TEXT("bUsedWith")))     { return TEXT("material usage is per-instance; set it via CheckMaterialUsage on the instance, not on the base"); }
	return nullptr; // not controlled — settable by reflection
}

bool FShaderLabSettingsApplier::ApplyReflectedSettings(
	UMaterial& Material,
	const TArray<TPair<FString, FString>>& RawSettings,
	TArray<FString>& OutErrors)
{
	using namespace ShaderLabSettings_Private;

	bool bOk = true;
	for (const TPair<FString, FString>& Pair : RawSettings)
	{
		const FString& Key = Pair.Key;
		const FString& Value = Pair.Value;

		// Top-level name (before any '.') for the deny check.
		FString TopName = Key;
		int32 DotIdx = INDEX_NONE;
		if (Key.FindChar(TEXT('.'), DotIdx))
		{
			TopName = Key.Left(DotIdx);
		}

		if (const TCHAR* DenyReason = FShaderLabSettingsApplier::GetControlledSettingReason(TopName))
		{
			OutErrors.Add(FString::Printf(TEXT("Setting '%s' is controlled by ShaderLab and cannot be set here: %s"), *Key, DenyReason));
			bOk = false;
			continue;
		}

		FProperty* Top = nullptr;
		FProperty* Leaf = nullptr;
		void* ValuePtr = nullptr;
		bool bNotFound = false;
		FString Reason;
		if (!ResolveKeyPath(Material, Key, Top, Leaf, ValuePtr, bNotFound, Reason))
		{
			if (bNotFound)
			{
#if WITH_EDITOR
				// At cook / in the editor the full property set is present, so an unknown key is an authoring
				// error (typo, or a setting that does not exist on this engine version).
				OutErrors.Add(FString::Printf(TEXT("UMaterial has no setting '%s'"), *Key));
				bOk = false;
#endif
				// Cooked runtime: an editor-only property is stripped from the class, so "not found" is expected —
				// its value was already baked into the instance's shader map at cook. Skip silently. (Genuine
				// typos were already rejected at cook, above.)
				continue;
			}
			OutErrors.Add(FString::Printf(TEXT("Setting '%s': %s"), *Key, *Reason));
			bOk = false;
			continue;
		}

		if (!IsAcceptableTopProperty(Top, Reason))
		{
			OutErrors.Add(FString::Printf(TEXT("Setting '%s': %s"), *Key, *Reason));
			bOk = false;
			continue;
		}

		if (!CoerceLeaf(Material, Leaf, ValuePtr, Value, Reason))
		{
			OutErrors.Add(FString::Printf(TEXT("Setting '%s': %s"), *Key, *Reason));
			bOk = false;
		}
	}
	return bOk;
}
