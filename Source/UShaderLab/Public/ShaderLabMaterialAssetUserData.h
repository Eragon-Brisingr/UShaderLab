// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/AssetUserData.h"
#include "ShaderLabMaterialAssetUserData.generated.h"

/**
 * Asset user data attached to a ShaderLab in-memory base UMaterial, carrying the virtual shader path of
 * the `.usl` it was built from (e.g. "/Project/Examples/Basic.usl"). Stored as the DSL virtual path
 * (not an absolute disk path) so it is stable across machines; the editor resolves it back to disk via
 * AllShaderSourceDirectoryMappings when needed. UShaderLabMaterialInstanceConstant reads this off its
 * parent base material to export the `ShaderLabPath` asset registry tag.
 */
UCLASS()
class USHADERLAB_API UShaderLabMaterialAssetUserData : public UAssetUserData
{
	GENERATED_BODY()

public:
	/** Virtual shader path of the source `.usl` (e.g. "/Project/Examples/Basic.usl"). */
	UPROPERTY()
	FString ShaderLabPath;
};
