#include "VisualEffectAutoFlowReports.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "JsonObjectConverter.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowSettings.h"
#include "VisualEffectAutoFlowStatic.h"
#include "VisualEffectAutoFlowToolset_Audit.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "NiagaraSystem.h"
#include "NiagaraValidationRules.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"

namespace VisualEffectAutoFlowReports
{
	FString ReportRoot()
	{
		const FString& Directory = GetDefault<UVisualEffectAutoFlowSettings>()->ReportDirectory;
		return FPaths::ConvertRelativePathToFull(FPaths::IsRelative(Directory) ? FPaths::ProjectSavedDir() / Directory : Directory);
	}

	bool WriteJson(const FString& Filename, const TSharedRef<FJsonObject>& Data)
	{
		FString Json;
		return FJsonSerializer::Serialize(Data, TJsonWriterFactory<>::Create(&Json))
			&& IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true)
			&& FFileHelper::SaveStringToFile(Json, *Filename, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	void FinishCompilation(UNiagaraSystem& System)
	{
		// The VM completion step may enqueue new GPU work after Niagara has gathered the pending shaders.
		System.WaitForCompilationComplete(false, false);
		System.WaitForCompilationComplete(true, false);
	}

	bool Validate(UNiagaraSystem& Candidate, TArray<FString>& Issues, FString& Error)
	{
		const auto State = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(Candidate);
		if (!State.bReady)
		{
			Error = TEXT("Compilation: ") + State.Readiness + TEXT(" ") + FString::Join(State.Diagnostics, TEXT(" "));
			return false;
		}
		if (NiagaraValidation::HasValidationRules(&Candidate))
		{
			FNiagaraSystemViewModelOptions Options;
			Options.bCanSimulate = false;
			Options.bCanAutoCompile = false;
			Options.bCanModifyEmittersFromTimeline = false;
			Options.bIsForDataProcessingOnly = true;
			Options.MessageLogGuid = Candidate.GetAssetGuid();
			TSharedRef<FNiagaraSystemViewModel> Model = MakeShared<FNiagaraSystemViewModel>();
			Model->Initialize(Candidate, Options);
			NiagaraValidation::ValidateAllRulesInSystem(Model, [&Issues, &Error](const FNiagaraValidationResult& Issue)
			{
				if (Issue.Severity == ENiagaraValidationSeverity::Info) { return; }
				const bool bBlocking = Issue.Severity == ENiagaraValidationSeverity::Error;
				Issues.Add(FString::Printf(TEXT("%s: %s — %s"), bBlocking ? TEXT("Error") : TEXT("Warning"),
					*Issue.SummaryText.ToString(), *Issue.Description.ToString()));
				if (bBlocking) { Error = TEXT("Niagara validation reported errors."); }
			});
		}

		if (Candidate.HasActiveCompilations() || Candidate.HasOutstandingCompilationRequests(true))
		{
			Error = TEXT("Validation queued another compilation. Retry from the saved baseline.");
		}
		return Error.IsEmpty();
	}

	bool Review(UNiagaraSystem& Source, UNiagaraSystem& Candidate, const FString& AppliedJson,
		const FString& ReviewId, const FString& Filename, FString& Summary, FString& Error)
	{
		TSharedPtr<FJsonObject> Patch;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(AppliedJson), Patch) || !Patch)
		{
			Error = TEXT("Invalid patch receipt.");
			return false;
		}
		const FVisualEffectAutoFlowCompileResult Compilation = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(Candidate);
		TArray<FString> Issues;
		if (Compilation.bReady && Validate(Candidate, Issues, Error))
		{
			FVisualEffectAutoFlowPatch::Verify(Candidate, AppliedJson, Error);
		}

		const auto Before = UVisualEffectAutoFlowToolset_Audit::RunAudit(Source, EVisualEffectAutoFlowSeverity::Info);
		const auto After = UVisualEffectAutoFlowToolset_Audit::RunAudit(Candidate, EVisualEffectAutoFlowSeverity::Info);
		if (!Compilation.bReady)
		{
			Error = TEXT("Candidate compilation is ") + Compilation.Readiness + TEXT(". ") + FString::Join(Compilation.Diagnostics, TEXT(" "));
		}
		else if (Candidate.HasOutstandingCompilationRequests(true) || Candidate.HasActiveCompilations())
		{
			Error = TEXT("Validation requested another compilation. Retry from a clean baseline.");
		}
		else if (Source.GetPackage()->IsDirty() || FVisualEffectAutoFlowPatch::GetBaseRevision(&Source) != Patch->GetStringField(TEXT("baseRevision")))
		{
			Error = TEXT("Source changed during preview. Refresh the baseline.");
		}

		Summary = FString::Printf(TEXT("Compile %s | High %d -> %d | Medium %d -> %d | Low %d -> %d"),
			*Compilation.Readiness, Before.NumHigh, After.NumHigh, Before.NumMedium, After.NumMedium, Before.NumLow, After.NumLow);
		if (!Issues.IsEmpty()) { Summary += TEXT("\n") + FString::Join(Issues, TEXT("\n")); }
		const auto Report = MakeShared<FJsonObject>();
		const auto& Operations = Patch->GetArrayField(TEXT("operations"));
		if (Operations.Num() == 1 && Operations[0]->AsObject()->GetStringField(TEXT("op")) == TEXT("OptimizeHlsl"))
		{
			const auto& Operation = Operations[0]->AsObject();
			const auto& Expected = Operation->GetObjectField(TEXT("expect"));
			const bool bControl = !Operation->HasField(TEXT("niagaraGraph")) && Operation->GetStringField(TEXT("value")).Equals(Expected->GetStringField(TEXT("hlsl")), ESearchCase::CaseSensitive);
			Summary += FString(bControl ? TEXT("\nRead-only control. Original material and module: ") : TEXT("\nSystem-local scratch copy of ")) + Expected->GetStringField(TEXT("modulePath"))
				+ TEXT("\n") + Operation->GetStringField(TEXT("reason"));
			Report->SetObjectField(TEXT("hlslAnalysis"), VisualEffectAutoFlowStatic::Compare(
				Operation->GetStringField(TEXT("value")), Expected->GetStringField(TEXT("hlsl"))));
			if (Operation->HasField(TEXT("mode")))
			{
				Summary += TEXT("\nOriginal materials retained. VFX Artist check: ") + Operation->GetStringField(TEXT("check"));
			}
			const FString Folder = FPaths::GetPath(Filename);
			if (!IFileManager::Get().MakeDirectory(*Folder, true)
				|| !FFileHelper::SaveStringToFile(Expected->GetStringField(TEXT("hlsl")), *(Folder / TEXT("before.hlsl")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
				|| !FFileHelper::SaveStringToFile(Operation->GetStringField(TEXT("value")), *(Folder / TEXT("candidate.hlsl")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				Error = TEXT("Could not write the HLSL comparison files.");
			}
		}
		if (Operations.Num() == 1 && Operations[0]->AsObject()->HasField(TEXT("niagaraGraph")))
		{
			const auto& Op = Operations[0]->AsObject();
			const auto& Graph = Op->GetArrayField(TEXT("niagaraGraph"));
			Report->SetArrayField(TEXT("niagaraGraph"), Graph);
			Summary += FString::Printf(TEXT("\n%d Niagara graph edits. Original materials retained."), Graph.Num());
			if (Op->GetStringField(TEXT("op")) == TEXT("OptimizeGraph"))
			{
				Summary += TEXT("\n") + Op->GetStringField(TEXT("reason")) + TEXT("\nArtist check: ") + Op->GetStringField(TEXT("check"));
			}
		}
		Report->SetStringField(TEXT("reviewId"), ReviewId);
		Report->SetStringField(TEXT("systemPath"), Source.GetPathName());
		Report->SetObjectField(TEXT("receipt"), Patch);
		Report->SetBoolField(TEXT("eligibleForReview"), Error.IsEmpty());
		Report->SetStringField(TEXT("error"), Error);
		Report->SetStringField(TEXT("summary"), Summary);
		Report->SetStringField(TEXT("runtimeEvidence"), TEXT("Not measured by dry run. Compare matched captures and visuals before applying."));
		Report->SetObjectField(TEXT("compilation"), FJsonObjectConverter::UStructToJsonObject(Compilation));
		Report->SetObjectField(TEXT("baselineAudit"), FJsonObjectConverter::UStructToJsonObject(Before));
		Report->SetObjectField(TEXT("candidateAudit"), FJsonObjectConverter::UStructToJsonObject(After));
		if (!WriteJson(Filename, Report))
		{
			Error = TEXT("Could not persist review report: ") + Filename;
		}
		return Error.IsEmpty();
	}
}
