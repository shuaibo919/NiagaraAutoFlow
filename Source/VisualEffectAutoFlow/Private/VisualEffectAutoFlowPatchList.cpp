#include "VisualEffectAutoFlowPatchList.h"

#include "Dom/JsonObject.h"
#include "VisualEffectAutoFlowGraph.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"

namespace VisualEffectAutoFlowPatchList
{
	namespace
	{
		using FObject = TSharedRef<FJsonObject>;
		using FValues = TArray<TSharedPtr<FJsonValue>>;
		constexpr int32 MaxSteps = 64;
		constexpr int32 MaxId = 128;
		constexpr int32 MaxBody = 262144;
		constexpr int32 MaxJson = 4 * 1024 * 1024;

		bool Fail(FString& Error, const FString& Message)
		{
			Error = Message;
			return false;
		}

		bool Same(const FString& A, const FString& B)
		{
			return A.Equals(B, ESearchCase::CaseSensitive);
		}

		bool Parse(const FString& Text, TSharedPtr<FJsonObject>& Object)
		{
			return Text.Len() <= MaxJson && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Object) && Object.IsValid();
		}

		bool Write(const FObject& Object, FString& Text)
		{
			return FJsonSerializer::Serialize(Object, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text));
		}

		bool Read(const FJsonObject& Object, const TCHAR* Field, FString& Value, int32 Limit, bool bAllowEmpty = false)
		{
			return Object.HasTypedField<EJson::String>(Field) && Object.TryGetStringField(Field, Value)
				&& Value.Len() <= Limit && (bAllowEmpty || !Value.TrimStartAndEnd().IsEmpty());
		}

		bool CopyText(const FJsonObject& Source, FJsonObject& Dest, const TCHAR* Field, int32 Limit, bool bAllowEmpty = false)
		{
			FString Value;
			if (!Read(Source, Field, Value, Limit, bAllowEmpty)) { return false; }
			Dest.SetStringField(Field, Value);
			return true;
		}

		bool Scalar(const FJsonObject& Object, double& Value)
		{
			return Object.HasTypedField<EJson::Number>(TEXT("value")) && Object.TryGetNumberField(TEXT("value"), Value)
				&& FMath::IsFinite(Value) && Value <= MAX_flt && Value > 0 && static_cast<float>(Value) > 0;
		}

		bool ContainsId(const TArray<FString>& Ids, const FString& Id)
		{
			return Ids.ContainsByPredicate([&](const FString& Item) { return Same(Item, Id); });
		}

		void SetStrings(FJsonObject& Dest, const TCHAR* Field, const TArray<FString>& Items)
		{
			FValues Values;
			for (const FString& Item : Items) { Values.Add(MakeShared<FJsonValueString>(Item)); }
			Dest.SetArrayField(Field, Values);
		}

		bool Strings(const FJsonObject& Source, const TCHAR* Field, int32 Limit, TArray<FString>& Out)
		{
			const FValues* Array = nullptr;
			if (!Source.TryGetArrayField(Field, Array) || Array->Num() > MaxSteps) { return false; }
			for (const auto& Entry : *Array)
			{
				if (!Entry || Entry->Type != EJson::String) { return false; }
				FString Text = Entry->AsString();
				if (Text.Len() > Limit || Text.TrimStartAndEnd().IsEmpty()) { return false; }
				Out.Add(MoveTemp(Text));
			}
			return true;
		}

		struct FStep
		{
			FString Id, Target, Op;
			TArray<FString> Dependencies;
			FObject Json = MakeShared<FJsonObject>();

			bool Load(const FJsonObject& Input, const FString& SuppliedId, FString& Error)
			{
				Id = SuppliedId;
				const TSharedPtr<FJsonObject>* Expected = nullptr;
				if ((Input.HasField(TEXT("id")) && !Read(Input, TEXT("id"), Id, MaxId))
					|| Id.Len() > MaxId || Id.TrimStartAndEnd().IsEmpty() || (!SuppliedId.IsEmpty() && !Same(Id, SuppliedId))
					|| !Read(Input, TEXT("op"), Op, 64) || !Read(Input, TEXT("targetId"), Target, 512)
					|| !Input.TryGetObjectField(TEXT("expect"), Expected) || !Expected->IsValid())
				{
					return Fail(Error, TEXT("invalid_step: expected matching id (1-128), op, targetId (1-512) and an expect object."));
				}
				Json->SetStringField(TEXT("id"), Id);
				Json->SetStringField(TEXT("op"), Op);
				Json->SetStringField(TEXT("targetId"), Target);
				const auto Expect = MakeShared<FJsonObject>();
				Json->SetObjectField(TEXT("expect"), Expect);
				const bool bGraph = Same(Op, TEXT("OptimizeGraph"));
				if (bGraph || Input.HasField(TEXT("niagaraGraph")))
				{
					const TArray<TSharedPtr<FJsonValue>>* Actions = nullptr;
					if ((!bGraph && !Same(Op, TEXT("OptimizeHlsl"))) || Input.HasField(TEXT("material"))
						|| !Input.TryGetArrayField(TEXT("niagaraGraph"), Actions)
						|| !CopyText(**Expected, *Expect, TEXT("materialBindings"), 8192)
						|| !CopyText(Input, *Json, TEXT("reason"), 1024) || !CopyText(Input, *Json, TEXT("check"), 1024))
					{
						return Fail(Error, TEXT("Graph edits require a reason, artist check and original material bindings."));
					}
					if (!VisualEffectAutoFlowGraph::Validate(*Actions, Error)) { return false; }
					Json->SetArrayField(TEXT("niagaraGraph"), *Actions);
				}
				if (bGraph)
				{
					if (!Same(Target, TEXT("NiagaraGraph")) || Input.HasField(TEXT("value")))
					{
						return Fail(Error, TEXT("OptimizeGraph only accepts the NiagaraGraph target without a body."));
					}
				}
				else if (Same(Op, TEXT("SetLocalScalar")))
				{
					FString Mode, Type;
					double Previous = 0, Next = 0;
					if (!Read(**Expected, TEXT("mode"), Mode, 32) || !Same(Mode, TEXT("Local"))
						|| !Read(**Expected, TEXT("type"), Type, 32) || !Same(Type, TEXT("float"))
						|| !Scalar(**Expected, Previous) || !Scalar(Input, Next) || static_cast<float>(Next) >= static_cast<float>(Previous))
					{
						return Fail(Error, TEXT("scalar_rejected: expected Local float and a positive reduction at ") + Id);
					}
					Expect->SetStringField(TEXT("mode"), Mode);
					Expect->SetStringField(TEXT("type"), Type);
					Expect->SetNumberField(TEXT("value"), Previous);
					Json->SetNumberField(TEXT("value"), Next);
				}
				else if (Same(Op, TEXT("AssignEffectType")))
				{
					if (!Same(Target, TEXT("effectType")) || !CopyText(**Expected, *Expect, TEXT("value"), 4096, true)
						|| !CopyText(Input, *Json, TEXT("value"), 4096))
					{
						return Fail(Error, TEXT("effect_type_rejected: expected effectType and string values at ") + Id);
					}
				}
				else if (Same(Op, TEXT("OptimizeHlsl")))
				{
					if (Input.HasField(TEXT("material")))
					{
						return Fail(Error, TEXT("Material patches are no longer supported. Run a separate temporary material experiment."));
					}
					if (Input.HasField(TEXT("mode")))
					{
						FString Mode, Check;
						if (!Read(Input, TEXT("mode"), Mode, 32) || !Same(Mode, TEXT("Algorithm"))
							|| !Read(Input, TEXT("check"), Check, 1024) || Check.TrimStartAndEnd().IsEmpty())
						{
							return Fail(Error, TEXT("invalid_step: algorithm proposals require mode Algorithm and an artist check at ") + Id);
						}
						Json->SetStringField(TEXT("mode"), Mode);
					}
					for (const TCHAR* Field : { TEXT("modulePath"), TEXT("moduleRevision"), TEXT("nodeGuid"), TEXT("emitterHandleId"), TEXT("usageId") })
					{
						if (!CopyText(**Expected, *Expect, Field, 4096))
						{
							return Fail(Error, FString(TEXT("invalid_step: missing or invalid OptimizeHlsl expect.")) + Field);
						}
					}
					if (!CopyText(**Expected, *Expect, TEXT("hlsl"), MaxBody) || !CopyText(Input, *Json, TEXT("value"), MaxBody))
					{
						return Fail(Error, TEXT("invalid_step: expected original and proposed HLSL bodies at ") + Id);
					}
				}
				else { return Fail(Error, TEXT("unsupported_op: ") + Op); }

				if (Input.HasField(TEXT("dependsOn")))
				{
					if (!Strings(Input, TEXT("dependsOn"), MaxId, Dependencies))
					{
						return Fail(Error, TEXT("invalid_dependency: expected an array of step ids at ") + Id);
					}
					SetStrings(*Json, TEXT("dependsOn"), Dependencies);
				}
				if (Input.HasField(TEXT("evidence")))
				{
					TArray<FString> Evidence;
					if (!Strings(Input, TEXT("evidence"), 4096, Evidence)) { return Fail(Error, TEXT("invalid_step: malformed evidence at ") + Id); }
					SetStrings(*Json, TEXT("evidence"), Evidence);
				}
				if ((Input.HasField(TEXT("check")) && !CopyText(Input, *Json, TEXT("check"), 1024))
					|| ((Input.HasField(TEXT("reason")) || Same(Op, TEXT("OptimizeHlsl"))) && !CopyText(Input, *Json, TEXT("reason"), 1024)))
				{
					return Fail(Error, TEXT("invalid_step: invalid check or reason (required for OptimizeHlsl) at ") + Id);
				}
				return true;
			}
		};

		struct FList
		{
			FObject Root = MakeShared<FJsonObject>();
			TArray<FStep> Steps;
			TArray<FString> Removed, Invalidated;
			FString EditedId;

			bool Validate(FString& Error) const
			{
				if (Steps.Num() > MaxSteps) { return Fail(Error, TEXT("invalid_patch: maximum 64 operations.")); }
				TArray<FString> Completed;
				TSet<FString> Targets;
				for (const FStep& Step : Steps)
				{
					if ((Same(Step.Op, TEXT("OptimizeGraph")) || Same(Step.Op, TEXT("OptimizeHlsl"))) && Steps.Num() != 1)
					{
						return Fail(Error, TEXT("unsupported_op: A graph or HLSL proposal must be one atomic operation."));
					}
					if (ContainsId(Completed, Step.Id)) { return Fail(Error, TEXT("invalid_step: duplicate id ") + Step.Id); }
					// Target lookup uses FString map keys. Case aliases cannot identify distinct targets.
					if (Targets.Contains(Step.Target)) { return Fail(Error, TEXT("invalid_step: duplicate targetId ") + Step.Target); }
					TArray<FString> Seen;
					for (const FString& Dep : Step.Dependencies)
					{
						if (!ContainsId(Completed, Dep) || ContainsId(Seen, Dep))
						{
							return Fail(Error, TEXT("invalid_dependency: expected distinct earlier ids at ") + Step.Id + TEXT(", got ") + Dep);
						}
						Seen.Add(Dep);
					}
					Completed.Add(Step.Id);
					Targets.Add(Step.Target);
				}
				return true;
			}

			bool Load(const FString& Text, bool bForRun, bool bKeepRevision, FString& Error)
			{
				TSharedPtr<FJsonObject> Input;
				Root->SetNumberField(TEXT("schema"), 1);
				if (!Parse(Text, Input) || !Input->HasTypedField<EJson::Number>(TEXT("schema")) || Input->GetNumberField(TEXT("schema")) != 1
					|| !CopyText(*Input, *Root, TEXT("asset"), 4096) || !CopyText(*Input, *Root, TEXT("baseRevision"), 512, true)
					|| (Input->HasField(TEXT("policy")) && !CopyText(*Input, *Root, TEXT("policy"), 1024)))
				{
					return Fail(Error, TEXT("invalid_patch: expected schema 1, asset, baseRevision and optional string policy."));
				}
				if (Input->HasField(TEXT("dependencyRevision")))
				{
					FString Revision;
					if (!Read(*Input, TEXT("dependencyRevision"), Revision, 512, true))
					{
						return Fail(Error, TEXT("invalid_patch: dependencyRevision must be a string."));
					}
					if (bKeepRevision && !Revision.IsEmpty()) { Root->SetStringField(TEXT("dependencyRevision"), Revision); }
				}
				const FValues* Ops = nullptr;
				if (!Input->HasField(TEXT("operations")) && !bForRun && Input->HasTypedField<EJson::Array>(TEXT("targets")))
				{
					// A fresh DescribePatchTargets document provides identity, not executable steps.
					return true;
				}
				if (!Input->TryGetArrayField(TEXT("operations"), Ops) || Ops->Num() > MaxSteps || (bForRun && Ops->IsEmpty()))
				{
					return Fail(Error, TEXT("invalid_patch: expected at most 64 operations, at least one for execution."));
				}
				if (bForRun && Root->GetStringField(TEXT("baseRevision")).TrimStartAndEnd().IsEmpty())
				{
					return Fail(Error, TEXT("conflict: empty baseRevision. Refresh targets from a saved System."));
				}
				for (const auto& Op : *Ops)
				{
					const TSharedPtr<FJsonObject>* Object = nullptr;
					if (!Op || !Op->TryGetObject(Object) || !Object->IsValid()) { return Fail(Error, TEXT("invalid_step: expected an operation object.")); }
					if (!Steps.AddDefaulted_GetRef().Load(**Object, FString(), Error)) { return false; }
				}
				return Validate(Error);
			}

			int32 IndexOf(const FString& Id) const
			{
				return Steps.IndexOfByPredicate([&](const FStep& Step) { return Same(Step.Id, Id); });
			}

			bool Change(const FString& Action, const FString& Id, const FString& Operation, FString& Error)
			{
				if (Same(Action, TEXT("Validate"))) { return true; }
				const bool bAppend = Same(Action, TEXT("Append"));
				const bool bReplace = Same(Action, TEXT("Replace"));
				const bool bRemove = Same(Action, TEXT("Remove"));
				const bool bMove = Same(Action, TEXT("MoveBefore"));
				if (!bAppend && !bReplace && !bRemove && !bMove)
				{
					return Fail(Error, TEXT("invalid_action: use Validate, Append, Replace, Remove or MoveBefore."));
				}
				const int32 Index = IndexOf(Id);
				if (!bAppend && Index == INDEX_NONE) { return Fail(Error, TEXT("invalid_step: unknown StepId.")); }
				EditedId = Id;
				if (bAppend || bReplace)
				{
					TSharedPtr<FJsonObject> Input;
					if (!Parse(Operation, Input)) { return Fail(Error, TEXT("invalid_step: provide one operation object.")); }
					FStep NewStep;
					if (!NewStep.Load(*Input, Id, Error)) { return false; }
					EditedId = NewStep.Id;
					if (bAppend) { Steps.Add(MoveTemp(NewStep)); }
					else { Steps[Index] = MoveTemp(NewStep); }
				}
				else if (bRemove)
				{
					// The input was topologically validated. One forward pass finds every descendant.
					TArray<FStep> Kept;
					for (FStep& Step : Steps)
					{
						if (Same(Step.Id, Id)) { Removed.Add(Step.Id); }
						else if (Step.Dependencies.ContainsByPredicate([&](const FString& Dep) { return ContainsId(Removed, Dep); }))
						{
							Removed.Add(Step.Id);
							Invalidated.Add(Step.Id);
						}
						else { Kept.Add(MoveTemp(Step)); }
					}
					Steps = MoveTemp(Kept);
				}
				else
				{
					const int32 Before = Operation.IsEmpty() ? Steps.Num() : IndexOf(Operation);
					if (Before == INDEX_NONE || Before == Index) { return Fail(Error, TEXT("invalid_step: expected a different beforeStepId or empty for the end.")); }
					FStep Moved = MoveTemp(Steps[Index]);
					Steps.RemoveAt(Index);
					Steps.Insert(MoveTemp(Moved), Before > Index ? Before - 1 : Before);
				}
				return Validate(Error);
			}

			bool Serialize(FString& Canonical, FString& Error)
			{
				FValues Operations;
				for (const FStep& Step : Steps) { Operations.Add(MakeShared<FJsonValueObject>(Step.Json)); }
				Root->SetArrayField(TEXT("operations"), Operations);
				return (Write(Root, Canonical) && Canonical.Len() <= MaxJson) || Fail(Error, TEXT("invalid_patch: cannot serialize within the 4 Mi-character limit."));
			}

			bool Changes(const FString& Action, FString& Out, FString& Error) const
			{
				const auto Result = MakeShared<FJsonObject>();
				Result->SetStringField(TEXT("action"), Action);
				Result->SetStringField(TEXT("stepId"), EditedId);
				SetStrings(*Result, TEXT("removedIds"), Removed);
				SetStrings(*Result, TEXT("invalidatedIds"), Invalidated);
				TArray<FString> Order;
				for (const FStep& Step : Steps) { Order.Add(Step.Id); }
				SetStrings(*Result, TEXT("order"), Order);
				return Write(Result, Out) || Fail(Error, TEXT("invalid_patch: cannot serialize edit result."));
			}
		};
	}

	bool Edit(const FString& PatchJson, const FString& Action, const FString& StepId, const FString& OperationJson,
		FString& OutPatchJson, FString& OutChangesJson, FString& Error)
	{
		Error.Reset();
		FList List;
		FString Canonical, Changes;
		if (!List.Load(PatchJson, false, Same(Action, TEXT("Validate")), Error) || !List.Change(Action, StepId, OperationJson, Error)
			|| !List.Serialize(Canonical, Error) || !List.Changes(Action, Changes, Error))
		{
			OutPatchJson.Reset();
			OutChangesJson.Reset();
			return false;
		}
		OutPatchJson = MoveTemp(Canonical);
		OutChangesJson = MoveTemp(Changes);
		return true;
	}

	bool ValidateForRun(const FString& PatchJson, FString& CanonicalJson, FString& Error)
	{
		Error.Reset();
		FList List;
		FString Canonical;
		if (!List.Load(PatchJson, true, true, Error) || !List.Serialize(Canonical, Error))
		{
			CanonicalJson.Reset();
			return false;
		}
		CanonicalJson = MoveTemp(Canonical);
		return true;
	}
}
