// Copyright UShaderLab. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * Pure-data model parsed from a `.usl` DSL file.
 *
 * This layer has NO Engine/GPU/UObject dependency on purpose: it is the single source of truth
 * shared by both the editor graph builder (which turns it into a UMaterialExpression graph) and the
 * cooked-runtime shell builder (which applies the settings to a never-rendered base shell). The same
 * .usl is re-parsed at runtime from the packaged build. Keeping it pure also makes it trivially
 * unit-testable without an editor or shader compiler.
 */

enum class EShaderLabPropertyType : uint8
{
	Scalar,
	Color,
	Vector,
	Texture2D,
	TextureCube,
	Texture2DArray,
	Texture3D,        // volume texture
	TextureCubeArray,
	StaticBool,
};

/** True for any texture-object property type (2D/Cube/2DArray/3D/CubeArray). */
inline bool ShaderLabIsTextureType(EShaderLabPropertyType T)
{
	return T == EShaderLabPropertyType::Texture2D || T == EShaderLabPropertyType::TextureCube
		|| T == EShaderLabPropertyType::Texture2DArray || T == EShaderLabPropertyType::Texture3D
		|| T == EShaderLabPropertyType::TextureCubeArray;
}

enum class EShaderLabDomain : uint8
{
	Surface,
	PostProcess,
	UI,
	Decal,
	Volume,        // MD_Volume — volumetric fog/cloud materials; requires an SL_VOLUME entry
	LightFunction, // MD_LightFunction — light gobo/pattern; requires an SL_LIGHTFUNCTION entry
};

/** Which single pixel-entry a shader declared (when bHasSurface). Selects the output struct + wiring. */
enum class EShaderLabEntry : uint8
{
	Surface,      // FShaderLabSurface -> Substrate slab
	PostProcess,  // FShaderLabPostProcess -> EmissiveColor/Opacity
	UI,           // FShaderLabUI -> EmissiveColor/Opacity
};

/**
 * Which Substrate BSDF a named block (`FShaderLabSlab`) or single-entry sugar builds. Slab is the classic
 * composable path (SL_SURFACE / SL_SLAB); the others are dedicated BSDFs (SL_UNLIT/HAIR/EYE/WATER/CLEARCOAT/
 * TOON/VOLUME/LIGHTFUNCTION). Each maps to a concrete UMaterialExpressionSubstrate*BSDF node + output struct.
 * The graph builder keys a per-BSDF descriptor table on this. Composition legality (which types may feed which
 * topology operator) is validated by FShaderLabModel::ValidateTopology mirroring the engine allow-lists.
 */
enum class EShaderLabBsdfType : uint8
{
	Slab,          // FShaderLabSurface       -> UMaterialExpressionSubstrateSlabBSDF
	Unlit,         // FShaderLabUnlit         -> UMaterialExpressionSubstrateUnlitBSDF
	Hair,          // FShaderLabHair          -> UMaterialExpressionSubstrateHairBSDF
	Eye,           // FShaderLabEye           -> UMaterialExpressionSubstrateEyeBSDF
	Water,         // FShaderLabWater         -> UMaterialExpressionSubstrateSingleLayerWaterBSDF
	Volume,        // FShaderLabVolume        -> UMaterialExpressionSubstrateVolumetricFogCloudBSDF
	ClearCoat,     // FShaderLabClearCoat     -> UMaterialExpressionSubstrateSimpleClearCoatBSDF
	Toon,          // FShaderLabToon          -> UMaterialExpressionSubstrateToonBSDF
	LightFunction, // FShaderLabLightFunction -> UMaterialExpressionSubstrateLightFunction
};

enum class EShaderLabBlendMode : uint8
{
	Opaque,
	Masked,
	Translucent,
	Additive,
	Modulate,
	AlphaComposite, // BLEND_AlphaComposite — premultiplied alpha
	AlphaHoldout,   // BLEND_AlphaHoldout
};

/** A single declared shader property -> becomes a standard UE material parameter. */
struct USHADERLAB_API FShaderLabProperty
{
	FName Name;
	EShaderLabPropertyType Type = EShaderLabPropertyType::Scalar;

	FString Group;
	int32 SortPriority = 0;

	/** ClampMin/ClampMax slider bounds (UE UPROPERTY style) — only meaningful for Scalar. Each is
	 *  independent; a set field maps to the ScalarParameter's SliderMin/SliderMax respectively. */
	bool bHasClampMin = false;
	float ClampMin = 0.0f;
	bool bHasClampMax = false;
	float ClampMax = 1.0f;

	/**
	 * bUseCustomPrimitiveData: read this parameter from the component's Custom Primitive Data instead of a
	 * material uniform (per-instance data without a Material Instance). Only Scalar/Vector support it in UE.
	 * PrimitiveDataIndex is the mandatory, author-specified float slot (Scalar uses 1 float, Vector uses 4).
	 */
	bool bUseCustomPrimitiveData = false;
	int32 PrimitiveDataIndex = INDEX_NONE;

	// Defaults (only the field matching Type is meaningful).
	float ScalarDefault = 0.0f;
	FLinearColor VectorDefault = FLinearColor::Black;
	/** Built-in texture token ("white"/"black"/"normal"/"grey") or an asset path. */
	FString TextureDefault;
	bool bStaticBoolDefault = false;

	/**
	 * Optional SamplerType override for texture properties (SL_PROPERTY(SamplerType=...)). Empty = infer
	 * (normal default token -> Normal, else Color). Stored as the engine token WITHOUT the SAMPLERTYPE_
	 * prefix ("Color"/"LinearColor"/"Normal"/"Grayscale"/"LinearGrayscale"/"Masks"/"Alpha"/
	 * "DistanceFieldFont"/"Data"). Virtual* tokens are rejected by the parser (use SL_VTSAMPLE). The graph
	 * builder maps this to EMaterialSamplerType (kept as a string here to keep the model Engine-free).
	 */
	FString SamplerType;
};

/**
 * A `SL_COLLECTION(Path="...", [Parameter="..."]) floatN <Name>;` declaration: a read of a Material Parameter
 * Collection (MPC) value. Unlike SL_PROPERTY it is NOT a per-instance knob — it reads a global collection
 * value (UMaterialExpressionCollectionParameter). Type (Scalar/Color/Vector) is inferred from the HLSL type.
 */
struct USHADERLAB_API FShaderLabCollectionParam
{
	FName Name;                 // in-HLSL identifier the body references
	FString CollectionPath;     // asset path of the UMaterialParameterCollection
	FName ParameterName;        // parameter name within the collection (defaults to Name)
	EShaderLabPropertyType Type = EShaderLabPropertyType::Scalar; // Scalar / Color / Vector
	int32 Line = 0;
};

/**
 * The sampling coordinate for a pre-sampled VT/RVT read (SL_VTSAMPLE/SL_RVTSAMPLE `UV=...`). Because a
 * virtual texture cannot be sampled inside an opaque Custom node, the graph builder builds a real sample
 * node whose Coordinates pin is fed by this UV; the float4/struct result is then wired into the body.
 *   TexCoord  : UE_TextureCoordinate(Index)              — a UMaterialExpressionTextureCoordinate node
 *   ValueBlock: an SL_VALUE block returning float2        — computed per-pixel HLSL feeding Coordinates
 *   World     : derive UV from world position (RVT only) — leaves Coordinates unconnected
 */
struct USHADERLAB_API FShaderLabUV
{
	enum class EKind : uint8 { TexCoord, ValueBlock, World };
	EKind Kind = EKind::TexCoord;
	int32 TexCoordIndex = 0;   // when Kind == TexCoord
	FName ValueBlockName;      // when Kind == ValueBlock (references an SL_VALUE float2 block)
};

/**
 * A `SL_VTSAMPLE(DefaultTexture="...", [SamplerType=Virtual*], UV=...) float4 <Name>;` declaration: a
 * pre-sampled streaming Virtual Texture read. The graph builder builds a UMaterialExpressionTextureSample-
 * Parameter2D (SamplerType = a Virtual* type) sampling at UV; its RGBA output is wired into the body as a
 * plain float4 input named <Name>. The artist rebinds the streaming VT asset on the MIC (it is a parameter).
 */
struct USHADERLAB_API FShaderLabVTSample
{
	FName Name;                 // in-HLSL identifier the body references (as a float4)
	FString DefaultTexture;     // asset path of the default streaming VT (empty = engine default)
	FString SamplerType;        // Virtual* token WITHOUT prefix (default "VirtualColor")
	FShaderLabUV UV;
	int32 Line = 0;
};

/**
 * A `SL_RVTSAMPLE(VirtualTexture="...", MaterialType=..., UV=...) FShaderLabRVT <Name>;` declaration: a
 * pre-sampled Runtime Virtual Texture read. The graph builder builds a UMaterialExpressionRuntimeVirtual-
 * TextureSampleParameter (MaterialType selects the layout/output pins) sampling at UV; each referenced
 * `<Name>.<Member>` in the body is rewritten to a wired input carrying that output pin. RVT rebinds on MIC.
 */
struct USHADERLAB_API FShaderLabRVTSample
{
	FName Name;                 // struct-instance identifier the body reads members from
	FString VirtualTexture;     // asset path of the default URuntimeVirtualTexture (empty = null, compiles to constants)
	FString MaterialType;        // ERuntimeVirtualTextureMaterialType token (e.g. "BaseColor_Normal_Roughness")
	FShaderLabUV UV;
	int32 Line = 0;
};

/** A parameter in a `Surface(...)`/`Vertex(...)` entry-point signature. */
struct USHADERLAB_API FShaderLabEntryParam
{
	FString Type;
	FString Name;
	bool bInout = false;
};

/**
 * Non-pin BSDF node modifiers set via marker specifiers (SL_SURFACE/SL_SLAB(...), etc.): asset references and
 * enum selectors that are node properties, not connectable float pins. Empty/None means "leave the node default".
 * SubsurfaceProfile/SpecularProfile apply to Slab (SubsurfaceProfile also to Eye); ToonProfile applies to Toon;
 * SubSurfaceType (Slab) is one of None/Wrap/TwoSidedWrap/Diffusion/SimpleVolume.
 */
struct USHADERLAB_API FShaderLabBsdfModifiers
{
	FString SubsurfaceProfilePath;
	FString SpecularProfilePath;
	FString ToonProfilePath;
	FString SubSurfaceType; // enum token; empty = leave default
};

/**
 * A named BSDF block in a multi-slab / multi-BSDF shader, e.g. `SL_SLAB() void <Name>(inout FShaderLabSurface S){...}`
 * or `SL_HAIR() void <Name>(inout FShaderLabHair H){...}`. BsdfType (set by the marker) selects the engine node
 * and output struct; the graph builder keys its per-BSDF descriptor table on it.
 */
struct USHADERLAB_API FShaderLabSlab
{
	FName Name;
	EShaderLabBsdfType BsdfType = EShaderLabBsdfType::Slab;
	/** Name of the inout output-struct parameter (e.g. "S"). */
	FString OutParamName;
	FString Body;
	int32 BodyLine = 0;
	FShaderLabBsdfModifiers Modifiers;
};

/**
 * A named `SL_VALUE() floatN <Name>(){ return <HLSL>; }` block. Scalar (float) blocks are topology mix
 * factors / material-level outputs; a float2 block may be referenced as a pre-sample UV (SL_VTSAMPLE/
 * SL_RVTSAMPLE `UV=<Name>`). ReturnType defaults to "float" (validated by the parser: float or float2).
 */
struct USHADERLAB_API FShaderLabValue
{
	FName Name;
	FString ReturnType = TEXT("float");
	FString Body;
	int32 BodyLine = 0;
};

/**
 * A `SL_INTERPOLATOR() floatN <Name>(){ return <vertex-frequency HLSL>; }` block: a value computed at
 * vertex frequency and interpolated to the pixel shader (backed by UMaterialExpressionVertexInterpolator).
 * Read in a pixel body via `UE_Interpolator(Name)`, or used as a topology mix factor when scalar.
 */
struct USHADERLAB_API FShaderLabInterpolator
{
	FName Name;
	/** HLSL return type: one of float/float2/float3/float4 (validated by the parser). */
	FString ReturnType;
	FString Body;
	int32 BodyLine = 0;
};

/**
 * A verbatim chunk of free top-level HLSL (function / struct / global / `#define`) written directly in
 * the `.usl`. Emitted into a generated `.gen.ush` at file scope (in source order) and #included by every
 * generated Custom node, so it is defined-before-use for all pixel/vertex bodies regardless of the
 * translator's per-node compile order. Line is the 1-based source line of the chunk's first character.
 */
struct USHADERLAB_API FShaderLabLocalCode
{
	FString Text;
	int32 Line = 0;
};

/**
 * A `SL_FUNCTION() <ret> <Name>(<params>){...}` block in a `.uslfunc` function library. A library
 * function is reusable HLSL that may use `UE_` intrinsics, reference the library's own properties, and
 * call other library functions. The graph builder emits it (rewritten to take the referenced
 * properties/intrinsics as trailing parameters) and injects the matching context at each call site.
 */
struct USHADERLAB_API FShaderLabFunction
{
	FName Name;
	/** HLSL return type verbatim ("float3", "void", ...). */
	FString ReturnType;
	/** Author-declared parameters verbatim (the text inside the signature `(...)`). */
	FString SignatureInner;
	FString Body;
	int32 BodyLine = 0;
};

/**
 * A `#include "<path>.uslfunc"` import of a function library, optionally annotated by a preceding
 * `SL_IMPORT(Namespace = "...")` marker. Importing a library promotes its properties onto the consuming
 * material and makes its functions callable. Namespacing decouples the promoted material-parameter name
 * (identity/merge key) from the in-HLSL identifier, so same-named properties across libraries stay
 * distinct. Present in both shaders and libraries (libraries may import other libraries).
 */
struct USHADERLAB_API FShaderLabImport
{
	/** Virtual path as written, e.g. "/Project/Lib/DetailLib.uslfunc". */
	FString Path;
	/** From `SL_IMPORT(Namespace = "...")`; empty means merge promoted properties by bare name. */
	FString Namespace;
	int32 Line = 0;
};

/** Substrate topology operators (short DSL aliases mapping to engine Substrate expression nodes). */
enum class EShaderLabOp : uint8
{
	SlabRef,        // leaf: references a named Slab
	VerticalLayer,  // VerticalLayer(Top, Base, Thickness)
	HorizontalMix,  // HorizontalMix(Background, Foreground, Mix)
	Add,            // Add(A, B)
	Weight,         // Weight(A, Weight)
	Select,         // Select(A, B, Threshold)
};

/**
 * A scalar argument to a topology operator. Either a float literal or a named reference; the named
 * case is resolved by the graph builder to a Value block (preferred) or a Scalar property, error if
 * neither exists (the parser cannot classify it because Value blocks may be declared later).
 */
struct USHADERLAB_API FShaderLabFactor
{
	enum class EKind : uint8 { Literal, Named };
	EKind Kind = EKind::Literal;
	float Literal = 0.0f;
	FName Name; // value-block or scalar-property name (when Kind == Named)
};

/** One node of the FrontMaterial topology tree. Children index into FShaderLabModel::Topology. */
struct USHADERLAB_API FShaderLabTopoNode
{
	EShaderLabOp Op = EShaderLabOp::SlabRef;
	FName SlabRef;                 // for SlabRef
	int32 ChildA = INDEX_NONE;     // first material input
	int32 ChildB = INDEX_NONE;     // second material input (binary ops)
	bool bHasFactor = false;
	FShaderLabFactor Factor;       // for VerticalLayer/HorizontalMix/Weight/Select
	/** 1-based source line of this operator/leaf token inside SL_FRONTMATERIAL, for composition-error mapping. */
	int32 SourceLine = 0;
};

struct USHADERLAB_API FShaderLabSettings
{
	EShaderLabDomain Domain = EShaderLabDomain::Surface;
	EShaderLabBlendMode BlendMode = EShaderLabBlendMode::Opaque;
	bool bTwoSided = false;
};

struct USHADERLAB_API FShaderLabModel
{
	/** Display/identity name = source file base name (e.g. "Basic" from "Basic.usl"). Drives the object name. */
	FString ShaderName;

	/** Source file this model was parsed from (for diagnostics / hashing context). */
	FString SourceFilePath;

	/**
	 * Diagnostics captured when a valid model could NOT be built (e.g. parse errors). When non-empty this
	 * is an "error model": only ShaderName/SourceFilePath are meaningful, and the editor graph builder
	 * emits a poison material whose shader deliberately fails to compile with these messages (mapped back
	 * to the .usl). That routes parse errors through the standard shader-compile path — MIC editor red
	 * text, GetCompileErrors, cook — exactly like an HLSL error, instead of being silently swallowed.
	 */
	TArray<FString> LoadErrors;

	FShaderLabSettings Settings;

	/**
	 * Long-tail material settings applied via reflection onto UMaterial by name (the typed
	 * Domain/BlendMode/TwoSided above stay first-class because the graph builder branches on them).
	 * Stored as raw key/value strings to keep this model Core-only; reflection resolution (any editable
	 * UMaterial property, incl. dotted `Struct.Field` keys) and value coercion happen in
	 * FShaderLabSettingsApplier at build/runtime, where errors are surfaced.
	 */
	TArray<TPair<FString, FString>> RawSettings;

	TArray<FShaderLabProperty> Properties;
	/** Material Parameter Collection reads (SL_COLLECTION). Global values, not per-instance knobs. */
	TArray<FShaderLabCollectionParam> Collections;
	/** Pre-sampled streaming Virtual Texture reads (SL_VTSAMPLE). Each yields a float4 body input. */
	TArray<FShaderLabVTSample> VTSamples;
	/** Pre-sampled Runtime Virtual Texture reads (SL_RVTSAMPLE). Each yields an FShaderLabRVT struct. */
	TArray<FShaderLabRVTSample> RVTSamples;
	TArray<FString> Includes;

	/**
	 * `.uslfunc` function-library imports (`#include "...uslfunc"`, optionally annotated by SL_IMPORT).
	 * Present in both shaders and libraries. Resolved (transitively) by the editor graph builder, which
	 * promotes each library's properties and emits its functions; the cooked runtime ignores them (the
	 * MIC's baked shader map already carries the promoted parameters).
	 */
	TArray<FShaderLabImport> Imports;

	/**
	 * True when this model was parsed from a `.uslfunc`: it is a reusable function library, NOT a renderable
	 * shader. It has no pixel/vertex entry and no base material is created for it; only its Properties,
	 * Functions, Includes, Imports and LocalCode are meaningful.
	 */
	bool bIsFunctionLibrary = false;

	/** Reusable functions (only in a `.uslfunc` library). */
	TArray<FShaderLabFunction> Functions;

	// Pixel stage. Either a single `Surface(...)` (sugar: one anonymous slab straight to FrontMaterial),
	// OR one-or-more named `Slab` blocks + a `FrontMaterial = <topology>` expression. The two are
	// mutually exclusive (enforced by the parser).
	TArray<FShaderLabEntryParam> SurfaceParams;
	FString SurfaceBody;
	/** 1-based source line of the first character of SurfaceBody (for #line mapping of compile errors). */
	int32 SurfaceBodyLine = 0;
	/** True when a single pixel-entry (`Surface`/`PostProcess`/`UI`) was used (vs named Slabs + FrontMaterial). */
	bool bHasSurface = false;
	/** Which single pixel-entry was declared (valid when bHasSurface). */
	EShaderLabEntry SurfaceEntry = EShaderLabEntry::Surface;
	/** BSDF node modifiers from SL_SURFACE(...) specifiers (only meaningful for the Surface entry). */
	FShaderLabBsdfModifiers SurfaceModifiers;

	// Multi-slab topology (used when !bHasSurface).
	TArray<FShaderLabSlab> Slabs;
	TArray<FShaderLabValue> Values;
	TArray<FShaderLabTopoNode> Topology;
	int32 TopologyRoot = INDEX_NONE;

	/**
	 * Optional material-level output block (multi-slab): `SL_MATERIAL() void <Name>(inout FShaderLabMaterialOutput O){...}`.
	 * The whole-material pixel-stage outputs (Opacity/OpacityMask/Refraction/PixelDepthOffset/AmbientOcclusion/
	 * SurfaceThickness) written here feed the main-material-node pins from a single Custom node (shared computation).
	 * Mutually exclusive with the single-entry Surface (which carries these fields inline); at most one per shader.
	 */
	bool bHasMaterialOutput = false;
	TArray<FShaderLabEntryParam> MaterialOutputParams;
	FString MaterialOutputBody;
	int32 MaterialOutputBodyLine = 0;
	/** Name of the inout FShaderLabMaterialOutput parameter (e.g. "O"). */
	FString MaterialOutputParamName;

	// Runtime Virtual Texture write (optional): a `SL_RVTOUTPUT() void <Name>(inout FShaderLabRVTOutput O){...}`
	// block that fills the channels written into an RVT. Additive alongside the pixel entry (the material still
	// shades normally on the mesh); backed by a UMaterialExpressionRuntimeVirtualTextureOutput custom output.
	bool bHasRVTOutput = false;
	FString RVTOutputBody;
	int32 RVTOutputBodyLine = 0;
	/** Name of the inout FShaderLabRVTOutput parameter (e.g. "O"). */
	FString RVTOutputParamName;

	// Vertex stage (optional).
	bool bHasVertex = false;
	TArray<FShaderLabEntryParam> VertexParams;
	FString VertexBody;
	int32 VertexBodyLine = 0;

	// Vertex interpolators (optional): VS-frequency values interpolated to the pixel shader.
	TArray<FShaderLabInterpolator> Interpolators;

	// Free top-level HLSL captured verbatim (helpers/structs/globals/#defines), in source order.
	TArray<FShaderLabLocalCode> LocalCode;

	/** Find a property by name (nullptr if absent). */
	const FShaderLabProperty* FindProperty(FName InName) const;

	/** Find an interpolator by name (nullptr if absent). */
	const FShaderLabInterpolator* FindInterpolator(FName InName) const;

	/** Find a library function by name (nullptr if absent). */
	const FShaderLabFunction* FindFunction(FName InName) const;

	/** True if any property is a StaticBool (drives shader-map permutation count). */
	bool HasStaticSwitches() const;

	/**
	 * Validate the FrontMaterial topology against the Substrate operator BSDF-type allow-lists (mirrors the
	 * engine's SubstrateTranslatorCommon allow-lists): VerticalLayer/HorizontalMix/Add accept only Slab; Weight
	 * accepts Unlit/Slab/Toon; Select accepts Slab/Hair/Eye/Toon. On an illegal combination, appends an error
	 * mapped to the offending operator's .usl line. Returns true when the topology is legal (or empty).
	 */
	bool ValidateTopology(TArray<FString>& OutErrors) const;
};
