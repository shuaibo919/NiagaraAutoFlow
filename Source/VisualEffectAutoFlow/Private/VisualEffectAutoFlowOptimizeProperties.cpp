#include "VisualEffectAutoFlowOptimizeProperties.h"

#include "Dom/JsonObject.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraScriptSourceBase.h"
#include "NiagaraSystem.h"
#include "UObject/EnumProperty.h"
#include "UObject/UnrealType.h"

namespace VisualEffectAutoFlowOptimizeProperties
{
	using FValues = TArray<TSharedPtr<FJsonValue>>;

	// Only existing local properties. Never follow a UObject reference or edit material,
	// script, data interface, source-mode, activation or visibility bindings.
	static const TSet<FName>& Allowed(const FString& Op)
	{
		static const TSet<FName> System {
			TEXT("bBakeOutRapidIteration"), TEXT("bCompressAttributes"), TEXT("bTrimAttributes"), TEXT("bDisableDebugSwitches"),
			TEXT("bRequireCurrentFrameData"), TEXT("bFixedBounds"), TEXT("FixedBounds"), TEXT("bDeterminism"), TEXT("RandomSeed"),
			TEXT("bFixedTickDelta"), TEXT("FixedTickDeltaTime"), TEXT("WarmupTickCount"), TEXT("WarmupTickDelta"),
			TEXT("bOverrideCastShadow"), TEXT("bCastShadow"), TEXT("bOverrideReceivesDecals"), TEXT("bReceivesDecals"),
			TEXT("bOverrideRenderCustomDepth"), TEXT("bRenderCustomDepth")
		};
		static const TSet<FName> Emitter {
			TEXT("bLocalSpace"), TEXT("bDeterminism"), TEXT("RandomSeed"), TEXT("InterpolatedSpawnMode"), TEXT("SimTarget"),
			TEXT("CalculateBoundsMode"), TEXT("FixedBounds"), TEXT("bRequiresPersistentIDs"), TEXT("MaxGPUParticlesSpawnPerFrame"),
			TEXT("AllocationMode"), TEXT("PreAllocationCount")
		};
		static const TSet<FName> Renderer {
			TEXT("MotionVectorSetting"), TEXT("bAllowInCullProxies"), TEXT("bCastShadows"), TEXT("SortOrderHint"),
			TEXT("SortMode"), TEXT("SortPrecision"), TEXT("GpuTranslucentLatency"), TEXT("bSortOnlyWhenTranslucent"),
			TEXT("bEnableFrustumCulling"), TEXT("MeshBoundsScale"), TEXT("bEnableCameraDistanceCulling"),
			TEXT("MinCameraDistance"), TEXT("MaxCameraDistance"), TEXT("bSubImageBlend"), TEXT("SubImageSize"),
			TEXT("PixelCoverageMode"), TEXT("PixelCoverageBlend"), TEXT("Alignment"), TEXT("FacingMode"),
			TEXT("MinFacingCameraBlendDistance"), TEXT("MaxFacingCameraBlendDistance"), TEXT("PivotInUVSpace"),
			TEXT("bUseGPUInit"), TEXT("bEnableAccurateGeometry"), TEXT("bUseGeometryNormals"), TEXT("MaxNumRibbons"),
			TEXT("WidthSegmentationCount"), TEXT("MultiPlaneCount"), TEXT("TubeSubdivisions"), TEXT("TessellationMode"),
			TEXT("bUseConstantFactor"), TEXT("bScreenSpaceTessellation"), TEXT("TessellationFactor"), TEXT("TessellationAngle"),
			TEXT("CurveTension"), TEXT("bAffectsTranslucency"), TEXT("bAllowMegaLights"), TEXT("bMegaLightsCastShadows"),
			TEXT("RadiusScale"), TEXT("bUseInverseSquaredFalloff"), TEXT("ComponentCountLimit"), TEXT("bAssignComponentsOnParticleID"),
			TEXT("bCreateComponentFirstParticleFrame"), TEXT("bOnlyActivateNewlyAquiredComponents"), TEXT("DecalScreenSizeFade"),
			TEXT("StepFactor"), TEXT("LightingDownsampleFactor"), TEXT("ShadowStepFactor"), TEXT("ShadowBiasFactor")
		};
		return Op == TEXT("OptimizeSystem") ? System : Op == TEXT("OptimizeEmitter") ? Emitter : Renderer;
	}

	static bool Fail(FString& Error, const FString& Text)
	{
		Error = Text;
		return false;
	}

	bool Validate(const FJsonObject& Action, FString& Error)
	{
		FString Op, Property, Emitter;
		FGuid Guid;
		double Index;
		if (!Action.TryGetStringField(TEXT("op"), Op) || !Action.TryGetStringField(TEXT("property"), Property)
			|| Property.IsEmpty() || Property.Len() >= NAME_SIZE || !Allowed(Op).Contains(FName(*Property))
			|| !Action.HasField(TEXT("value")) || Action.TryGetField(TEXT("value"))->IsNull())
		{
			return Fail(Error, TEXT("Expected an existing tunable property and value."));
		}
		if (Op == TEXT("OptimizeSystem")) { return Action.Values.Num() == 3 || Fail(Error, TEXT("OptimizeSystem has no emitterId.")); }
		if (!Action.TryGetStringField(TEXT("emitterId"), Emitter) || !FGuid::ParseExact(Emitter, EGuidFormats::Digits, Guid) || !Guid.IsValid())
		{
			return Fail(Error, TEXT("Expected a 32-digit emitterId."));
		}
		if (Op == TEXT("OptimizeEmitter")) { return Action.Values.Num() == 4 || Fail(Error, TEXT("Unexpected emitter action fields.")); }
		return (Op == TEXT("OptimizeRenderer") && Action.Values.Num() == 5 && Action.HasTypedField<EJson::Number>(TEXT("rendererIndex"))
			&& Action.TryGetNumberField(TEXT("rendererIndex"), Index) && Index >= 0 && Index <= MAX_int32 && Index == int32(Index))
			|| Fail(Error, TEXT("Expected a zero-based rendererIndex."));
	}

	struct FTarget
	{
		UObject* Owner;
		FVersionedNiagaraEmitterData* Data;
		UStruct* Type() const { return Data ? static_cast<UStruct*>(FVersionedNiagaraEmitterData::StaticStruct()) : Owner->GetClass(); }
		void* Address(FProperty& P) const { return Data ? P.ContainerPtrToValuePtr<void>(Data) : P.ContainerPtrToValuePtr<void>(Owner); }
	};

	static FTarget Resolve(UNiagaraSystem& System, const FJsonObject& Action)
	{
		const FString Op = Action.GetStringField(TEXT("op"));
		if (Op == TEXT("OptimizeSystem")) { return { &System, nullptr }; }
		FGuid Guid;
		FGuid::ParseExact(Action.GetStringField(TEXT("emitterId")), EGuidFormats::Digits, Guid);
		for (const auto& H : System.GetEmitterHandles())
		{
			if (H.GetId() != Guid || !H.GetIsEnabled()) { continue; }
			UNiagaraEmitter* E = H.GetInstance().Emitter;
			auto* D = H.GetEmitterData();
			if (!E || !D || !E->IsIn(&System) || !D->GraphSource || !D->GraphSource->IsIn(&System)) { break; }
			if (Op == TEXT("OptimizeEmitter")) { return { E, D }; }
			auto* R = D->GetRenderer(int32(Action.GetNumberField(TEXT("rendererIndex"))));
			if (R && R->IsIn(E) && R->GetIsEnabled() && R->GetEmitterData() == D) { return { R, nullptr }; }
		}
		return { nullptr, nullptr };
	}

	static UEnum* EnumType(FProperty& P)
	{
		if (auto* E = CastField<FEnumProperty>(&P)) { return E->GetEnum(); }
		if (auto* N = CastField<FNumericProperty>(&P)) { return N->GetIntPropertyEnum(); }
		return nullptr;
	}

	static bool Selectable(const UEnum& Enum, int32 I)
	{
		return !Enum.HasMetaData(TEXT("Hidden"), I) && !Enum.GetNameStringByIndex(I).EndsWith(TEXT("_MAX"));
	}

	static bool Tunable(FProperty& P)
	{
		if (P.ArrayDim != 1 || !P.HasAnyPropertyFlags(CPF_Edit) || P.HasAnyPropertyFlags(CPF_EditConst | CPF_Transient | CPF_Deprecated)) { return false; }
		auto* S = CastField<FStructProperty>(&P);
		if (S)
		{
			const auto Name = S->Struct->GetFName();
			if (P.GetFName() == TEXT("FixedBounds")) { return Name == TEXT("Box") && P.GetSize() == sizeof(FBox); }
			if (P.GetFName() == TEXT("MeshBoundsScale")) { return Name == TEXT("Vector") && P.GetSize() == sizeof(FVector); }
			return Name == TEXT("Vector2D") && P.GetSize() == sizeof(FVector2D);
		}
		return P.IsA<FBoolProperty>() || P.IsA<FNumericProperty>() || P.IsA<FEnumProperty>();
	}

	static bool Vector(const FJsonValue& V, FVector& Out, int32 N = 3)
	{
		const FValues* A;
		if (!V.TryGetArray(A) || A->Num() != N) { return false; }
		for (int32 I = 0; I < N; ++I)
		{
			if ((*A)[I]->Type != EJson::Number || !(*A)[I]->TryGetNumber(Out[I]) || !FMath::IsFinite(Out[I]) || FMath::Abs(Out[I]) > 1.e9) { return false; }
		}
		return true;
	}

	static bool Decode(FProperty& P, const FJsonValue& V, void* Dest)
	{
		const FName Key = P.GetFName();
		if (auto* B = CastField<FBoolProperty>(&P); B && V.Type == EJson::Boolean) { B->SetPropertyValue(Dest, V.AsBool()); return true; }
		if (UEnum* E = EnumType(P))
		{
			auto* EP = CastField<FEnumProperty>(&P);
			auto* N = EP ? EP->GetUnderlyingProperty() : CastField<FNumericProperty>(&P);
			for (int32 I = 0; N && V.Type == EJson::String && I < E->NumEnums(); ++I)
			{
				if (Selectable(*E, I) && E->GetNameStringByIndex(I) == V.AsString()) { N->SetIntPropertyValue(Dest, E->GetValueByIndex(I)); return true; }
			}
			return false;
		}
		if (auto* N = CastField<FNumericProperty>(&P))
		{
			double X;
			if (V.Type != EJson::Number || !V.TryGetNumber(X) || !FMath::IsFinite(X) || FMath::Abs(X) > 4294967295.0
				|| (P.HasMetaData(TEXT("ClampMin")) && X < P.GetDoubleMetaData(TEXT("ClampMin")))
				|| (P.HasMetaData(TEXT("ClampMax")) && X > P.GetDoubleMetaData(TEXT("ClampMax")))) { return false; }
			if (X < 0 && Key != TEXT("RandomSeed") && Key != TEXT("SortOrderHint") && Key != TEXT("ShadowBiasFactor")) { return false; }
			if ((Key == TEXT("FixedTickDeltaTime") || Key == TEXT("WarmupTickDelta")) && (X < 1.e-5 || X > 60)) { return false; }
			if ((Key == TEXT("StepFactor") || Key == TEXT("ShadowStepFactor") || Key == TEXT("LightingDownsampleFactor")) && X <= 0) { return false; }
			if (Key == TEXT("PixelCoverageBlend") && X > 1) { return false; }
			if (N->IsFloatingPoint()) { N->SetFloatingPointPropertyValue(Dest, X); return true; }
			if (double(int64(X)) != X || !N->CanHoldValue(int64(X))) { return false; }
			N->SetIntPropertyValue(Dest, int64(X));
			return true;
		}
		FVector A, B;
		if (Key == TEXT("FixedBounds"))
		{
			const TSharedPtr<FJsonObject>* Fields;
			if (!V.TryGetObject(Fields) || (*Fields)->Values.Num() != 2 || !(*Fields)->HasField(TEXT("Min")) || !(*Fields)->HasField(TEXT("Max"))
				|| !Vector(*(*Fields)->TryGetField(TEXT("Min")), A) || !Vector(*(*Fields)->TryGetField(TEXT("Max")), B)
				|| A.X >= B.X || A.Y >= B.Y || A.Z >= B.Z) { return false; }
			*static_cast<FBox*>(Dest) = FBox(A, B);
			return true;
		}
		if (Key == TEXT("MeshBoundsScale") && Vector(V, A) && A.GetMin() > 0) { *static_cast<FVector*>(Dest) = A; return true; }
		if (Vector(V, A, 2) && (Key == TEXT("PivotInUVSpace") || (Key == TEXT("SubImageSize") && A.X >= 1 && A.Y >= 1)))
		{
			*static_cast<FVector2D*>(Dest) = FVector2D(A.X, A.Y);
			return true;
		}
		return false;
	}

	bool Execute(UNiagaraSystem& System, const FJsonObject& Action, bool bVerify, FString& Error)
	{
		if (!Validate(Action, Error)) { return false; }
		const FTarget Target = Resolve(System, Action);
		const FString Name = Action.GetStringField(TEXT("property"));
		auto* P = Target.Owner ? FindFProperty<FProperty>(Target.Type(), FName(*Name)) : nullptr;
		if (!P || !Tunable(*P)) { return Fail(Error, TEXT("Unavailable property or non-local target: ") + Name); }
		FDefaultConstructedPropertyElement Desired(P);
		void* Value = Desired.GetObjAddress();
		if (!Decode(*P, *Action.TryGetField(TEXT("value")), Value)) { return Fail(Error, TEXT("Invalid type, range or enum option: ") + Name); }
		if (bVerify && Target.Data && P->GetFName() == TEXT("SimTarget"))
		{
			for (const auto* Renderer : Target.Data->GetRenderers())
			{
				if (Renderer && Renderer->GetIsEnabled() && !Renderer->IsSimTargetSupported(Target.Data->SimTarget))
				{
					return Fail(Error, TEXT("Existing renderer does not support the new simulation target."));
				}
			}
		}
		if (bVerify && (Name == TEXT("MinCameraDistance") || Name == TEXT("MaxCameraDistance") || Name == TEXT("bEnableCameraDistanceCulling")))
		{
			auto* Min = FindFProperty<FFloatProperty>(Target.Type(), TEXT("MinCameraDistance"));
			auto* Max = FindFProperty<FFloatProperty>(Target.Type(), TEXT("MaxCameraDistance"));
			if (Min && Max && Min->GetPropertyValue(Target.Address(*Min)) >= Max->GetPropertyValue(Target.Address(*Max)))
			{
				return Fail(Error, TEXT("Invalid final renderer distance range."));
			}
		}
		void* Dest = Target.Address(*P);
		const bool bMatch = P->Identical(Dest, Value);
		if (bVerify) { return bMatch || Fail(Error, TEXT("Compiled or reloaded property differs: ") + Name); }
		if (bMatch) { return Fail(Error, TEXT("Unchanged property: ") + Name); }
		Target.Owner->Modify();
		Target.Owner->PreEditChange(P);
		P->CopyCompleteValue(Dest, Value);
		FPropertyChangedEvent Change(P, EPropertyChangeType::ValueSet);
		if (Target.Data) { CastChecked<UNiagaraEmitter>(Target.Owner)->PostEditChangeVersionedProperty(Change, Target.Data->Version.VersionGuid); }
		else { Target.Owner->PostEditChangeProperty(Change); }
		return P->Identical(Target.Address(*P), Value) || Fail(Error, TEXT("Engine adjusted requested property: ") + Name);
	}

	static FValues Numbers(std::initializer_list<double> Components)
	{
		FValues Result;
		for (double X : Components) { Result.Add(MakeShared<FJsonValueNumber>(X)); }
		return Result;
	}

	static TSharedRef<FJsonObject> Fields(const FTarget& Target, const FString& Op)
	{
		auto Result = MakeShared<FJsonObject>();
		for (const auto& Key : Allowed(Op))
		{
			auto* P = FindFProperty<FProperty>(Target.Type(), Key);
			if (!P || !Tunable(*P)) { continue; }
			auto Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("type"), P->GetCPPType());
			const void* Src = Target.Address(*P);
			if (auto* B = CastField<FBoolProperty>(P)) { Row->SetBoolField(TEXT("value"), B->GetPropertyValue(Src)); }
			else if (UEnum* E = EnumType(*P))
			{
				auto* EP = CastField<FEnumProperty>(P);
				auto* N = EP ? EP->GetUnderlyingProperty() : CastField<FNumericProperty>(P);
				Row->SetStringField(TEXT("value"), E->GetNameStringByValue(N->GetSignedIntPropertyValue(Src)));
				FValues Choices;
				for (int32 I = 0; I < E->NumEnums(); ++I)
				{
					if (Selectable(*E, I)) { Choices.Add(MakeShared<FJsonValueString>(E->GetNameStringByIndex(I))); }
				}
				Row->SetArrayField(TEXT("choices"), MoveTemp(Choices));
			}
			else if (auto* N = CastField<FNumericProperty>(P))
			{
				Row->SetNumberField(TEXT("value"), N->IsFloatingPoint() ? N->GetFloatingPointPropertyValue(Src) : double(N->GetSignedIntPropertyValue(Src)));
				if (P->HasMetaData(TEXT("ClampMin"))) { Row->SetNumberField(TEXT("min"), P->GetDoubleMetaData(TEXT("ClampMin"))); }
				if (P->HasMetaData(TEXT("ClampMax"))) { Row->SetNumberField(TEXT("max"), P->GetDoubleMetaData(TEXT("ClampMax"))); }
			}
			else if (Key == TEXT("FixedBounds"))
			{
				const auto& Box = *static_cast<const FBox*>(Src);
				auto Bounds = MakeShared<FJsonObject>();
				Bounds->SetArrayField(TEXT("Min"), Numbers({Box.Min.X, Box.Min.Y, Box.Min.Z}));
				Bounds->SetArrayField(TEXT("Max"), Numbers({Box.Max.X, Box.Max.Y, Box.Max.Z}));
				Row->SetObjectField(TEXT("value"), Bounds);
			}
			else if (Key == TEXT("MeshBoundsScale"))
			{
				const auto& V = *static_cast<const FVector*>(Src);
				Row->SetArrayField(TEXT("value"), Numbers({V.X, V.Y, V.Z}));
			}
			else
			{
				const auto& V = *static_cast<const FVector2D*>(Src);
				Row->SetArrayField(TEXT("value"), Numbers({V.X, V.Y}));
			}
			Result->SetObjectField(Key.ToString(), Row);
		}
		return Result;
	}

	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System)
	{
		auto Result = MakeShared<FJsonObject>();
		Result->SetObjectField(TEXT("system"), Fields({ &System, nullptr }, TEXT("OptimizeSystem")));
		FValues Emitters;
		for (const auto& H : System.GetEmitterHandles())
		{
			if (!H.GetIsEnabled()) { continue; }
			UNiagaraEmitter* E = H.GetInstance().Emitter;
			auto* D = H.GetEmitterData();
			if (!E || !D || !E->IsIn(&System) || !D->GraphSource || !D->GraphSource->IsIn(&System)) { continue; }
			auto Emitter = MakeShared<FJsonObject>();
			Emitter->SetStringField(TEXT("emitterId"), H.GetId().ToString(EGuidFormats::Digits));
			Emitter->SetObjectField(TEXT("properties"), Fields({ E, D }, TEXT("OptimizeEmitter")));
			FValues Renderers;
			for (int32 I = 0; I < D->GetRenderers().Num(); ++I)
			{
				auto* R = D->GetRenderer(I);
				if (!R || !R->IsIn(E) || !R->GetIsEnabled() || R->GetEmitterData() != D) { continue; }
				auto Entry = MakeShared<FJsonObject>();
				Entry->SetNumberField(TEXT("rendererIndex"), I);
				Entry->SetStringField(TEXT("class"), R->GetClass()->GetName());
				Entry->SetObjectField(TEXT("properties"), Fields({ R, nullptr }, TEXT("OptimizeRenderer")));
				Renderers.Add(MakeShared<FJsonValueObject>(Entry));
			}
			Emitter->SetArrayField(TEXT("renderers"), MoveTemp(Renderers));
			Emitters.Add(MakeShared<FJsonValueObject>(Emitter));
		}
		Result->SetArrayField(TEXT("emitters"), MoveTemp(Emitters));
		return Result;
	}
}
