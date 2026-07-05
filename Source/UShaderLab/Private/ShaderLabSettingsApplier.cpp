// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabSettingsApplier.h"

#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/UnrealType.h"

namespace ShaderLabSettings_Private
{
	// UMaterial properties a `.usl` Settings block may set by reflection. Names only — adding a
	// setting is a one-line edit here. Every entry must be a non-editor-only property so the cooked
	// runtime shell can apply the identical value.
	const TSet<FName>& AllowedSettingNames()
	{
		static const TSet<FName> Names = {
			FName(TEXT("OpacityMaskClipValue")),
			FName(TEXT("TranslucencyLightingMode")),
			FName(TEXT("TranslucencyPass")),
			FName(TEXT("bCastDynamicShadowAsMasked")),
			FName(TEXT("bEnableResponsiveAA")),
			FName(TEXT("bScreenSpaceReflections")),
			FName(TEXT("bContactShadows")),
			FName(TEXT("bIsThinSurface")),
			FName(TEXT("DitheredLODTransition")),
			FName(TEXT("RefractionMethod")),
			FName(TEXT("NumCustomizedUVs")), // caps how many CustomizedUV<i> vertex outputs the material compiles
		};
		return Names;
	}

	bool ParseBool(const FString& In, bool& Out)
	{
		const FString V = In.TrimStartAndEnd();
		if (V == TEXT("true") || V == TEXT("1")) { Out = true; return true; }
		if (V == TEXT("false") || V == TEXT("0")) { Out = false; return true; }
		return false;
	}

	// Coerce `Value` to `Prop`'s type and write it into `Material`. Returns false with a reason on
	// type mismatch / unresolved enum token.
	bool CoerceAndSet(UMaterial& Material, FProperty* Prop, const FString& Value, FString& OutReason)
	{
		void* ValuePtr = Prop->ContainerPtrToValuePtr<void>(&Material);

		if (FBoolProperty* BoolProp = CastField<FBoolProperty>(Prop))
		{
			bool bVal = false;
			if (!ParseBool(Value, bVal))
			{
				OutReason = TEXT("expected true/false");
				return false;
			}
			BoolProp->SetPropertyValue_InContainer(&Material, bVal);
			return true;
		}
		if (FFloatProperty* FloatProp = CastField<FFloatProperty>(Prop))
		{
			FloatProp->SetPropertyValue(ValuePtr, FCString::Atof(*Value));
			return true;
		}
		if (FDoubleProperty* DoubleProp = CastField<FDoubleProperty>(Prop))
		{
			DoubleProp->SetPropertyValue(ValuePtr, FCString::Atod(*Value));
			return true;
		}
		if (FIntProperty* IntProp = CastField<FIntProperty>(Prop))
		{
			IntProp->SetPropertyValue(ValuePtr, FCString::Atoi(*Value));
			return true;
		}
		// TEnumAsByte<EFoo> reflects as FByteProperty with ->Enum set; resolve the bare token by name.
		if (FByteProperty* ByteProp = CastField<FByteProperty>(Prop))
		{
			if (UEnum* Enum = ByteProp->Enum)
			{
				const int64 EnumVal = Enum->GetValueByNameString(Value);
				if (EnumVal == INDEX_NONE)
				{
					OutReason = FString::Printf(TEXT("unknown enum value '%s' for %s"), *Value, *Enum->GetName());
					return false;
				}
				ByteProp->SetPropertyValue(ValuePtr, static_cast<uint8>(EnumVal));
				return true;
			}
			ByteProp->SetPropertyValue(ValuePtr, static_cast<uint8>(FCString::Atoi(*Value)));
			return true;
		}
		// enum class reflects as FEnumProperty.
		if (FEnumProperty* EnumProp = CastField<FEnumProperty>(Prop))
		{
			UEnum* Enum = EnumProp->GetEnum();
			const int64 EnumVal = Enum ? Enum->GetValueByNameString(Value) : INDEX_NONE;
			if (EnumVal == INDEX_NONE)
			{
				OutReason = FString::Printf(TEXT("unknown enum value '%s'"), *Value);
				return false;
			}
			EnumProp->GetUnderlyingProperty()->SetIntPropertyValue(ValuePtr, EnumVal);
			return true;
		}

		OutReason = FString::Printf(TEXT("unsupported property type '%s'"), *Prop->GetClass()->GetName());
		return false;
	}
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
		const FName Key(*Pair.Key);
		if (!AllowedSettingNames().Contains(Key))
		{
			OutErrors.Add(FString::Printf(TEXT("Setting '%s' is not in the ShaderLab allowlist"), *Pair.Key));
			bOk = false;
			continue;
		}
		FProperty* Prop = UMaterial::StaticClass()->FindPropertyByName(Key);
		if (!Prop)
		{
			OutErrors.Add(FString::Printf(TEXT("UMaterial has no property '%s'"), *Pair.Key));
			bOk = false;
			continue;
		}
		FString Reason;
		if (!CoerceAndSet(Material, Prop, Pair.Value, Reason))
		{
			OutErrors.Add(FString::Printf(TEXT("Setting '%s': %s"), *Pair.Key, *Reason));
			bOk = false;
		}
	}
	return bOk;
}

