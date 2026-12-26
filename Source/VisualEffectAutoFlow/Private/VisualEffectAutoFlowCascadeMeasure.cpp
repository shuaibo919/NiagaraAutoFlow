#include "VisualEffectAutoFlowCascadeMeasure.h"

#include "Dom/JsonObject.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Particles/ParticleEmitter.h"
#include "Particles/ParticleLODLevel.h"
#include "Particles/ParticleModule.h"
#include "Particles/ParticleModuleRequired.h"
#include "Particles/ParticleSystem.h"
#include "Particles/ParticleSystemComponent.h"
#include "Particles/Spawn/ParticleModuleSpawn.h"
#include "Particles/TypeData/ParticleModuleTypeDataMesh.h"
#include "PreviewScene.h"
#include "RHI.h"
#include "UObject/Package.h"

namespace VisualEffectAutoFlowCascade::Timing
{
	// An editor preview has no moving parent, gameplay events, collision scene or bones.
	// CameraOffset is safe: its module writes a particle payload consumed by the renderer.
	static bool NeedsScene(const UParticleModule& Module)
	{
		const FString Name = Module.GetClass()->GetName();
		return Name.StartsWith(TEXT("ParticleModuleCollision"))
			|| Name.StartsWith(TEXT("ParticleModuleVectorField"))
			|| Name == TEXT("ParticleModuleLocationBoneSocket")
			|| Name == TEXT("ParticleModuleLocationSkelVertSurface")
			|| Name == TEXT("ParticleModuleVelocityInheritParent")
			|| Name == TEXT("ParticleModuleSourceMovement")
			|| Name == TEXT("ParticleModuleSpawnPerUnit")
			|| Module.GetModuleType() == EPMT_Event || Module.GetModuleType() == EPMT_Light
			// Built-in Cascade classes moved from Engine to CascadeRuntime in UE 5.9.
			|| Module.GetClass()->GetPackage() != UParticleModule::StaticClass()->GetPackage();
	}

	static bool CheckCopy(UParticleSystem& Copy, FString& Error)
	{
		if (Copy.bOrientZAxisTowardCamera || Copy.Emitters.IsEmpty())
		{
			Error = TEXT("Cascade CPU timing requires a nonempty system without camera-driven orientation.");
			return false;
		}
		for (const UParticleEmitter* Emitter : Copy.Emitters)
		{
			if (!Emitter || !Emitter->IsIn(&Copy) || Emitter->LODLevels.IsEmpty())
			{
				Error = TEXT("Cascade emitter missing, external or without LODs.");
				return false;
			}
			for (const UParticleLODLevel* LOD : Emitter->LODLevels)
			{
				if (!LOD || !LOD->IsIn(&Copy) || !LOD->RequiredModule || !LOD->RequiredModule->IsIn(&Copy)
					|| !LOD->SpawnModule || !LOD->SpawnModule->IsIn(&Copy))
				{
					Error = TEXT("Cannot isolate a Cascade LOD, required module or spawn module.");
					return false;
				}
				if (LOD->TypeDataModule && (!LOD->TypeDataModule->IsA<UParticleModuleTypeDataMesh>()
					|| !LOD->TypeDataModule->IsIn(&Copy)))
				{
					Error = TEXT("Only CPU sprites and meshes can be timed in isolation. Unsupported type: ")
						+ LOD->TypeDataModule->GetClass()->GetName();
					return false;
				}
				for (const UParticleModule* Module : LOD->Modules)
				{
					if (!Module || !Module->IsIn(&Copy) || (Module->bEnabled && NeedsScene(*Module)))
					{
						Error = TEXT("External, missing or scene-dependent Cascade module: ") + GetNameSafe(Module);
						return false;
					}
				}
			}
		}
		return true;
	}

	static double Median(const TArray<double>& Sorted)
	{
		const int32 N = Sorted.Num();
		return (Sorted[(N - 1) / 2] + Sorted[N / 2]) * 0.5;
	}

	struct FSide
	{
		FPreviewScene Scene{FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false)
			.SetTransactional(false).SetForceMipsResident(false).SetCreatePhysicsScene(false)};
		// FPreviewScene retains registered components and unregisters them on all exit paths.
		UParticleSystemComponent* Component = nullptr;
		TArray<double> Samples;
		int32 ActiveFrames = 0;
		int32 PeakParticles = 0;
		int64 TotalParticles = 0;

		bool Init(UParticleSystem& Asset, int32 Frames, FString& Error)
		{
			UParticleSystem* Copy = DuplicateObject<UParticleSystem>(&Asset, GetTransientPackage());
			if (!Copy)
			{
				Error = TEXT("Could not duplicate Cascade timing template.");
				return false;
			}
			Copy->ClearFlags(RF_Public | RF_Standalone | RF_Transactional);
			Copy->SetFlags(RF_Transient);
			if (!CheckCopy(*Copy, Error)) { return false; }
			// Rebuild non-serialized emitter offsets on both transient templates.
			Copy->bAllowManagedTicking = false;
			Copy->UpdateAllModuleLists();
			Copy->BuildEmitters();

			Samples.Reserve(Frames);
			Component = NewObject<UParticleSystemComponent>(GetTransientPackage(), NAME_None, RF_Transient);
			Component->SetAutoActivate(false);
			Component->bAutoDestroy = false;
			Component->bOverrideLODMethod = true;
			Component->LODMethod = PARTICLESYSTEMLODMETHOD_DirectSet;
			Component->bSkipUpdateDynamicDataDuringTick = true;
			Component->SetTemplate(Copy);
			Scene.AddComponent(Component, FTransform::Identity);
			if (!Component->IsRegistered() || !Component->FXSystem)
			{
				Error = TEXT("Preview world failed to register a Cascade FX system.");
				return false;
			}
			return true;
		}

		bool Start(int32 Seed, FString& Error)
		{
			Component->RandomStream.Initialize(Seed);
			Component->ActivateSystem(true);
			Component->SetLODLevel(0);
			Component->SetComponentTickEnabled(false);
			if (!Component->IsActive() || Component->IsTickManaged() || Component->GetCurrentLODIndex() != 0
				|| Component->EmitterInstances.IsEmpty())
			{
				Error = TEXT("Could not activate an isolated LOD 0 Cascade simulation.");
				return false;
			}
			return true;
		}

		void Step(float Delta, bool bRecord)
		{
			// A null tick function forces synchronous compute and finalize on unmanaged PSCs.
			const uint64 Begin = FPlatformTime::Cycles64();
			Component->TickComponent(Delta, LEVELTICK_All, nullptr);
			const uint64 Elapsed = FPlatformTime::Cycles64() - Begin;
			if (!bRecord) { return; }
			Samples.Add(FPlatformTime::ToMilliseconds64(Elapsed));
			const int32 Count = Component->GetNumActiveParticles();
			ActiveFrames += Count > 0 ? 1 : 0;
			PeakParticles = FMath::Max(PeakParticles, Count);
			TotalParticles += Count;
		}

		double Output(FJsonObject& Result, const TCHAR* Key)
		{
			Samples.Sort();
			const double P95 = Samples[(95 * Samples.Num() - 1) / 100];
			const auto Stats = MakeShared<FJsonObject>();
			Stats->SetNumberField(TEXT("n"), Samples.Num());
			Stats->SetNumberField(TEXT("p50"), Median(Samples));
			Stats->SetNumberField(TEXT("p95"), P95);
			const auto Row = MakeShared<FJsonObject>();
			Row->SetObjectField(TEXT("cpuTickMs"), Stats);
			Row->SetNumberField(TEXT("activeFrames"), ActiveFrames);
			Row->SetNumberField(TEXT("peakActiveParticles"), PeakParticles);
			Row->SetNumberField(TEXT("meanActiveParticles"), double(TotalParticles) / Samples.Num());
			Result.SetObjectField(Key, Row);
			return P95;
		}
	};
}

bool VisualEffectAutoFlowCascade::Measure(UParticleSystem& Source, UParticleSystem& Candidate,
	int32 Frames, FJsonObject& Result, FString& Error)
{
	using namespace Timing;
	if (!IsInGameThread() || IsRunningCommandlet() || !FApp::CanEverRender() || GUsingNullRHI)
	{
		Error = TEXT("Use the rendering editor with -AutoFlowBatch -RenderOffscreen for Cascade CPU timing.");
		return false;
	}
	if (Frames < 30 || Frames > 600)
	{
		Error = TEXT("Cascade CPU timing requires 30 to 600 paired frames.");
		return false;
	}
	const float Delta = Source.SystemUpdateMode == EPSUM_FixedTime ? Source.UpdateTime_Delta : 1.0f / 60.0f;
	if (!FMath::IsFinite(Delta) || Delta <= 0 || Delta > 1 || Source.SystemUpdateMode != Candidate.SystemUpdateMode
		|| (Source.SystemUpdateMode == EPSUM_FixedTime && Candidate.UpdateTime_Delta != Delta)
		|| FMath::Max(Source.MinTimeBetweenTicks, Candidate.MinTimeBetweenTicks) > uint32(Delta * 1000))
	{
		Error = TEXT("Cascade timing requires matching simulation steps without skipped ticks.");
		return false;
	}

	FSide A, B;
	if (!A.Init(Source, Frames, Error) || !B.Init(Candidate, Frames, Error)) { return false; }
	constexpr int32 Warmup = 15;
	int32 Restarts = 0;
	TArray<double> Savings;
	Savings.Reserve(Frames);
	for (int32 Index = -Warmup; Index < Frames; ++Index)
	{
		// Rewind after warmup so the measured window includes short bursts. Repeat one-shots
		// on a shared schedule; a shorter candidate does not get additional activations.
		if (Index == 0)
		{
			A.Component->ResetParticles(true);
			B.Component->ResetParticles(true);
		}
		if (!A.Component->IsActive() && !B.Component->IsActive())
		{
			if (Index > 0) { ++Restarts; }
			const int32 Seed = 12345 + Index;
			if (!A.Start(Seed, Error) || !B.Start(Seed, Error)) { return false; }
		}
		const bool bAFirst = (Index % 2 == 0);
		(bAFirst ? A : B).Step(Delta, Index >= 0);
		(bAFirst ? B : A).Step(Delta, Index >= 0);
		if (Index >= 0) { Savings.Add(A.Samples.Last() - B.Samples.Last()); }
	}

	Result.SetStringField(TEXT("mode"), TEXT("CascadeCpuSimulation"));
	Result.SetStringField(TEXT("scope"), TEXT("LOD 0, isolated synchronous CPU TickComponent, alternating AB/BA. Excludes startup, render and GPU. Matched component seeds do not guarantee identical random draws."));
	Result.SetStringField(TEXT("approval"), TEXT("VFXArtistRequired"));
	Result.SetNumberField(TEXT("frames"), Frames);
	Result.SetNumberField(TEXT("warmup"), Warmup);
	Result.SetNumberField(TEXT("fixedStepSeconds"), Delta);
	Result.SetNumberField(TEXT("restartCount"), Restarts);
	const double Base = A.Output(Result, TEXT("baseline"));
	const double Test = B.Output(Result, TEXT("candidate"));
	if (!A.ActiveFrames || !B.ActiveFrames || Base <= 0 || Test <= 0)
	{
		Error = TEXT("No measurable Cascade workload on one or both sides. Check spawn, detail mode and duration.");
		return false;
	}
	Savings.Sort();
	const double Center = Median(Savings);
	for (double& Value : Savings) { Value = FMath::Abs(Value - Center); }
	Savings.Sort();
	Result.SetNumberField(TEXT("savedMs"), Base - Test);
	Result.SetNumberField(TEXT("savedPercent"), 100.0 * (Base - Test) / Base);
	Result.SetNumberField(TEXT("pairedMedianSavedMs"), Center);
	Result.SetNumberField(TEXT("pairedMadMs"), Median(Savings));
	return true;
}
