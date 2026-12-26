#include "VisualEffectAutoFlowStatic.h"

#include "Dom/JsonObject.h"
#include "JsonObjectConverter.h"
#include "Misc/Paths.h"
#include "VisualEffectAutoFlowHlslAnalysis.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowToolset_Audit.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeCustomHlsl.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "UObject/UnrealType.h"

namespace VisualEffectAutoFlowStatic
{
	FString Body(const UNiagaraNodeCustomHlsl& Node)
	{
		// MinimalAPI: the Custom HLSL getter is private to NiagaraEditor.
		const auto* Field = FindFProperty<FStrProperty>(UNiagaraNodeCustomHlsl::StaticClass(), TEXT("CustomHlsl"));
		return Field ? Field->GetPropertyValue_InContainer(&Node) : FString();
	}

	TSharedRef<FJsonObject> Compare(const FString& Hlsl, const FString& Baseline)
	{
		const auto After = VisualEffectAutoFlowHlslAnalysis::Analyze(Hlsl);
		if (Baseline.IsEmpty()) { return After; }
		const auto Before = VisualEffectAutoFlowHlslAnalysis::Analyze(Baseline);
		const auto Result = MakeShared<FJsonObject>();
		Result->SetObjectField(TEXT("baseline"), Before);
		Result->SetObjectField(TEXT("candidate"), After);
		const auto Delta = MakeShared<FJsonObject>();
		for (const TCHAR* Key : {TEXT("staticCounts"), TEXT("expandedCounts")})
		{
			const TSharedPtr<FJsonObject>* Old = nullptr;
			const TSharedPtr<FJsonObject>* Next = nullptr;
			if (!Before->TryGetObjectField(Key, Old) || !After->TryGetObjectField(Key, Next)) { continue; }
			const auto Counts = MakeShared<FJsonObject>();
			for (const auto& Entry : (*Old)->Values)
			{
				if (Entry.Value->Type == EJson::Number && (*Next)->HasTypedField<EJson::Number>(Entry.Key))
				{
					Counts->SetNumberField(Entry.Key, (*Next)->GetNumberField(Entry.Key) - Entry.Value->AsNumber());
				}
				else { Counts->SetField(Entry.Key, MakeShared<FJsonValueNull>()); }
			}
			Delta->SetObjectField(Key, Counts);
		}
		Result->SetObjectField(TEXT("candidateMinusBaseline"), Delta);
		return Result;
	}

	TSharedPtr<FJsonObject> Run(UNiagaraSystem* System, FString& Error, bool bIncludeCustomSource)
	{
		if (!IsInGameThread() || !IsValid(System))
		{
			Error = TEXT("Select a valid Niagara System on the game thread.");
			return {};
		}
		const auto Report = MakeShared<FJsonObject>();
		const auto State = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(*System);
		Report->SetStringField(TEXT("systemPath"), System->GetPathName());
		Report->SetStringField(TEXT("readiness"), State.Readiness);
		Report->SetStringField(TEXT("scope"), TEXT("Graph inventory and cached translations overlap. Counts are per source, not summed or weighted by execution frequency. Disabled and unused graph nodes may be present."));
		const auto Audit = UVisualEffectAutoFlowToolset_Audit::RunAudit(*System, EVisualEffectAutoFlowSeverity::Info);
		Report->SetObjectField(TEXT("audit"), FJsonObjectConverter::UStructToJsonObject(Audit));

		TArray<TSharedPtr<FJsonValue>> Rows;
		TArray<const UNiagaraGraph*> Pending;
		TSet<const UNiagaraGraph*> Seen;
		bool bTruncated = false;
		auto Queue = [&](const UNiagaraScriptSource* Source)
		{
			if (!Source || !Source->NodeGraph || Seen.Contains(Source->NodeGraph.Get())) { return; }
			if (Seen.Num() >= 2048) { bTruncated = true; return; }
			Seen.Add(Source->NodeGraph.Get());
			Pending.Add(Source->NodeGraph.Get());
		};
		TArray<FVisualEffectAutoFlowScriptSlot> Slots;
		UVisualEffectAutoFlowToolset::GatherScriptSlots(*System, Slots);
		const bool bCompiling = System->HasActiveCompilations() || System->HasOutstandingCompilationRequests(true);
		for (const auto& Slot : Slots)
		{
			const auto& Data = Slot.Script->GetVMExecutableData();
			const bool bGpu = Slot.Script->IsGPUScript();
			Queue(Cast<UNiagaraScriptSource>(Slot.Script->GetLatestSource()));
			const FString& Code = bGpu ? Data.LastHlslTranslationGPU : Data.LastHlslTranslation;
			const auto Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("kind"), bGpu ? TEXT("TranslatedGpu") : TEXT("TranslatedVM"));
			Row->SetStringField(TEXT("name"), FString::Printf(TEXT("%s / %s [%d]"), Slot.EmitterName.IsEmpty() ? TEXT("System") : *Slot.EmitterName, *Slot.ScriptUsage, Slot.UsageIndex));
			Row->SetStringField(TEXT("emitterName"), Slot.EmitterName);
			Row->SetStringField(TEXT("scriptUsage"), Slot.ScriptUsage);
			Row->SetNumberField(TEXT("usageIndex"), Slot.UsageIndex);
			if (bCompiling || Code.IsEmpty())
			{
				Row->SetStringField(TEXT("note"), bCompiling ? TEXT("Compilation pending. Previous translation excluded.") : TEXT("No cached translation. Use RecompileSystem for a fresh source if needed."));
			}
			else { Row->SetObjectField(TEXT("analysis"), VisualEffectAutoFlowHlslAnalysis::Analyze(Code)); }
			Rows.Add(MakeShared<FJsonValueObject>(Row));
		}

		// Follow the script version selected by each function call. Shared graphs are counted once.
		for (int32 Index = 0; Index < Pending.Num(); ++Index)
		{
			const auto* Graph = Pending[Index];
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (const auto* Custom = Cast<UNiagaraNodeCustomHlsl>(Node))
				{
					const auto* Script = Graph->GetTypedOuter<UNiagaraScript>();
					const auto Row = MakeShared<FJsonObject>();
					Row->SetStringField(TEXT("kind"), TEXT("CustomHlsl"));
					Row->SetStringField(TEXT("modulePath"), Script ? Script->GetPathName() : Graph->GetPathName());
					Row->SetStringField(TEXT("name"), (Script ? Script->GetName() : Graph->GetName()) + TEXT(" / ") + Custom->GetName());
					Row->SetStringField(TEXT("nodeGuid"), Custom->NodeGuid.ToString(EGuidFormats::DigitsWithHyphens));
					Row->SetBoolField(TEXT("nodeEnabled"), Custom->IsNodeEnabled());
					const FString Code = Body(*Custom);
					if (bIncludeCustomSource) { Row->SetStringField(TEXT("hlsl"), Code); }
					Row->SetObjectField(TEXT("analysis"), VisualEffectAutoFlowHlslAnalysis::Analyze(Code));
					Rows.Add(MakeShared<FJsonValueObject>(Row));
				}
				else if (const auto* Call = Cast<UNiagaraNodeFunctionCall>(Node); Call && Call->FunctionScript)
				{
					Queue(Call->GetFunctionScriptSource());
				}
			}
		}
		Report->SetBoolField(TEXT("graphTraversalTruncated"), bTruncated);
		Report->SetArrayField(TEXT("sources"), MoveTemp(Rows));
		const FString File = VisualEffectAutoFlowReports::ReportRoot() / TEXT("StaticAnalysis") / (FGuid::NewGuid().ToString() + TEXT(".json"));
		Report->SetStringField(TEXT("reportFile"), File);
		if (!VisualEffectAutoFlowReports::WriteJson(File, Report))
		{
			Error = TEXT("Could not write static analysis to ") + File;
			return {};
		}
		return Report;
	}
}
