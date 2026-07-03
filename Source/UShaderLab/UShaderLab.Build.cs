// Copyright UShaderLab. All Rights Reserved.

using System;
using System.IO;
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

		StageShaderLabSources(Target);
	}

	/// <summary>
	/// Stage every `.usl` / `.uslfunc` under the project's `Shaders/` and any project plugin's `Shaders/` into the
	/// pak (UFS) so the cooked runtime can re-parse them to rebuild the memory base-material shells. Config-free
	/// (no Config/DefaultGame.ini edit) and plugin-generic (scans all project plugins), so it is invisible to the
	/// user of the plugin.
	///
	/// Files are enumerated here (at build-graph generation) and added EXPLICITLY, and each shader source
	/// directory is registered in ExternalDependencies so that adding/removing/editing a `.usl` changes the
	/// directory's timestamp, invalidates UBT's makefile, and re-runs this enumeration. That is what avoids the
	/// classic RuntimeDependencies-wildcard trap: UBT expands a wildcard once and caches the result, so files
	/// added afterwards are silently dropped from the pak (which made new base materials fall back to the default
	/// material at runtime).
	/// </summary>
	private void StageShaderLabSources(ReadOnlyTargetRules Target)
	{
		if (Target.ProjectFile == null)
		{
			return; // engine build with no project — nothing project-side to stage
		}
		string ProjectDir = Target.ProjectFile.Directory.FullName;

		// Collect the shader roots: <Project>/Shaders and every "Shaders" dir under <Project>/Plugins.
		var Roots = new System.Collections.Generic.List<string>();
		string ProjectShaders = Path.Combine(ProjectDir, "Shaders");
		if (Directory.Exists(ProjectShaders))
		{
			Roots.Add(ProjectShaders);
		}
		string PluginsDir = Path.Combine(ProjectDir, "Plugins");
		if (Directory.Exists(PluginsDir))
		{
			foreach (string Dir in Directory.GetDirectories(PluginsDir, "*", SearchOption.AllDirectories))
			{
				if (string.Equals(Path.GetFileName(Dir), "Shaders", StringComparison.OrdinalIgnoreCase))
				{
					Roots.Add(Dir);
				}
			}
		}

		foreach (string Root in Roots)
		{
			// Watch the whole tree so an add/remove of a .usl (which bumps a directory's mtime) invalidates the
			// makefile and re-triggers this enumeration on the next build.
			ExternalDependencies.Add(Root);
			foreach (string SubDir in Directory.GetDirectories(Root, "*", SearchOption.AllDirectories))
			{
				ExternalDependencies.Add(SubDir);
			}

			foreach (string File in Directory.GetFiles(Root, "*.usl", SearchOption.AllDirectories))
			{
				RuntimeDependencies.Add(File, StagedFileType.UFS);
			}
			foreach (string File in Directory.GetFiles(Root, "*.uslfunc", SearchOption.AllDirectories))
			{
				RuntimeDependencies.Add(File, StagedFileType.UFS);
			}
		}
	}
}
