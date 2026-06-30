// Copyright FlecsProj. All Rights Reserved.

#include "ShaderLabParser.h"

#include "Misc/Paths.h"
#include "ShaderLabModel.h"

namespace ShaderLabParser_Private
{
	/** Character scanner with line/column tracking and comment-aware trivia skipping. */
	struct FScanner
	{
		const TCHAR* Ptr = nullptr;
		const TCHAR* End = nullptr;
		int32 Line = 1;
		int32 Column = 1;
		TArray<FShaderLabParseError>& Errors;
		bool bFailed = false;

		FScanner(const FString& Source, TArray<FShaderLabParseError>& InErrors)
			: Ptr(*Source), End(*Source + Source.Len()), Errors(InErrors)
		{
		}

		bool IsEnd() const { return Ptr >= End; }
		TCHAR Peek(int32 Ahead = 0) const { return (Ptr + Ahead < End) ? Ptr[Ahead] : TEXT('\0'); }

		TCHAR Advance()
		{
			if (IsEnd())
			{
				return TEXT('\0');
			}
			const TCHAR C = *Ptr++;
			if (C == TEXT('\n'))
			{
				++Line;
				Column = 1;
			}
			else
			{
				++Column;
			}
			return C;
		}

		void Error(const FString& Message, int32 L = -1, int32 C = -1)
		{
			if (bFailed)
			{
				return; // Report only the first error to keep diagnostics focused.
			}
			bFailed = true;
			FShaderLabParseError E;
			E.Line = (L >= 0) ? L : Line;
			E.Column = (C >= 0) ? C : Column;
			E.Message = Message;
			Errors.Add(MoveTemp(E));
		}

		// Skip whitespace and line/block comments.
		void SkipTrivia()
		{
			while (!IsEnd())
			{
				const TCHAR C = Peek();
				if (FChar::IsWhitespace(C))
				{
					Advance();
				}
				else if (C == TEXT('/') && Peek(1) == TEXT('/'))
				{
					while (!IsEnd() && Peek() != TEXT('\n'))
					{
						Advance();
					}
				}
				else if (C == TEXT('/') && Peek(1) == TEXT('*'))
				{
					Advance();
					Advance();
					while (!IsEnd() && !(Peek() == TEXT('*') && Peek(1) == TEXT('/')))
					{
						Advance();
					}
					Advance(); // *
					Advance(); // /
				}
				else
				{
					break;
				}
			}
		}

		bool Match(TCHAR Expected)
		{
			SkipTrivia();
			if (Peek() == Expected)
			{
				Advance();
				return true;
			}
			return false;
		}

		bool Expect(TCHAR Expected, const TCHAR* Context)
		{
			if (!Match(Expected))
			{
				Error(FString::Printf(TEXT("Expected '%c' %s, found '%c'"), Expected, Context,
					IsEnd() ? TEXT('\0') : Peek()));
				return false;
			}
			return true;
		}

		static bool IsIdentStart(TCHAR C) { return FChar::IsAlpha(C) || C == TEXT('_'); }
		static bool IsIdentChar(TCHAR C) { return FChar::IsAlnum(C) || C == TEXT('_'); }

		bool ReadIdentifier(FString& Out)
		{
			SkipTrivia();
			if (!IsIdentStart(Peek()))
			{
				return false;
			}
			const TCHAR* Start = Ptr;
			while (!IsEnd() && IsIdentChar(Peek()))
			{
				Advance();
			}
			Out.Reset();
			Out.AppendChars(Start, static_cast<int32>(Ptr - Start));
			return true;
		}

		bool ReadString(FString& Out)
		{
			SkipTrivia();
			if (Peek() != TEXT('"'))
			{
				Error(TEXT("Expected a quoted string"));
				return false;
			}
			Advance(); // opening quote
			FString Result;
			while (!IsEnd() && Peek() != TEXT('"'))
			{
				const TCHAR C = Advance();
				if (C == TEXT('\\') && !IsEnd())
				{
					Result.AppendChar(Advance());
				}
				else
				{
					Result.AppendChar(C);
				}
			}
			if (!Match(TEXT('"')))
			{
				Error(TEXT("Unterminated string literal"));
				return false;
			}
			Out = MoveTemp(Result);
			return true;
		}

		/**
		 * Capture verbatim text between matching `Open`/`Close`, respecting nested
		 * delimiters, string/char literals and comments. The next non-trivia char must be
		 * `Open`. The returned text excludes the outermost delimiters.
		 */
		bool ReadBalanced(TCHAR Open, TCHAR Close, FString& OutInner, int32* OutStartLine = nullptr)
		{
			const int32 OpenLine = Line;
			const int32 OpenCol = Column;
			if (!Expect(Open, TEXT("to open block")))
			{
				return false;
			}
			if (OutStartLine)
			{
				// Line of the first character after the opening delimiter (used for #line mapping).
				*OutStartLine = Line;
			}

			FString Inner;
			int32 Depth = 1;
			while (!IsEnd())
			{
				const TCHAR C = Peek();

				if (C == TEXT('"') || C == TEXT('\''))
				{
					const TCHAR Quote = C;
					Inner.AppendChar(Advance());
					while (!IsEnd() && Peek() != Quote)
					{
						const TCHAR S = Advance();
						Inner.AppendChar(S);
						if (S == TEXT('\\') && !IsEnd())
						{
							Inner.AppendChar(Advance());
						}
					}
					if (!IsEnd())
					{
						Inner.AppendChar(Advance()); // closing quote
					}
					continue;
				}
				if (C == TEXT('/') && Peek(1) == TEXT('/'))
				{
					while (!IsEnd() && Peek() != TEXT('\n'))
					{
						Inner.AppendChar(Advance());
					}
					continue;
				}
				if (C == TEXT('/') && Peek(1) == TEXT('*'))
				{
					Inner.AppendChar(Advance());
					Inner.AppendChar(Advance());
					while (!IsEnd() && !(Peek() == TEXT('*') && Peek(1) == TEXT('/')))
					{
						Inner.AppendChar(Advance());
					}
					if (!IsEnd())
					{
						Inner.AppendChar(Advance()); // *
						Inner.AppendChar(Advance()); // /
					}
					continue;
				}

				if (C == Open)
				{
					++Depth;
				}
				else if (C == Close)
				{
					--Depth;
					if (Depth == 0)
					{
						Advance(); // consume closing delimiter
						OutInner = MoveTemp(Inner);
						return true;
					}
				}
				Inner.AppendChar(Advance());
			}

			Error(FString::Printf(TEXT("Unterminated block opened with '%c'"), Open), OpenLine, OpenCol);
			return false;
		}
	};

	/**
	 * Remove `//` line and block comments, preserving quoted strings. Used on the structured blocks
	 * (Settings/Usage/Properties) before splitting them into statements — HLSL bodies keep their
	 * comments verbatim and must NOT pass through here.
	 */
	static FString StripComments(const FString& In)
	{
		FString Out;
		Out.Reserve(In.Len());
		const int32 N = In.Len();
		int32 i = 0;
		while (i < N)
		{
			const TCHAR C = In[i];
			if (C == TEXT('"') || C == TEXT('\''))
			{
				const TCHAR Quote = C;
				Out.AppendChar(C);
				++i;
				while (i < N)
				{
					if (In[i] == TEXT('\\') && i + 1 < N)
					{
						Out.AppendChar(In[i]);
						Out.AppendChar(In[i + 1]);
						i += 2;
						continue;
					}
					Out.AppendChar(In[i]);
					const bool bClose = (In[i] == Quote);
					++i;
					if (bClose) { break; }
				}
				continue;
			}
			if (C == TEXT('/') && i + 1 < N && In[i + 1] == TEXT('/'))
			{
				while (i < N && In[i] != TEXT('\n')) { ++i; }
				continue;
			}
			if (C == TEXT('/') && i + 1 < N && In[i + 1] == TEXT('*'))
			{
				i += 2;
				while (i + 1 < N && !(In[i] == TEXT('*') && In[i + 1] == TEXT('/'))) { ++i; }
				i += 2;
				continue;
			}
			Out.AppendChar(C);
			++i;
		}
		return Out;
	}

	/** Split `Inner` on top-level occurrences of `Delim`, respecting (), [] and quotes. */
	static TArray<FString> SplitTopLevel(const FString& Inner, TCHAR Delim)
	{
		TArray<FString> Parts;
		FString Current;
		int32 Paren = 0;
		int32 Bracket = 0;
		bool bInString = false;
		TCHAR Quote = TEXT('\0');

		for (int32 i = 0; i < Inner.Len(); ++i)
		{
			const TCHAR C = Inner[i];
			if (bInString)
			{
				Current.AppendChar(C);
				if (C == Quote)
				{
					bInString = false;
				}
				continue;
			}
			switch (C)
			{
			case TEXT('"'):
			case TEXT('\''):
				bInString = true;
				Quote = C;
				Current.AppendChar(C);
				break;
			case TEXT('('): ++Paren; Current.AppendChar(C); break;
			case TEXT(')'): --Paren; Current.AppendChar(C); break;
			case TEXT('['): ++Bracket; Current.AppendChar(C); break;
			case TEXT(']'): --Bracket; Current.AppendChar(C); break;
			default:
				if (C == Delim && Paren == 0 && Bracket == 0)
				{
					Parts.Add(Current.TrimStartAndEnd());
					Current.Reset();
				}
				else
				{
					Current.AppendChar(C);
				}
				break;
			}
		}
		Current = Current.TrimStartAndEnd();
		if (!Current.IsEmpty() || Parts.Num() > 0)
		{
			Parts.Add(Current);
		}
		return Parts;
	}

	static bool ParsePropertyType(const FString& Token, EShaderLabPropertyType& Out)
	{
		if (Token == TEXT("Scalar")) { Out = EShaderLabPropertyType::Scalar; return true; }
		if (Token == TEXT("Color")) { Out = EShaderLabPropertyType::Color; return true; }
		if (Token == TEXT("Vector")) { Out = EShaderLabPropertyType::Vector; return true; }
		if (Token == TEXT("Texture2D")) { Out = EShaderLabPropertyType::Texture2D; return true; }
		if (Token == TEXT("TextureCube")) { Out = EShaderLabPropertyType::TextureCube; return true; }
		if (Token == TEXT("StaticBool")) { Out = EShaderLabPropertyType::StaticBool; return true; }
		return false;
	}

	static bool ParseDomain(const FString& Token, EShaderLabDomain& Out)
	{
		if (Token == TEXT("Surface")) { Out = EShaderLabDomain::Surface; return true; }
		if (Token == TEXT("PostProcess")) { Out = EShaderLabDomain::PostProcess; return true; }
		if (Token == TEXT("UI")) { Out = EShaderLabDomain::UI; return true; }
		if (Token == TEXT("Decal")) { Out = EShaderLabDomain::Decal; return true; }
		return false;
	}

	static bool ParseBlendMode(const FString& Token, EShaderLabBlendMode& Out)
	{
		if (Token == TEXT("Opaque")) { Out = EShaderLabBlendMode::Opaque; return true; }
		if (Token == TEXT("Masked")) { Out = EShaderLabBlendMode::Masked; return true; }
		if (Token == TEXT("Translucent")) { Out = EShaderLabBlendMode::Translucent; return true; }
		if (Token == TEXT("Additive")) { Out = EShaderLabBlendMode::Additive; return true; }
		if (Token == TEXT("Modulate")) { Out = EShaderLabBlendMode::Modulate; return true; }
		return false;
	}

	static bool ParseBool(const FString& Token, bool& Out)
	{
		if (Token == TEXT("true")) { Out = true; return true; }
		if (Token == TEXT("false")) { Out = false; return true; }
		return false;
	}

	/** Parse a parenthesized float list "(r, g, b[, a])" into a color (alpha defaults to 1). */
	static bool ParseColorLiteral(const FString& InRaw, FLinearColor& Out)
	{
		FString Raw = InRaw.TrimStartAndEnd();
		if (!Raw.StartsWith(TEXT("(")) || !Raw.EndsWith(TEXT(")")))
		{
			return false;
		}
		Raw = Raw.Mid(1, Raw.Len() - 2);
		const TArray<FString> Comps = SplitTopLevel(Raw, TEXT(','));
		if (Comps.Num() < 3 || Comps.Num() > 4)
		{
			return false;
		}
		Out = FLinearColor(
			FCString::Atof(*Comps[0]),
			FCString::Atof(*Comps[1]),
			FCString::Atof(*Comps[2]),
			Comps.Num() == 4 ? FCString::Atof(*Comps[3]) : 1.0f);
		return true;
	}

	/** Parse the contents of an entry-point signature `(...)` into typed params. */
	static bool ParseEntryParams(const FString& Inner, TArray<FShaderLabEntryParam>& Out)
	{
		const TArray<FString> Args = SplitTopLevel(Inner, TEXT(','));
		for (const FString& Arg : Args)
		{
			if (Arg.IsEmpty())
			{
				continue;
			}
			TArray<FString> Tokens;
			Arg.ParseIntoArrayWS(Tokens);
			if (Tokens.Num() < 2)
			{
				return false;
			}
			FShaderLabEntryParam Param;
			int32 TypeIdx = 0;
			if (Tokens[0] == TEXT("inout") || Tokens[0] == TEXT("out") || Tokens[0] == TEXT("in"))
			{
				Param.bInout = (Tokens[0] == TEXT("inout") || Tokens[0] == TEXT("out"));
				TypeIdx = 1;
			}
			if (TypeIdx + 1 >= Tokens.Num())
			{
				return false;
			}
			Param.Type = Tokens[TypeIdx];
			Param.Name = Tokens[TypeIdx + 1];
			Out.Add(MoveTemp(Param));
		}
		return true;
	}
}

using namespace ShaderLabParser_Private;

namespace
{
	void ParseSettings(FScanner& S, FShaderLabModel& Model)
	{
		FShaderLabSettings& Out = Model.Settings;
		FString Inner;
		if (!S.ReadBalanced(TEXT('{'), TEXT('}'), Inner))
		{
			return;
		}
		// Settings are simple `Key = Value;` pairs; tolerate trailing items.
		for (const FString& StmtRaw : SplitTopLevel(StripComments(Inner), TEXT(';')))
		{
			const FString Stmt = StmtRaw.TrimStartAndEnd();
			if (Stmt.IsEmpty())
			{
				continue;
			}
			FString Key, Value;
			if (!Stmt.Split(TEXT("="), &Key, &Value))
			{
				S.Error(FString::Printf(TEXT("Malformed setting '%s' (expected Key = Value)"), *Stmt));
				return;
			}
			Key = Key.TrimStartAndEnd();
			Value = Value.TrimStartAndEnd();

			if (Key == TEXT("Domain"))
			{
				if (!ParseDomain(Value, Out.Domain))
				{
					S.Error(FString::Printf(TEXT("Unknown Domain '%s'"), *Value));
					return;
				}
			}
			else if (Key == TEXT("BlendMode"))
			{
				if (!ParseBlendMode(Value, Out.BlendMode))
				{
					S.Error(FString::Printf(TEXT("Unknown BlendMode '%s'"), *Value));
					return;
				}
			}
			else if (Key == TEXT("TwoSided"))
			{
				if (!ParseBool(Value, Out.bTwoSided))
				{
					S.Error(FString::Printf(TEXT("TwoSided expects true/false, found '%s'"), *Value));
					return;
				}
			}
			else
			{
				// Long-tail setting: stored verbatim. Allowlist + type validation happens in
				// FShaderLabSettingsApplier at build time (the parser is Engine-reflection-free).
				Model.RawSettings.Emplace(Key, Value);
			}
		}
	}

	void ParseOnePropertyDecl(FScanner& S, const FString& Stmt, FShaderLabModel& Model)
	{
		// Form: Type Name ( "Disp", "Group" [, Range(a,b)] ) = default
		FString TypeName;
		int32 Cursor = 0;
		const FString Trimmed = Stmt.TrimStartAndEnd();

		// Read type token.
		while (Cursor < Trimmed.Len() && !FChar::IsWhitespace(Trimmed[Cursor]))
		{
			++Cursor;
		}
		TypeName = Trimmed.Left(Cursor).TrimStartAndEnd();

		EShaderLabPropertyType Type;
		if (!ParsePropertyType(TypeName, Type))
		{
			S.Error(FString::Printf(TEXT("Unknown property type '%s'"), *TypeName));
			return;
		}

		// Read name token up to '('.
		const int32 ParenOpen = Trimmed.Find(TEXT("("), ESearchCase::CaseSensitive, ESearchDir::FromStart, Cursor);
		if (ParenOpen == INDEX_NONE)
		{
			S.Error(FString::Printf(TEXT("Property '%s' missing '(' metadata block"), *TypeName));
			return;
		}
		const FString NameToken = Trimmed.Mid(Cursor, ParenOpen - Cursor).TrimStartAndEnd();
		if (NameToken.IsEmpty())
		{
			S.Error(TEXT("Property is missing a name"));
			return;
		}

		// Find matching ')' for the metadata block (no nested parens except Range(...)).
		int32 Depth = 0;
		int32 ParenClose = INDEX_NONE;
		for (int32 i = ParenOpen; i < Trimmed.Len(); ++i)
		{
			if (Trimmed[i] == TEXT('(')) { ++Depth; }
			else if (Trimmed[i] == TEXT(')')) { --Depth; if (Depth == 0) { ParenClose = i; break; } }
		}
		if (ParenClose == INDEX_NONE)
		{
			S.Error(FString::Printf(TEXT("Property '%s' has an unterminated '(' block"), *NameToken));
			return;
		}

		FShaderLabProperty Prop;
		Prop.Name = FName(*NameToken);
		Prop.Type = Type;

		const FString MetaInner = Trimmed.Mid(ParenOpen + 1, ParenClose - ParenOpen - 1);
		const TArray<FString> MetaArgs = SplitTopLevel(MetaInner, TEXT(','));
		int32 StringArgIndex = 0;
		for (const FString& ArgRaw : MetaArgs)
		{
			const FString Arg = ArgRaw.TrimStartAndEnd();
			if (Arg.IsEmpty())
			{
				continue;
			}
			if (Arg.StartsWith(TEXT("\"")))
			{
				const FString Unquoted = Arg.TrimQuotes();
				if (StringArgIndex == 0) { Prop.DisplayName = Unquoted; }
				else if (StringArgIndex == 1) { Prop.Group = Unquoted; }
				++StringArgIndex;
			}
			else if (Arg.StartsWith(TEXT("Range")))
			{
				FString RangeInner;
				const int32 RO = Arg.Find(TEXT("("));
				const int32 RC = Arg.Find(TEXT(")"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
				if (RO == INDEX_NONE || RC == INDEX_NONE || RC <= RO)
				{
					S.Error(FString::Printf(TEXT("Property '%s' has malformed Range(...)"), *NameToken));
					return;
				}
				RangeInner = Arg.Mid(RO + 1, RC - RO - 1);
				const TArray<FString> RangeComps = SplitTopLevel(RangeInner, TEXT(','));
				if (RangeComps.Num() != 2)
				{
					S.Error(FString::Printf(TEXT("Property '%s' Range expects (min,max)"), *NameToken));
					return;
				}
				Prop.bHasRange = true;
				Prop.RangeMin = FCString::Atof(*RangeComps[0]);
				Prop.RangeMax = FCString::Atof(*RangeComps[1]);
			}
			else
			{
				S.Error(FString::Printf(TEXT("Property '%s' has unknown metadata '%s'"), *NameToken, *Arg));
				return;
			}
		}
		if (Prop.DisplayName.IsEmpty())
		{
			Prop.DisplayName = NameToken;
		}

		// Default value after '='.
		const FString AfterParen = Trimmed.Mid(ParenClose + 1).TrimStartAndEnd();
		if (!AfterParen.StartsWith(TEXT("=")))
		{
			S.Error(FString::Printf(TEXT("Property '%s' is missing '= default'"), *NameToken));
			return;
		}
		const FString DefaultRaw = AfterParen.Mid(1).TrimStartAndEnd();

		switch (Type)
		{
		case EShaderLabPropertyType::Scalar:
			Prop.ScalarDefault = FCString::Atof(*DefaultRaw);
			break;
		case EShaderLabPropertyType::Color:
		case EShaderLabPropertyType::Vector:
			if (!ParseColorLiteral(DefaultRaw, Prop.VectorDefault))
			{
				S.Error(FString::Printf(TEXT("Property '%s' default must be (r,g,b[,a])"), *NameToken));
				return;
			}
			break;
		case EShaderLabPropertyType::Texture2D:
		case EShaderLabPropertyType::TextureCube:
			if (!DefaultRaw.StartsWith(TEXT("\"")))
			{
				S.Error(FString::Printf(TEXT("Property '%s' default must be a quoted texture token"), *NameToken));
				return;
			}
			Prop.TextureDefault = DefaultRaw.TrimQuotes();
			break;
		case EShaderLabPropertyType::StaticBool:
			if (!ParseBool(DefaultRaw, Prop.bStaticBoolDefault))
			{
				S.Error(FString::Printf(TEXT("Property '%s' default must be true/false"), *NameToken));
				return;
			}
			break;
		}

		Prop.SortPriority = Model.Properties.Num();
		if (Model.FindProperty(Prop.Name) != nullptr)
		{
			S.Error(FString::Printf(TEXT("Duplicate property name '%s'"), *NameToken));
			return;
		}
		Model.Properties.Add(MoveTemp(Prop));
	}

	void ParseProperties(FScanner& S, FShaderLabModel& Model)
	{
		FString Inner;
		if (!S.ReadBalanced(TEXT('{'), TEXT('}'), Inner))
		{
			return;
		}
		for (const FString& StmtRaw : SplitTopLevel(StripComments(Inner), TEXT(';')))
		{
			const FString Stmt = StmtRaw.TrimStartAndEnd();
			if (Stmt.IsEmpty())
			{
				continue;
			}
			ParseOnePropertyDecl(S, Stmt, Model);
			if (S.bFailed)
			{
				return;
			}
		}
	}

	void ParseIncludes(FScanner& S, FShaderLabModel& Model)
	{
		FString Inner;
		if (!S.ReadBalanced(TEXT('{'), TEXT('}'), Inner))
		{
			return;
		}
		// Accept whitespace/comma/semicolon separated quoted strings.
		FScanner Sub(Inner, S.Errors);
		while (true)
		{
			Sub.SkipTrivia();
			if (Sub.IsEnd())
			{
				break;
			}
			if (Sub.Peek() == TEXT(',') || Sub.Peek() == TEXT(';'))
			{
				Sub.Advance();
				continue;
			}
			FString Path;
			if (!Sub.ReadString(Path))
			{
				S.Error(TEXT("Includes block expects quoted paths"));
				return;
			}
			Model.Includes.Add(Path);
		}
	}

	void ParseSlab(FScanner& S, FShaderLabModel& Model)
	{
		FString Name;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("Slab must be followed by a name"));
			return;
		}
		FString SigInner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), SigInner))
		{
			return;
		}
		TArray<FShaderLabEntryParam> Params;
		if (!ParseEntryParams(SigInner, Params) || Params.Num() < 1)
		{
			S.Error(FString::Printf(TEXT("Slab '%s' must take an (inout FShaderLabSurface) parameter"), *Name));
			return;
		}
		FString Body;
		int32 BodyLine = 0;
		if (!S.ReadBalanced(TEXT('{'), TEXT('}'), Body, &BodyLine))
		{
			return;
		}
		FShaderLabSlab Slab;
		Slab.Name = FName(*Name);
		Slab.OutParamName = Params.Last().Name;
		Slab.Body = MoveTemp(Body);
		Slab.BodyLine = BodyLine;
		Model.Slabs.Add(MoveTemp(Slab));
	}

	void ParseValue(FScanner& S, FShaderLabModel& Model)
	{
		FString Name;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("Value must be followed by a name"));
			return;
		}
		FString SigInner;
		if (!S.ReadBalanced(TEXT('('), TEXT(')'), SigInner)) // signature is empty: Value Name() { ... }
		{
			return;
		}
		FString Body;
		int32 BodyLine = 0;
		if (!S.ReadBalanced(TEXT('{'), TEXT('}'), Body, &BodyLine))
		{
			return;
		}
		FShaderLabValue Value;
		Value.Name = FName(*Name);
		Value.Body = MoveTemp(Body);
		Value.BodyLine = BodyLine;
		Model.Values.Add(MoveTemp(Value));
	}

	/** Parse a scalar mix factor: a float literal, or a name (Value block / Scalar property, resolved later). */
	bool ParseTopoFactor(FScanner& S, FShaderLabFactor& Out)
	{
		S.SkipTrivia();
		const TCHAR C = S.Peek();
		if (FChar::IsDigit(C) || C == TEXT('.') || C == TEXT('-') || C == TEXT('+'))
		{
			FString Num;
			while (!S.IsEnd())
			{
				const TCHAR P = S.Peek();
				if (FChar::IsWhitespace(P) || P == TEXT(',') || P == TEXT(')'))
				{
					break;
				}
				Num.AppendChar(S.Advance());
			}
			Out.Kind = FShaderLabFactor::EKind::Literal;
			Out.Literal = FCString::Atof(*Num);
			return true;
		}
		FString Name;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("Expected a mix factor (number, Scalar property, or Value name)"));
			return false;
		}
		Out.Kind = FShaderLabFactor::EKind::Named;
		Out.Name = FName(*Name);
		return true;
	}

	/** Recursively parse a FrontMaterial topology expression; returns the node index (INDEX_NONE on error). */
	int32 ParseTopoExpr(FScanner& S, FShaderLabModel& Model)
	{
		FString Name;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(TEXT("Expected a slab name or topology operator"));
			return INDEX_NONE;
		}
		S.SkipTrivia();
		if (S.Peek() != TEXT('('))
		{
			// Bare identifier => slab reference (leaf).
			FShaderLabTopoNode Leaf;
			Leaf.Op = EShaderLabOp::SlabRef;
			Leaf.SlabRef = FName(*Name);
			return Model.Topology.Add(Leaf);
		}

		EShaderLabOp Op = EShaderLabOp::SlabRef;
		int32 NumExprChildren = 0;
		bool bFactor = false;
		if (Name == TEXT("VerticalLayer")) { Op = EShaderLabOp::VerticalLayer; NumExprChildren = 2; bFactor = true; }
		else if (Name == TEXT("HorizontalMix")) { Op = EShaderLabOp::HorizontalMix; NumExprChildren = 2; bFactor = true; }
		else if (Name == TEXT("Add")) { Op = EShaderLabOp::Add; NumExprChildren = 2; bFactor = false; }
		else if (Name == TEXT("Weight")) { Op = EShaderLabOp::Weight; NumExprChildren = 1; bFactor = true; }
		else if (Name == TEXT("Select")) { Op = EShaderLabOp::Select; NumExprChildren = 2; bFactor = true; }
		else
		{
			S.Error(FString::Printf(TEXT("Unknown topology operator '%s'"), *Name));
			return INDEX_NONE;
		}

		if (!S.Expect(TEXT('('), TEXT("after topology operator")))
		{
			return INDEX_NONE;
		}
		FShaderLabTopoNode Node;
		Node.Op = Op;
		Node.ChildA = ParseTopoExpr(S, Model);
		if (S.bFailed) { return INDEX_NONE; }
		if (NumExprChildren >= 2)
		{
			if (!S.Expect(TEXT(','), TEXT("between topology operands"))) { return INDEX_NONE; }
			Node.ChildB = ParseTopoExpr(S, Model);
			if (S.bFailed) { return INDEX_NONE; }
		}
		if (bFactor)
		{
			if (!S.Expect(TEXT(','), TEXT("before topology mix factor"))) { return INDEX_NONE; }
			Node.bHasFactor = true;
			if (!ParseTopoFactor(S, Node.Factor)) { return INDEX_NONE; }
		}
		if (!S.Expect(TEXT(')'), TEXT("to close topology operator"))) { return INDEX_NONE; }
		return Model.Topology.Add(Node);
	}

	void ParseFrontMaterial(FScanner& S, FShaderLabModel& Model)
	{
		if (!S.Expect(TEXT('='), TEXT("after FrontMaterial")))
		{
			return;
		}
		Model.TopologyRoot = ParseTopoExpr(S, Model);
		if (S.bFailed)
		{
			return;
		}
		S.Expect(TEXT(';'), TEXT("after FrontMaterial expression"));
	}

	/** Parse `Opacity = <ValueName>;` / `OpacityMask = <ValueName>;` (material-level outputs). */
	void ParseMaterialOutput(FScanner& S, FName& OutValueName, const TCHAR* What)
	{
		if (!S.Expect(TEXT('='), What))
		{
			return;
		}
		FString Name;
		if (!S.ReadIdentifier(Name))
		{
			S.Error(FString::Printf(TEXT("%s expects a Value block name"), What));
			return;
		}
		OutValueName = FName(*Name);
		S.Expect(TEXT(';'), What);
	}
}

bool FShaderLabParser::Parse(
	const FString& Source,
	const FString& SourceName,
	FShaderLabModel& OutModel,
	TArray<FShaderLabParseError>& OutErrors)
{
	OutModel = FShaderLabModel();
	OutModel.SourceFilePath = SourceName;
	// Identity + display name come from the file name (e.g. "Basic.usl" -> "Basic"); the file IS the
	// shader, so there is no top-level `shader "Name" { }` wrapper — sections are parsed flat to EOF.
	OutModel.ShaderName = FPaths::GetBaseFilename(SourceName);

	FScanner S(Source, OutErrors);

	while (!S.bFailed)
	{
		S.SkipTrivia();
		if (S.IsEnd())
		{
			break; // End of file: all sections parsed.
		}

		FString Section;
		if (!S.ReadIdentifier(Section))
		{
			S.Error(FString::Printf(TEXT("Expected a section keyword, found '%c'"), S.Peek()));
			return false;
		}

		if (Section == TEXT("Settings"))
		{
			ParseSettings(S, OutModel);
		}
		else if (Section == TEXT("Properties"))
		{
			ParseProperties(S, OutModel);
		}
		else if (Section == TEXT("Includes"))
		{
			ParseIncludes(S, OutModel);
		}
		else if (Section == TEXT("Slab"))
		{
			ParseSlab(S, OutModel);
		}
		else if (Section == TEXT("Value"))
		{
			ParseValue(S, OutModel);
		}
		else if (Section == TEXT("FrontMaterial"))
		{
			ParseFrontMaterial(S, OutModel);
		}
		else if (Section == TEXT("Opacity"))
		{
			ParseMaterialOutput(S, OutModel.OpacityValueName, TEXT("Opacity"));
		}
		else if (Section == TEXT("OpacityMask"))
		{
			ParseMaterialOutput(S, OutModel.OpacityMaskValueName, TEXT("OpacityMask"));
		}
		else if (Section == TEXT("Surface") || Section == TEXT("PostProcess") || Section == TEXT("UI") || Section == TEXT("Vertex"))
		{
			const bool bIsSurface = (Section != TEXT("Vertex"));
			FString SigInner;
			if (!S.ReadBalanced(TEXT('('), TEXT(')'), SigInner))
			{
				return false;
			}
			TArray<FShaderLabEntryParam> Params;
			if (!ParseEntryParams(SigInner, Params))
			{
				S.Error(FString::Printf(TEXT("%s has a malformed parameter signature"), *Section));
				return false;
			}
			FString Body;
			int32 BodyLine = 0;
			if (!S.ReadBalanced(TEXT('{'), TEXT('}'), Body, &BodyLine))
			{
				return false;
			}
			if (bIsSurface)
			{
				if (OutModel.bHasSurface)
				{
					S.Error(TEXT("A shader may declare only one pixel entry (Surface/PostProcess/UI)"));
					return false;
				}
				OutModel.SurfaceParams = MoveTemp(Params);
				OutModel.SurfaceBody = MoveTemp(Body);
				OutModel.SurfaceBodyLine = BodyLine;
				OutModel.bHasSurface = true;
				OutModel.SurfaceEntry = (Section == TEXT("PostProcess")) ? EShaderLabEntry::PostProcess
					: (Section == TEXT("UI")) ? EShaderLabEntry::UI
					: EShaderLabEntry::Surface;
			}
			else
			{
				OutModel.VertexParams = MoveTemp(Params);
				OutModel.VertexBody = MoveTemp(Body);
				OutModel.VertexBodyLine = BodyLine;
				OutModel.bHasVertex = true;
			}
		}
		else
		{
			S.Error(FString::Printf(TEXT("Unknown section '%s'"), *Section));
			return false;
		}
	}

	if (S.bFailed)
	{
		return false;
	}

	// Pixel stage: exactly one of { single Surface } or { named Slabs + FrontMaterial }.
	const bool bHasMultiSlab = OutModel.Slabs.Num() > 0 || OutModel.TopologyRoot != INDEX_NONE;
	if (OutModel.bHasSurface && bHasMultiSlab)
	{
		S.Error(TEXT("Use either a single Surface(...) or named Slab blocks with FrontMaterial, not both"));
		return false;
	}
	if (!OutModel.bHasSurface && !bHasMultiSlab)
	{
		S.Error(TEXT("Shader must declare a Surface(...) entry point, or Slab blocks with a FrontMaterial expression"));
		return false;
	}
	if (bHasMultiSlab)
	{
		if (OutModel.Slabs.Num() == 0)
		{
			S.Error(TEXT("FrontMaterial requires at least one Slab block"));
			return false;
		}
		if (OutModel.TopologyRoot == INDEX_NONE)
		{
			S.Error(TEXT("Slab blocks require a 'FrontMaterial = ...;' topology expression"));
			return false;
		}
	}

	// Domain must match the declared pixel entry. PostProcess/UI domains use their dedicated single
	// entries; Surface/Decal use Surface or multi-slab (both Substrate paths).
	const EShaderLabDomain Domain = OutModel.Settings.Domain;
	if (Domain == EShaderLabDomain::PostProcess && !(OutModel.bHasSurface && OutModel.SurfaceEntry == EShaderLabEntry::PostProcess))
	{
		S.Error(TEXT("Domain = PostProcess requires a PostProcess(inout FShaderLabPostProcess) entry"));
		return false;
	}
	if (Domain == EShaderLabDomain::UI && !(OutModel.bHasSurface && OutModel.SurfaceEntry == EShaderLabEntry::UI))
	{
		S.Error(TEXT("Domain = UI requires a UI(inout FShaderLabUI) entry"));
		return false;
	}
	if ((Domain == EShaderLabDomain::Surface || Domain == EShaderLabDomain::Decal) && OutModel.bHasSurface
		&& OutModel.SurfaceEntry != EShaderLabEntry::Surface)
	{
		S.Error(TEXT("Surface/Decal domains require a Surface entry (or Slab blocks), not PostProcess/UI"));
		return false;
	}

	return true;
}
