#include "VisualEffectAutoFlowReplay.h"

#include "Components/SceneCaptureComponent2D.h"
#include "Dom/JsonObject.h"
#include "DynamicRHI.h"
#include "Editor.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "Materials/MaterialInterface.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSpriteRendererProperties.h"
#include "VisualEffectAutoFlowDraw.h"
#include "VisualEffectAutoFlowMaterials.h"
#include "VisualEffectAutoFlowMotion.h"
#include "VisualEffectAutoFlowOverdraw.h"
#include "VisualEffectAutoFlowPass.h"
#include "VisualEffectAutoFlowRaster.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "VisualEffectAutoFlowVisual.h"
#include "NiagaraComponent.h"
#include "NiagaraGpuComputeDispatchInterface.h"
#include "NiagaraSystem.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Serialization/JsonSerializer.h"
#include "TextureResource.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectIterator.h"

namespace VisualEffectAutoFlowReplay
{
	static constexpr int32 Warmup = 60;
	static constexpr int32 Size = 512;

	static UWorld* EditorWorld()
	{
		return GEditor && !GEditor->PlayWorld ? GEditor->GetEditorWorldContext().World() : nullptr;
	}

	bool FConfig::Load(const FString& Path, FString& Error)
	{
		FString Contents, File;
		auto Vector = [&](const TCHAR* Key, FVector& Out)
		{
			const TArray<TSharedPtr<FJsonValue>>* Values;
			if (!Json->TryGetArrayField(Key, Values) || Values->Num() != 3) { return false; }
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				const auto& Item = (*Values)[Axis];
				if (Item->Type != EJson::Number || !Item->TryGetNumber(Out[Axis]) || !FMath::IsFinite(Out[Axis])
					|| FMath::Abs(Out[Axis]) > 1.e7) { return false; }
			}
			return true;
		};
		auto Number = [&](const TCHAR* Key, double Low, double High, double& Out)
		{
			return Json->HasTypedField<EJson::Number>(Key) && Json->TryGetNumberField(Key, Out) && Out >= Low && Out <= High;
		};
		double Count = 0, Length = 0;
		if (IFileManager::Get().FileSize(*Path) > 65536 || !FFileHelper::LoadFileToString(Contents, *Path)
			|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Contents), Json) || !Json
			|| !Json->TryGetStringField(TEXT("map"), Map) || !Map.StartsWith(TEXT("/Game/"))
			|| !FPackageName::IsValidLongPackageName(Map) || !FPackageName::DoesPackageExist(Map, &File)
			|| !Number(TEXT("instances"), 2, 128, Count) || Count != int32(Count)
			|| !Number(TEXT("frames"), 24, 240, Length) || Length != int32(Length)
			|| !Number(TEXT("spacingCm"), 1, 5000, Spacing) || !Number(TEXT("fov"), 10, 120, Fov)
			|| !Vector(TEXT("origin"), Origin) || !Vector(TEXT("camera"), Camera)
			|| !Vector(TEXT("cameraEnd"), End) || !Vector(TEXT("lookAt"), LookAt)
			|| FMath::PointDistToSegment(LookAt, Camera, End) < 1.0)
		{
			Error = TEXT("Invalid replay map, instance grid, frame count or camera path."); return false;
		}
		UWorld* World = EditorWorld();
		if (!World || !World->Scene || World->GetPackage()->GetName() != Map)
		{
			Error = TEXT("Start the offscreen editor in the prescribed replay map: ") + Map; return false;
		}
		Instances = int32(Count);
		Frames = int32(Length);
		const FMD5Hash Hash = FMD5Hash::HashFile(*File);
		if (!Hash.IsValid()) { Error = TEXT("Cannot identify replay map revision."); return false; }
		Revision = LexToString(Hash);
		// Freeze pre-placed Niagara effects in this private process. Never save the map.
		for (TObjectIterator<UNiagaraComponent> It; It; ++It)
		{
			if (It->GetWorld() == World && It->IsRegistered()) { It->DeactivateImmediate(); }
		}
		return true;
	}

	FVector FConfig::Position(int32 Index) const
	{
		const int32 Columns = FMath::CeilToInt(FMath::Sqrt(double(Instances)));
		const int32 Rows = FMath::DivideAndRoundUp(Instances, Columns);
		return Origin + FVector((Index % Columns - (Columns - 1) * 0.5) * Spacing,
			(Index / Columns - (Rows - 1) * 0.5) * Spacing, 0);
	}

	// Timestamp the actual graphics queue around the scene capture. Do not use wall time,
	// include a readback in the interval, or attribute scene cost to a single material.
	struct FInterval
	{
		FRenderQueryRHIRef Start, End;
		TSharedPtr<VisualEffectAutoFlowPass::FSample> PassSample;
		void Stamp(bool bEnd)
		{
			auto& Query = bEnd ? End : Start;
			Query = RHICreateRenderQuery(RQT_AbsoluteTime);
			if (Query)
			{
				ENQUEUE_RENDER_COMMAND(AutoFlowSceneStamp)([Ref = Query](FRHICommandListImmediate& Cmd)
				{
					Cmd.EndRenderQuery(Ref);
				});
			}
		}
	};

	struct FPass
	{
		TArray<FInterval> Intervals;
		TSharedRef<FJsonObject> Data = MakeShared<FJsonObject>();

		bool Resolve(int32 Expected)
		{
			TArray<double> Times;
			VisualEffectAutoFlowPass::FSeries Windows;
			ENQUEUE_RENDER_COMMAND(AutoFlowResolveScene)([this, &Times, &Windows](FRHICommandListImmediate& Cmd)
			{
				Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				for (const FInterval& Pair : Intervals)
				{
					uint64 Start = 0, End = 0;
					if (!Pair.Start || !Pair.End || !RHIGetRenderQueryResult(Pair.Start, Start, true)
						|| !RHIGetRenderQueryResult(Pair.End, End, true) || End <= Start || End - Start > MAX_uint32) { break; }
					Times.Add(double(End - Start) / 1000.0);
					if (Pair.PassSample) { Windows.Resolve_RenderThread(*Pair.PassSample, Start, End); }
				}
			});
			FlushRenderingCommands();
			if (Times.Num() != Expected) { return false; }
			Data->SetObjectField(TEXT("sceneGpuMs"), VisualEffectAutoFlowPass::Statistics(Times));
			Windows.Publish(*Data, Expected);
			return true;
		}
	};

	struct FSession
	{
		FConfig Config;
		FString Directory, VisualError;
		TSharedRef<FJsonObject> Evidence = MakeShared<FJsonObject>();
		TStrongObjectPtr<UTextureRenderTarget2D> Target;
		TStrongObjectPtr<USceneCaptureComponent2D> View;
		TArray<TStrongObjectPtr<UNiagaraComponent>> Owned;
		TStrongObjectPtr<UNiagaraSystem> Copies[2];
		TSharedPtr<VisualEffectAutoFlowMotion::FTrack> Motion;
		TArray<UNiagaraComponent*> Sides[2];
		TArray<TWeakObjectPtr<UPrimitiveComponent>> Hidden;
		FPass Passes[3]; // A, B, background
		TArray<TSharedPtr<FJsonValue>> Visuals;
		FNiagaraGpuComputeDispatchInterface* Dispatch = nullptr;
		int32 Index = -Warmup;
		bool bReady = false;

		~FSession()
		{
			if (View.IsValid()) { View->DestroyComponent(); }
			for (auto& Instance : Owned) { if (Instance.IsValid()) { Instance->DestroyComponent(); } }
		}

		bool Fail(const FString& Issue)
		{
			Evidence->SetStringField(TEXT("error"), Issue);
			return false;
		}

		void Show(int32 Side)
		{
			View->HiddenComponents = Hidden;
			for (int32 S = 0; S < 2; ++S)
			{
				if (S != Side)
				{
					for (auto* Component : Sides[S]) { View->HiddenComponents.Add(Component); }
				}
			}
		}

		bool Start(UNiagaraSystem& A, UNiagaraSystem& B)
		{
			UWorld* World = EditorWorld();
			if (!World || World->GetPackage()->GetName() != Config.Map) { return Fail(TEXT("Replay map changed.")); }
			if (Config.Json->HasField(TEXT("motion")))
			{
				FString Error;
				Motion = VisualEffectAutoFlowMotion::Start(*World, *Config.Json, *Evidence, Error);
				if (!Motion) { return Fail(Error); }
				Evidence->SetStringField(TEXT("motionScope"), TEXT("One level mesh driven once per camera tick, held across A/B and background captures."));
			}
			Dispatch = FNiagaraGpuComputeDispatchInterface::Get(World);
			if (!Dispatch) { return Fail(TEXT("No GPU dispatch interface in replay world.")); }
			for (TObjectIterator<UNiagaraComponent> It; It; ++It)
			{
				if (It->GetWorld() == World && It->IsRegistered()) { Hidden.Add(*It); }
			}
			for (int32 S = 0; S < 2; ++S)
			{
				auto& System = S == 0 ? A : B;
				Passes[S].Data->SetObjectField(TEXT("materials"), VisualEffectAutoFlowMaterials::Describe(System));
				// Only these disposable copies ever bind the diagnostic coverage shader.
				UObject* Package = GetTransientPackage();
				const FName Name = MakeUniqueObjectName(Package, System.GetClass(), TEXT("AF_Replay"));
				auto* Copy = Cast<UNiagaraSystem>(StaticDuplicateObject(&System, Package, Name, RF_AllFlags & ~(RF_Public | RF_Standalone | RF_Transactional)));
				if (!Copy) { return Fail(TEXT("Could not isolate replay renderer.")); }
				Copies[S].Reset(Copy);
				Copy->SetFlags(RF_Transient);
				// Duplicating a System also duplicates its local materials. These new resources can
				// still be compiling while the first views are submitted. Use the exact compiled
				// bindings from the reviewed variant, changing only the disposable renderer slots.
				const auto& Handles = System.GetEmitterHandles();
				const auto& Clones = Copy->GetEmitterHandles();
				if (Handles.Num() != Clones.Num()) { return Fail(TEXT("Replay emitter layout changed.")); }
				for (int32 I = 0; I < Handles.Num(); ++I)
				{
					if (!Handles[I].GetIsEnabled()) { continue; }
					const auto* Src = Handles[I].GetEmitterData();
					const auto* Dst = Clones[I].GetEmitterData();
					if (!Src || !Dst || Handles[I].GetId() != Clones[I].GetId() || Src->GetRenderers().Num() != Dst->GetRenderers().Num())
					{
						return Fail(TEXT("Replay renderer layout changed."));
					}
					for (int32 J = 0; J < Src->GetRenderers().Num(); ++J)
					{
						const auto* From = Cast<UNiagaraSpriteRendererProperties>(Src->GetRenderers()[J]);
						if (!From || !From->Material || !From->GetIsEnabled()) { continue; }
						auto* To = Cast<UNiagaraSpriteRendererProperties>(Dst->GetRenderers()[J]);
						if (!To || To == From || !To->IsIn(Copy)) { return Fail(TEXT("Cannot isolate the sprite renderer.")); }
						To->Material = From->Material;
						To->Material->EnsureIsComplete();
					}
				}
				Copy->RequestCompile(false);
				VisualEffectAutoFlowReports::FinishCompilation(*Copy);
				if (!UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(*Copy).bReady) { return Fail(TEXT("Replay copy compilation failed.")); }
				for (int32 I = 0; I < Config.Instances; ++I)
				{
					auto* C = NewObject<UNiagaraComponent>(GetTransientPackage(), NAME_None, RF_Transient);
					Owned.Emplace(C);
					Sides[S].Add(C);
					C->SetAutoActivate(false);
					C->SetForceSolo(true);
					C->SetAllowScalability(false);
					C->SetAsset(Copy);
					C->SetRandomSeedOffset(I);
					C->SetWorldLocation(Config.Position(I));
					C->RegisterComponentWithWorld(World);
					C->Activate(true);
					C->SetComponentTickEnabled(false);
					if (!C->IsRegistered() || !C->IsActive()) { return Fail(TEXT("Replay instance failed to activate.")); }
				}
			}
			Target.Reset(NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient));
			Target->ClearColor = FLinearColor::Black;
			Target->InitCustomFormat(Size, Size, PF_FloatRGBA, true);
			Target->UpdateResourceImmediate(true);
			View.Reset(NewObject<USceneCaptureComponent2D>(GetTransientPackage(), NAME_None, RF_Transient));
			View->bCaptureEveryFrame = false;
			View->bCaptureOnMovement = false;
			View->bExcludeFromSceneTextureExtents = true;
			View->CaptureSource = SCS_SceneColorHDRNoAlpha;
			View->TextureTarget = Target.Get();
			View->FOVAngle = float(Config.Fov);
			View->RegisterComponentWithWorld(World);
			if (!View->IsRegistered()) { return Fail(TEXT("Replay camera registration failed.")); }
			View->ShowFlags.SetEyeAdaptation(false);
			View->ShowFlags.SetPostProcessing(false);
			View->ShowFlags.SetAntiAliasing(false);
			return true;
		}

		void Keyframe()
		{
			auto Row = MakeShared<FJsonObject>();
			Visuals.Add(MakeShared<FJsonValueObject>(Row));
			Row->SetNumberField(TEXT("tick"), Index + 1);
			Row->SetBoolField(TEXT("valid"), false);
			Row->SetStringField(TEXT("cameraLocationCm"), View->GetComponentLocation().ToString());
			Row->SetNumberField(TEXT("horizontalFovDegrees"), Config.Fov);
			Row->SetNumberField(TEXT("cameraYawDegrees"), View->GetComponentRotation().Yaw);
			TArray<FLinearColor> Images[3];
			FReadSurfaceDataFlags Flags(RCM_MinMax);
			Flags.SetLinearToGamma(false);
			for (int32 S = 0; S < 3; ++S)
			{
				Show(S);
				View->CaptureScene();
				auto* Surface = Target->GameThread_GetRenderTargetResource();
				if (!Surface || !Surface->ReadLinearColorPixels(Images[S], Flags) || Images[S].Num() != Size * Size)
				{
					VisualError = TEXT("Could not read scene keyframe.");
					Row->SetStringField(TEXT("reason"), VisualError);
					return;
				}
			}
			FString Error;
			if (!VisualEffectAutoFlowVisual::CompareReplay(Images[0], Images[1], Images[2], Directory, Index + 1, *Row, Error))
			{
				VisualError = Error;
			}
			else if (!Row->GetBoolField(TEXT("valid")))
			{
				Row->TryGetStringField(TEXT("reason"), VisualError);
			}
		}

		bool Advance()
		{
			UWorld* World = EditorWorld();
			if (!bReady) { return false; }
			if (!World || World != View->GetWorld() || World->GetPackage()->GetName() != Config.Map)
			{
				return Fail(TEXT("Lost the replay map."));
			}
			if (Motion && Index >= 0)
			{
				FString Error;
				if (!VisualEffectAutoFlowMotion::Apply(*Motion, Index, Error)) { return Fail(Error); }
			}
			for (auto& C : Owned)
			{
				if (!C->IsActive() || !C->IsRegistered()) { return Fail(TEXT("Replay no longer has the requested instance count.")); }
				C->AdvanceSimulation(1, 1.f / 60.f);
				C->MarkRenderDynamicDataDirty();
			}
			const FVector Eye = FMath::Lerp(Config.Camera, Config.End, double(FMath::Max(Index, 0)) / (Config.Frames - 1));
			View->SetWorldLocationAndRotation(Eye, (Config.LookAt - Eye).Rotation());
			World->SendAllEndOfFrameUpdates();
			Dispatch->FlushPendingTicks_GameThread();

			// Warm the scene, then balance first/last position across all six permutations.
			static constexpr int32 Order[6][3] = {{0,1,2}, {1,0,2}, {2,0,1}, {2,1,0}, {0,2,1}, {1,2,0}};
			if (Index >= -12)
			{
				// The first view of an editor tick also drains shared per-frame scene setup.
				// Keep that cost out of all three query windows, including the background control.
				Show(2);
				View->CaptureScene();
				for (int32 Side : Order[(Index + Warmup) % 6])
				{
					Show(Side);
					if (Index < 0) { View->CaptureScene(); continue; }
					FInterval& Pair = Passes[Side].Intervals.AddDefaulted_GetRef();
					Pair.Stamp(false);
					Pair.PassSample = VisualEffectAutoFlowPass::Capture(*View);
					Pair.Stamp(true);
				}
			}
			if (Index == 0 || Index == Config.Frames / 2 || Index == Config.Frames - 1)
			{
				Keyframe();
				if (Index == Config.Frames / 2)
				{
					for (int32 S = 0; S < 2; ++S)
					{
						Show(S);
						Passes[S].Data->SetObjectField(TEXT("overdraw"), VisualEffectAutoFlowOverdraw::Measure(*View, Sides[S]));
					}
				}
			}
			if (++Index < Config.Frames) { return true; }
			Evidence->SetArrayField(TEXT("visualSamples"), MoveTemp(Visuals));
			Evidence->SetStringField(TEXT("visualError"), VisualError);
			for (auto& Pass : Passes)
			{
				if (!Pass.Resolve(Config.Frames)) { return Fail(TEXT("Incomplete or invalid scene GPU timestamps.")); }
			}
			for (int32 S = 0; S < 2; ++S)
			{
				Show(S);
				Passes[S].Data->SetObjectField(TEXT("drawGpu"), VisualEffectAutoFlowDraw::Measure(*View, Sides[S], Config.Frames));
			}
			for (int32 S = 0; S < 2; ++S)
			{
				Show(S);
				Passes[S].Data->SetObjectField(TEXT("rasterOverdraw"), VisualEffectAutoFlowRaster::Measure(*View, *Copies[S], Sides[S],
					Directory, S == 0 ? TEXT("baseline") : TEXT("candidate"), Config.Frames));
			}
			Evidence->SetBoolField(TEXT("complete"), true);
			return false;
		}
	};

	TSharedPtr<FSession> Begin(const FConfig& Config, UNiagaraSystem& A, UNiagaraSystem& B, FJsonObject& Report, const FString& Directory)
	{
		auto Session = MakeShared<FSession>();
		Session->Config = Config;
		Session->Directory = Directory;
		auto& Data = Session->Evidence;
		Report.SetObjectField(TEXT("replay"), Data);
		Data->SetObjectField(TEXT("config"), Config.Json);
		Data->SetStringField(TEXT("mapRevision"), Config.Revision);
		Data->SetNumberField(TEXT("warmup"), Warmup);
		Data->SetNumberField(TEXT("resolution"), Size);
		Data->SetStringField(TEXT("scope"), TEXT("Editor map, optional prescribed mesh motion, placed Niagara excluded. Fixed 60 Hz solo grid with index seed offsets. Untimed background primer per camera tick. Graphics queue timestamps for linear HDR capture, including scene and queue gaps. No post, AA or gameplay. Simulation measured separately."));
		Data->SetBoolField(TEXT("complete"), false);
		Data->SetStringField(TEXT("error"), TEXT(""));
		Data->SetObjectField(TEXT("baseline"), Session->Passes[0].Data);
		Data->SetObjectField(TEXT("candidate"), Session->Passes[1].Data);
		Data->SetObjectField(TEXT("background"), Session->Passes[2].Data);
		Session->bReady = Session->Start(A, B);
		return Session;
	}

	bool Step(FSession& Session)
	{
		return Session.Advance();
	}
}
