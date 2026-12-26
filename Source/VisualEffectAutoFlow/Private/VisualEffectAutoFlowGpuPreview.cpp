#include "VisualEffectAutoFlowToolset_Patches.h"

#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "Editor.h"
#include "DynamicRHI.h"
#include "Misc/MessageDialog.h"
#include "Materials/MaterialInterface.h"
#include "VisualEffectAutoFlowEvaluation.h"
#include "VisualEffectAutoFlowHlsl.h"
#include "VisualEffectAutoFlowOptimizeInputs.h"
#include "VisualEffectAutoFlowReplay.h"
#include "VisualEffectAutoFlowPlan.h"
#include "HAL/FileManager.h"
#include "VisualEffectAutoFlowReviewStore.h"
#include "VisualEffectAutoFlowScreening.h"
#include "VisualEffectAutoFlowVisual.h"
#include "NiagaraDataInterfaceGrid2DCollection.h"
#include "NiagaraDataInterfaceGrid3DCollection.h"
#include "NiagaraDataInterfaceRenderTarget2D.h"
#include "NiagaraDataInterfaceUtilities.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraGpuComputeDispatchInterface.h"
#include "NiagaraPlatformSet.h"
#include "NiagaraSystem.h"
#include "NiagaraUserRedirectionParameterStore.h"
#include "PreviewScene.h"
#include "RHI.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

namespace VisualEffectAutoFlowGpuPreview
{
	// Only use preview worlds for self-contained systems. Scene inputs and external
	// writes cannot be faithfully reproduced by a standalone simulation.
	static bool Inspect(UNiagaraSystem& System, bool& bGpu, bool& bFluid, bool& bSeeded, FString& Error)
	{
		const auto State = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(System);
		if (!State.bReady) { Error = TEXT("Wait for CPU and GPU compilation before measuring."); return false; }
		bGpu = State.NumCheckedGpuScripts > 0;
		bSeeded = System.NeedsDeterminism();
		bool bMeshInput = false;
		for (const auto& Handle : System.GetEmitterHandles())
		{
			if (!Handle.GetIsEnabled()) { continue; }
			const auto* Data = Handle.GetEmitterData();
			if (!Data) { Error = TEXT("Stateless emitters require a scene capture."); return false; }
			bSeeded &= Data->bDeterminism;
			for (const auto* Stage : Data->GetSimulationStages())
			{
				if (!Stage || !Stage->bEnabled) { continue; }
				if (Stage->SimulationStageName == TEXT("MeshVertexInput")) { bMeshInput = true; }
				if (Stage->SimulationStageName == TEXT("SkeletalVertexInput") || Stage->SimulationStageName == TEXT("StencilInput"))
				{
					Error = TEXT("Animated mesh and stencil inputs require matched scene captures."); return false;
				}
			}
		}
		const FNiagaraVariable TextureParam(FNiagaraTypeDefinition(UTextureRenderTarget2D::StaticClass()), TEXT("User.OutputTexture"));
		bFluid = bGpu && bMeshInput && System.GetExposedParameters().IndexOf(TextureParam) != INDEX_NONE;
		FNiagaraDataInterfaceUtilities::ForEachDataInterface(&System, [&](const FNiagaraDataInterfaceUtilities::FDataInterfaceUsageContext& Use)
		{
			if (!Use.DataInterface) { return true; }
			const FString Class = Use.DataInterface->GetClass()->GetName();
			// Collection buffers are per instance, but an explicit export can copy both worlds into one RT.
			FName GridOutput;
			if (const auto* Grid2D = Cast<UNiagaraDataInterfaceGrid2DCollection>(Use.DataInterface))
			{
				GridOutput = Grid2D->RenderTargetUserParameter.Parameter.GetName();
			}
			else if (const auto* Grid3D = Cast<UNiagaraDataInterfaceGrid3DCollection>(Use.DataInterface))
			{
				GridOutput = Grid3D->RenderTargetUserParameter.Parameter.GetName();
			}
			if (!GridOutput.IsNone() && !(bFluid && Class == TEXT("NiagaraDataInterfaceGrid2DCollection") && GridOutput == TEXT("User.OutputTexture")))
			{
				Error = TEXT("Cannot isolate grid output ") + GridOutput.ToString(); return false;
			}
			if (bFluid)
			{
				if (const auto* Output = Cast<UNiagaraDataInterfaceRenderTarget2D>(Use.DataInterface))
				{
					const FName Param = Output->RenderTargetUserParameter.Parameter.GetName();
					if (Param.IsNone() || Param == TEXT("User.OutputTexture")) { return true; }
					Error = TEXT("Cannot isolate output ") + Param.ToString(); return false;
				}
				// The MeshVertexInput template also declares unused camera and GBuffer parameters.
				if (Class == TEXT("NiagaraDataInterfaceGrid2DCollection") || Class == TEXT("NiagaraDataInterfaceStaticMesh")
					|| Class == TEXT("NiagaraDataInterfaceCamera") || Class == TEXT("NiagaraDataInterfaceGBuffer")) { return true; }
			}
			// A particle preview has no gameplay depth, external writers or moving scene providers.
			// The read-only texture and curve DIs below can be shared by both preview worlds.
			if (bGpu && !bFluid)
			{
				if (Use.DataInterface->RequiresDepthBuffer() || Use.DataInterface->RequiresGlobalDistanceField()
					|| Use.DataInterface->RequiresEarlyViewData())
				{
					Error = TEXT("Scene-dependent GPU input requires a matched scene: ") + Class; return false;
				}
				if (Class == TEXT("NiagaraDataInterfaceTexture3D") || Class == TEXT("NiagaraDataInterfaceTexture2DArray")
					|| Class == TEXT("NiagaraDataInterfaceCubeTexture") || Class == TEXT("NiagaraDataInterfaceVectorField")
					|| Class == TEXT("NiagaraDataInterfaceStaticMesh") || Class == TEXT("NiagaraDataInterfaceGrid2DCollection")
					|| Class == TEXT("NiagaraDataInterfaceGrid3DCollection")) { return true; }
			}
			if (Class == TEXT("NiagaraDataInterfaceCurve") || Class == TEXT("NiagaraDataInterfaceColorCurve")
				|| Class == TEXT("NiagaraDataInterfaceVectorCurve") || Class == TEXT("NiagaraDataInterfaceVector2DCurve")
				|| Class == TEXT("NiagaraDataInterfaceVector4Curve") || Class == TEXT("NiagaraDataInterfaceTexture")
				|| Class == TEXT("NiagaraDataInterfaceParticleRead") || Class == TEXT("NiagaraDataInterfaceSimpleCounter")) { return true; }
			Error = TEXT("Use a matched scene for this data interface: ") + Class;
			return false;
		});
		return Error.IsEmpty();
	}

	struct FVariant
	{
		TStrongObjectPtr<UVisualEffectAutoFlowAsyncPerformance> Capture;
		TStrongObjectPtr<UTextureRenderTarget2D> Texture;
		TStrongObjectPtr<UNiagaraComponent> Component;
		TArray<TStrongObjectPtr<UNiagaraComponent>> ExtraInstances;
		TUniquePtr<FPreviewScene> Scene;
		FNiagaraGpuComputeDispatchInterface* Dispatch = nullptr;

		bool StartWorld(UNiagaraSystem* Asset, bool bGpu, bool bFluid, const VisualEffectAutoFlowReplay::FConfig* Grid, FString& Issue)
		{
			for (TObjectIterator<UNiagaraComponent> It; It; ++It)
			{
				if (It->GetAsset() == Asset && It->IsActive()) { Issue = TEXT("Close other active previews of this System before comparing."); return false; }
			}
			Scene = MakeUnique<FPreviewScene>(FPreviewScene::ConstructionValues().SetTransactional(false).AllowAudioPlayback(false));
			Component.Reset(NewObject<UNiagaraComponent>(GetTransientPackage(), NAME_None, RF_Transient));
			Component->SetAutoActivate(false);
			Component->SetForceSolo(true);
			Component->SetAllowScalability(false);
			Component->SetAsset(Asset);
			Component->SetRandomSeedOffset(0);
			Scene->AddComponent(Component.Get(), Grid ? FTransform(Grid->Position(0)) : FTransform::Identity);
			if (bFluid)
			{
				const FNiagaraVariable Output(FNiagaraTypeDefinition(UTextureRenderTarget2D::StaticClass()), TEXT("User.OutputTexture"));
				const auto& Params = Asset->GetExposedParameters();
				auto* Original = Params.IndexOf(Output) != INDEX_NONE ? Cast<UTextureRenderTarget2D>(Params.GetUObject(Output).Get()) : nullptr;
				if (!Original || Original->SizeX < 1 || Original->SizeY < 1 || Original->SizeX > 1024 || Original->SizeY > 1024)
				{
					Issue = TEXT("Expected a small User.OutputTexture TextureRenderTarget2D."); return false;
				}
				Texture.Reset(NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient));
				Texture->bCanCreateUAV = true;
				Texture->ClearColor = FLinearColor::Transparent;
				Texture->InitCustomFormat(Original->SizeX, Original->SizeY, Original->GetFormat(), true);
				Texture->UpdateResourceImmediate(true);
				auto& Overrides = Component->GetOverrideParameters();
				if (Overrides.IndexOf(Output) == INDEX_NONE) { Overrides.AddParameter(Output); }
				Overrides.SetUObject(Texture.Get(), Output);
				if (Overrides.GetUObject(Output).Get() != Texture.Get()) { Issue = TEXT("Cannot isolate output texture."); return false; }
			}
			if (bGpu)
			{
				Dispatch = FNiagaraGpuComputeDispatchInterface::Get(Scene->GetWorld());
				if (!Dispatch) { Issue = TEXT("Preview world has no GPU compute dispatch interface."); return false; }
			}
			Component->Activate(true);
			// The isolated keyframes show only instance zero. The dispatch window includes the whole grid.
			for (int32 I = 1; Grid && I < Grid->Instances; ++I)
			{
				auto* Extra = NewObject<UNiagaraComponent>(GetTransientPackage(), NAME_None, RF_Transient);
				ExtraInstances.Emplace(Extra);
				Extra->SetAutoActivate(false);
				Extra->SetForceSolo(true);
				Extra->SetAllowScalability(false);
				Extra->SetAsset(Asset);
				Extra->SetRandomSeedOffset(I);
				Scene->AddComponent(Extra, FTransform(Grid->Position(I)));
				Extra->Activate(true);
				if (!Extra->IsActive()) { Issue = TEXT("Could not activate the requested GPU grid."); return false; }
			}
			if (!bFluid)
			{
				// A first draw can otherwise use the default fallback until the material's
				// on-demand shader jobs finish. Only wait for this component's materials.
				TArray<UMaterialInterface*> Materials;
				Component->GetUsedMaterials(Materials);
				for (UMaterialInterface* Material : Materials)
				{
					if (Material) { Material->EnsureIsComplete(); }
				}
			}
			return true;
		}

		void Simulate()
		{
			UWorld* World = Scene->GetWorld();
			World->Tick(LEVELTICK_All, 1.0f / 60.0f);
			World->SendAllEndOfFrameUpdates();
			if (Dispatch) { Dispatch->FlushPendingTicks_GameThread(); }
		}

		bool MeasureOutput(FJsonObject& Row, FString& Issue)
		{
			// Read one small field after the timing window. No readback is performed during sampling.
			TArray<FLinearColor> Pixels;
			auto* Resource = Texture->GameThread_GetRenderTargetResource();
			if (!Resource || !Resource->ReadLinearColorPixels(Pixels, FReadSurfaceDataFlags(RCM_MinMax)) || Pixels.IsEmpty())
			{
				Issue = TEXT("Could not read the private fluid field."); return false;
			}
			int32 ActiveCells = 0;
			double Density = 0, MaxSpeedSquared = 0;
			for (const auto& Pixel : Pixels)
			{
				if (!FMath::IsFinite(Pixel.R) || !FMath::IsFinite(Pixel.G) || !FMath::IsFinite(Pixel.B) || !FMath::IsFinite(Pixel.A))
				{
					Issue = TEXT("Non-finite fluid output."); return false;
				}
				ActiveCells += Pixel.R > 0.001f;
				Density += Pixel.R;
				MaxSpeedSquared = FMath::Max(MaxSpeedSquared, double(Pixel.B) * Pixel.B + double(Pixel.A) * Pixel.A);
			}
			Row.SetNumberField(TEXT("width"), Texture->SizeX);
			Row.SetNumberField(TEXT("height"), Texture->SizeY);
			Row.SetNumberField(TEXT("activeCells"), ActiveCells);
			Row.SetNumberField(TEXT("densitySum"), Density);
			Row.SetNumberField(TEXT("peakSpeed"), FMath::Sqrt(MaxSpeedSquared));
			if (!ActiveCells) { Issue = TEXT("No active fluid cells in the private output. Check the mesh and texture binding."); return false; }
			return true;
		}

		bool Finish(FJsonObject& Row, const FString& TargetEmitter, const FString& TargetUsage, bool bParticleStage, FString& Issue)
		{
			TSharedPtr<FJsonObject> Data;
			if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Capture->Value), Data) || !Data)
			{
				Issue = TEXT("No performance report."); return false;
			}
			Row.SetStringField(TEXT("capture"), Data->GetStringField(TEXT("reportFile")));
			Row.SetStringField(TEXT("systemPath"), Data->GetStringField(TEXT("systemPath")));
			Row.SetStringField(TEXT("pairId"), Data->GetStringField(TEXT("pairId")));
			for (const TCHAR* Key : { TEXT("activeFrames"), TEXT("frames"), TEXT("instances"), TEXT("gtIncludingConcurrentMs"), TEXT("gtOnlyMs"), TEXT("rtMs") })
			{
				Row.SetField(Key, Data->Values.FindChecked(Key));
			}
			if (!Dispatch) { return true; }
			Row.SetObjectField(TEXT("window"), Data->GetObjectField(TEXT("dispatchWindow")));
			Row.SetStringField(TEXT("dispatchStatus"), Data->GetStringField(TEXT("dispatchStatus")));
			TSharedPtr<FJsonObject> Stage;
			for (const auto& Item : Data->GetArrayField(TEXT("dispatchGroups")))
			{
				const auto& Group = Item->AsObject();
				if (TargetEmitter.IsEmpty() || Group->GetStringField(TEXT("emitterHandleId")) != TargetEmitter) { continue; }
				FString Usage;
				const bool bMatch = bParticleStage ? Group->GetStringField(TEXT("kind")) == TEXT("ParticleSpawnUpdate")
					: Group->TryGetStringField(TEXT("usageId"), Usage) && Usage == TargetUsage;
				if (bMatch)
				{
					if (Stage) { Stage.Reset(); break; }
					Stage = Group;
				}
			}
			if (Stage && Stage->HasTypedField<EJson::Object>(TEXT("gpuFrameMs"))) { Row.SetObjectField(TEXT("stage"), Stage); }
			else if (Texture.IsValid())
			{
				Issue = TEXT("No unambiguous GPU samples for target stage. ") + Data->GetStringField(TEXT("dispatchStatus")) + TEXT(" ") + Data->GetStringField(TEXT("reportFile"));
				return false;
			}
			Dispatch->FlushAndWait_GameThread();
			return !Texture.IsValid() || MeasureOutput(Row, Issue);
		}
	};

	struct FComparison
	{
		TStrongObjectPtr<UNiagaraSystem> Source, Candidate;
		TStrongObjectPtr<UVisualEffectAutoFlowAsyncPerformance> Result;
		FTSTicker::FDelegateHandle Ticker;
		FVariant A, B;
		TSharedPtr<VisualEffectAutoFlowReplay::FConfig> Grid;
		TSharedPtr<VisualEffectAutoFlowReplay::FSession> Replay;
		TOptional<VisualEffectAutoFlowPlan::FProposal> Experiment;
		TStrongObjectPtr<UNiagaraSystem> Temporary;
		TSharedPtr<FJsonObject> ProbeReport;
		FString ReviewId, Directory, Patch, TargetEmitter, TargetUsage, VisualError;
		const FString PairId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		int32 Frames = 0;
		int32 Quality = 0;
		int32 TickIndex = 0;
		bool bGpu = false;
		bool bFluid = false;
		bool bParticleStage = false;
		bool bNotify = false;
		bool bMeasuring = false;
		TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Samples;
		VisualEffectAutoFlowVisual::FCamera Camera;
		static constexpr int32 Warmup = 60;

		void Keyframe()
		{
			if (bGpu)
			{
				A.Dispatch->FlushAndWait_GameThread();
				B.Dispatch->FlushAndWait_GameThread();
			}
			const auto Row = MakeShared<FJsonObject>();
			FString Failure;
			if (!VisualEffectAutoFlowVisual::CapturePair(*A.Component, *B.Component, A.Texture.Get(), B.Texture.Get(), Directory,
				TickIndex, *Row, Failure, &Camera))
			{
				VisualError = Failure;
				Row->SetStringField(TEXT("reason"), Failure);
			}
			Samples.Add(MakeShared<FJsonValueObject>(Row));
		}

		bool Step(FString& Issue)
		{
			if (!Source.IsValid() || !Candidate.IsValid() || !GEditor || GEditor->PlayWorld
				|| Quality != FNiagaraPlatformSet::GetQualityLevel() || Source->GetPackage()->IsDirty() || Candidate->GetPackage()->IsDirty())
			{
				Issue = TEXT("Source, candidate, play state or quality changed during A/B.");
				return false;
			}
			if (Replay)
			{
				if (VisualEffectAutoFlowReplay::Step(*Replay)) { return true; }
				// End the previous camera and restore moving actors before a fresh paired replay.
				Replay.Reset();
				if (!Experiment) { return false; }
				const auto& Recipe = Experiment.GetValue();
				if (!ProbeReport)
				{
					if (!Report->GetObjectField(TEXT("replay"))->GetBoolField(TEXT("complete"))) { return false; }
					ProbeReport = MakeShared<FJsonObject>();
					Report->SetObjectField(TEXT("materialExperiment"), ProbeReport);
					ProbeReport->SetStringField(TEXT("path"), Recipe.MaterialPath);
					ProbeReport->SetStringField(TEXT("kind"), Recipe.MaterialGraph ? TEXT("Graph") : TEXT("Hlsl"));
					ProbeReport->SetStringField(TEXT("planMd5"), Recipe.PlanMd5);
					ProbeReport->SetStringField(TEXT("revision"), Recipe.MaterialRevision);
					ProbeReport->SetBoolField(TEXT("niagaraUnchanged"), Recipe.bControl);
					ProbeReport->SetBoolField(TEXT("rolledBack"), false);
					const FString Folder = Directory / TEXT("materialProbe");
					FString Failure;
					if (IFileManager::Get().MakeDirectory(*Folder, true))
					{
						Temporary.Reset(VisualEffectAutoFlowHlsl::MakeProbe(*Candidate, Recipe, Failure));
					}
					else { Failure = TEXT("Cannot create material experiment folder."); }
					ProbeReport->SetStringField(TEXT("error"), Failure);
					if (Temporary.IsValid())
					{
						// The new baseline is the exact deliverable. Only this second B uses a temporary shader.
						Replay = VisualEffectAutoFlowReplay::Begin(*Grid, *Candidate, *Temporary, *ProbeReport, Folder);
						return true;
					}
				}
				else
				{
					const auto& Trial = ProbeReport->GetObjectField(TEXT("replay"));
					if (!Trial->GetBoolField(TEXT("complete"))) { ProbeReport->SetStringField(TEXT("error"), Trial->GetStringField(TEXT("error"))); }
				}
				Temporary.Reset();
				const bool bClean = VisualEffectAutoFlowHlsl::CheckOriginal(*Source, Recipe, Issue)
					&& VisualEffectAutoFlowHlsl::CheckOriginal(*Candidate, Recipe, Issue)
					&& FVisualEffectAutoFlowPatch::Verify(*Candidate, Patch, Issue);
				ProbeReport->SetBoolField(TEXT("rolledBack"), bClean);
				if (!bClean && Issue.IsEmpty()) { Issue = TEXT("Cannot confirm original material and Niagara patch."); }
				return false;
			}
			if (TickIndex == 0 && (!A.StartWorld(Source.Get(), bGpu, bFluid, Grid.Get(), Issue)
				|| !B.StartWorld(Candidate.Get(), bGpu, bFluid, Grid.Get(), Issue))) { return false; }

			// Alternate order within a shared editor tick. Keep scene capture and texture reads outside timing.
			if (TickIndex % 2 == 0) { A.Simulate(); B.Simulate(); }
			else { B.Simulate(); A.Simulate(); }
			++TickIndex;
			if (TickIndex == 15 || TickIndex == 45) { Keyframe(); }
			if (TickIndex == Warmup)
			{
				const auto Pair = UVisualEffectAutoFlowToolset_Performance::CapturePairedSystems(Source.Get(), Candidate.Get(), Frames, PairId, bGpu);
				A.Capture.Reset(Pair.Key);
				B.Capture.Reset(Pair.Value);
				bMeasuring = !A.Capture->bIsComplete;
			}
			if (TickIndex <= Warmup || !A.Capture->bIsComplete || !B.Capture->bIsComplete) { return true; }
			bMeasuring = false;
			if (!A.Capture->Error.IsEmpty() || !B.Capture->Error.IsEmpty())
			{
				Issue = A.Capture->Error + TEXT(" ") + B.Capture->Error;
				return false;
			}
			if (TickIndex < Frames + Warmup + 24) { return true; }
			Keyframe();
			auto Left = MakeShared<FJsonObject>();
			auto Right = MakeShared<FJsonObject>();
			Report->SetObjectField(TEXT("baseline"), Left);
			Report->SetObjectField(TEXT("candidate"), Right);
			Report->SetNumberField(TEXT("outputTick"), TickIndex);
			if (!A.Finish(*Left, TargetEmitter, TargetUsage, bParticleStage, Issue)
				|| !B.Finish(*Right, TargetEmitter, TargetUsage, bParticleStage, Issue)) { return false; }
			FString Bound, Stored;
			if (!VisualEffectAutoFlowReviewStore::Read(ReviewId, Stored, Issue) || !FVisualEffectAutoFlowPatch::Bind(*Source, Stored, Bound, Issue)
				|| !Patch.Equals(Bound, ESearchCase::CaseSensitive) || !FVisualEffectAutoFlowPatch::Verify(*Candidate, Patch, Issue))
			{
				if (Issue.IsEmpty()) { Issue = TEXT("Review changed during comparison."); }
				return false;
			}
			bool bComplete = true;
			bool bStageComparable = bGpu;
			for (const auto& Row : { Left, Right })
			{
				const int32 Expected = Grid ? Grid->Instances : 1;
				const auto& Counts = Row->GetObjectField(TEXT("instances"));
				bComplete &= Row->GetStringField(TEXT("pairId")) == PairId && Row->GetNumberField(TEXT("frames")) == Frames
					&& Row->GetNumberField(TEXT("activeFrames")) == Frames && Counts->GetNumberField(TEXT("peak")) == Expected
					&& Counts->GetNumberField(TEXT("n")) == Frames && Counts->GetNumberField(TEXT("sum")) == Expected * Frames;
				if (bGpu)
				{
					const auto& Window = Row->GetObjectField(TEXT("window"));
					bComplete &= Window->GetNumberField(TEXT("matchedContexts")) == 1 && Window->GetNumberField(TEXT("matchedGpuFrames")) == Frames
						&& Window->GetNumberField(TEXT("invalidTimestampDispatches")) == 0 && Window->GetNumberField(TEXT("unidentifiedEmitterDispatches")) == 0
						&& Window->GetNumberField(TEXT("componentMismatchDispatches")) == 0 && Window->HasTypedField<EJson::Object>(TEXT("gpuFrameMs"))
						&& Window->GetObjectField(TEXT("gpuFrameMs"))->GetNumberField(TEXT("n")) == Frames;
					bStageComparable &= Row->HasTypedField<EJson::Object>(TEXT("stage"))
						&& Row->GetObjectField(TEXT("stage"))->GetObjectField(TEXT("gpuFrameMs"))->GetNumberField(TEXT("n")) == Frames;
				}
			}
			if (bStageComparable)
			{
				bStageComparable = Left->GetObjectField(TEXT("stage"))->GetStringField(TEXT("key"))
					== Right->GetObjectField(TEXT("stage"))->GetStringField(TEXT("key"));
			}
			if (bFluid) { bComplete &= bStageComparable; }
			if (bGpu) { Report->SetBoolField(TEXT("stageComparable"), bStageComparable); }
			Report->SetBoolField(TEXT("fullCoverage"), bComplete);
			if (bFluid)
			{
				bool bMatch = true;
				for (const TCHAR* Field : { TEXT("width"), TEXT("height"), TEXT("activeCells"), TEXT("densitySum"), TEXT("peakSpeed") })
				{
					bMatch &= Left->GetNumberField(Field) == Right->GetNumberField(Field);
				}
				Report->SetBoolField(TEXT("sameOutputAggregates"), bMatch);
			}
			if (bGpu && bComplete)
			{
				for (const TCHAR* Metric : { TEXT("stage"), TEXT("window") })
				{
					if (!bStageComparable && FCString::Strcmp(Metric, TEXT("stage")) == 0) { continue; }
					const auto& Before = Left->GetObjectField(Metric)->GetObjectField(TEXT("gpuFrameMs"));
					const auto& After = Right->GetObjectField(Metric)->GetObjectField(TEXT("gpuFrameMs"));
					Report->SetNumberField(FString(Metric) + TEXT("P95DeltaMs"), After->GetNumberField(TEXT("p95")) - Before->GetNumberField(TEXT("p95")));
				}
			}
			if (Grid)
			{
				// Stop both simulation worlds before creating the scene instances.
				A.Scene.Reset();
				B.Scene.Reset();
				Replay = VisualEffectAutoFlowReplay::Begin(*Grid, *Source, *Candidate, *Report, Directory);
				return true;
			}
			return false;
		}
	};

	static TSharedPtr<FComparison> Current;
	static bool Tick(float)
	{
		const TSharedPtr<FComparison> Job = Current;
		if (!Job) { return false; }
		FString Issue;
		if (Job->Step(Issue)) { return true; }
		if (Job->bMeasuring && !Job->A.Capture->bIsComplete) { UVisualEffectAutoFlowToolset_Performance::StopCapture(); }
		Job->Report->SetArrayField(TEXT("visualSamples"), MoveTemp(Job->Samples));
		Job->Report->SetStringField(TEXT("visualError"), Job->VisualError);
		Job->Report->SetStringField(TEXT("error"), Issue);
		VisualEffectAutoFlowScreening::Evaluate(*Job->Report);
		FString Json;
		if (VisualEffectAutoFlowEvaluation::Publish(Job->Report, Issue) && !FJsonSerializer::Serialize(Job->Report, TJsonWriterFactory<>::Create(&Json)))
		{
			Issue = TEXT("Cannot serialize comparison.");
		}
		Job->A.Scene.Reset();
		Job->B.Scene.Reset();
		Current.Reset();
		if (Issue.IsEmpty()) { Job->Result->SetValue(Json); }
		else { Job->Result->SetError(Issue); }
		if (Job->bNotify)
		{
			const FString Message = Issue.IsEmpty()
				? TEXT("A/B 完成，请刷新候选列表。\n") + Job->Report->GetObjectField(TEXT("screening"))->GetStringField(TEXT("decision"))
					+ TEXT("\n") + Job->Report->GetStringField(TEXT("summaryFile")) : Issue;
			FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Message));
		}
		return false;
	}
}

UVisualEffectAutoFlowAsyncPerformance* VisualEffectAutoFlowEvaluation::Start(UNiagaraSystem* System, const FString& ReviewId, int32 Frames, bool bGpuOnly, bool bNotify,
	TSharedPtr<VisualEffectAutoFlowReplay::FConfig> Replay, const VisualEffectAutoFlowPlan::FProposal* Experiment)
{
	using namespace VisualEffectAutoFlowGpuPreview;
	TStrongObjectPtr<UVisualEffectAutoFlowAsyncPerformance> Result(NewObject<UVisualEffectAutoFlowAsyncPerformance>());
	auto Reject = [&](const FString& Issue)
	{
		Result->SetError(Issue);
		if (bNotify) { FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Issue)); }
		return Result.Get();
	};
	if (!IsValid(System) || Current || UVisualEffectAutoFlowToolset_Patches::IsPreviewBusy() || UVisualEffectAutoFlowToolset_Performance::IsCapturing()
		|| !GEditor || GEditor->PlayWorld || IsRunningCommandlet() || GUsingNullRHI || !GDynamicRHI || Frames < 30 || Frames > 600)
	{
		return Reject(TEXT("Use a rendering editor outside PIE, one saved review, no other preview or capture and 30-600 frames."));
	}
	const auto Job = MakeShared<FComparison>();
	Job->Source.Reset(System);
	Job->Result.Reset(Result.Get());
	Job->ReviewId = ReviewId;
	Job->Frames = Frames;
	Job->bNotify = bNotify;
	Job->Quality = FNiagaraPlatformSet::GetQualityLevel();
	Job->Directory = VisualEffectAutoFlowReviewStore::Directory(ReviewId) / TEXT("Evaluations") / Job->PairId;

	FString Receipt, Issue;
	Job->Candidate.Reset(VisualEffectAutoFlowReviewStore::Restore(*System, ReviewId, Job->Patch, Receipt, Issue));
	if (!Job->Candidate.IsValid()) { return Reject(Issue); }
	bool bSeedA, bSeedB, bGpuB, bFluidB;
	if (!Inspect(*System, Job->bGpu, Job->bFluid, bSeedA, Issue) || !Inspect(*Job->Candidate, bGpuB, bFluidB, bSeedB, Issue)) { return Reject(Issue); }
	if (Replay && (!Job->bGpu || Job->bFluid)) { return Reject(TEXT("Scene replay currently requires self-contained GPU particles.")); }
	if (Experiment)
	{
		if (!Replay || Experiment->ReviewId != ReviewId || Experiment->MaterialRevision.IsEmpty()
			|| !VisualEffectAutoFlowHlsl::CheckOriginal(*Job->Candidate, *Experiment, Issue))
		{
			return Reject(Issue.IsEmpty() ? TEXT("Unbound material experiment.") : Issue);
		}
		Job->Experiment = *Experiment;
	}
	Job->Grid = MoveTemp(Replay);
	if (Job->bGpu != bGpuB || Job->bFluid != bFluidB || (bGpuOnly && !Job->bGpu) || (Job->bGpu && !GSupportsTimestampRenderQueries))
	{
		return Reject(TEXT("Expected matching simulation modes and GPU timestamp queries for GPU capture."));
	}
	TSharedPtr<FJsonObject> Patch;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Job->Patch), Patch) || !Patch) { return Reject(TEXT("Invalid review.")); }
	const auto& Steps = Patch->GetArrayField(TEXT("operations"));
	if (Job->bGpu && Steps.Num() == 1 && Steps[0]->AsObject()->GetStringField(TEXT("op")) == TEXT("OptimizeHlsl"))
	{
		const auto& Expected = Steps[0]->AsObject()->GetObjectField(TEXT("expect"));
		Job->Report->SetBoolField(TEXT("comparisonOnly"), !Steps[0]->AsObject()->HasField(TEXT("niagaraGraph")) && Steps[0]->AsObject()->GetStringField(TEXT("value")).Equals(
			Expected->GetStringField(TEXT("hlsl")), ESearchCase::CaseSensitive));
		Job->TargetEmitter = Expected->GetStringField(TEXT("emitterHandleId"));
		Job->TargetUsage = Expected->GetStringField(TEXT("usageId"));
		// Spawn and Update are fused into a single profiler label. Never assign its time to one module.
		if (!Job->bFluid)
		{
			const FString Id = Steps[0]->AsObject()->GetStringField(TEXT("targetId"));
			Job->bParticleStage = VisualEffectAutoFlowHlsl::IsParticleCall(*System, Id);
		}
	}
	else if (Job->bFluid && (Steps.Num() != 1 || !Steps[0]->AsObject()->HasField(TEXT("niagaraGraph"))))
	{
		return Reject(TEXT("The fluid preview requires one identifiable stage."));
	}
	if (Steps.Num() == 1 && Steps[0]->AsObject()->HasField(TEXT("niagaraGraph")))
	{
		const auto& Actions = Steps[0]->AsObject()->GetArrayField(TEXT("niagaraGraph"));
		Job->Report->SetArrayField(TEXT("niagaraGraph"), Actions);
		// Global edits, renderer-only edits and multi-stage proposals have no unique target
		// kernel. Keep whole-window measurements without inventing per-module attribution.
		TSet<FString> Emitters, Stages;
		bool bGlobal = false;
		bool bParticle = Job->bParticleStage;
		TSharedPtr<FJsonObject> Inputs;
		if (!Job->TargetEmitter.IsEmpty())
		{
			Emitters.Add(Job->TargetEmitter);
			if (!bParticle && !Job->TargetUsage.IsEmpty()) { Stages.Add(Job->TargetUsage); }
		}
		for (const auto& Entry : Actions)
		{
			const auto Action = Entry->AsObject();
			const FString Op = Action->GetStringField(TEXT("op"));
			if (Op == TEXT("OptimizeSystem")) { bGlobal = true; continue; }
			FGuid Id;
			if (!FGuid::ParseExact(Action->GetStringField(TEXT("emitterId")), EGuidFormats::Digits, Id)) { return Reject(TEXT("Invalid emitter.")); }
			Emitters.Add(Id.ToString(EGuidFormats::DigitsWithHyphens));
			if (Op == TEXT("OptimizeStage"))
			{
				FString Usage;
				if (!Action->TryGetStringField(TEXT("usageId"), Usage) || !FGuid::Parse(Usage, Id)) { return Reject(TEXT("Invalid stage.")); }
				Stages.Add(Id.ToString(EGuidFormats::DigitsWithHyphens));
			}
			else if (Op == TEXT("SetModuleInput"))
			{
				if (!Inputs) { Inputs = VisualEffectAutoFlowOptimizeInputs::Describe(*System); }
				const TArray<TSharedPtr<FJsonValue>>* Modules = nullptr;
				if (!Inputs->TryGetArrayField(TEXT("modules"), Modules)) { bGlobal = true; continue; }
				for (const auto& Row : *Modules)
				{
					const auto Module = Row->AsObject();
					if (Module->GetStringField(TEXT("nodeGuid")) != Action->GetStringField(TEXT("nodeGuid"))
						|| Module->GetStringField(TEXT("emitterId")) != Action->GetStringField(TEXT("emitterId"))) { continue; }
					const FString Usage = Module->GetStringField(TEXT("usage"));
					if (Usage == TEXT("ParticleSimulationStageScript") && FGuid::Parse(Module->GetStringField(TEXT("usageId")), Id))
					{
						Stages.Add(Id.ToString(EGuidFormats::DigitsWithHyphens));
					}
					else if (Usage.StartsWith(TEXT("ParticleSpawn")) || Usage == TEXT("ParticleUpdateScript")) { bParticle = true; }
				}
			}
			else if (Op == TEXT("SetInput") || Op == TEXT("LinkInput") || Op == TEXT("InsertModule") || Op == TEXT("MoveModule")
				|| Op == TEXT("SetModuleEnabled") || Op == TEXT("RewriteScratch")) { bParticle = true; }
		}
		const bool bSingle = !bGlobal && Emitters.Num() == 1 && (bParticle ? Stages.IsEmpty() : Stages.Num() == 1);
		Job->TargetEmitter = bSingle ? *Emitters.CreateConstIterator() : FString();
		Job->TargetUsage = bSingle && !bParticle ? *Stages.CreateConstIterator() : FString();
		Job->bParticleStage = bSingle && bParticle && !Job->bFluid;
		if (Job->bFluid && Job->TargetUsage.IsEmpty()) { return Reject(TEXT("The fluid preview requires a single simulation stage.")); }
	}
	Job->Report->SetNumberField(TEXT("schemaVersion"), 2);
	Job->Report->SetStringField(TEXT("reviewId"), ReviewId);
	Job->Report->SetStringField(TEXT("pairId"), Job->PairId);
	Job->Report->SetStringField(TEXT("systemPath"), System->GetPathName());
	Job->Report->SetStringField(TEXT("baseRevision"), Patch->GetStringField(TEXT("baseRevision")));
	Job->Report->SetStringField(TEXT("dependencyRevision"), Patch->GetStringField(TEXT("dependencyRevision")));
	Job->Report->SetStringField(TEXT("mode"), Job->bFluid ? TEXT("GpuStage") : Job->bGpu ? TEXT("GpuParticles") : TEXT("CpuSimulation"));
	Job->Report->SetStringField(TEXT("visualSource"), Job->bFluid ? TEXT("FluidField") : TEXT("SceneColor"));
	if (Job->bGpu) { Job->Report->SetStringField(TEXT("stageScope"), Job->TargetEmitter.IsEmpty() ? TEXT("Whole window only. No unique target kernel.") : Job->bParticleStage ? TEXT("Fused particle spawn and update, all calls.") : TEXT("Matched simulation stage when available.")); }
	Job->Report->SetStringField(TEXT("adapter"), GRHIAdapterName);
	Job->Report->SetStringField(TEXT("rhi"), GDynamicRHI->GetName());
	Job->Report->SetNumberField(TEXT("qualityLevel"), Job->Quality);
	Job->Report->SetNumberField(TEXT("seedOffset"), 0);
	Job->Report->SetBoolField(TEXT("deterministic"), bSeedA && bSeedB && System->GetRandomSeed() == Job->Candidate->GetRandomSeed());
	Job->Report->SetBoolField(TEXT("hasEffectTypeChange"), System->GetEffectType() != Job->Candidate->GetEffectType());
	Job->Report->SetBoolField(TEXT("fullCoverage"), false);
	Job->Report->SetStringField(TEXT("scope"), TEXT("Isolated solo components with scalability disabled, shared editor ticks, alternating order. Only simulation is timed. Draws, full frame, memory, occlusion, gameplay and quality-tier behavior need separate review."));
	Job->Report->SetNumberField(TEXT("fixedStepSeconds"), 1.0 / 60.0);
	Job->Report->SetNumberField(TEXT("warmup"), FComparison::Warmup);
	Job->Report->SetNumberField(TEXT("frames"), Frames);
	if (Job->Grid)
	{
		Job->Report->SetStringField(TEXT("scope"), TEXT("Matched fixed-size solo grids, seed offset by instance index. Isolated keyframes show instance zero. Separate scene replay captures the entire grid."));
	}
	Current = Job;
	Job->Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&VisualEffectAutoFlowGpuPreview::Tick));
	return Result.Get();
}

UVisualEffectAutoFlowAsyncPerformance* UVisualEffectAutoFlowToolset_Patches::EvaluateCandidate(UNiagaraSystem* System, const FString& ReviewId, int32 NumFrames)
{
	return VisualEffectAutoFlowEvaluation::Start(System, ReviewId, NumFrames, false, false);
}

UVisualEffectAutoFlowAsyncPerformance* UVisualEffectAutoFlowToolset_Patches::CompareGpuStagePreview(UNiagaraSystem* System, const FString& ReviewId, int32 NumFrames)
{
	return VisualEffectAutoFlowEvaluation::Start(System, ReviewId, NumFrames, true, false);
}

bool UVisualEffectAutoFlowToolset_Patches::IsComparing()
{
	return VisualEffectAutoFlowGpuPreview::Current.IsValid();
}

void UVisualEffectAutoFlowToolset_Patches::StopComparison()
{
	using namespace VisualEffectAutoFlowGpuPreview;
	if (Current)
	{
		FTSTicker::GetCoreTicker().RemoveTicker(Current->Ticker);
		Current.Reset();
	}
}
