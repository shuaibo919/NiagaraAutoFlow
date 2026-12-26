#include "VisualEffectAutoFlowCascadeOps.h"

#include "Distributions/DistributionFloatConstant.h"
#include "Distributions/DistributionFloatUniform.h"
#include "Dom/JsonObject.h"
#include "Materials/MaterialInterface.h"
#include "Particles/Lifetime/ParticleModuleLifetime.h"
#include "Particles/ParticleEmitter.h"
#include "Particles/ParticleLODLevel.h"
#include "Particles/ParticleModuleRequired.h"
#include "Particles/ParticleSystem.h"
#include "Particles/Spawn/ParticleModuleSpawn.h"
#include "Particles/TypeData/ParticleModuleTypeDataGpu.h"

namespace VisualEffectAutoFlowCascade
{
	namespace
	{
		using FObject = TSharedRef<FJsonObject>;
		using FValues = TArray<TSharedPtr<FJsonValue>>;
		const TCHAR* const SortModes[] = { TEXT("None"), TEXT("ViewProjDepth"), TEXT("DistanceToView"), TEXT("AgeOldestFirst"), TEXT("AgeNewestFirst") };
		static_assert(UE_ARRAY_COUNT(SortModes) == PSORTMODE_MAX);

		FObject Append(FValues& Rows)
		{
			const FObject Row = MakeShared<FJsonObject>();
			Rows.Add(MakeShared<FJsonValueObject>(Row));
			return Row;
		}

		// LODValidity alone does not detect references from a second emitter at the same LOD.
		struct FOwnership
		{
			TMap<const UObject*, int32> References;
			bool bLocal = true;

			explicit FOwnership(UParticleSystem& System)
			{
				auto Track = [&](const UObject* Object)
				{
					if (!Object || !Object->IsIn(&System) || Object->IsTemplate()) { bLocal = false; }
					else { ++References.FindOrAdd(Object); }
				};
				for (UParticleEmitter* Emitter : System.Emitters)
				{
					Track(Emitter);
					if (!Emitter) { continue; }
					for (UParticleLODLevel* Level : Emitter->LODLevels)
					{
						Track(Level);
						if (!Level) { continue; }
						Track(Level->RequiredModule);
						Track(Level->SpawnModule);
						if (Level->TypeDataModule) { Track(Level->TypeDataModule); }
						for (UParticleModule* Module : Level->Modules) { Track(Module); }
					}
				}
			}

			bool Writable(UParticleModule* Module, int32 Index) const
			{
				return bLocal && Module && Module->bEnabled && Module->bEditable && References.FindRef(Module) == 1
					&& Index < 8 && Module->LODValidity == (1u << Index);
			}
		};

		// Only edit distributions owned by the module. Never bake runtime parameters or curves into constants.
		bool SimpleRange(const FRawDistributionFloat& Raw, float& Low, float& High)
		{
			const UDistributionFloat* Dist = Raw.Distribution;
			if (!Dist || (Dist->GetClass() != UDistributionFloatConstant::StaticClass()
				&& Dist->GetClass() != UDistributionFloatUniform::StaticClass())) { return false; }
			Dist->GetOutRange(Low, High);
			return FMath::IsFinite(Low) && FMath::IsFinite(High) && Low >= 0 && High >= Low;
		}

		bool CanScale(const FRawDistributionFloat& Raw, UParticleModule& Module)
		{
			float Low, High;
			return SimpleRange(Raw, Low, High) && High > 0 && Raw.Distribution->IsIn(&Module) && !Raw.Distribution->IsTemplate();
		}

		FObject Range(const FRawDistributionFloat& Raw)
		{
			const FObject Json = MakeShared<FJsonObject>();
			if (const UDistributionFloat* Dist = Raw.Distribution)
			{
				Json->SetStringField(TEXT("distribution"), Dist->GetClass()->GetName());
				float Low, High;
				Dist->GetOutRange(Low, High);
				if (FMath::IsFinite(Low) && FMath::IsFinite(High))
				{
					Json->SetNumberField(TEXT("min"), Low);
					Json->SetNumberField(TEXT("max"), High);
				}
			}
			return Json;
		}

		UParticleModuleLifetime* LifetimeModule(UParticleLODLevel& Level)
		{
			UParticleModuleLifetime* Found = nullptr;
			for (UParticleModule* Module : Level.Modules)
			{
				if (auto* Lifetime = Cast<UParticleModuleLifetime>(Module); Lifetime && Lifetime->bEnabled)
				{
					if (Found) { return nullptr; }
					Found = Lifetime;
				}
			}
			return Found;
		}

		void AddTargets(FValues& Targets, const FOwnership& Ownership, UParticleLODLevel& Level, int32 EmitterIndex, int32 LODIndex)
		{
			if (!Level.bEnabled || Level.Level != LODIndex) { return; }
			auto Add = [&](const TCHAR* Op, const TCHAR* Hint)
			{
				const FObject Row = Append(Targets);
				Row->SetStringField(TEXT("op"), Op);
				Row->SetNumberField(TEXT("emitterIndex"), EmitterIndex);
				Row->SetNumberField(TEXT("lodIndex"), LODIndex);
				Row->SetStringField(TEXT("hint"), Hint);
				return Row;
			};
			UParticleModuleSpawn* Spawn = Level.SpawnModule;
			if (Ownership.Writable(Spawn, LODIndex))
			{
				float Low, High;
				if (Spawn->Rate.Distribution && (!SimpleRange(Spawn->Rate, Low, High) || High > 0) && CanScale(Spawn->RateScale, *Spawn)
					&& Spawn->RateScale.Distribution != Spawn->Rate.Distribution
					&& Spawn->RateScale.Distribution != Spawn->BurstScale.Distribution)
				{
					Add(TEXT("ScaleSpawnRate"), TEXT("Multiply RateScale by (0,1]. Check sustained density; bursts are independent."));
				}
				if (Spawn->BurstList.ContainsByPredicate([](const FParticleBurst& Burst) { return Burst.Count > 1; }))
				{
					Add(TEXT("ScaleBurstCount"), TEXT("Multiply burst counts by (0,1]. Keep positive counts at least one and preserve timing."));
				}
			}
			auto* Lifetime = LifetimeModule(Level);
			if (Ownership.Writable(Lifetime, LODIndex) && CanScale(Lifetime->Lifetime, *Lifetime))
			{
				Add(TEXT("ScaleLifetime"), TEXT("Multiply lifetime seconds by (0,1]. Check fade, trail length and death events."));
			}
			if (Ownership.Writable(Level.RequiredModule, LODIndex))
			{
				if (!Level.TypeDataModule)
				{
					Add(TEXT("SetMaxDrawCount"), TEXT("Positive integer draw cap for CPU sprites. Does not reduce simulation cost."));
				}
				FValues Choices;
				for (const TCHAR* Choice : SortModes) { Choices.Add(MakeShared<FJsonValueString>(Choice)); }
				Add(TEXT("SetSortMode"), TEXT("Check translucent overlap from multiple angles."))->SetArrayField(TEXT("choices"), Choices);
			}
		}
	}

	TSharedRef<FJsonObject> Describe(UParticleSystem& System)
	{
		const FObject Result = MakeShared<FJsonObject>();
		const FOwnership Ownership(System);
		Result->SetBoolField(TEXT("localModuleGraph"), Ownership.bLocal);
		Result->SetNumberField(TEXT("warmupSeconds"), System.WarmupTime);
		Result->SetBoolField(TEXT("fixedBounds"), System.bUseFixedRelativeBoundingBox);
		Result->SetStringField(TEXT("estimateScope"), TEXT("Steady rate only: max(rate) * max(rate scale) * max(lifetime). Excludes bursts, events, loop timing, runtime overrides and global scaling. Not measured particle counts or timings."));
		Result->SetStringField(TEXT("lodMethod"), System.LODMethod == PARTICLESYSTEMLODMETHOD_DirectSet ? TEXT("DirectSet")
			: System.LODMethod == PARTICLESYSTEMLODMETHOD_Automatic ? TEXT("Automatic") : TEXT("ActivateAutomatic"));
		FValues Emitters, Targets, Distances;
		for (int32 Index = 0; Index < System.LODDistances.Num(); ++Index)
		{
			Distances.Add(MakeShared<FJsonValueNumber>(System.LODDistances[Index]));
			if (Index > 0 && Ownership.bLocal && System.LODMethod != PARTICLESYSTEMLODMETHOD_DirectSet
				&& System.Emitters.ContainsByPredicate([Index](const TObjectPtr<UParticleEmitter>& Emitter)
					{ return Emitter && Emitter->LODLevels.IsValidIndex(Index); }))
			{
				const FObject Target = Append(Targets);
				Target->SetStringField(TEXT("op"), TEXT("SetLODDistance"));
				Target->SetNumberField(TEXT("lodIndex"), Index);
				Target->SetStringField(TEXT("hint"), TEXT("Distance in cm. Keep thresholds strictly increasing; check the transition in scene."));
			}
		}
		Result->SetArrayField(TEXT("lodDistancesCm"), Distances);
		for (int32 I = 0; I < System.Emitters.Num(); ++I)
		{
			UParticleEmitter* Emitter = System.Emitters[I];
			if (!Emitter) { continue; }
			const FObject E = Append(Emitters);
			E->SetNumberField(TEXT("emitterIndex"), I);
			E->SetStringField(TEXT("name"), Emitter->EmitterName.ToString());
			FValues Levels;
			for (int32 J = 0; J < Emitter->LODLevels.Num(); ++J)
			{
				UParticleLODLevel* Level = Emitter->LODLevels[J];
				if (!Level) { continue; }
				const FObject L = Append(Levels);
				L->SetNumberField(TEXT("lodIndex"), J);
				L->SetBoolField(TEXT("enabled"), Level->bEnabled);
				L->SetBoolField(TEXT("gpu"), Level->TypeDataModule && Level->TypeDataModule->IsA<UParticleModuleTypeDataGpu>());
				L->SetStringField(TEXT("type"), Level->TypeDataModule ? Level->TypeDataModule->GetClass()->GetName() : TEXT("Sprite"));
				L->SetNumberField(TEXT("cachedPeakActiveParticles"), Level->PeakActiveParticles);
				if (const UParticleModuleRequired* Required = Level->RequiredModule)
				{
					L->SetStringField(TEXT("material"), GetPathNameSafe(Required->Material.Get()));
					L->SetNumberField(TEXT("durationSeconds"), Required->EmitterDuration);
					L->SetNumberField(TEXT("loops"), Required->EmitterLoops);
					L->SetNumberField(TEXT("maxDrawCount"), Required->bUseMaxDrawCount ? Required->MaxDrawCount : -1);
					const int32 Mode = Required->SortMode.GetIntValue();
					L->SetStringField(TEXT("sortMode"), Mode < PSORTMODE_MAX ? SortModes[Mode] : TEXT("Unknown"));
				}
				if (const UParticleModuleSpawn* Spawn = Level->SpawnModule)
				{
					L->SetObjectField(TEXT("ratePerSecond"), Range(Spawn->Rate));
					L->SetObjectField(TEXT("rateScale"), Range(Spawn->RateScale));
					L->SetObjectField(TEXT("burstScale"), Range(Spawn->BurstScale));
					const auto* Life = LifetimeModule(*Level);
					float Low, RateMax, ScaleMax, LifeMax;
					if (Level->bEnabled && Spawn->bEnabled && Life
						&& SimpleRange(Spawn->Rate, Low, RateMax) && SimpleRange(Spawn->RateScale, Low, ScaleMax)
						&& SimpleRange(Life->Lifetime, Low, LifeMax) && Low > 0)
					{
						L->SetNumberField(TEXT("estimatedSteadyParticles"), static_cast<double>(RateMax) * ScaleMax * LifeMax);
					}
					FValues Bursts;
					for (const FParticleBurst& Burst : Spawn->BurstList)
					{
						const FObject Entry = Append(Bursts);
						Entry->SetNumberField(TEXT("time"), Burst.Time);
						Entry->SetNumberField(TEXT("count"), Burst.Count);
						Entry->SetNumberField(TEXT("countLow"), Burst.CountLow);
					}
					L->SetArrayField(TEXT("bursts"), Bursts);
				}
				FValues Modules;
				for (UParticleModule* Module : Level->Modules)
				{
					if (!Module) { continue; }
					const FObject M = Append(Modules);
					M->SetStringField(TEXT("type"), Module->GetClass()->GetName());
					M->SetBoolField(TEXT("enabled"), Module->bEnabled);
					M->SetBoolField(TEXT("spawn"), Module->bSpawnModule);
					M->SetBoolField(TEXT("update"), Module->bUpdateModule);
					if (const auto* Lifetime = Cast<UParticleModuleLifetime>(Module))
					{
						M->SetObjectField(TEXT("lifetimeSeconds"), Range(Lifetime->Lifetime));
					}
				}
				L->SetArrayField(TEXT("modules"), Modules);
				AddTargets(Targets, Ownership, *Level, I, J);
			}
			E->SetArrayField(TEXT("lods"), Levels);
		}
		Result->SetArrayField(TEXT("emitters"), Emitters);
		Result->SetArrayField(TEXT("targets"), Targets);
		return Result;
	}

	namespace
	{
		bool ReadIndex(const FJsonObject& Op, const TCHAR* Key, int32& Index)
		{
			double Number = 0;
			if (!Op.HasTypedField<EJson::Number>(Key) || !Op.TryGetNumberField(Key, Number)
				|| !FMath::IsFinite(Number) || Number < 0 || Number > MAX_int32 || Number != static_cast<int32>(Number)) { return false; }
			Index = static_cast<int32>(Number);
			return true;
		}

		bool Scale(FRawDistributionFloat& Raw, double Factor)
		{
			float Low, High;
			Raw.Distribution->GetOutRange(Low, High);
			const float NewLow = static_cast<float>(Low * Factor);
			const float NewHigh = static_cast<float>(High * Factor);
			if (NewHigh <= 0 || (Low > 0 && NewLow <= 0) || (Low == NewLow && High == NewHigh)) { return false; }
			if (auto* Constant = Cast<UDistributionFloatConstant>(Raw.Distribution))
			{
				Constant->Constant = NewHigh;
			}
			else
			{
				auto* Uniform = CastChecked<UDistributionFloatUniform>(Raw.Distribution);
				Uniform->Min = NewLow;
				Uniform->Max = NewHigh;
			}
			Raw.Distribution->bIsDirty = true;
			Raw.Initialize();
			return true;
		}

		bool Edit(UParticleSystem& Candidate, const FString& Op, int32 EmitterIndex, int32 LODIndex, const FJsonValue& Value)
		{
			if (Op == TEXT("SetSortMode"))
			{
				if (Value.Type != EJson::String) { return false; }
				auto& Sort = Candidate.Emitters[EmitterIndex]->LODLevels[LODIndex]->RequiredModule->SortMode;
				for (int32 I = 0; I < PSORTMODE_MAX; ++I)
				{
					if (Value.AsString() == SortModes[I] && static_cast<int32>(Sort.GetValue()) != I)
					{
						Sort = static_cast<EParticleSortMode>(I);
						return true;
					}
				}
				return false;
			}
			if (Value.Type != EJson::Number) { return false; }
			const double Number = Value.AsNumber();
			if (!FMath::IsFinite(Number) || Number <= 0) { return false; }
			if (Op == TEXT("SetLODDistance"))
			{
				if (Number > MAX_flt || Candidate.LODDistances[LODIndex] == static_cast<float>(Number)) { return false; }
				Candidate.LODDistances[LODIndex] = static_cast<float>(Number);
				return true;
			}
			UParticleLODLevel& Level = *Candidate.Emitters[EmitterIndex]->LODLevels[LODIndex];
			if (Op == TEXT("SetMaxDrawCount"))
			{
				auto& Required = *Level.RequiredModule;
				if (Number > MAX_int32 || Number != static_cast<int32>(Number)
					|| (Required.bUseMaxDrawCount && Number == Required.MaxDrawCount)) { return false; }
				Required.bUseMaxDrawCount = true;
				Required.MaxDrawCount = static_cast<int32>(Number);
				return true;
			}
			if (Number > 1) { return false; }
			if (Op == TEXT("ScaleSpawnRate")) { return Scale(Level.SpawnModule->RateScale, Number); }
			if (Op == TEXT("ScaleLifetime")) { return Scale(LifetimeModule(Level)->Lifetime, Number); }
			if (Op != TEXT("ScaleBurstCount")) { return false; }
			bool bChanged = false;
			for (FParticleBurst& Burst : Level.SpawnModule->BurstList)
			{
				for (int32* Count : { &Burst.Count, &Burst.CountLow })
				{
					if (*Count <= 0) { continue; }
					const int32 NewCount = FMath::Max(1, FMath::RoundToInt32(*Count * Number));
					bChanged |= NewCount != *Count;
					*Count = NewCount;
				}
			}
			return bChanged;
		}
	}

	bool Apply(UParticleSystem& Source, UParticleSystem& Candidate, const FValues& Operations, FString& Error)
	{
		if (&Source == &Candidate || Source.GetOutermost() == Candidate.GetOutermost()
			|| Source.Emitters.Num() != Candidate.Emitters.Num() || Operations.IsEmpty() || Operations.Num() > 64)
		{
			Error = TEXT("Expected an isolated Cascade duplicate and 1-64 operations.");
			return false;
		}
		// Resolve on both objects: duplication must not turn an inherited or externally
		// owned source module into a writable target.
		const auto Original = Describe(Source);
		const auto Copy = Describe(Candidate);
		TSet<FString> Edited;
		for (int32 Step = 0; Step < Operations.Num(); ++Step)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			Error = FString::Printf(TEXT("Cascade operation %d has invalid fields or indices."), Step + 1);
			if (!Operations[Step] || !Operations[Step]->TryGetObject(Object) || !Object || !*Object) { return false; }
			const auto& Action = **Object;
			FString Op;
			int32 EmitterIndex = INDEX_NONE, LODIndex = INDEX_NONE;
			if (!Action.TryGetStringField(TEXT("op"), Op) || !ReadIndex(Action, TEXT("lodIndex"), LODIndex)
				|| !Action.HasField(TEXT("value"))) { return false; }
			const bool bSystem = Op == TEXT("SetLODDistance");
			if (Action.Values.Num() != (bSystem ? 3 : 4)
				|| (!bSystem && !ReadIndex(Action, TEXT("emitterIndex"), EmitterIndex))) { return false; }

			const FString Key = FString::Printf(TEXT("%s/%d/%d"), *Op, EmitterIndex, LODIndex);
			auto Matches = [&](const TSharedPtr<FJsonValue>& Entry)
			{
				const auto& Target = Entry->AsObject();
				return Target->GetStringField(TEXT("op")) == Op && Target->GetIntegerField(TEXT("lodIndex")) == LODIndex
					&& (bSystem || Target->GetIntegerField(TEXT("emitterIndex")) == EmitterIndex);
			};
			if (Edited.Contains(Key) || !Original->GetArrayField(TEXT("targets")).ContainsByPredicate(Matches)
				|| !Copy->GetArrayField(TEXT("targets")).ContainsByPredicate(Matches))
			{
				Error = TEXT("Repeated, shared or unavailable Cascade target: ") + Key;
				return false;
			}
			const auto Value = Action.TryGetField(TEXT("value"));
			if (!Value || !Edit(Candidate, Op, EmitterIndex, LODIndex, *Value))
			{
				Error = TEXT("Invalid value or unchanged Cascade target: ") + Key;
				return false;
			}
			Edited.Add(Key);
		}
		for (int32 I = 1; I < Candidate.LODDistances.Num(); ++I)
		{
			if (!(Candidate.LODDistances[I] > Candidate.LODDistances[I - 1]))
			{
				Error = TEXT("Cascade LOD distances must increase strictly.");
				return false;
			}
		}
		Candidate.UpdateAllModuleLists();
		Candidate.BuildEmitters();
		Error.Reset();
		return true;
	}
}
