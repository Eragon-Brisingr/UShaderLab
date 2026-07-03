// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabRuntimeBuilder.h"

#include "Engine/EngineTypes.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "ShaderLabModel.h"
#include "ShaderLabSettingsApplier.h"

DEFINE_LOG_CATEGORY_STATIC(LogShaderLabRuntime, Log, All);

void FShaderLabRuntimeBuilder::ApplySettings(UMaterial& Material, const FShaderLabModel& Model)
{
	switch (Model.Settings.Domain)
	{
	case EShaderLabDomain::PostProcess: Material.MaterialDomain = MD_PostProcess; break;
	case EShaderLabDomain::UI: Material.MaterialDomain = MD_UI; break;
	case EShaderLabDomain::Decal: Material.MaterialDomain = MD_DeferredDecal; break;
	case EShaderLabDomain::Volume: Material.MaterialDomain = MD_Volume; break;
	case EShaderLabDomain::LightFunction: Material.MaterialDomain = MD_LightFunction; break;
	case EShaderLabDomain::Surface:
	default: Material.MaterialDomain = MD_Surface; break;
	}

	switch (Model.Settings.BlendMode)
	{
	case EShaderLabBlendMode::Masked: Material.BlendMode = BLEND_Masked; break;
	case EShaderLabBlendMode::Translucent: Material.BlendMode = BLEND_Translucent; break;
	case EShaderLabBlendMode::Additive: Material.BlendMode = BLEND_Additive; break;
	case EShaderLabBlendMode::Modulate: Material.BlendMode = BLEND_Modulate; break;
	case EShaderLabBlendMode::AlphaComposite: Material.BlendMode = BLEND_AlphaComposite; break;
	case EShaderLabBlendMode::AlphaHoldout: Material.BlendMode = BLEND_AlphaHoldout; break;
	case EShaderLabBlendMode::Opaque:
	default: Material.BlendMode = BLEND_Opaque; break;
	}

	Material.TwoSided = Model.Settings.bTwoSided ? 1 : 0;

	// Reflected long-tail settings. A failure here means a malformed .usl shipped in the build, so
	// log it loudly. (No usage flags: the base shell is a never-rendered template; usage lives on
	// the instances.)
	TArray<FString> Errors;
	FShaderLabSettingsApplier::ApplyReflectedSettings(Material, Model.RawSettings, Errors);
	for (const FString& Error : Errors)
	{
		UE_LOG(LogShaderLabRuntime, Error, TEXT("ShaderLab runtime settings '%s': %s"), *Model.ShaderName, *Error);
	}
}
