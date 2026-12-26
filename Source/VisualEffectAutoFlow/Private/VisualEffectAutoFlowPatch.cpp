#include "VisualEffectAutoFlowPatch.h"

#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "VisualEffectAutoFlowHlsl.h"
#include "VisualEffectAutoFlowGraph.h"
#include "VisualEffectAutoFlowPatchGuard.h"
#include "VisualEffectAutoFlowPatchList.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "VisualEffectAutoFlowSettings.h"
#include "NiagaraEffectType.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "NiagaraValidationRules.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "ScopedTransaction.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "ViewModels/Stack/NiagaraStackFunctionInput.h"
#include "ViewModels/Stack/NiagaraStackModuleItem.h"

namespace UE::VisualEffectAutoFlow::Patch
{
	static FString EffectPath(const UNiagaraSystem& System)
	{
		return System.GetEffectType() ? System.GetEffectType()->GetPathName() : FString();
	}

	static bool IsListed(const TArray<FString>& AllowList, const FString& Path)
	{
		return !Path.IsEmpty() && AllowList.ContainsByPredicate([&Path](const FString& Item)
		{
			return Path.Equals(Item, ESearchCase::CaseSensitive);
		});
	}

	static bool Fail(FString& Error, const FString& Message)
	{
		Error = Message;
		return false;
	}

	static bool ReadString(const FJsonObject& Object, const TCHAR* Key, FString& Value)
	{
		return Object.HasTypedField<EJson::String>(Key) && Object.TryGetStringField(Key, Value);
	}

	static bool ReadFloat(const FJsonObject& Object, const TCHAR* Key, float& Value)
	{
		return Object.HasTypedField<EJson::Number>(Key) && Object.TryGetNumberField(Key, Value) && FMath::IsFinite(Value);
	}

	static UNiagaraSystem* CopySystem(UNiagaraSystem& System)
	{
		UPackage* Outer = GetTransientPackage();
		const FName Name = MakeUniqueObjectName(Outer, System.GetClass(), *FString::Printf(TEXT("%s_AI"), *System.GetName()));
		TMap<UObject*, UObject*> Objects;
		auto Params = InitStaticDuplicateObjectParams(&System, Outer, Name, RF_AllFlags & ~(RF_Public | RF_Standalone | RF_Transactional));
		Params.CreatedObjects = &Objects;
		UNiagaraSystem* Copy = Cast<UNiagaraSystem>(StaticDuplicateObjectEx(Params));
		if (Copy)
		{
			Copy->SetFlags(RF_Transient);
			// Managed scratch definitions live in graph metadata, outside the serialized UObject fields.
			for (const auto& Pair : Objects)
			{
				if (Pair.Key->IsIn(&System) && Pair.Value->IsIn(Copy)) { FMetaData::CopyMetadata(Pair.Key, Pair.Value); }
			}
		}
		return Copy;
	}

	// SetLocalValue can remove connected nodes. Only accept a freshly resolved Local value.
	// In Niagara's UpdateValuesFromOverridePin a linked pin can never resolve to Local.
	static bool ReadLocal(UNiagaraStackFunctionInput* Input, float& Value)
	{
		if (!IsValid(Input) || Input->IsFinalized() || !Input->GetInputFunctionCallNodePtr()
			|| Input->GetValueMode() != UNiagaraStackFunctionInput::EValueMode::Local
			|| Input->GetInputType() != FNiagaraTypeDefinition::GetFloatDef() || Input->IsStaticParameter()
			|| Input->GetInputParameterHandlePath().Num() != 1 || !Input->GetInputParameterHandle().IsModuleHandle()
			|| !Input->GetIsEnabledAndOwnerIsEnabled() || !Input->GetShouldPassFilterForVisibleCondition()
			|| (Input->GetHasEditCondition() && !Input->GetEditConditionEnabled()))
		{
			return false;
		}

		const TSharedPtr<const FStructOnScope> Local = Input->GetLocalValueStruct();
		if (!Local.IsValid() || Local->GetStruct() != Input->GetInputType().GetStruct() || !Local->GetStructMemory())
		{
			return false;
		}
		Value = reinterpret_cast<const FNiagaraFloat*>(Local->GetStructMemory())->Value;
		return FMath::IsFinite(Value) && Value > 0.0f;
	}

	struct FScalar
	{
		TWeakObjectPtr<UNiagaraStackFunctionInput> Input;
		float Current = 0.0f;
		float Minimum = 0.0f;
		bool bAllowed = false;
		TSharedRef<FJsonObject> Info = MakeShared<FJsonObject>();
	};

	/** Keep the stack alive until the last read back. Only target the System-owned graph and scripts. */
	struct FStack
	{
		TSharedPtr<FNiagaraSystemViewModel> ViewModel;
		TMap<FString, FScalar> Scalars;

		bool Gather(UNiagaraSystem& Target, const FString& SourcePath, const FString& Revision, FString& Error)
		{
			TArray<UNiagaraScript*> Scripts = { Target.GetSystemSpawnScript(), Target.GetSystemUpdateScript() };
			for (const FNiagaraEmitterHandle& Handle : Target.GetEmitterHandles())
			{
				if (const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData())
				{
					Data->GetScripts(Scripts, false);
				}
			}
			if (Scripts.ContainsByPredicate([&Target](UNiagaraScript* Script) { return !Script || !Script->IsIn(&Target); }))
			{
				return Fail(Error, TEXT("unsafe_owner: a simulation script is missing or belongs to another asset."));
			}

			FNiagaraSystemViewModelOptions Options;
			Options.bCanModifyEmittersFromTimeline = false;
			Options.bCanAutoCompile = false;
			Options.bCanSimulate = false;
			Options.bIsForDataProcessingOnly = true;
			Options.MessageLogGuid = Target.GetAssetGuid();
			ViewModel = MakeShared<FNiagaraSystemViewModel>();
			ViewModel->Initialize(Target, Options);

			const UVisualEffectAutoFlowSettings* Policy = GetDefault<UVisualEffectAutoFlowSettings>();
			const float Ratio = Policy->MinScalarRatio;
			const bool bSystemAllowed = !Revision.IsEmpty() && IsListed(Policy->EditableScalarSystems, SourcePath)
				&& FMath::IsFinite(Ratio) && Ratio >= 0.01f && Ratio < 1.0f;
			for (const TSharedRef<FNiagaraEmitterHandleViewModel>& Emitter : ViewModel->GetEmitterHandleViewModels())
			{
				const FNiagaraEmitterHandle* Handle = Emitter->GetEmitterHandle();
				if (!Handle || !Handle->GetIsEnabled() || !Handle->GetEmitterData() || !Emitter->GetEmitterStackViewModel())
				{
					continue;
				}
				const FString HandleId = Handle->GetId().ToString();
				const FString EmitterVersion = Handle->GetInstance().Version.ToString();
				for (UNiagaraStackModuleItem* Module : NiagaraValidation::GetStackEntries<UNiagaraStackModuleItem>(Emitter->GetEmitterStackViewModel()))
				{
					UNiagaraNodeFunctionCall& Node = Module->GetModuleNode();
					const UNiagaraNodeOutput* Output = Module->GetOutputNode();
					UNiagaraScript* Script = Node.FunctionScript.Get();
					if (!Output || !Module->GetIsEnabled() || !Node.NodeGuid.IsValid() || !Node.IsIn(&Target) || !Script
						|| !Script->IsAsset() || Script->GetUsage() != ENiagaraScriptUsage::Module)
					{
						continue;
					}
					const FString ModulePath = Script->GetPathName();
					const FString Usage = StaticEnum<ENiagaraScriptUsage>()->GetNameStringByValue(static_cast<int64>(Output->GetUsage()));
					const FString UsageId = Output->GetUsageId().ToString();
					const FString NodeGuid = Node.NodeGuid.ToString();
					const FString Version = Node.SelectedScriptVersion.ToString();
					TArray<UNiagaraStackFunctionInput*> Inputs;
					Module->GetUnfilteredChildrenOfType(Inputs, true);
					for (UNiagaraStackFunctionInput* Input : Inputs)
					{
						float Value = 0.0f;
						if (Input->GetInputFunctionCallNodePtr() != &Node || !ReadLocal(Input, Value))
						{
							continue;
						}
						const FString Parameter = Input->GetInputParameterHandle().GetParameterHandleString().ToString();
						const FString Key = FString::Join(TArray<FString>{SourcePath, Revision, HandleId, EmitterVersion, Usage, UsageId, NodeGuid, ModulePath, Version, Parameter}, TEXT("|"));
						const FString Id = FGuid::NewDeterministicGuid(Key).ToString();
						if (FScalar* Existing = Scalars.Find(Id))
						{
							if (Existing->Input.Get() != Input)
							{
								return Fail(Error, TEXT("ambiguous_target: multiple inputs resolve to the same target."));
							}
							continue;
						}

						FScalar& Scalar = Scalars.Add(Id);
						Scalar.Input = Input;
						Scalar.Current = Value;
						const FNiagaraInputParameterCustomization Limits = Input->GetInputWidgetCustomization();
						Scalar.Minimum = FMath::Max(Value * (bSystemAllowed ? Ratio : 1.0f), Limits.bHasMinValue ? Limits.MinValue : 0.0f);
						Scalar.bAllowed = bSystemAllowed && IsListed(Policy->EditableScalarModules, ModulePath) && !Script->GetPackage()->IsDirty()
							&& (Policy->EditableScalarTargetIds.IsEmpty() || IsListed(Policy->EditableScalarTargetIds, Id))
							&& Scalar.Minimum < Value && (!Limits.bHasMaxValue || Value <= Limits.MaxValue);

						TSharedRef<FJsonObject> Expect = MakeShared<FJsonObject>();
						Expect->SetStringField(TEXT("mode"), TEXT("Local"));
						Expect->SetStringField(TEXT("type"), TEXT("float"));
						Expect->SetNumberField(TEXT("value"), Value);
						Scalar.Info->SetObjectField(TEXT("expect"), Expect);
						Scalar.Info->SetStringField(TEXT("targetId"), Id);
						Scalar.Info->SetStringField(TEXT("op"), TEXT("SetLocalScalar"));
						Scalar.Info->SetStringField(TEXT("emitter"), Handle->GetName().ToString());
						Scalar.Info->SetStringField(TEXT("emitterId"), HandleId);
						Scalar.Info->SetStringField(TEXT("emitterVersion"), EmitterVersion);
						Scalar.Info->SetStringField(TEXT("modulePath"), ModulePath);
						Scalar.Info->SetStringField(TEXT("usage"), Usage);
						Scalar.Info->SetStringField(TEXT("usageId"), UsageId);
						Scalar.Info->SetStringField(TEXT("nodeGuid"), NodeGuid);
						Scalar.Info->SetStringField(TEXT("scriptVersion"), Version);
						Scalar.Info->SetStringField(TEXT("input"), Parameter);
						Scalar.Info->SetNumberField(TEXT("minValue"), Scalar.Minimum);
						Scalar.Info->SetBoolField(TEXT("allowed"), Scalar.bAllowed);
					}
				}
			}
			return true;
		}
	};

	struct FStep
	{
		FString Id;
		FString TargetId;
		TStrongObjectPtr<UNiagaraEffectType> NewType;
		FScalar* Scalar = nullptr;
		float Value = 0.0f;
	};

	struct FPlan
	{
		TSharedPtr<FJsonObject> Patch;
		TSharedPtr<FJsonObject> Algorithm;
		FStack Stack;
		TArray<FStep> Steps;

		bool Prepare(UNiagaraSystem& Source, UNiagaraSystem& Target, const FString& Text, FString& Error)
		{
			FString Path;
			FString Revision;
			const TArray<TSharedPtr<FJsonValue>>* Operations = nullptr;
			if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Patch) || !Patch.IsValid()
				|| !Patch->HasTypedField<EJson::Number>(TEXT("schema")) || Patch->GetNumberField(TEXT("schema")) != 1.0
				|| !ReadString(*Patch, TEXT("asset"), Path) || !ReadString(*Patch, TEXT("baseRevision"), Revision)
				|| !Patch->TryGetArrayField(TEXT("operations"), Operations) || Operations->IsEmpty())
			{
				return Fail(Error, TEXT("invalid_patch: expected schema 1, asset, baseRevision and non-empty operations."));
			}
			if (!Path.Equals(Source.GetPathName(), ESearchCase::CaseSensitive) || Revision.IsEmpty()
				|| !Revision.Equals(FVisualEffectAutoFlowPatch::GetBaseRevision(&Source), ESearchCase::CaseSensitive))
			{
				return Fail(Error, TEXT("conflict: asset or saved package revision changed. Refresh targets."));
			}

			// Bind has already validated shape, uniqueness, ordering and dependencies.
			for (const TSharedPtr<FJsonValue>& Entry : *Operations)
			{
				const auto& Change = *Entry->AsObject();
				const auto& Expect = *Change.GetObjectField(TEXT("expect"));
				FStep& Step = Steps.AddDefaulted_GetRef();
				Step.Id = Change.GetStringField(TEXT("id"));
				Step.TargetId = Change.GetStringField(TEXT("targetId"));
				const FString& TargetId = Step.TargetId;
				const FString Op = Change.GetStringField(TEXT("op"));
				if (Op.Equals(TEXT("AssignEffectType"), ESearchCase::CaseSensitive))
				{
					FString Previous;
					FString Desired;
					if (!TargetId.Equals(TEXT("effectType"), ESearchCase::CaseSensitive) || !ReadString(Expect, TEXT("value"), Previous)
						|| !Previous.Equals(EffectPath(Target), ESearchCase::CaseSensitive) || !ReadString(Change, TEXT("value"), Desired)
						|| Desired == Previous || !IsListed(GetDefault<UVisualEffectAutoFlowSettings>()->ApprovedEffectTypes, Desired))
					{
						return Fail(Error, TEXT("effect_type_rejected: check targetId, previous value and ApprovedEffectTypes at ") + Step.Id);
					}
					Step.NewType.Reset(LoadObject<UNiagaraEffectType>(nullptr, *Desired, nullptr, LOAD_NoWarn | LOAD_NoRedirects));
					if (!Step.NewType.IsValid() || !Step.NewType->IsAsset() || Step.NewType->GetPackage()->IsDirty()
						|| !Desired.Equals(Step.NewType->GetPathName(), ESearchCase::CaseSensitive))
					{
						return Fail(Error, TEXT("effect_type_unavailable: approved preset is missing, redirected or unsaved."));
					}
				}
				else if (Op.Equals(TEXT("SetLocalScalar"), ESearchCase::CaseSensitive))
				{
					if (!Stack.ViewModel.IsValid() && !Stack.Gather(Target, Path, Revision, Error))
					{
						return false;
					}
					Step.Scalar = Stack.Scalars.Find(TargetId);
					FString Mode;
					FString Type;
					float Previous = 0.0f;
					if (!Step.Scalar || !Step.Scalar->bAllowed || !Step.Scalar->Info->GetStringField(TEXT("targetId")).Equals(TargetId, ESearchCase::CaseSensitive)
						|| !ReadString(Expect, TEXT("mode"), Mode)
						|| !Mode.Equals(TEXT("Local"), ESearchCase::CaseSensitive) || !ReadString(Expect, TEXT("type"), Type)
						|| !Type.Equals(TEXT("float"), ESearchCase::CaseSensitive) || !ReadFloat(Expect, TEXT("value"), Previous)
						|| Previous != Step.Scalar->Current || !ReadFloat(Change, TEXT("value"), Step.Value)
						|| Step.Value <= 0.0f || Step.Value < Step.Scalar->Minimum || Step.Value >= Previous)
					{
						return Fail(Error, TEXT("scalar_rejected: check the target, policy, Local float and range at ") + Step.Id);
					}
				}
				else
				{
					if ((Op != TEXT("OptimizeHlsl") && Op != TEXT("OptimizeGraph")) || Operations->Num() != 1)
					{
						return Fail(Error, TEXT("unsupported_op: use AssignEffectType, SetLocalScalar or one isolated graph/HLSL proposal."));
					}
					Algorithm = Entry->AsObject();
					if (Algorithm->HasField(TEXT("niagaraGraph"))
						&& (!VisualEffectAutoFlowHlsl::CanEditGraph(Path, Target)
							|| !VisualEffectAutoFlowGraph::CheckBindings(Source, *Algorithm, Error)))
					{
						if (Error.IsEmpty()) { Error = TEXT("Graph edits require --preview-graph or an entry in EditableGraphSystems for artist approval."); }
						return false;
					}
				}
			}
			// Synchronous asset loading and stack creation can process editor callbacks.
			if (Source.GetPackage()->IsDirty() || Source.HasActiveCompilations() || Source.HasOutstandingCompilationRequests(true))
			{
				return Fail(Error, TEXT("conflict: source changed or compilation started during preflight."));
			}
			return true;
		}

		bool Apply(UNiagaraSystem& Target, FString& Error) const
		{
			TArray<TSharedPtr<FJsonValue>> Readbacks;
			for (int32 Index = 0; Index < Steps.Num(); ++Index)
			{
				const FStep& Step = Steps[Index];
				const auto Row = MakeShared<FJsonObject>();
				Row->SetStringField(TEXT("id"), Step.Id);
				Row->SetStringField(TEXT("targetId"), Step.TargetId);
				if (Algorithm)
				{
					const bool bGraph = Algorithm->HasField(TEXT("niagaraGraph"));
					if (bGraph && !VisualEffectAutoFlowGraph::Apply(Target, *Algorithm, *Row, Error)) { return false; }
					if (Algorithm->GetStringField(TEXT("op")) == TEXT("OptimizeHlsl"))
					{
						if (!VisualEffectAutoFlowHlsl::ApplyLocalCopy(Target, Patch->GetStringField(TEXT("asset")),
							Patch->GetStringField(TEXT("baseRevision")), *Algorithm, Error)) { return false; }
						const bool bSame = Algorithm->GetStringField(TEXT("value")).Equals(
							Algorithm->GetObjectField(TEXT("expect"))->GetStringField(TEXT("hlsl")), ESearchCase::CaseSensitive);
						Row->SetStringField(TEXT("scope"), bGraph ? TEXT("Niagara graph and module") : bSame ? TEXT("Unchanged control") : TEXT("System scratch script"));
						Row->SetStringField(TEXT("modulePath"), Algorithm->GetObjectField(TEXT("expect"))->GetStringField(TEXT("modulePath")));
					}
					else { Row->SetStringField(TEXT("scope"), TEXT("Niagara graph")); }
				}
				else if (Step.NewType.IsValid())
				{
					Row->SetStringField(TEXT("before"), EffectPath(Target));
					Target.SetEffectType(Step.NewType.Get());
					if (Target.GetEffectType() != Step.NewType.Get() || Step.NewType->GetPackage()->IsDirty())
					{
						return Fail(Error, TEXT("readback_failed: effect type assignment at ") + Step.Id);
					}
					Row->SetStringField(TEXT("after"), EffectPath(Target));
					Row->SetStringField(TEXT("scope"), TEXT("System only. Preset culling and budgets can change visibility."));
				}
				else
				{
					UNiagaraStackFunctionInput* Input = Step.Scalar->Input.Get();
					float LiveValue = 0.0f;
					if (!ReadLocal(Input, LiveValue) || LiveValue != Step.Scalar->Current)
					{
						return Fail(Error, TEXT("conflict: scalar input changed during execution at ") + Step.Id);
					}
					Row->SetNumberField(TEXT("before"), LiveValue);
					for (const TCHAR* Key : { TEXT("emitter"), TEXT("emitterId"), TEXT("modulePath"), TEXT("nodeGuid"), TEXT("usage"), TEXT("usageId"), TEXT("input") })
					{
						Row->SetStringField(Key, Step.Scalar->Info->GetStringField(Key));
					}
					TSharedRef<FStructOnScope> NewValue = MakeShared<FStructOnScope>(Input->GetInputType().GetStruct());
					reinterpret_cast<FNiagaraFloat*>(NewValue->GetStructMemory())->Value = Step.Value;
					Input->SetLocalValue(NewValue);
					if (!ReadLocal(Input, LiveValue) || LiveValue != Step.Value)
					{
						return Fail(Error, TEXT("readback_failed: local float at ") + Step.Id);
					}
					Row->SetNumberField(TEXT("after"), LiveValue);
					Row->SetStringField(TEXT("scope"), TEXT("Local float. May change appearance on all quality tiers."));
				}
				Row->SetBoolField(TEXT("readBack"), true);
				// The last operation is checked by the async editor service or commandlet.
				if (Index + 1 < Steps.Num())
				{
					Target.RequestCompile(false);
					VisualEffectAutoFlowReports::FinishCompilation(Target);
					TArray<FString> Issues;
					if (!VisualEffectAutoFlowReports::Validate(Target, Issues, Error))
					{
						Error = TEXT("step_validation_failed: ") + Step.Id + TEXT(" ") + Error;
						return false;
					}
					Row->SetStringField(TEXT("intermediateValidation"), TEXT("Ready"));
					if (Issues.Num()) { Row->SetStringField(TEXT("warnings"), FString::Join(Issues, TEXT("\n"))); }
				}
				Readbacks.Add(MakeShared<FJsonValueObject>(Row));
			}
			Patch->SetArrayField(TEXT("stepResults"), Readbacks);
			return true;
		}
	};

	static bool CanPatch(UNiagaraSystem* System, FString& Error)
	{
		Error.Reset();
		if (!IsInGameThread() || !IsValid(System) || !System->IsAsset() || System->GetPackage()->IsDirty())
		{
			return Fail(Error, TEXT("conflict: select a clean saved Niagara System asset on the game thread."));
		}
		if (System->HasActiveCompilations() || System->HasOutstandingCompilationRequests(true))
		{
			return Fail(Error, TEXT("busy: wait for source CPU and GPU compilation to finish."));
		}
		return true;
	}
}

FString FVisualEffectAutoFlowPatch::GetBaseRevision(const UNiagaraSystem* System)
{
	if (!IsInGameThread() || !IsValid(System) || !System->IsAsset() || System->GetPackage()->IsDirty())
	{
		return FString();
	}
	FString File;
	if (!FPackageName::DoesPackageExist(System->GetPackage()->GetName(), &File))
	{
		return FString();
	}
	const FMD5Hash Revision = FMD5Hash::HashFile(*File);
	return Revision.IsValid() ? LexToString(Revision) : FString();
}

bool FVisualEffectAutoFlowPatch::Bind(UNiagaraSystem& Source, const FString& Json, FString& Bound, FString& Error, bool bAllowEmpty)
{
	using namespace UE::VisualEffectAutoFlow::Patch;
	FString Normalized, Changes;
	if (!CanPatch(&Source, Error)) { return false; }
	if (bAllowEmpty)
	{
		if (!VisualEffectAutoFlowPatchList::Edit(Json, TEXT("Validate"), {}, {}, Normalized, Changes, Error)) { return false; }
	}
	else if (!VisualEffectAutoFlowPatchList::ValidateForRun(Json, Normalized, Error)) { return false; }
	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Normalized), Root) || !Root
		|| !Root->GetStringField(TEXT("asset")).Equals(Source.GetPathName(), ESearchCase::CaseSensitive)
		|| !Root->GetStringField(TEXT("baseRevision")).Equals(GetBaseRevision(&Source), ESearchCase::CaseSensitive))
	{
		return Fail(Error, TEXT("conflict: source asset or revision changed. Refresh the targets."));
	}
	FString Dependencies, Expected;
	if (!VisualEffectAutoFlowPatchGuard::Capture(Source, Normalized, Dependencies, Error)) { return false; }
	if (Root->TryGetStringField(TEXT("dependencyRevision"), Expected) && Expected != Dependencies)
	{
		return Fail(Error, TEXT("conflict: a dependency changed. Create a new patch from the current baseline."));
	}
	Root->SetStringField(TEXT("dependencyRevision"), Dependencies);
	Bound.Reset();
	return FJsonSerializer::Serialize(Root.ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Bound));
}

bool FVisualEffectAutoFlowPatch::Verify(UNiagaraSystem& Candidate, const FString& PatchJson, FString& Error)
{
	using namespace UE::VisualEffectAutoFlow::Patch;
	TSharedPtr<FJsonObject> Patch;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(PatchJson), Patch) || !Patch) { return Fail(Error, TEXT("invalid_patch: malformed receipt.")); }
	FStack Stack;
	for (const auto& Item : Patch->GetArrayField(TEXT("operations")))
	{
		const auto& Op = Item->AsObject();
		const FString Kind = Op->GetStringField(TEXT("op"));
		bool bMatch = false;
		if (Kind == TEXT("AssignEffectType"))
		{
			bMatch = EffectPath(Candidate).Equals(Op->GetStringField(TEXT("value")), ESearchCase::CaseSensitive);
		}
		else if (Kind == TEXT("SetLocalScalar"))
		{
			if (!Stack.ViewModel && !Stack.Gather(Candidate, Patch->GetStringField(TEXT("asset")), Patch->GetStringField(TEXT("baseRevision")), Error)) { return false; }
			const FScalar* Scalar = Stack.Scalars.Find(Op->GetStringField(TEXT("targetId")));
			bMatch = Scalar && Scalar->Current == static_cast<float>(Op->GetNumberField(TEXT("value")));
		}
		else if (Kind == TEXT("OptimizeHlsl"))
		{
			bMatch = VisualEffectAutoFlowHlsl::VerifyLocalCopy(Candidate, *Op);
		}
		if (Op->HasField(TEXT("niagaraGraph")) && (bMatch || Kind == TEXT("OptimizeGraph")))
		{
			if (!VisualEffectAutoFlowGraph::Verify(Candidate, *Op, Error)) { return false; }
			bMatch = true;
		}
		if (!bMatch) { return Fail(Error, TEXT("readback_failed: final value or binding changed at ") + Op->GetStringField(TEXT("id"))); }
	}
	return true;
}

bool FVisualEffectAutoFlowPatch::Describe(UNiagaraSystem* System, FString& OutTargetsJson, FString& OutError)
{
	using namespace UE::VisualEffectAutoFlow::Patch;
	OutTargetsJson.Reset();
	OutError.Reset();
	if (!IsInGameThread() || !IsValid(System))
	{
		return Fail(OutError, TEXT("invalid_asset: expected a Niagara System on the game thread."));
	}
	if (System->HasActiveCompilations() || System->HasOutstandingCompilationRequests(true))
	{
		return Fail(OutError, TEXT("busy: wait for source CPU and GPU compilation to finish."));
	}

	const FString Revision = GetBaseRevision(System);
	TStrongObjectPtr<UNiagaraSystem> Copy(CopySystem(*System));
	if (!Copy.IsValid())
	{
		return Fail(OutError, TEXT("copy_failed: could not isolate the System."));
	}
	FStack Stack;
	if (!Stack.Gather(*Copy, System->GetPathName(), Revision, OutError))
	{
		return false;
	}

	const UVisualEffectAutoFlowSettings* Policy = GetDefault<UVisualEffectAutoFlowSettings>();
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("schema"), 1);
	Root->SetStringField(TEXT("asset"), System->GetPathName());
	Root->SetStringField(TEXT("baseRevision"), Revision);
	Root->SetStringField(TEXT("effectType"), EffectPath(*System));
	Root->SetNumberField(TEXT("minScalarRatio"), Policy->MinScalarRatio);
	TArray<TSharedPtr<FJsonValue>> Presets;
	for (const FString& Path : Policy->ApprovedEffectTypes)
	{
		if (!Path.IsEmpty() && Path != EffectPath(*System))
		{
			Presets.Add(MakeShared<FJsonValueString>(Path));
		}
	}
	Root->SetArrayField(TEXT("approvedEffectTypes"), Presets);

	TArray<TSharedPtr<FJsonValue>> Targets;
	TSharedRef<FJsonObject> Effect = MakeShared<FJsonObject>();
	Effect->SetStringField(TEXT("op"), TEXT("AssignEffectType"));
	Effect->SetStringField(TEXT("targetId"), TEXT("effectType"));
	Effect->SetBoolField(TEXT("allowed"), !Revision.IsEmpty() && !Presets.IsEmpty());
	TSharedRef<FJsonObject> Expected = MakeShared<FJsonObject>();
	Expected->SetStringField(TEXT("value"), EffectPath(*System));
	Effect->SetObjectField(TEXT("expect"), Expected);
	Targets.Add(MakeShared<FJsonValueObject>(Effect));
	for (const TPair<FString, FScalar>& Pair : Stack.Scalars)
	{
		Targets.Add(MakeShared<FJsonValueObject>(Pair.Value.Info));
	}
	Root->SetArrayField(TEXT("targets"), Targets);
	return FJsonSerializer::Serialize(Root, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&OutTargetsJson));
}

UNiagaraSystem* FVisualEffectAutoFlowPatch::DryRun(UNiagaraSystem* System, const FString& PatchJson, FString& OutResultJson, FString& OutError)
{
	using namespace UE::VisualEffectAutoFlow::Patch;
	OutResultJson.Reset();
	FString Bound;
	if (!System || !Bind(*System, PatchJson, Bound, OutError)) { return nullptr; }
	if (!UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(*System).bReady)
	{
		OutError = TEXT("baseline_not_ready: check CPU and GPU compilation.");
		return nullptr;
	}
	VisualEffectAutoFlowPatchGuard::FDirtyScope Scope;
	TStrongObjectPtr<UNiagaraSystem> Copy(CopySystem(*System));
	if (!Copy.IsValid())
	{
		OutError = TEXT("copy_failed: could not isolate the System.");
		return nullptr;
	}
	FPlan Plan;
	if (!Plan.Prepare(*System, *Copy, Bound, OutError))
	{
		return nullptr;
	}
	// SetLocalValue starts an internal transaction. Discard its undo record only.
	// Isolation and rollback come from dropping the candidate, not transaction cancellation.
	FScopedTransaction Scratch(NSLOCTEXT("VisualEffectAutoFlow", "PreviewPatch", "Preview Niagara patch"), Plan.Stack.ViewModel.IsValid() || Plan.Algorithm.IsValid());
	const bool bApplied = Plan.Apply(*Copy, OutError);
	Scratch.Cancel();
	if (!Scope.Check(*System, OutError) || !bApplied)
	{
		return nullptr;
	}
	Plan.Patch->SetStringField(TEXT("candidate"), Copy->GetPathName());
	Plan.Patch->SetNumberField(TEXT("appliedCount"), Plan.Steps.Num());
	Plan.Patch->SetBoolField(TEXT("saved"), false);
	if (!FJsonSerializer::Serialize(Plan.Patch.ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&OutResultJson)))
	{
		OutError = TEXT("result_error: could not serialize patch result.");
		return nullptr;
	}
	return Copy.Get();
}

bool FVisualEffectAutoFlowPatch::Replay(UNiagaraSystem* System, const FString& PatchJson, FString& OutError)
{
	using namespace UE::VisualEffectAutoFlow::Patch;
	FString Bound;
	if (!System || !Bind(*System, PatchJson, Bound, OutError)) { return false; }
	if (IsRunningCommandlet() || !GEditor || !GEditor->IsTransactionActive())
	{
		return Fail(OutError, TEXT("approval_required: replay is only available inside an interactive editor transaction."));
	}
	FPlan Plan;
	if (!Plan.Prepare(*System, *System, Bound, OutError))
	{
		return false;
	}
	if (Plan.Algorithm && !Plan.Algorithm->HasField(TEXT("niagaraGraph")) && Plan.Algorithm->GetStringField(TEXT("value")).Equals(
		Plan.Algorithm->GetObjectField(TEXT("expect"))->GetStringField(TEXT("hlsl")), ESearchCase::CaseSensitive))
	{
		return Fail(OutError, TEXT("This is an unchanged control. There is no patch to apply."));
	}
	System->Modify();
	return Plan.Apply(*System, OutError);
}
