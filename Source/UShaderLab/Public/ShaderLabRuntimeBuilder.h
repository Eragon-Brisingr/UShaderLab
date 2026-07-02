// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UMaterial;
struct FShaderLabModel;

/**
 * Runtime (cooked) counterpart to the editor graph builder. There is no expression graph at runtime,
 * so this only applies the material settings (domain / blend mode / two-sided + reflected settings)
 * onto the base shell. The shell carries no shader map and is never rendered directly — it exists so
 * that cooked UShaderLabMaterialInstanceConstant instances (which carry their own shaders) resolve
 * their Parent and read parameter/setting metadata.
 */
struct USHADERLAB_API FShaderLabRuntimeBuilder
{
	/** Apply the material settings (domain / blend / two-sided) + the reflected long-tail settings onto the shell. */
	static void ApplySettings(UMaterial& Material, const FShaderLabModel& Model);
};
