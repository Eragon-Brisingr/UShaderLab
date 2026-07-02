// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/** Locates `.usl` source files under the project and enabled plugins. */
struct USHADERLAB_API FShaderLabDiscovery
{
	/** Directories scanned for `*.usl` files: <Project>/ShaderLab and <Plugin>/ShaderLab. */
	static TArray<FString> GetSearchRoots();

	/** Absolute paths of every discovered `.usl` file. */
	static TArray<FString> FindShaderLabFiles();
};
