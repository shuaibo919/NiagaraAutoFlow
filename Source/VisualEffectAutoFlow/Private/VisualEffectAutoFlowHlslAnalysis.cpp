#include "VisualEffectAutoFlowHlslAnalysis.h"

#include "Containers/StringView.h"
#include "Dom/JsonObject.h"

namespace VisualEffectAutoFlowHlslAnalysis
{
	namespace
	{
		constexpr int32 MaxChars = 4 * 1024 * 1024;
		constexpr int32 MaxTokens = 512 * 1024;
		constexpr int32 MaxNesting = 64;
		constexpr int32 MaxRows = 24;
		constexpr int64 MaxEstimate = 1000000000000LL;
		constexpr int64 Unknown = -1;
		enum EMetric { Alu, Special, Divide, Modulo, Sample, Load, Store, DI, Branch, NumMetrics };
		const TCHAR* const Names[] = { TEXT("alu"), TEXT("specialMath"), TEXT("divides"), TEXT("modulo"),
			TEXT("textureSamples"), TEXT("loads"), TEXT("stores"), TEXT("diCalls"), TEXT("branches") };

		static void Estimate(FJsonObject& Obj, const TCHAR* Key, int64 Value)
		{
			if (Value == Unknown) { Obj.SetField(Key, MakeShared<FJsonValueNull>()); }
			else { Obj.SetNumberField(Key, double(Value)); }
		}

		struct FCounts
		{
			int64 Values[NumMetrics] = {};
			void Add(EMetric Key, int64 Weight)
			{
				int64& Value = Values[Key];
				if (Weight == Unknown || Value == Unknown || Value > MaxEstimate - Weight) { Value = Unknown; }
				else { Value += Weight; }
			}
			TSharedRef<FJsonObject> Json() const
			{
				const auto Result = MakeShared<FJsonObject>();
				for (int32 I = 0; I < NumMetrics; ++I) { Estimate(*Result, Names[I], Values[I]); }
				return Result;
			}
		};

		struct FPart
		{
			FStringView Text;
			int32 Line;
			int32 Mate = INDEX_NONE;
		};

		static bool Word(TCHAR C) { return C == '_' || FChar::IsAlpha(C); }

		struct FSource
		{
			TArray<FPart> Parts;
			TArray<int32> Lines = {0};
			bool bDirectives = false;
			FString Error;

			FStringView At(int32 I) const { return Parts.IsValidIndex(I) ? Parts[I].Text : FStringView(); }
			bool Is(int32 I, const TCHAR* Value) const { return At(I).Equals(Value); }
			bool Identifier(int32 I) const { return Parts.IsValidIndex(I) && Word(Parts[I].Text[0]); }
			int32 After(int32 I) const { return Parts.IsValidIndex(I) && Parts[I].Mate > I ? Parts[I].Mate + 1 : I + 1; }

			void Scan(const FString& Text)
			{
				const int32 N = Text.Len();
				if (N > MaxChars) { Error = TEXT("Source exceeds 4 Mi characters. Analyze one module or script page."); return; }
				int32 I = 0;
				TArray<int32> Stack;
				auto Peek = [&]() -> TCHAR { return I < N ? Text[I] : 0; };
				auto Advance = [&]()
				{
					const TCHAR C = Text[I++];
					if (C == '\r' && Peek() == '\n') { ++I; }
					if (C == '\n' || C == '\r') { Lines.Add(I); }
				};
				while (I < N)
				{
					const int32 Begin = I;
					const TCHAR C = Peek();
					Advance();
					if (FChar::IsWhitespace(C)) { continue; }
					if (C == '#' || (C == '/' && Peek() == '/'))
					{
						bDirectives |= C == '#';
						while (I < N)
						{
							const bool bEnd = (Peek() == '\n' || Peek() == '\r') && Text[I - 1] != '\\';
							Advance();
							if (bEnd) { break; }
						}
						continue;
					}
					if (C == '/' && Peek() == '*')
					{
						++I;
						while (I + 1 < N && !(Peek() == '*' && Text[I + 1] == '/')) { Advance(); }
						if (I + 1 >= N) { Error = TEXT("Unterminated block comment."); return; }
						I += 2;
						continue;
					}
					if (C == '"' || C == '\'')
					{
						while (I < N && Peek() != C)
						{
							if (Peek() == '\\') { ++I; }
							if (I < N) { Advance(); }
						}
						if (I >= N) { Error = TEXT("Unterminated string."); return; }
						++I;
						continue;
					}
					if (Word(C))
					{
						while (I < N && (Word(Peek()) || FChar::IsDigit(Peek()))) { ++I; }
					}
					else if (FChar::IsDigit(C) || (C == '.' && FChar::IsDigit(Peek())))
					{
						while (I < N && (FChar::IsAlnum(Peek()) || Peek() == '.' ||
							((Peek() == '+' || Peek() == '-') && (Text[I - 1] == 'E' || Text[I - 1] == 'e')))) { ++I; }
					}
					else if ((Peek() == '=' && FCString::Strchr(TEXT("+-*/%=!<>&|^"), C))
						|| (C == Peek() && FCString::Strchr(TEXT("+-&|<>"), C)))
					{
						++I;
						if ((C == '<' || C == '>') && Text[I - 1] == C && Peek() == '=') { ++I; }
					}
					if (Parts.Num() >= MaxTokens) { Error = TEXT("Token limit reached. Analyze smaller modules."); return; }
					const int32 Index = Parts.Add(FPart{FStringView(*Text + Begin, I - Begin), Lines.Num()});
					if (C == '(' || C == '[' || C == '{')
					{
						if (Stack.Num() >= MaxNesting) { Error = TEXT("Excessive delimiter nesting."); return; }
						Stack.Add(Index);
					}
					else if (C == ')' || C == ']' || C == '}')
					{
						if (Stack.IsEmpty() || Parts[Stack.Last()].Text[0] != (C == ')' ? '(' : C == ']' ? '[' : '{'))
						{
							Error = TEXT("Unmatched closing delimiter."); return;
						}
						Parts[Index].Mate = Stack.Pop();
						Parts[Parts[Index].Mate].Mate = Index;
					}
				}
				if (!Stack.IsEmpty()) { Error = TEXT("Unmatched opening delimiter."); }
				else if (Parts.IsEmpty()) { Error = TEXT("No HLSL tokens available."); }
			}

			// Exclusive end of a braced body, a single statement or a nested control structure.
			int32 StatementEnd(int32 I, int32 Depth = 0) const
			{
				if (Depth >= MaxNesting) { return INDEX_NONE; }
				while (Is(I, TEXT("["))) { I = After(I); }
				if (Is(I, TEXT("{"))) { return After(I); }
				if (Is(I + 1, TEXT("(")) && (Is(I, TEXT("if")) || Is(I, TEXT("for")) || Is(I, TEXT("while")) || Is(I, TEXT("switch"))))
				{
					const int32 End = StatementEnd(After(I + 1), Depth + 1);
					return Is(I, TEXT("if")) && Is(End, TEXT("else")) ? StatementEnd(End + 1, Depth + 1) : End;
				}
				if (Is(I, TEXT("do")))
				{
					const int32 End = StatementEnd(I + 1, Depth + 1);
					return Is(End, TEXT("while")) && Is(End + 1, TEXT("(")) ? After(End + 1) + 1 : INDEX_NONE;
				}
				for (; I < Parts.Num() && !Is(I, TEXT("}")); I = After(I))
				{
					if (Is(I, TEXT(";"))) { return I + 1; }
				}
				return INDEX_NONE;
			}

			bool Integer(int32& I, int64& Out) const
			{
				const bool bNegative = Is(I, TEXT("-"));
				if (bNegative || Is(I, TEXT("+"))) { ++I; }
				FStringView Digits = At(I++);
				if (Digits.EndsWith('u') || Digits.EndsWith('U')) { Digits = Digits.LeftChop(1); }
				if (Digits.IsEmpty() || Digits.Len() > 10 || (Digits.Len() > 1 && Digits[0] == '0')) { return false; }
				Out = 0;
				for (TCHAR C : Digits)
				{
					if (C < '0' || C > '9') { return false; }
					Out = Out * 10 + C - '0';
				}
				if (bNegative) { Out = -Out; }
				return Out >= MIN_int32 && Out <= MAX_int32;
			}

			// Recognize literal induction only. A data-dependent exit, mutation or wrap invalidates the multiplier.
			int64 Trips(int32 I, int32 Body, int32 End) const
			{
				const bool bUnsigned = Is(I, TEXT("uint"));
				if (!bUnsigned && !Is(I, TEXT("int"))) { return Unknown; }
				++I;
				if (!Identifier(I) || !Is(I + 1, TEXT("="))) { return Unknown; }
				const FStringView Counter = At(I);
				I += 2;
				int64 Start, Limit, Step = 1;
				if (!Integer(I, Start) || !Is(I, TEXT(";")) || !At(I + 1).Equals(Counter)) { return Unknown; }
				I += 2;
				const bool bUp = Is(I, TEXT("<")) || Is(I, TEXT("<="));
				const bool bInclusive = Is(I, TEXT("<=")) || Is(I, TEXT(">="));
				if (!bUp && !Is(I, TEXT(">")) && !Is(I, TEXT(">="))) { return Unknown; }
				++I;
				if (!Integer(I, Limit) || !Is(I, TEXT(";")) || (bUnsigned && (Start < 0 || Limit < 0))) { return Unknown; }
				++I;
				const TCHAR* Increment = bUp ? TEXT("++") : TEXT("--");
				if (At(I).Equals(Counter) && Is(I + 1, bUp ? TEXT("+=") : TEXT("-=")))
				{
					I += 2;
					if (!Integer(I, Step) || Step <= 0) { return Unknown; }
				}
				else if ((At(I).Equals(Counter) && Is(I + 1, Increment)) || (Is(I, Increment) && At(I + 1).Equals(Counter))) { I += 2; }
				else { return Unknown; }
				if (I != Body - 1) { return Unknown; }
				const int64 Distance = (bUp ? Limit - Start : Start - Limit) + (bInclusive ? 1 : 0);
				const int64 Count = Distance <= 0 ? 0 : (Distance + Step - 1) / Step;
				const int64 Exit = Start + (bUp ? Step : -Step) * Count;
				if (Exit < (bUnsigned ? 0 : MIN_int32) || Exit > (bUnsigned ? int64(MAX_uint32) : int64(MAX_int32))) { return Unknown; }
				for (int32 K = Body; K < End; ++K)
				{
					if (Is(K, TEXT("break")) || Is(K, TEXT("return")) || Is(K, TEXT("discard"))) { return Unknown; }
					if (!At(K).Equals(Counter)) { continue; }
					if (Is(K-1, TEXT("++")) || Is(K-1, TEXT("--")) || Is(K+1, TEXT("++")) || Is(K+1, TEXT("--"))
						|| (At(K+1).EndsWith('=') && !Is(K+1, TEXT("==")) && !Is(K+1, TEXT(">=")) && !Is(K+1, TEXT("<=")) && !Is(K+1, TEXT("!=")))) { return Unknown; }
				}
				return Count;
			}
		};

		static EMetric Classify(const FSource& S, int32 I)
		{
			const FStringView T = S.At(I);
			if (T.Equals(TEXT("if")) || T.Equals(TEXT("switch")) || T.Equals(TEXT("?")) || T.Equals(TEXT("&&")) || T.Equals(TEXT("||"))) { return Branch; }
			if (T.Equals(TEXT("%")) || T.Equals(TEXT("%="))) { return Modulo; }
			if (T.Equals(TEXT("/")) || T.Equals(TEXT("/="))) { return Divide; }
			if (!Word(T[0]))
			{
				if ((T.Equals(TEXT("+")) || T.Equals(TEXT("-"))) && I > 0 && S.Parts[I - 1].Text.Len() == 1
					&& FCString::Strchr(TEXT("(:,=+-*/%?["), S.Parts[I - 1].Text[0])) { return NumMetrics; }
				if (FCString::Strchr(TEXT("+-*&|^~"), T[0]) || T.StartsWith(TEXT("<<")) || T.StartsWith(TEXT(">>"))) { return Alu; }
				return NumMetrics;
			}
			if (!S.Is(I + 1, TEXT("("))) { return NumMetrics; }
			const bool bMember = S.Is(I - 1, TEXT("."));
			// A type followed by a function name is a definition or prototype. Arguments are visited separately.
			if (!bMember && S.Identifier(I - 1) && !S.Is(I - 1, TEXT("return")) && !S.Is(I - 1, TEXT("else"))) { return NumMetrics; }
			if ((bMember && (T.StartsWith(TEXT("Sample"), ESearchCase::CaseSensitive) || T.StartsWith(TEXT("Gather"), ESearchCase::CaseSensitive)))
				|| T.StartsWith(TEXT("Texture2DSample")) || T.StartsWith(TEXT("Texture3DSample")) || T.StartsWith(TEXT("TextureCubeSample"))
				|| T.StartsWith(TEXT("tex2D")) || T.StartsWith(TEXT("tex3D")) || T.StartsWith(TEXT("texCUBE")) || T.StartsWith(TEXT("tex1D"))) { return Sample; }
			if (bMember)
			{
				if (T.StartsWith(TEXT("Load"), ESearchCase::CaseSensitive)) { return Load; }
				if (T.StartsWith(TEXT("Store"), ESearchCase::CaseSensitive)) { return Store; }
				return DI;
			}
			if (T.Equals(TEXT("fmod"))) { return Modulo; }
			static const TSet<FStringView> Specials = {
				TEXT("sin"), TEXT("cos"), TEXT("sincos"), TEXT("tan"), TEXT("asin"), TEXT("acos"), TEXT("atan"), TEXT("atan2"),
				TEXT("sinh"), TEXT("cosh"), TEXT("tanh"), TEXT("pow"), TEXT("sqrt"), TEXT("rsqrt"), TEXT("exp"), TEXT("exp2"),
				TEXT("log"), TEXT("log2"), TEXT("log10"), TEXT("rcp")
			};
			static const TSet<FStringView> Maths = {
				TEXT("dot"), TEXT("mul"), TEXT("mad"), TEXT("fma"), TEXT("length"), TEXT("normalize"), TEXT("distance"), TEXT("cross"),
				TEXT("saturate"), TEXT("min"), TEXT("max"), TEXT("clamp"), TEXT("abs"), TEXT("sign"), TEXT("lerp"), TEXT("step"),
				TEXT("smoothstep"), TEXT("reflect"), TEXT("refract"), TEXT("frac"), TEXT("floor"), TEXT("ceil"), TEXT("round"),
				TEXT("trunc"), TEXT("ddx"), TEXT("ddy"), TEXT("fwidth")
			};
			if (Specials.Contains(T)) { return Special; }
			return Maths.Contains(T) ? Alu : NumMetrics;
		}

		struct FLoop
		{
			int32 End;
			int64 Weight;
		};

		struct FSite
		{
			int32 Index;
			EMetric Key;
			int64 Weight;
			int32 Depth;

			int64 Priority() const
			{
				// Rank by likely repetition and use category only to break ties. No assumed GPU cycle costs.
				return (Weight == Unknown ? MaxEstimate + 1 : Weight) * 4 + (Key == Alu ? 0 : Key == Branch ? 1 : 2);
			}
		};
	}

	TSharedRef<FJsonObject> Analyze(const FString& Hlsl)
	{
		FSource S;
		S.Scan(Hlsl);
		const auto Result = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Notes, LoopRows, Hotspots;
		auto Note = [&](const TCHAR* Text) { Notes.Add(MakeShared<FJsonValueString>(Text)); };
		Result->SetStringField(TEXT("scope"), TEXT("Source sites only. ALU includes special math, division and remainder. Loop bodies weighted by literal trips, both branch paths counted, functions counted once without inlining. No vector width, compiler folding, stage iterations, thread count, machine instructions or time inferred."));
		Result->SetNumberField(TEXT("lines"), S.Lines.Num());
		Result->SetNumberField(TEXT("tokens"), S.Parts.Num());
		if (S.bDirectives) { Note(TEXT("Preprocessor lines omitted. Conditional variants remain combined and macros are not expanded.")); }

		auto AddLocation = [&](FJsonObject& Row, int32 Index, int32 Depth, int64 Weight)
		{
			const int32 Line = S.Parts[Index].Line;
			const int32 Begin = S.Lines[Line - 1];
			const int32 Length = (S.Lines.IsValidIndex(Line) ? S.Lines[Line] : Hlsl.Len()) - Begin;
			Row.SetNumberField(TEXT("line"), Line);
			Row.SetNumberField(TEXT("depth"), Depth);
			Row.SetStringField(TEXT("source"), Hlsl.Mid(Begin, FMath::Min(Length, 180)).TrimStartAndEnd());
			Estimate(Row, TEXT("weight"), Weight);
		};
		FCounts Static, Expanded;
		TArray<FLoop> Stack;
		TSet<int32> Tails;
		TArray<FSite> Sites;
		int32 LoopCount = 0, UnknownCount = 0, Depth = 0;
		bool bOverflow = false;
		for (int32 I = 0; S.Error.IsEmpty() && I < S.Parts.Num(); ++I)
		{
			while (!Stack.IsEmpty() && Stack.Last().End <= I) { Stack.Pop(); }
			const int64 Factor = Stack.IsEmpty() ? 1 : Stack.Last().Weight;
			const bool bFor = S.Is(I, TEXT("for"));
			const bool bDo = S.Is(I, TEXT("do"));
			if (bFor || bDo || (S.Is(I, TEXT("while")) && !Tails.Contains(I)))
			{
				if (Stack.Num() >= MaxNesting || (!bDo && !S.Is(I + 1, TEXT("(")))) { S.Error = TEXT("Unsupported or incomplete control flow."); break; }
				const int32 Body = bDo ? I + 1 : S.After(I + 1);
				int32 End = S.StatementEnd(Body);
				if (End <= Body || End > S.Parts.Num()) { S.Error = TEXT("Unresolved loop body."); break; }
				if (bDo)
				{
					if (!S.Is(End, TEXT("while")) || !S.Is(End + 1, TEXT("("))) { S.Error = TEXT("Incomplete do/while loop."); break; }
					Tails.Add(End);
					End = S.After(End + 1);
				}
				const int64 Count = bFor ? S.Trips(I + 2, Body, End) : Unknown;
				int64 Weight = Unknown;
				if (Count == 0 || Factor == 0) { Weight = 0; }
				else if (Count > 0 && Factor > 0)
				{
					if (Factor > MaxEstimate / Count) { bOverflow = true; }
					else { Weight = Factor * Count; }
				}
				Stack.Add(FLoop{End, Weight});
				Depth = FMath::Max(Depth, Stack.Num());
				++LoopCount;
				UnknownCount += Count == Unknown;
				if (LoopRows.Num() < MaxRows)
				{
					const auto Row = MakeShared<FJsonObject>();
					AddLocation(*Row, I, Stack.Num(), Weight);
					Row->SetStringField(TEXT("kind"), FString(S.At(I)));
					Row->SetNumberField(TEXT("endLine"), S.Parts[End - 1].Line);
					Estimate(*Row, TEXT("iterations"), Count);
					LoopRows.Add(MakeShared<FJsonValueObject>(Row));
				}
				// Loop control overhead is separate. For dynamic bounds still expose calls in the header.
				if (Count != Unknown) { I = Body - 1; }
				continue;
			}
			const EMetric Key = Classify(S, I);
			if (Key == NumMetrics) { continue; }
			Static.Add(Key, 1);
			Expanded.Add(Key, Factor);
			if (Key == Special || Key == Divide || Key == Modulo)
			{
				Static.Add(Alu, 1);
				Expanded.Add(Alu, Factor);
			}
			if (Factor > 0 && Expanded.Values[Key] == Unknown && !UnknownCount) { bOverflow = true; }
			const FSite Site{I, Key, Factor, Stack.Num()};
			if (Factor == 0 || (Sites.Num() >= MaxRows && Site.Priority() <= Sites.Last().Priority())) { continue; }
			// Keep a bounded set of representative lines, including distinct calls on one line.
			int32 Position = 0;
			bool bDuplicate = false;
			for (const FSite& Other : Sites)
			{
				if (Other.Priority() >= Site.Priority()) { ++Position; }
				if (Other.Key == Key && S.Parts[Other.Index].Line == S.Parts[I].Line && S.At(Other.Index).Equals(S.At(I)))
				{
					bDuplicate = true; break;
				}
			}
			if (!bDuplicate)
			{
				Sites.Insert(Site, Position);
				if (Sites.Num() > MaxRows) { Sites.Pop(); }
			}
		}

		if (!S.Error.IsEmpty())
		{
			// No partial counts from a truncated source may enter an A/B estimate.
			Result->SetStringField(TEXT("status"), TEXT("Unavailable"));
			Note(*S.Error);
			Result->SetArrayField(TEXT("notes"), MoveTemp(Notes));
			return Result;
		}
		for (const FSite& Site : Sites)
		{
			const auto Row = MakeShared<FJsonObject>();
			AddLocation(*Row, Site.Index, Site.Depth, Site.Weight);
			Row->SetStringField(TEXT("kind"), Names[Site.Key]);
			FString Symbol(S.At(Site.Index).Left(96));
			if (S.Is(Site.Index - 1, TEXT(".")) && S.Identifier(Site.Index - 2))
			{
				Symbol = FString(S.At(Site.Index - 2).Left(96)) + TEXT(".") + Symbol;
			}
			Row->SetStringField(TEXT("symbol"), Symbol);
			Hotspots.Add(MakeShared<FJsonValueObject>(Row));
		}
		if (UnknownCount) { Note(TEXT("Dynamic or unsupported loops have unknown trips. Affected expanded metrics are null.")); }
		if (bOverflow) { Note(TEXT("Expansion exceeded the estimate limit. Affected values are null.")); }
		if (LoopCount > MaxRows) { Note(TEXT("Only the first 24 loop locations are shown.")); }
		if (Static.Values[DI]) { Note(TEXT("DI candidates are non-texture member calls. Verify against compiled DI bindings. Buffer indexing and generated free-function wrappers are not classified.")); }
		Result->SetStringField(TEXT("status"), UnknownCount || bOverflow || S.bDirectives ? TEXT("Partial") : TEXT("Complete"));
		Result->SetNumberField(TEXT("loopCount"), LoopCount);
		Result->SetNumberField(TEXT("unknownLoopCount"), UnknownCount);
		Result->SetNumberField(TEXT("maxLoopDepth"), Depth);
		Result->SetObjectField(TEXT("staticCounts"), Static.Json());
		Result->SetObjectField(TEXT("expandedCounts"), Expanded.Json());
		Result->SetArrayField(TEXT("loops"), MoveTemp(LoopRows));
		Result->SetArrayField(TEXT("hotspots"), MoveTemp(Hotspots));
		Result->SetArrayField(TEXT("notes"), MoveTemp(Notes));
		return Result;
	}
}
