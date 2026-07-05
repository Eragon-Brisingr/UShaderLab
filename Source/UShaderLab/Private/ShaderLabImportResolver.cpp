// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabImportResolver.h"

#include "ShaderLabParser.h"

const FShaderLabFunction* FShaderLabResolvedProgram::FindFunction(FName Name, int32& OutLibraryIndex) const
{
	if (const int32* LibIdx = FunctionOwnerLibrary.Find(Name))
	{
		OutLibraryIndex = *LibIdx;
		return Libraries[*LibIdx].Model.FindFunction(Name);
	}
	OutLibraryIndex = INDEX_NONE;
	return nullptr;
}

FName FShaderLabImportResolver::PromoteName(const FString& Namespace, const FShaderLabProperty& Prop)
{
	// StaticBool promotes by bare name regardless of namespace: it reaches bodies through a global
	// preprocessor `#define` (via the ParameterAnchor), which has no namespace to key on.
	if (Prop.Type == EShaderLabPropertyType::StaticBool || Namespace.IsEmpty())
	{
		return Prop.Name;
	}
	return FName(*(Namespace + TEXT("_") + Prop.Name.ToString()));
}

namespace ShaderLabResolver_Private
{
	/** Canonical dedup key for a virtual path (case-insensitive, forward-slashed). */
	static FString Canonicalize(const FString& Path)
	{
		FString P = Path;
		P.ReplaceInline(TEXT("\\"), TEXT("/"));
		return P.ToLower();
	}

	struct FResolveState
	{
		const FShaderLabImportResolver::FSourceLoader& Loader;
		FShaderLabResolvedProgram& Program;
		TArray<FString>& Errors;

		/** Canonical path -> resolved library index. */
		TMap<FString, int32> ByCanonical;
		/** Canonical paths on the current DFS path (cycle detection). */
		TArray<FString> VisitingStack;
		/** Per library index: the direct child (imported) library indices. Index-aligned with Program.Libraries. */
		TArray<TArray<int32>> ChildLibs;

		void Fail(const FString& Message) { Errors.Add(Message); }
	};

	/**
	 * Depth-first resolve one library import. Returns its library index, or INDEX_NONE on error.
	 * Post-order: children are appended to Program.Libraries before their importer, so a library always
	 * precedes anything that imports it (emit order = defined-before-use).
	 */
	static int32 ResolveLibrary(FResolveState& State, const FString& VirtualPath, const FString& Namespace)
	{
		const FString Canonical = Canonicalize(VirtualPath);

		if (State.VisitingStack.Contains(Canonical))
		{
			State.Fail(FString::Printf(TEXT("ShaderLab: import cycle detected at '%s'"), *VirtualPath));
			return INDEX_NONE;
		}
		if (const int32* Existing = State.ByCanonical.Find(Canonical))
		{
			// Already resolved via another path: the namespace must agree (a library has one identity).
			const FShaderLabResolvedLibrary& Lib = State.Program.Libraries[*Existing];
			if (Lib.Namespace != Namespace)
			{
				State.Fail(FString::Printf(
					TEXT("ShaderLab: library '%s' is imported with conflicting namespaces '%s' and '%s'"),
					*VirtualPath, Lib.Namespace.IsEmpty() ? TEXT("<none>") : *Lib.Namespace,
					Namespace.IsEmpty() ? TEXT("<none>") : *Namespace));
				return INDEX_NONE;
			}
			return *Existing;
		}

		FString Source, DiskPath, LoadError;
		if (!State.Loader(VirtualPath, Source, DiskPath, LoadError))
		{
			State.Fail(FString::Printf(TEXT("ShaderLab: cannot load imported library '%s': %s"), *VirtualPath, *LoadError));
			return INDEX_NONE;
		}

		FShaderLabModel LibModel;
		TArray<FShaderLabParseError> ParseErrors;
		// Parse under the disk path so bodies' `#line` directives (and thus compile-error clicks) resolve
		// to the real file; dedup/diagnostics below still key off the virtual path.
		if (!FShaderLabParser::Parse(Source, DiskPath.IsEmpty() ? VirtualPath : DiskPath, LibModel, ParseErrors))
		{
			for (const FShaderLabParseError& E : ParseErrors)
			{
				State.Fail(FString::Printf(TEXT("ShaderLab: parse error in library '%s' %s"), *VirtualPath, *E.ToString()));
			}
			return INDEX_NONE;
		}
		if (!LibModel.bIsFunctionLibrary)
		{
			State.Fail(FString::Printf(TEXT("ShaderLab: '%s' is imported as a function library but is not a `.uslfunc`"), *VirtualPath));
			return INDEX_NONE;
		}

		// Recurse into this library's own imports first (post-order).
		State.VisitingStack.Push(Canonical);
		TArray<int32> Children;
		for (const FShaderLabImport& Import : LibModel.Imports)
		{
			const int32 ChildIdx = ResolveLibrary(State, Import.Path, Import.Namespace);
			if (ChildIdx == INDEX_NONE)
			{
				State.VisitingStack.Pop();
				return INDEX_NONE;
			}
			Children.AddUnique(ChildIdx);
		}
		State.VisitingStack.Pop();

		FShaderLabResolvedLibrary Resolved;
		Resolved.CanonicalPath = Canonical;
		Resolved.VirtualPath = VirtualPath;
		Resolved.Namespace = Namespace;
		Resolved.Model = MoveTemp(LibModel);
		const int32 Index = State.Program.Libraries.Add(MoveTemp(Resolved));
		State.ChildLibs.Add(MoveTemp(Children));
		check(State.ChildLibs.Num() == State.Program.Libraries.Num());
		State.ByCanonical.Add(Canonical, Index);
		return Index;
	}

	/** Accumulate the subtree (self + all transitively imported libraries) of a library, memoized. */
	static void CollectSubtree(const FResolveState& State, int32 LibIndex, TSet<int32>& OutSet)
	{
		if (OutSet.Contains(LibIndex))
		{
			return;
		}
		OutSet.Add(LibIndex);
		for (const int32 Child : State.ChildLibs[LibIndex])
		{
			CollectSubtree(State, Child, OutSet);
		}
	}
}

bool FShaderLabImportResolver::Resolve(
	const FShaderLabModel& RootModel,
	const FSourceLoader& Loader,
	FShaderLabResolvedProgram& OutProgram,
	TArray<FString>& OutErrors)
{
	using namespace ShaderLabResolver_Private;

	OutProgram = FShaderLabResolvedProgram();

	FResolveState State{ Loader, OutProgram, OutErrors };

	// 1) Load the transitive library closure (post-order into OutProgram.Libraries).
	for (const FShaderLabImport& Import : RootModel.Imports)
	{
		if (ResolveLibrary(State, Import.Path, Import.Namespace) == INDEX_NONE)
		{
			return false;
		}
	}

	// 2) Function-name uniqueness across the whole closure (functions are flat HLSL symbols).
	for (int32 LibIdx = 0; LibIdx < OutProgram.Libraries.Num(); ++LibIdx)
	{
		for (const FShaderLabFunction& Fn : OutProgram.Libraries[LibIdx].Model.Functions)
		{
			if (const int32* Prev = OutProgram.FunctionOwnerLibrary.Find(Fn.Name))
			{
				OutErrors.Add(FString::Printf(
					TEXT("ShaderLab: function '%s' is declared in both '%s' and '%s' (function names must be unique across imports)"),
					*Fn.Name.ToString(), *OutProgram.Libraries[*Prev].VirtualPath, *OutProgram.Libraries[LibIdx].VirtualPath));
				return false;
			}
			OutProgram.FunctionOwnerLibrary.Add(Fn.Name, LibIdx);
		}
	}

	// 3) Promote properties. Root shader properties come first (owner = INDEX_NONE, no namespace); then
	//    each library's properties, namespaced. Dedup by promoted name: same type merges (first wins, so a
	//    shader can override a library default by re-declaring the same name); different type is an error.
	auto AddPromoted = [&OutProgram, &OutErrors](const FShaderLabProperty& Prop, const FName PromotedName, int32 OwnerLib) -> bool
	{
		if (const int32* Existing = OutProgram.PropertyOwner.Find(PromotedName))
		{
			const FShaderLabProperty& Prior = OutProgram.Properties[OutProgram.Properties.IndexOfByPredicate(
				[PromotedName](const FShaderLabProperty& P) { return P.Name == PromotedName; })];
			if (Prior.Type != Prop.Type)
			{
				OutErrors.Add(FString::Printf(
					TEXT("ShaderLab: parameter '%s' is declared with conflicting types across the shader/imported libraries"),
					*PromotedName.ToString()));
				return false;
			}
			return true; // Same type: keep the first (shader-wins) declaration.
		}
		FShaderLabProperty Promoted = Prop;
		Promoted.Name = PromotedName;
		OutProgram.Properties.Add(MoveTemp(Promoted));
		OutProgram.PropertyOwner.Add(PromotedName, OwnerLib);
		return true;
	};

	for (const FShaderLabProperty& Prop : RootModel.Properties)
	{
		if (!AddPromoted(Prop, Prop.Name, INDEX_NONE))
		{
			return false;
		}
	}
	for (int32 LibIdx = 0; LibIdx < OutProgram.Libraries.Num(); ++LibIdx)
	{
		const FShaderLabResolvedLibrary& Lib = OutProgram.Libraries[LibIdx];
		for (const FShaderLabProperty& Prop : Lib.Model.Properties)
		{
			if (!AddPromoted(Prop, PromoteName(Lib.Namespace, Prop), LibIdx))
			{
				return false;
			}
		}
	}

	// 4) Build each library's PropRewrite (bare identifier -> promoted name) over its visibility scope
	//    (own + transitively imported properties), so function bodies can be rewritten. A bare name that
	//    is visible from two libraries with different promoted names is ambiguous HLSL -> error.
	for (int32 LibIdx = 0; LibIdx < OutProgram.Libraries.Num(); ++LibIdx)
	{
		TSet<int32> Subtree;
		CollectSubtree(State, LibIdx, Subtree);

		FShaderLabResolvedLibrary& Lib = OutProgram.Libraries[LibIdx];
		for (const int32 VisibleIdx : Subtree)
		{
			const FShaderLabResolvedLibrary& Visible = OutProgram.Libraries[VisibleIdx];
			for (const FShaderLabProperty& Prop : Visible.Model.Properties)
			{
				// StaticBool reaches function bodies through the global `#define` (promoted == bare name), so
				// it is never a rewritten identifier nor a function parameter — keep it out of PropRewrite.
				if (Prop.Type == EShaderLabPropertyType::StaticBool)
				{
					continue;
				}
				const FName Promoted = PromoteName(Visible.Namespace, Prop);
				if (const FName* Prior = Lib.PropRewrite.Find(Prop.Name))
				{
					if (*Prior != Promoted)
					{
						OutErrors.Add(FString::Printf(
							TEXT("ShaderLab: property '%s' is visible from multiple libraries in scope of '%s' — rename or namespace one of them"),
							*Prop.Name.ToString(), *Lib.VirtualPath));
						return false;
					}
					continue;
				}
				Lib.PropRewrite.Add(Prop.Name, Promoted);
				// A texture property of ANY kind (2D/Cube/2DArray/3D/CubeArray) carries a companion
				// `<Name>Sampler`; its promoted name must be rewritten in lockstep with the texture, or a
				// namespaced import leaves the body's `XSampler` unrewritten while the emitted parameter is
				// `NS_XSampler` -> undefined symbol. Use the canonical predicate (ShaderLabModel.h) so this
				// stays in step with the full set of texture types.
				if (ShaderLabIsTextureType(Prop.Type))
				{
					Lib.PropRewrite.Add(
						FName(*(Prop.Name.ToString() + TEXT("Sampler"))),
						FName(*(Promoted.ToString() + TEXT("Sampler"))));
				}
			}
		}
	}

	return true;
}
