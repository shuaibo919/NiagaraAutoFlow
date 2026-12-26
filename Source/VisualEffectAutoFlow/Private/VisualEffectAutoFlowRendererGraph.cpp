#include "VisualEffectAutoFlowRendererGraph.h"

#include "Dom/JsonObject.h"
#include "NiagaraDataSetCompiledData.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "UObject/UnrealType.h"

namespace VisualEffectAutoFlowRendererGraph
{
	using FSlot = UNiagaraRendererProperties;
	using FSprite = UNiagaraSpriteRendererProperties;
	using FMesh = UNiagaraMeshRendererProperties;
	using FBinding = FNiagaraVariableAttributeBinding;
	using FLayout = FNiagaraDataSetCompiledData;
	using FValues = TArray<TSharedPtr<FJsonValue>>;

	static bool Fail(FString& Error, const TCHAR* Why)
	{
		Error = Why;
		return false;
	}

	static FSlot* Resolve(UNiagaraSystem& System, const FNiagaraEmitterHandle& Handle, int32 Index)
	{
		const auto* Data = Handle.GetEmitterData();
		if (!Handle.GetIsEnabled() || !Data || !Data->GetRenderers().IsValidIndex(Index)) { return nullptr; }
		auto* Slot = Data->GetRenderers()[Index];
		if (!Slot || !Slot->GetIsEnabled() || !Slot->IsIn(&System) || Slot->GetEmitterData() != Data
			|| Slot->GetCurrentSourceMode() != ENiagaraRendererSourceDataMode::Particles) { return nullptr; }
		return Slot->IsA<FSprite>() || Slot->IsA<FMesh>() ? Slot : nullptr;
	}

	static const FLayout* Compiled(const UNiagaraSystem& System, int32 Index)
	{
		const auto& CompiledData = System.GetEmitterCompiledData();
		return CompiledData.IsValidIndex(Index) ? &CompiledData[Index]->DataSetCompiledData : nullptr;
	}

	// Only these renderer inputs can be redirected. Never expose material parameters,
	// renderer visibility, previous-frame cache fields or user variable overrides.
	template<class T>
	static TMap<FString, FBinding*> Inputs(T& R)
	{
		TMap<FString, FBinding*> Result {
			{TEXT("Position"), &R.PositionBinding}, {TEXT("Color"), &R.ColorBinding},
			{TEXT("Velocity"), &R.VelocityBinding}, {TEXT("CameraOffset"), &R.CameraOffsetBinding},
			{TEXT("SubImageIndex"), &R.SubImageIndexBinding}, {TEXT("CustomSorting"), &R.CustomSortingBinding},
			{TEXT("NormalizedAge"), &R.NormalizedAgeBinding}
		};
		if constexpr (std::is_same_v<T, FSprite>)
		{
			Result.Add(TEXT("SpriteSize"), &R.SpriteSizeBinding);
			Result.Add(TEXT("SpriteRotation"), &R.SpriteRotationBinding);
			Result.Add(TEXT("SpriteFacing"), &R.SpriteFacingBinding);
			Result.Add(TEXT("SpriteAlignment"), &R.SpriteAlignmentBinding);
			Result.Add(TEXT("UVScale"), &R.UVScaleBinding);
			Result.Add(TEXT("PivotOffset"), &R.PivotOffsetBinding);
		}
		else
		{
			Result.Add(TEXT("Scale"), &R.ScaleBinding);
			Result.Add(TEXT("MeshOrientation"), &R.MeshOrientationBinding);
		}
		return Result;
	}

	static FString ParticleName(const FNiagaraVariableBase& Variable)
	{
		const FString Name = Variable.GetName().ToString();
		return Name.StartsWith(TEXT("Particles.")) ? Name : TEXT("Particles.") + Name;
	}

	static TArray<FString> Compatible(const FBinding& Binding, const FLayout* Data)
	{
		TArray<FString> Names;
		if (!Data || !Binding.IsParticleBinding() || !Binding.GetType().IsValid()) { return Names; }
		for (const FNiagaraVariableBase& Var : Data->Variables)
		{
			if (Var.GetType() != Binding.GetType()) { continue; }
			const FString Name = ParticleName(Var);
			if (!Name.StartsWith(TEXT("Particles.Previous.")) && Name.Len() < NAME_SIZE) { Names.AddUnique(Name); }
		}
		return Names;
	}

	template<class T>
	static void Snapshot(T& R, const FLayout* Data, FJsonObject& Entry, FJsonObject& Choices)
	{
		auto Props = MakeShared<FJsonObject>();
		auto Enum = [&](const TCHAR* Key, auto Field)
		{
			const UEnum* Type = StaticEnum<decltype(Field)>();
			Props->SetStringField(Key, Type->GetNameStringByValue(int64(Field)));
			if (!Choices.HasField(Key))
			{
				FValues Names;
				for (int32 I = 0; I < Type->NumEnums(); ++I)
				{
					const FString Name = Type->GetNameStringByIndex(I);
					if (!Name.EndsWith(TEXT("_MAX"))) { Names.Add(MakeShared<FJsonValueString>(Name)); }
				}
				Choices.SetArrayField(Key, MoveTemp(Names));
			}
		};
		Enum(TEXT("sortMode"), R.SortMode);
		Enum(TEXT("sortPrecision"), R.SortPrecision);
		Enum(TEXT("motionVectors"), R.MotionVectorSetting);
		Props->SetBoolField(TEXT("castShadows"), R.bCastShadows);
		FValues Distance;
		if (R.bEnableCameraDistanceCulling)
		{
			Distance.Add(MakeShared<FJsonValueNumber>(R.MinCameraDistance));
			Distance.Add(MakeShared<FJsonValueNumber>(R.MaxCameraDistance));
		}
		Props->SetArrayField(TEXT("cameraDistance"), MoveTemp(Distance));
		if constexpr (std::is_same_v<T, FSprite>)
		{
			Entry.SetStringField(TEXT("type"), TEXT("Sprite"));
			Enum(TEXT("alignment"), R.Alignment);
			Enum(TEXT("facingMode"), R.FacingMode);
			Enum(TEXT("pixelCoverageMode"), R.PixelCoverageMode);
			Props->SetNumberField(TEXT("pixelCoverageBlend"), R.PixelCoverageBlend);
		}
		else
		{
			Entry.SetStringField(TEXT("type"), TEXT("Mesh"));
			Enum(TEXT("meshFacingMode"), R.FacingMode);
			Props->SetBoolField(TEXT("frustumCulling"), R.bEnableFrustumCulling);
		}
		Entry.SetObjectField(TEXT("properties"), Props);
		auto Bindings = MakeShared<FJsonObject>();
		for (const auto& Pair : Inputs(R))
		{
			const auto& Binding = *Pair.Value;
			if (!Binding.IsParticleBinding() || !Binding.GetType().IsValid()) { continue; }
			auto Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("attribute"), Binding.GetParamMapBindableVariable().GetName().ToString());
			Row->SetStringField(TEXT("type"), Binding.GetType().GetName());
			FValues Attributes;
			for (const auto& Name : Compatible(Binding, Data)) { Attributes.Add(MakeShared<FJsonValueString>(Name)); }
			Row->SetArrayField(TEXT("compatible"), MoveTemp(Attributes));
			Bindings->SetObjectField(Pair.Key, Row);
		}
		Entry.SetObjectField(TEXT("bindings"), Bindings);
	}

	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System)
	{
		auto Result = MakeShared<FJsonObject>();
		auto Choices = MakeShared<FJsonObject>();
		FValues Renderers;
		const auto& Handles = System.GetEmitterHandles();
		for (int32 I = 0; I < Handles.Num(); ++I)
		{
			const auto& Handle = Handles[I];
			const auto* Data = Handle.GetEmitterData();
			if (!Data || !Handle.GetIsEnabled()) { continue; }
			for (int32 J = 0; J < Data->GetRenderers().Num(); ++J)
			{
				FSlot* Slot = Resolve(System, Handle, J);
				if (!Slot) { continue; }
				auto Entry = MakeShared<FJsonObject>();
				Entry->SetStringField(TEXT("emitterId"), Handle.GetId().ToString(EGuidFormats::Digits));
				Entry->SetNumberField(TEXT("rendererIndex"), J);
				if (auto* Sprite = Cast<FSprite>(Slot)) { Snapshot(*Sprite, Compiled(System, I), *Entry, *Choices); }
				else { Snapshot(*CastChecked<FMesh>(Slot), Compiled(System, I), *Entry, *Choices); }
				Renderers.Add(MakeShared<FJsonValueObject>(Entry));
			}
		}
		Result->SetArrayField(TEXT("renderers"), MoveTemp(Renderers));
		Result->SetObjectField(TEXT("choices"), Choices);
		Result->SetStringField(TEXT("scope"), TEXT("SetRenderer uses property and value. cameraDistance is [minCm,maxCm] or [] for off. "
			"BindAttribute uses binding and attribute from compatible. Preserve readability, motion and intended viewing distance."));
		return Result;
	}

	// UE's renderer editor uses the specific member to refresh binding caches and
	// request compilation. Only a statically selected property reaches this helper.
	template<class F>
	static bool Commit(FSlot& Slot, FName Member, bool bSame, bool bVerify, FString& Error, F Change)
	{
		if (bVerify) { return bSame || Fail(Error, TEXT("Renderer readback differs from the reviewed action.")); }
		if (bSame) { return Fail(Error, TEXT("No change to renderer or particle binding.")); }
		FProperty* Property = FindFProperty<FProperty>(Slot.GetClass(), Member);
		if (!Property) { return Fail(Error, TEXT("Renderer member unavailable on this engine.")); }
		Slot.Modify();
		Slot.PreEditChange(Property);
		Change();
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		Slot.PostEditChangeProperty(Event);
		return true;
	}

	template<class T>
	static bool Edit(T& R, const FLayout* Data, const FJsonObject& Action, bool bVerify, FString& Error)
	{
		FString Key, Op;
		if (!Action.TryGetStringField(TEXT("op"), Op) || Action.Values.Num() != 5) { return Fail(Error, TEXT("Expected one renderer action with exactly five fields.")); }
		if (Op == TEXT("BindAttribute"))
		{
			FString Name;
			if (!Action.TryGetStringField(TEXT("binding"), Key) || !Action.TryGetStringField(TEXT("attribute"), Name))
			{
				return Fail(Error, TEXT("Specify binding and attribute."));
			}
			auto* Binding = Inputs(R).FindRef(Key);
			if (!Binding || !Compatible(*Binding, Data).Contains(Name))
			{
				return Fail(Error, TEXT("Expected an existing, compiled Particles attribute with the exact renderer input type."));
			}
			const auto IsBound = [&]() { return Binding->IsParticleBinding() && Binding->GetParamMapBindableVariable().GetName() == FName(*Name); };
			if (!Commit(R, FName(*(Key + TEXT("Binding"))), IsBound(), bVerify, Error, [&]()
			{
				Binding->SetValue(FName(*Name), R.GetOuterEmitterBase(), R.GetCurrentSourceMode());
			})) { return false; }
			return IsBound() || Fail(Error, TEXT("Failed to bind the requested particle attribute."));
		}

		const auto Value = Action.TryGetField(TEXT("value"));
		if (Op != TEXT("SetRenderer") || !Value || !Action.TryGetStringField(TEXT("property"), Key))
		{
			return Fail(Error, TEXT("Specify SetRenderer, property and value."));
		}
		auto Enum = [&](auto& Field, FName Member)
		{
			using E = std::remove_reference_t<decltype(Field)>;
			const UEnum* Type = StaticEnum<E>();
			FString Name;
			if (Value->Type == EJson::String && Value->TryGetString(Name) && !Name.EndsWith(TEXT("_MAX")))
			{
				for (int32 I = 0; I < Type->NumEnums(); ++I)
				{
					if (Name.Equals(Type->GetNameStringByIndex(I), ESearchCase::CaseSensitive))
					{
						const E Next = static_cast<E>(Type->GetValueByIndex(I));
						return Commit(R, Member, Field == Next, bVerify, Error, [&]() { Field = Next; });
					}
				}
			}
			return Fail(Error, TEXT("Unknown renderer enum choice. Use a name from choices."));
		};
		if (Key == TEXT("sortMode")) { return Enum(R.SortMode, GET_MEMBER_NAME_CHECKED(T, SortMode)); }
		if (Key == TEXT("sortPrecision"))
		{
			if (bVerify && R.SortMode == ENiagaraSortMode::None) { return Fail(Error, TEXT("Sort precision requires sorting.")); }
			return Enum(R.SortPrecision, GET_MEMBER_NAME_CHECKED(T, SortPrecision));
		}
		if (Key == TEXT("motionVectors")) { return Enum(R.MotionVectorSetting, GET_MEMBER_NAME_CHECKED(T, MotionVectorSetting)); }
		if (Key == TEXT("castShadows") && Value->Type == EJson::Boolean)
		{
			return Commit(R, TEXT("bCastShadows"), R.bCastShadows == Value->AsBool(), bVerify, Error, [&]() { R.bCastShadows = Value->AsBool(); });
		}
		if (Key == TEXT("cameraDistance"))
		{
			const FValues* Range = nullptr;
			if (!Value->TryGetArray(Range) || (Range->Num() != 2 && !Range->IsEmpty()))
			{
				return Fail(Error, TEXT("Expected cameraDistance = [minCm,maxCm] or [] for disabled."));
			}
			if (Range->IsEmpty())
			{
				return Commit(R, TEXT("bEnableCameraDistanceCulling"), !R.bEnableCameraDistanceCulling, bVerify, Error, [&]() { R.bEnableCameraDistanceCulling = false; });
			}
			if ((*Range)[0]->Type != EJson::Number || (*Range)[1]->Type != EJson::Number) { return Fail(Error, TEXT("Camera distances must be numeric.")); }
			const float Near = float((*Range)[0]->AsNumber()), Far = float((*Range)[1]->AsNumber());
			if (!FMath::IsFinite(Near) || !FMath::IsFinite(Far) || Near < 0 || Far <= Near || Far > 1.e9f)
			{
				return Fail(Error, TEXT("Invalid camera clipping range."));
			}
			return Commit(R, TEXT("bEnableCameraDistanceCulling"), R.bEnableCameraDistanceCulling && R.MinCameraDistance == Near
				&& R.MaxCameraDistance == Far, bVerify, Error, [&]()
			{
				R.bEnableCameraDistanceCulling = true;
				R.MinCameraDistance = Near;
				R.MaxCameraDistance = Far;
			});
		}
		if constexpr (std::is_same_v<T, FSprite>)
		{
			if (Key == TEXT("alignment")) { return Enum(R.Alignment, GET_MEMBER_NAME_CHECKED(T, Alignment)); }
			if (Key == TEXT("facingMode")) { return Enum(R.FacingMode, GET_MEMBER_NAME_CHECKED(T, FacingMode)); }
			if (Key == TEXT("pixelCoverageMode")) { return Enum(R.PixelCoverageMode, GET_MEMBER_NAME_CHECKED(T, PixelCoverageMode)); }
			if (Key == TEXT("pixelCoverageBlend") && Value->Type == EJson::Number)
			{
				const double Blend = Value->AsNumber();
				if (!FMath::IsFinite(Blend) || Blend < 0 || Blend > 1 || (bVerify && R.PixelCoverageMode == ENiagaraRendererPixelCoverageMode::Disabled))
				{
					return Fail(Error, TEXT("Expected coverage in [0,1] and an enabled coverage mode."));
				}
				return Commit(R, GET_MEMBER_NAME_CHECKED(T, PixelCoverageBlend), R.PixelCoverageBlend == float(Blend), bVerify, Error,
					[&]() { R.PixelCoverageBlend = float(Blend); });
			}
		}
		else
		{
			if (Key == TEXT("meshFacingMode")) { return Enum(R.FacingMode, GET_MEMBER_NAME_CHECKED(T, FacingMode)); }
			if (Key == TEXT("frustumCulling") && Value->Type == EJson::Boolean)
			{
				return Commit(R, TEXT("bEnableFrustumCulling"), R.bEnableFrustumCulling == Value->AsBool(), bVerify, Error,
					[&]() { R.bEnableFrustumCulling = Value->AsBool(); });
			}
		}
		return Fail(Error, TEXT("Unsupported renderer property or mismatched value type."));
	}

	static bool Execute(UNiagaraSystem& System, const FJsonObject& Action, bool bVerify, FString& Error)
	{
		FString Emitter;
		FGuid Id;
		double Index = -1;
		if (!Action.TryGetStringField(TEXT("emitterId"), Emitter) || !FGuid::ParseExact(Emitter, EGuidFormats::Digits, Id) || !Id.IsValid()
			|| !Action.HasTypedField<EJson::Number>(TEXT("rendererIndex")) || !Action.TryGetNumberField(TEXT("rendererIndex"), Index)
			|| !FMath::IsFinite(Index) || Index < 0 || Index > MAX_int32 || int32(Index) != Index)
		{
			return Fail(Error, TEXT("Specify a 32-digit emitterId and zero-based rendererIndex."));
		}
		const auto& Handles = System.GetEmitterHandles();
		const int32 I = Handles.IndexOfByPredicate([&](const FNiagaraEmitterHandle& H) { return H.GetId() == Id; });
		auto* Slot = Handles.IsValidIndex(I) ? Resolve(System, Handles[I], int32(Index)) : nullptr;
		if (!Slot) { return Fail(Error, TEXT("Expected an enabled system-local particle Sprite or Mesh renderer.")); }
		if (auto* Sprite = Cast<FSprite>(Slot)) { return Edit(*Sprite, Compiled(System, I), Action, bVerify, Error); }
		return Edit(*CastChecked<FMesh>(Slot), Compiled(System, I), Action, bVerify, Error);
	}

	bool Apply(UNiagaraSystem& System, const FJsonObject& Action, FString& Error)
	{
		return Execute(System, Action, false, Error);
	}

	bool Verify(UNiagaraSystem& System, const FJsonObject& Action, FString& Error)
	{
		return Execute(System, Action, true, Error);
	}
}
