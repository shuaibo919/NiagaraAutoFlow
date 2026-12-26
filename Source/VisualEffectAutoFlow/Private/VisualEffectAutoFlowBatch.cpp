#include "VisualEffectAutoFlowBatch.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "VisualEffectAutoFlowCascade.h"
#include "VisualEffectAutoFlowEvaluation.h"
#include "VisualEffectAutoFlowHlsl.h"
#include "VisualEffectAutoFlowGraph.h"
#include "VisualEffectAutoFlowHlslRules.h"
#include "VisualEffectAutoFlowMaterials.h"
#include "VisualEffectAutoFlowReplay.h"
#include "VisualEffectAutoFlowModule.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowPlan.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowReviewStore.h"
#include "VisualEffectAutoFlowShortlist.h"
#include "VisualEffectAutoFlowStatic.h"
#include "VisualEffectAutoFlowToolset_Patches.h"
#include "VisualEffectAutoFlowToolset_Snapshot.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/StrongObjectPtr.h"

namespace VisualEffectAutoFlowBatch
{
	using VisualEffectAutoFlowPlan::FProposal;
	using FRow = TSharedRef<FJsonObject>;

	static bool Fail(FString& Error, const FString& Why)
	{
		Error = Why;
		return false;
	}

	struct FRequest
	{
		FString Action, Directory, System, PlanFile;
		FString ReplayFile;
		TArray<FString> Modules, Materials, ReviewIds;
		int32 Frames = 300;
		bool bGraph = false;

		bool Parse(const FString& Params, bool bWorker, FString& Error)
		{
			TArray<FString> Tokens, Switches;
			FCommandLine::Parse(*Params, Tokens, Switches);
			auto Arg = [&Switches](const FString& Name)
			{
				const FString Key = Name + TEXT("=");
				for (const FString& Value : Switches)
				{
					if (Value.StartsWith(Key)) { return Value.Mid(Key.Len()).TrimQuotes(); }
				}
				return FString();
			};
			bGraph = Switches.Contains(TEXT("PreviewGraph"));
			Action = Arg(TEXT("FlowAction"));
			Directory = Arg(TEXT("FlowDir"));
			System = Arg(TEXT("System"));
			PlanFile = Arg(TEXT("PlanFile"));
			ReplayFile = Arg(TEXT("ReplayFile"));
			if (bWorker ? (Action != TEXT("Run") && Action != TEXT("Evaluate"))
				: (Action != TEXT("Prepare") && Action != TEXT("Generate")))
			{
				return Fail(Error, TEXT("Commandlet actions: Prepare, Generate. Render worker actions: Run, Evaluate."));
			}
			if (Directory.IsEmpty() || FPaths::IsRelative(Directory) || !FPackageName::IsValidObjectPath(System))
			{
				return Fail(Error, TEXT("Specify an absolute -FlowDir and a full -System object path."));
			}
			FPaths::NormalizeDirectoryName(Directory);
			if (!FPaths::CollapseRelativeDirectories(Directory) || FPaths::IsUnderDirectory(Directory, FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir())))
			{
				return Fail(Error, TEXT("Select a run directory outside Content."));
			}
			auto& Files = IFileManager::Get();
			if (!Files.MakeDirectory(*Directory, true)
				|| Files.FileExists(*(Directory / TEXT("manifest.json"))) || Files.FileExists(*(Directory / TEXT("summary.md")))
				|| (Action == TEXT("Prepare") && Files.FileExists(*(Directory / TEXT("context.json")))))
			{
				return Fail(Error, TEXT("Cannot create run directory or a previous result already exists."));
			}
			Arg(TEXT("PreviewModules")).ParseIntoArray(Modules, TEXT("+"), true);
			Arg(TEXT("PreviewMaterials")).ParseIntoArray(Materials, TEXT("+"), true);
			for (const FString& Material : Materials)
			{
				if (!FPackageName::IsValidObjectPath(Material) || Material.Len() >= NAME_SIZE)
				{
					return Fail(Error, TEXT("PreviewMaterials must contain full object paths."));
				}
			}
			for (const FString& Module : Modules)
			{
				if (!Module.StartsWith(TEXT("/Game/")) || !FPackageName::IsValidObjectPath(Module))
				{
					return Fail(Error, TEXT("PreviewModules must contain exact /Game module paths."));
				}
			}
			const FString Count = Arg(TEXT("Frames"));
			if (!Count.IsEmpty() && (!LexTryParseString(Frames, *Count) || FString::FromInt(Frames) != Count || Frames < 300 || Frames > 600))
			{
				return Fail(Error, TEXT("Use 300..600 measured frames."));
			}
			Arg(TEXT("ReviewIds")).ParseIntoArray(ReviewIds, TEXT("+"), true);
			if (Action == TEXT("Evaluate"))
			{
				TSet<FString> Seen;
				for (FString& ReviewId : ReviewIds)
				{
					FGuid Id;
					if (!FGuid::ParseExact(ReviewId, EGuidFormats::Digits, Id) || !Id.IsValid() || Seen.Contains(ReviewId.ToUpper()))
					{
						return Fail(Error, TEXT("Expected distinct 32-digit review IDs."));
					}
					ReviewId = Id.ToString(EGuidFormats::Digits);
					Seen.Add(ReviewId);
				}
				return (!ReviewIds.IsEmpty() && ReviewIds.Num() <= 8 && PlanFile.IsEmpty())
					|| Fail(Error, TEXT("Evaluate takes 1..8 review IDs and no plan."));
			}
			return (ReviewIds.IsEmpty() && (Action == TEXT("Prepare") ? PlanFile.IsEmpty() : !PlanFile.IsEmpty()))
				|| Fail(Error, TEXT("Supply -PlanFile only for Run or Generate and -ReviewIds only for Evaluate."));
		}
	};

	struct FRun
	{
		FRequest Request;
		TStrongObjectPtr<UNiagaraSystem> Source;
		TArray<FProposal> Proposals;
		TArray<TSharedPtr<FJsonValue>> Rows;
		FString Revision;

		bool Load(FString& Error)
		{
			auto& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
			Registry.SearchAllAssets(true);
			Source.Reset(LoadObject<UNiagaraSystem>(nullptr, *Request.System));
			if (!Source.IsValid() || !Source->GetPathName().Equals(Request.System, ESearchCase::CaseSensitive))
			{
				return Fail(Error, TEXT("Expected a saved Niagara System at ") + Request.System);
			}
			VisualEffectAutoFlowReports::FinishCompilation(*Source);
			Revision = FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get());
			return !Revision.IsEmpty() || Fail(Error, TEXT("Cannot use a dirty or unsaved System."));
		}

		bool Prepare(FString& Error)
		{
			FString Json;
			TSharedPtr<FJsonObject> Context;
			const VisualEffectAutoFlowHlsl::FPreviewScope Access(Request.System, Request.Modules, Request.Materials, Request.bGraph);
			if (!VisualEffectAutoFlowHlsl::Describe(Source.Get(), {}, Json, Error, true)
				|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Context) || !Context)
			{
				if (Error.IsEmpty()) { Error = TEXT("Cannot read optimization targets."); }
				return false;
			}
			const auto Analysis = VisualEffectAutoFlowStatic::Run(Source.Get(), Error);
			if (!Analysis) { return false; }
			Context->SetNumberField(TEXT("schemaVersion"), 1);
			Context->SetStringField(TEXT("system"), Request.System);
			Context->SetObjectField(TEXT("staticAnalysis"), Analysis);
			Context->SetObjectField(TEXT("niagaraGraph"), VisualEffectAutoFlowGraph::Describe(*Source, Request.bGraph));
			Context->SetObjectField(TEXT("materials"), VisualEffectAutoFlowMaterials::Describe(*Source, &Request.Materials));
			Context->SetObjectField(TEXT("snapshot"), UVisualEffectAutoFlowToolset_Snapshot::BuildSnapshot(*Source));
			Context->SetStringField(TEXT("scope"), TEXT("Every final candidate retains original materials. Material graphs and HLSL are transient experiments only, requiring a scene replay. Each proposal starts from this saved revision."));
			const FString Path = Request.Directory / TEXT("context.json");
			if (!VisualEffectAutoFlowReports::WriteJson(Path, Context.ToSharedRef())) { return Fail(Error, TEXT("Cannot write ") + Path); }
			UE_LOG(LogVisualEffectAutoFlow, Display, TEXT("Agent context: %s"), *Path);
			return true;
		}

		bool ReadPlan(FString& Error)
		{
			if (Request.Action == TEXT("Evaluate"))
			{
				for (const FString& Id : Request.ReviewIds)
				{
					FProposal& Proposal = Proposals.AddDefaulted_GetRef();
					Proposal.Id = Proposal.ReviewId = Id;
					FString Patch;
					TSharedPtr<FJsonObject> Bound;
					const TArray<TSharedPtr<FJsonValue>>* Steps = nullptr;
					if (VisualEffectAutoFlowReviewStore::Read(Id, Patch, Proposal.Error)
						&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Patch), Bound) && Bound
						&& Bound->TryGetArrayField(TEXT("operations"), Steps) && Steps->Num() == 1 && (*Steps)[0]->Type == EJson::Object)
					{
						const auto& Step = (*Steps)[0]->AsObject();
						Step->TryGetStringField(TEXT("reason"), Proposal.Reason);
						Step->TryGetStringField(TEXT("check"), Proposal.Check);
						Step->TryGetStringField(TEXT("targetId"), Proposal.TargetId);
						const TArray<TSharedPtr<FJsonValue>>* Actions = nullptr;
						if (Step->TryGetArrayField(TEXT("niagaraGraph"), Actions)) { Proposal.Graph = *Actions; }
						const TSharedPtr<FJsonObject>* Expect = nullptr;
						FString Previous, Current;
						if (Proposal.Graph.IsEmpty() && Step->TryGetObjectField(TEXT("expect"), Expect) && (*Expect)->TryGetStringField(TEXT("hlsl"), Previous)
							&& Step->TryGetStringField(TEXT("value"), Current) && Previous.Equals(Current, ESearchCase::CaseSensitive))
						{
							Proposal.Error = TEXT("A comparison-only control needs the original experiment plan.");
						}
					}
				}
				return true;
			}
			FString Json;
			const int64 Size = IFileManager::Get().FileSize(*Request.PlanFile);
			if (Size < 1 || Size > 8 * 1024 * 1024 || !FFileHelper::LoadFileToString(Json, *Request.PlanFile))
			{
				return Fail(Error, TEXT("Plan file unreadable, empty or over 8 MiB."));
			}
			if (!VisualEffectAutoFlowPlan::Parse(Json, Request.System, Revision, Proposals, Error)) { return false; }
			const auto PlanHash = FMD5Hash::HashFile(*Request.PlanFile);
			if (!PlanHash.IsValid()) { return Fail(Error, TEXT("Cannot fingerprint plan.")); }
			for (FProposal& Proposal : Proposals)
			{
				if (!Proposal.MaterialPath.IsEmpty() && Proposal.Error.IsEmpty())
				{
					if (Request.Action != TEXT("Run") || Request.ReplayFile.IsEmpty())
					{
						Proposal.Error = TEXT("Material experiments require Run with --replay. The source material is retained.");
					}
					Proposal.PlanMd5 = LexToString(PlanHash).ToLower();
				}
			}
			return true;
		}

		// Lineage records the optimization being refined. The baseline is always the clean source.
		bool CheckParent(FProposal& Proposal, FString& Changes)
		{
			if (Proposal.ParentReviewId.IsEmpty()) { return true; }
			FString Patch, Bound;
			if (!VisualEffectAutoFlowReviewStore::Read(Proposal.ParentReviewId, Patch, Proposal.Error)
				|| !FVisualEffectAutoFlowPatch::Bind(*Source, Patch, Bound, Proposal.Error)) { return false; }
			TSharedPtr<FJsonObject> Parent;
			if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Bound), Parent) || !Parent)
			{
				return Fail(Proposal.Error, TEXT("Cannot read the parent patch."));
			}
			const auto& Ops = Parent->GetArrayField(TEXT("operations"));
			if (Ops.Num() != 1 || Ops[0]->AsObject()->GetStringField(TEXT("op")) != (Proposal.IsGraphOnly() ? TEXT("OptimizeGraph") : TEXT("OptimizeHlsl"))
				|| Ops[0]->AsObject()->GetStringField(TEXT("targetId")) != Proposal.TargetId)
			{
				return Fail(Proposal.Error, TEXT("Parent must address the same target and revision."));
			}
			FString OldBody, NewBody;
			const TArray<TSharedPtr<FJsonValue>>* OldGraph = nullptr;
			Ops[0]->AsObject()->TryGetArrayField(TEXT("niagaraGraph"), OldGraph);
			if (!Proposal.IsGraphOnly() && (!VisualEffectAutoFlowHlslRules::TokenKey(Ops[0]->AsObject()->GetStringField(TEXT("value")), OldBody, Proposal.Error)
				|| !VisualEffectAutoFlowHlslRules::TokenKey(Proposal.Hlsl, NewBody, Proposal.Error))) { return false; }
			// Parent patches only contain Niagara. An experiment may keep its Niagara input fixed.
			if (Proposal.MaterialPath.IsEmpty() && OldBody.Equals(NewBody, ESearchCase::CaseSensitive)
				&& (OldGraph ? VisualEffectAutoFlowGraph::Key(*OldGraph) == VisualEffectAutoFlowGraph::Key(Proposal.Graph) : Proposal.Graph.IsEmpty()))
			{
				return Fail(Proposal.Error, TEXT("Child has the same algorithm and graph as its parent. Evaluate the existing review instead."));
			}
			auto Edit = MakeShared<FJsonObject>();
			Edit->SetStringField(TEXT("action"), TEXT("RefineAlgorithm"));
			Edit->SetStringField(TEXT("proposalId"), Proposal.Id);
			Edit->SetStringField(TEXT("targetId"), Proposal.TargetId);
			return FJsonSerializer::Serialize(Edit, TJsonWriterFactory<>::Create(&Changes));
		}

		void Generate()
		{
			for (FProposal& Proposal : Proposals)
			{
				const auto Row = MakeShared<FJsonObject>();
				Rows.Add(MakeShared<FJsonValueObject>(Row));
				Row->SetStringField(TEXT("id"), Proposal.Id);
				Row->SetStringField(TEXT("targetId"), Proposal.TargetId);
				if (!Proposal.ParentReviewId.IsEmpty()) { Row->SetStringField(TEXT("parentReviewId"), Proposal.ParentReviewId); }
				Row->SetStringField(TEXT("reason"), Proposal.Reason);
				Row->SetStringField(TEXT("check"), Proposal.Check);
				if (!Proposal.Graph.IsEmpty()) { Row->SetArrayField(TEXT("niagaraGraph"), Proposal.Graph); }
				if (Proposal.Error.IsEmpty() && Request.Action != TEXT("Evaluate"))
				{
					// Never chain one proposal to another. Re-resolve the call site and use a fresh copy every time.
					const VisualEffectAutoFlowHlsl::FPreviewScope Access(Request.System, Request.Modules, Request.Materials, Request.bGraph);
					FString Patch, Changes;
					if (FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get()) != Revision)
					{
						Proposal.Error = TEXT("System changed since plan validation.");
					}
					else if (!CheckParent(Proposal, Changes) || !VisualEffectAutoFlowHlsl::MakeProposal(*Source, Proposal, Patch)
						|| !VisualEffectAutoFlowReviewStore::Run(*Source, Patch, Proposal.ReviewId, Proposal.Error, Proposal.ParentReviewId, Changes))
					{
						if (Proposal.Error.IsEmpty()) { Proposal.Error = TEXT("The isolated proposal was rejected."); }
					}
				}
				Row->SetStringField(TEXT("error"), Proposal.Error);
				Row->SetBoolField(TEXT("ok"), Proposal.Error.IsEmpty() && Request.Action == TEXT("Generate"));
				if (!Proposal.Error.IsEmpty())
				{
					UE_LOG(LogVisualEffectAutoFlow, Warning, TEXT("%s: %s"), *Proposal.Id, *Proposal.Error);
					continue;
				}
				const FString Folder = VisualEffectAutoFlowReviewStore::Directory(Proposal.ReviewId);
				Row->SetStringField(TEXT("reviewId"), Proposal.ReviewId);
				Row->SetStringField(TEXT("candidateFile"), Folder / TEXT("Candidate.uasset"));
				Row->SetStringField(TEXT("patchFile"), Folder / TEXT("patch.json"));
				Row->SetBoolField(TEXT("comparisonOnly"), Proposal.bControl);
				Row->SetStringField(TEXT("reviewFile"), Folder / TEXT("review.json"));
				UE_LOG(LogVisualEffectAutoFlow, Display, TEXT("%s: review %s"), *Proposal.Id, *Proposal.ReviewId);
			}
		}

		int32 Publish(const FString& Error)
		{
			const auto Manifest = MakeShared<FJsonObject>();
			Manifest->SetNumberField(TEXT("schemaVersion"), 1);
			Manifest->SetStringField(TEXT("system"), Request.System);
			Manifest->SetStringField(TEXT("baseRevision"), Revision);
			Manifest->SetStringField(TEXT("action"), Request.Action);
			Manifest->SetStringField(TEXT("createdUtc"), FDateTime::UtcNow().ToIso8601());
			Manifest->SetNumberField(TEXT("frames"), Request.Action == TEXT("Generate") ? 0 : Request.Frames);
			Manifest->SetStringField(TEXT("approval"), TEXT("VFXArtistRequired"));
			Manifest->SetStringField(TEXT("error"), Error);
			int32 Success = 0;
			for (const auto& Row : Rows) { Success += Row->AsObject()->GetBoolField(TEXT("ok")) ? 1 : 0; }
			const bool bComplete = Error.IsEmpty() && Success == Rows.Num() && Success > 0;
			Manifest->SetBoolField(TEXT("ok"), bComplete);
			Manifest->SetNumberField(TEXT("succeeded"), Success);
			Manifest->SetArrayField(TEXT("candidates"), Rows);
			const FString File = Request.Directory / TEXT("manifest.json");
			const FString Summary = Request.Directory / TEXT("summary.md");
			if (VisualEffectAutoFlowShortlist::Write(*Manifest, Summary)) { Manifest->SetStringField(TEXT("summaryFile"), Summary); }
			else
			{
				Manifest->SetStringField(TEXT("error"), Error + TEXT(" Unable to write artist summary."));
				Manifest->SetBoolField(TEXT("ok"), false);
			}
			if (!VisualEffectAutoFlowReports::WriteJson(File, Manifest)) { return 3; }
			UE_LOG(LogVisualEffectAutoFlow, Display, TEXT("Completed %d of %d. Manifest: %s"), Success, Rows.Num(), *File);
			return Manifest->GetBoolField(TEXT("ok")) ? 0 : 1;
		}
	};

	int32 Commandlet(const FString& Params)
	{
		FRun Run;
		FString Error;
		if (!Run.Request.Parse(Params, false, Error) || !Run.Load(Error))
		{
			UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("%s"), *Error);
			return 2;
		}
		if (Run.Request.Action == TEXT("Prepare"))
		{
			if (Run.Prepare(Error)) { return 0; }
			UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("%s"), *Error);
			return 1;
		}
		if (Run.ReadPlan(Error)) { Run.Generate(); }
		return Run.Publish(Error);
	}

	// Pairing requires real GT/RT begin/end-frame delegates and GPU query readback.
	// Use the engine's regular offscreen loop, never a blocking busy loop in Main().
	struct FRenderWorker : FRun
	{
		int32 Index = 0;
		double Deadline = 0;
		TStrongObjectPtr<UVisualEffectAutoFlowAsyncPerformance> Pending;
		TSharedPtr<VisualEffectAutoFlowReplay::FConfig> Replay;
		bool bStarted = false;

		static bool Exit(int32 Code)
		{
			FPlatformMisc::RequestExitWithStatus(false, static_cast<uint8>(Code));
			return false;
		}

		void FinishPair(FJsonObject& Row)
		{
			FString Error = Pending->Error;
			TSharedPtr<FJsonObject> Evaluation;
			if (!Pending->bIsComplete)
			{
				UVisualEffectAutoFlowToolset_Patches::StopComparison();
				Error = TEXT("Timed out waiting for A/B.");
			}
			if (Error.IsEmpty())
			{
				if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Pending->Value), Evaluation) || !Evaluation
					|| Evaluation->GetStringField(TEXT("reviewId")) != Proposals[Index].ReviewId
					|| Evaluation->GetStringField(TEXT("baseRevision")) != Revision
					|| !Evaluation->HasTypedField<EJson::Object>(TEXT("screening")))
				{
					Error = TEXT("Missing or mismatched paired evaluation.");
				}
				else
				{
					for (const TCHAR* Field : {TEXT("pairId"), TEXT("mode"), TEXT("fullCoverage"), TEXT("screening"),
						TEXT("comparisonFile"), TEXT("summaryFile"), TEXT("deterministic"), TEXT("stageP95DeltaMs"),
						TEXT("stageComparable"), TEXT("visualSource"), TEXT("dependencyRevision")})
					{
						if (const auto* Value = Evaluation->Values.Find(Field)) { Row.SetField(Field, *Value); }
					}
					if (!Proposals[Index].MaterialPath.IsEmpty())
					{
						const TSharedPtr<FJsonObject>* Probe = nullptr;
						bool bClean = false;
						if (!Evaluation->TryGetObjectField(TEXT("materialExperiment"), Probe)
							|| !(*Probe)->TryGetBoolField(TEXT("rolledBack"), bClean) || !bClean)
						{
							Error = TEXT("Original material could not be verified. Do not promote this candidate.");
						}
						else
						{
							auto Meta = MakeShared<FJsonObject>();
							for (const auto& Field : (*Probe)->Values)
							{
								if (Field.Key != TEXT("replay")) { Meta->SetField(Field.Key, Field.Value); }
							}
							Row.SetObjectField(TEXT("materialExperiment"), Meta);
						}
					}
					if (!Evaluation->GetBoolField(TEXT("fullCoverage")))
					{
						Error = TEXT("Incomplete paired coverage. Inspect this candidate's report before retrying.");
					}
					if (Replay)
					{
						const TSharedPtr<FJsonObject>* Evidence;
						bool bComplete = false;
						if (!Evaluation->TryGetObjectField(TEXT("replay"), Evidence)
							|| !(*Evidence)->TryGetBoolField(TEXT("complete"), bComplete) || !bComplete)
						{
							Error = TEXT("Incomplete scene replay. Check comparison.json.");
						}
					}
				}
			}
			Row.SetStringField(TEXT("error"), Error);
			Row.SetBoolField(TEXT("ok"), Error.IsEmpty());
			UE_LOG(LogVisualEffectAutoFlow, Display, TEXT("A/B %d/%d %s: %s"), Index + 1, Proposals.Num(),
				*Proposals[Index].Id, Error.IsEmpty() ? TEXT("complete") : *Error);
			Pending.Reset();
			++Index;
		}

		bool Advance()
		{
			if (!bStarted)
			{
				bStarted = true;
				FString Error;
				if (!Request.Parse(FCommandLine::Get(), true, Error))
				{
					UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("%s"), *Error);
					return Exit(2);
				}
				if (!Load(Error) || !ReadPlan(Error)) { return Exit(Publish(Error)); }
				if (!Request.ReplayFile.IsEmpty())
				{
					Replay = MakeShared<VisualEffectAutoFlowReplay::FConfig>();
					if (!Replay->Load(Request.ReplayFile, Error)) { return Exit(Publish(Error)); }
				}
				Generate();
				return true;
			}
			if (Pending.IsValid())
			{
				if (!Pending->bIsComplete && FPlatformTime::Seconds() < Deadline) { return true; }
				FinishPair(*Rows[Index]->AsObject());
				return true;
			}
			while (Index < Proposals.Num() && !Proposals[Index].Error.IsEmpty()) { ++Index; }
			if (Index == Proposals.Num()) { return Exit(Publish({})); }
			const FProposal& Proposal = Proposals[Index];
			UE_LOG(LogVisualEffectAutoFlow, Display, TEXT("Starting A/B for %s"), *Proposal.Id);
			Pending.Reset(VisualEffectAutoFlowEvaluation::Start(Source.Get(), Proposal.ReviewId, Request.Frames, false, false, Replay,
				Proposal.MaterialPath.IsEmpty() ? nullptr : &Proposal));
			Deadline = FPlatformTime::Seconds() + 300.0;
			return true;
		}
	};

	static FDelegateHandle InitHandle;
	static FTSTicker::FDelegateHandle TickHandle;
	static TUniquePtr<FRenderWorker> Worker;

	static void Begin()
	{
		Worker = MakeUnique<FRenderWorker>();
		TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
		{
			FString Backend;
			if (FParse::Value(FCommandLine::Get(), TEXT("Backend="), Backend)
				&& Backend.Equals(TEXT("Cascade"), ESearchCase::IgnoreCase))
			{
				Worker.Reset();
				return FRenderWorker::Exit(VisualEffectAutoFlowCascade::Commandlet(FCommandLine::Get()));
			}
			if (!Worker) { return false; }
			if (Worker->Advance()) { return true; }
			Worker.Reset();
			return false;
		}));
	}

	void RegisterWorker()
	{
		if (!IsRunningCommandlet() && FApp::IsUnattended() && FParse::Param(FCommandLine::Get(), TEXT("AutoFlowBatch")))
		{
			InitHandle = FCoreDelegates::OnFEngineLoopInitComplete.AddStatic(&Begin);
		}
	}

	void UnregisterWorker()
	{
		if (InitHandle.IsValid()) { FCoreDelegates::OnFEngineLoopInitComplete.Remove(InitHandle); InitHandle.Reset(); }
		if (TickHandle.IsValid()) { FTSTicker::GetCoreTicker().RemoveTicker(TickHandle); TickHandle.Reset(); }
		Worker.Reset();
	}
}
