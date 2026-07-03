// Copyright UShaderLab. All Rights Reserved.

#include "ShaderLabModel.h"

#include "Templates/Function.h"

const FShaderLabProperty* FShaderLabModel::FindProperty(FName InName) const
{
	return Properties.FindByPredicate([InName](const FShaderLabProperty& P) { return P.Name == InName; });
}

const FShaderLabInterpolator* FShaderLabModel::FindInterpolator(FName InName) const
{
	return Interpolators.FindByPredicate([InName](const FShaderLabInterpolator& I) { return I.Name == InName; });
}

const FShaderLabFunction* FShaderLabModel::FindFunction(FName InName) const
{
	return Functions.FindByPredicate([InName](const FShaderLabFunction& F) { return F.Name == InName; });
}

bool FShaderLabModel::HasStaticSwitches() const
{
	return Properties.ContainsByPredicate(
		[](const FShaderLabProperty& P) { return P.Type == EShaderLabPropertyType::StaticBool; });
}

namespace
{
	// One-hot flag per BSDF type; a subtree's flowing-type set is the OR of its leaves.
	uint32 BsdfTypeFlag(EShaderLabBsdfType T) { return 1u << static_cast<uint32>(T); }

	const TCHAR* BsdfTypeName(EShaderLabBsdfType T)
	{
		switch (T)
		{
		case EShaderLabBsdfType::Slab: return TEXT("Slab");
		case EShaderLabBsdfType::Unlit: return TEXT("Unlit");
		case EShaderLabBsdfType::Hair: return TEXT("Hair");
		case EShaderLabBsdfType::Eye: return TEXT("Eye");
		case EShaderLabBsdfType::Water: return TEXT("Water");
		case EShaderLabBsdfType::Volume: return TEXT("Volume");
		case EShaderLabBsdfType::ClearCoat: return TEXT("ClearCoat");
		case EShaderLabBsdfType::Toon: return TEXT("Toon");
		case EShaderLabBsdfType::LightFunction: return TEXT("LightFunction");
		default: return TEXT("?");
		}
	}

	const TCHAR* OpName(EShaderLabOp Op)
	{
		switch (Op)
		{
		case EShaderLabOp::VerticalLayer: return TEXT("VerticalLayer");
		case EShaderLabOp::HorizontalMix: return TEXT("HorizontalMix");
		case EShaderLabOp::Add: return TEXT("Add");
		case EShaderLabOp::Weight: return TEXT("Weight");
		case EShaderLabOp::Select: return TEXT("Select");
		default: return TEXT("SlabRef");
		}
	}

	// Allowed flowing-type mask per operator (mirrors SubstrateTranslatorCommon.cpp allow-lists).
	uint32 AllowedMask(EShaderLabOp Op)
	{
		const uint32 Slab = BsdfTypeFlag(EShaderLabBsdfType::Slab);
		const uint32 Unlit = BsdfTypeFlag(EShaderLabBsdfType::Unlit);
		const uint32 Toon = BsdfTypeFlag(EShaderLabBsdfType::Toon);
		const uint32 Hair = BsdfTypeFlag(EShaderLabBsdfType::Hair);
		const uint32 Eye = BsdfTypeFlag(EShaderLabBsdfType::Eye);
		switch (Op)
		{
		case EShaderLabOp::VerticalLayer:
		case EShaderLabOp::HorizontalMix:
		case EShaderLabOp::Add:      return Slab;
		case EShaderLabOp::Weight:   return Unlit | Slab | Toon;
		case EShaderLabOp::Select:   return Slab | Hair | Eye | Toon;
		default:                     return 0xFFFFFFFFu; // SlabRef: leaf, unconstrained here
		}
	}
}

bool FShaderLabModel::ValidateTopology(TArray<FString>& OutErrors) const
{
	if (TopologyRoot == INDEX_NONE || Topology.Num() == 0)
	{
		return true; // Single-Surface sugar / non-Substrate entries: nothing to validate.
	}

	auto SlabTypeByName = [this](FName SlabName, EShaderLabBsdfType& OutType) -> bool
	{
		for (const FShaderLabSlab& S : Slabs)
		{
			if (S.Name == SlabName) { OutType = S.BsdfType; return true; }
		}
		return false;
	};

	bool bOk = true;
	// Recursively compute a subtree's flowing-type mask and validate each operator against its allow-list.
	TFunction<uint32(int32)> Visit = [&](int32 Index) -> uint32
	{
		if (!Topology.IsValidIndex(Index)) { return 0; }
		const FShaderLabTopoNode& Node = Topology[Index];
		if (Node.Op == EShaderLabOp::SlabRef)
		{
			EShaderLabBsdfType T;
			return SlabTypeByName(Node.SlabRef, T) ? BsdfTypeFlag(T) : 0;
		}
		uint32 Mask = 0;
		if (Node.ChildA != INDEX_NONE) { Mask |= Visit(Node.ChildA); }
		if (Node.ChildB != INDEX_NONE) { Mask |= Visit(Node.ChildB); }

		const uint32 Allowed = AllowedMask(Node.Op);
		const uint32 Illegal = Mask & ~Allowed;
		if (Illegal != 0)
		{
			// List the offending flowing types.
			FString Types;
			for (uint32 i = 0; i <= static_cast<uint32>(EShaderLabBsdfType::LightFunction); ++i)
			{
				if (Illegal & (1u << i))
				{
					if (!Types.IsEmpty()) { Types += TEXT(", "); }
					Types += BsdfTypeName(static_cast<EShaderLabBsdfType>(i));
				}
			}
			OutErrors.Add(FString::Printf(
				TEXT("%s(%d): Substrate error: operator '%s' cannot combine BSDF type(s) {%s} (only Slab layers/mixes/adds; Weight allows Unlit/Slab/Toon; Select allows Slab/Hair/Eye/Toon)."),
				*SourceFilePath, Node.SourceLine, OpName(Node.Op), *Types));
			bOk = false;
		}
		return Mask;
	};
	Visit(TopologyRoot);
	return bOk;
}
