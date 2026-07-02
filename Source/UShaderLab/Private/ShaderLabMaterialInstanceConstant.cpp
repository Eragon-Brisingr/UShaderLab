// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabMaterialInstanceConstant.h"

#include "Materials/Material.h"
#include "ShaderLabMaterialAssetUserData.h"
#include "ShaderLabMaterialRegistry.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/Package.h"

const FName UShaderLabMaterialInstanceConstant::ShaderLabPathTagName(TEXT("ShaderLabPath"));

bool UShaderLabMaterialInstanceConstant::HasOverridenBaseProperties() const
{
	// Force a self-contained permutation only at the ROOT — where our immediate parent is a ShaderLab
	// in-memory /Script base material (which has no serialized shader map). For child instances (parent
	// is another instance) fall through to stock behavior so they DEFER to and SHARE the root's shader
	// map — this is what bounds the shader-map count (no combinatorial explosion across variants).
	//
	// The condition compares the parent's package against the ShaderLab /Script package POINTER (not a
	// string name): a non-instance parent in that exact package is one of our bases.
	if (const UMaterial* BaseMaterial = Cast<UMaterial>(Parent))
	{
		if (BaseMaterial->GetOutermost() == FShaderLabMaterialRegistry::Get().GetPackage())
		{
			return true;
		}
	}

	return Super::HasOverridenBaseProperties();
}

FString UShaderLabMaterialInstanceConstant::GetShaderLabPath(const UMaterialInterface* Material)
{
	// Walk parent -> ... -> ShaderLab base material; the base carries the source .usl virtual path.
	const UMaterialInterface* Current = Material;
	while (Current)
	{
		if (const UShaderLabMaterialAssetUserData* UserData =
			const_cast<UMaterialInterface*>(Current)->GetAssetUserData<UShaderLabMaterialAssetUserData>())
		{
			return UserData->ShaderLabPath;
		}
		const UMaterialInstance* Instance = Cast<UMaterialInstance>(Current);
		Current = Instance ? ToRawPtr(Instance->Parent) : nullptr;
	}
	return FString();
}

#if WITH_EDITOR
void UShaderLabMaterialInstanceConstant::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);

	// Export the source .usl virtual path so users can filter ShaderLab instances in the Content Browser.
	const FString Path = GetShaderLabPath(this);
	if (!Path.IsEmpty())
	{
		Context.AddTag(FAssetRegistryTag(ShaderLabPathTagName, Path, FAssetRegistryTag::TT_Alphabetical));
	}
}
#endif
