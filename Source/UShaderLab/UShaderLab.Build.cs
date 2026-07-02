// Copyright UShaderLab. All Rights Reserved.

using UnrealBuildTool;

public class UShaderLab : ModuleRules
{
	public UShaderLab(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		bUseUnity = false;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"RenderCore",
			"RHI",
			"Projects",
		});

		// Stage the .usl sources into packaged builds so the cooked runtime can rebuild base-material
		// shells by re-parsing them (no serialized side data, no cook-time hook). A wildcard works here
		// because .usl are source files that exist at build time (when RuntimeDependencies are globbed),
		// unlike a cook-generated file. "..." matches recursively, including the top level.
		RuntimeDependencies.Add("$(ProjectDir)/Shaders/.../*.usl", StagedFileType.UFS);
	}
}
