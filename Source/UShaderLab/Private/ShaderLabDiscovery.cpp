// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabDiscovery.h"

#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"

TArray<FString> FShaderLabDiscovery::GetSearchRoots()
{
	// `.usl` files live in `Shaders` directories (project + plugins) — the same place .ush library
	// files go and which is mapped to a virtual shader path (so `Includes { "/Project/..." }` resolves).
	TArray<FString> Roots;
	Roots.Add(FPaths::Combine(FPaths::ProjectDir(), TEXT("Shaders")));

	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPlugins())
	{
		const FString Candidate = FPaths::Combine(Plugin->GetBaseDir(), TEXT("Shaders"));
		Roots.AddUnique(Candidate);
	}
	return Roots;
}

TArray<FString> FShaderLabDiscovery::FindShaderLabFiles()
{
	TArray<FString> Files;
	for (const FString& Root : GetSearchRoots())
	{
		if (IFileManager::Get().DirectoryExists(*Root))
		{
			TArray<FString> Found;
			IFileManager::Get().FindFilesRecursive(Found, *Root, TEXT("*.usl"), true, false, false);
			for (const FString& File : Found)
			{
				// A `.usl` is a renderable shader (registered as a base material); a `.uslfunc` is a function
				// library (imported by shaders, never a base material). The Windows `*.usl` wildcard also
				// matches `*.uslfunc` via legacy short-name behavior, so filter by exact extension here.
				if (FPaths::GetExtension(File).Equals(TEXT("usl"), ESearchCase::IgnoreCase))
				{
					Files.Add(File);
				}
			}
		}
	}
	return Files;
}
