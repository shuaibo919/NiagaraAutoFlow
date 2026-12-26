#include "VisualEffectAutoFlowMotion.h"

#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "UObject/Package.h"

namespace VisualEffectAutoFlowMotion
{
	struct FKey
	{
		int32 Frame = 0;
		FVector Offset = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
	};

	static bool ReadVector(const FJsonObject& Object, const TCHAR* Name, double Limit, FVector& Out)
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (!Object.TryGetArrayField(Name, Values) || Values->Num() != 3) { return false; }
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const auto& Value = (*Values)[Axis];
			if (!Value || Value->Type != EJson::Number || !Value->TryGetNumber(Out[Axis])
				|| !FMath::IsFinite(Out[Axis]) || FMath::Abs(Out[Axis]) > Limit) { return false; }
		}
		return true;
	}

	static void WriteVector(FJsonObject& Object, const TCHAR* Name, const FVector& Value)
	{
		TArray<TSharedPtr<FJsonValue>> Values;
		for (int32 Axis = 0; Axis < 3; ++Axis) { Values.Add(MakeShared<FJsonValueNumber>(Value[Axis])); }
		Object.SetArrayField(Name, MoveTemp(Values));
	}

	static FVector RotationDegrees(const FTransform& Pose)
	{
		const FRotator Angles = Pose.Rotator();
		return FVector(Angles.Pitch, Angles.Yaw, Angles.Roll);
	}

	struct FTrack
	{
		TArray<FKey> Keys;
		TWeakObjectPtr<UStaticMeshComponent> Root;
		FTransform Original = FTransform::Identity;
		EComponentMobility::Type Mobility = EComponentMobility::Static;
		TMap<TWeakObjectPtr<UPackage>, bool> Dirty;
		TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Samples;
		int32 NextFrame = 0;
		int32 Segment = 0;

		~FTrack()
		{
			if (UStaticMeshComponent* Component = Root.Get())
			{
				Component->SetWorldTransform(Original, false, nullptr, ETeleportType::TeleportPhysics);
				Component->SetMobility(Mobility);
			}
			// An externally packaged actor can have a different package from its map.
			for (const auto& Entry : Dirty)
			{
				UPackage* Package = Entry.Key.Get();
				if (Package && Package->IsDirty() != Entry.Value) { Package->SetDirtyFlag(Entry.Value); }
			}
		}

		bool Pose(int32 Frame)
		{
			auto* Component = Root.Get();
			if (!Component || !Component->IsRegistered() || Component->GetMobility() != EComponentMobility::Movable
				|| Component->GetAttachParent() || Component->IsSimulatingPhysics()) { return false; }
			while (Keys[Segment + 1].Frame < Frame) { ++Segment; }
			const FKey& A = Keys[Segment];
			const FKey& B = Keys[Segment + 1];
			const double Alpha = double(Frame - A.Frame) / (B.Frame - A.Frame);
			const FVector Position = Original.GetLocation() + FMath::Lerp(A.Offset, B.Offset, Alpha);
			const FQuat Rotation = FQuat::Slerp(A.Rotation, B.Rotation, Alpha) * Original.GetRotation();
			const FTransform Target(Rotation, Position, Original.GetScale3D());
			Component->SetWorldTransform(Target, false, nullptr, ETeleportType::TeleportPhysics);
			return Component->GetComponentTransform().Equals(Target, 1.e-4);
		}
	};

	TSharedPtr<FTrack> Start(UWorld& World, const FJsonObject& Config, FJsonObject& Evidence, FString& Error)
	{
		const TSharedPtr<FJsonObject>* Motion = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Keys = nullptr;
		FString ActorName;
		int32 Frames = 0;
		if (!IsInGameThread() || World.WorldType != EWorldType::Editor || World.HasBegunPlay()
			|| !Config.TryGetNumberField(TEXT("frames"), Frames) || Frames < 2 || Frames > 240
			|| !Config.TryGetObjectField(TEXT("motion"), Motion) || !Motion->IsValid()
			|| !(*Motion)->TryGetStringField(TEXT("actor"), ActorName) || ActorName.IsEmpty()
			|| !(*Motion)->TryGetArrayField(TEXT("keys"), Keys) || Keys->Num() < 2 || Keys->Num() > Frames)
		{
			Error = TEXT("Motion requires an editor map, one actor and a bounded keyframe track.");
			return nullptr;
		}

		auto Track = MakeShared<FTrack>();
		for (const auto& Item : *Keys)
		{
			const TSharedPtr<FJsonObject>* Key = nullptr;
			double Index = 0;
			FVector Angles = FVector::ZeroVector, Offset = FVector::ZeroVector;
			if (!Item || !Item->TryGetObject(Key) || !Key->IsValid() || !(*Key)->HasTypedField<EJson::Number>(TEXT("frame"))
				|| !(*Key)->TryGetNumberField(TEXT("frame"), Index) || !FMath::IsFinite(Index)
				|| Index < 0 || Index >= Frames || int32(Index) != Index
				|| (Track->Keys.IsEmpty() ? Index != 0 : Index <= Track->Keys.Last().Frame)
				|| !ReadVector(**Key, TEXT("offsetCm"), 1.e7, Offset) || !ReadVector(**Key, TEXT("rotationDeg"), 360, Angles))
			{
				Error = TEXT("Motion keys require increasing integer frames from zero, offsetCm and rotationDeg [pitch, yaw, roll].");
				return nullptr;
			}
			FKey& Point = Track->Keys.AddDefaulted_GetRef();
			Point.Frame = int32(Index);
			Point.Offset = Offset;
			Point.Rotation = FRotator(Angles.X, Angles.Y, Angles.Z).Quaternion();
		}
		if (Track->Keys.Last().Frame != Frames - 1)
		{
			Error = TEXT("Motion must cover the final camera frame.");
			return nullptr;
		}

		AActor* Target = nullptr;
		for (TActorIterator<AActor> It(&World); It; ++It)
		{
			if (!It->GetName().Equals(ActorName) && !It->GetActorLabel(false).Equals(ActorName)) { continue; }
			if (Target)
			{
				Error = TEXT("Ambiguous motion actor name or label: ") + ActorName;
				return nullptr;
			}
			Target = *It;
		}
		// SetMobility propagates to attached children. Avoid changing other actors or running blueprint logic.
		auto* Mesh = Target && Target->GetClass() == AStaticMeshActor::StaticClass()
			? Cast<UStaticMeshComponent>(Target->GetRootComponent()) : nullptr;
		if (!Mesh || !Mesh->IsRegistered() || !Mesh->GetStaticMesh() || Mesh->GetAttachParent()
			|| !Mesh->GetAttachChildren().IsEmpty() || Mesh->IsSimulatingPhysics() || !Mesh->IsVisible() || Target->IsHidden())
		{
			Error = TEXT("Motion needs a visible detached StaticMeshActor without children or physics: ") + ActorName;
			return nullptr;
		}
		Track->Original = Mesh->GetComponentTransform();
		Track->Mobility = Mesh->GetMobility();
		Track->Root = Mesh;
		for (UPackage* Package : {World.GetPackage(), Target->GetPackage(), Mesh->GetPackage()})
		{
			Track->Dirty.Add(Package, Package->IsDirty());
		}
		auto& Data = *Track->Result;
		Data.SetStringField(TEXT("actor"), ActorName);
		Data.SetStringField(TEXT("name"), Target->GetName());
		Data.SetStringField(TEXT("path"), Target->GetPathName());
		Data.SetStringField(TEXT("mesh"), Mesh->GetStaticMesh()->GetPathName());
		Data.SetStringField(TEXT("interpolation"), TEXT("World offset linear, relative rotation quaternion shortest arc [pitch, yaw, roll]."));
		WriteVector(Data, TEXT("startLocationCm"), Track->Original.GetLocation());
		WriteVector(Data, TEXT("startRotationDeg"), RotationDegrees(Track->Original));
		WriteVector(Data, TEXT("startScale"), Track->Original.GetScale3D());
		Data.SetBoolField(TEXT("complete"), false);
		Data.SetNumberField(TEXT("appliedFrames"), 0);
		Evidence.SetObjectField(TEXT("motion"), Track->Result);
		Mesh->SetMobility(EComponentMobility::Movable);
		if (!Track->Pose(0)) { Error = TEXT("Motion warmup pose failed."); return nullptr; }
		return Track;
	}

	bool Apply(FTrack& Track, int32 Frame, FString& Error)
	{
		const int32 Last = Track.Keys.Last().Frame;
		if (!IsInGameThread() || Frame != Track.NextFrame || Frame > Last || !Track.Pose(Frame))
		{
			Error = FString::Printf(TEXT("Motion lost the actor or failed to reproduce camera frame %d."), Frame);
			return false;
		}
		auto& Data = *Track.Result;
		Data.SetNumberField(TEXT("appliedFrames"), ++Track.NextFrame);
		Data.SetNumberField(TEXT("lastFrame"), Frame);
		if (Frame == 0 || Frame == (Last + 1) / 2 || Track.Keys[Track.Segment + 1].Frame == Frame)
		{
			const FTransform& Actual = Track.Root->GetComponentTransform();
			auto Sample = MakeShared<FJsonObject>();
			Sample->SetNumberField(TEXT("frame"), Frame);
			WriteVector(*Sample, TEXT("locationCm"), Actual.GetLocation());
			WriteVector(*Sample, TEXT("rotationDeg"), RotationDegrees(Actual));
			Track.Samples.Add(MakeShared<FJsonValueObject>(Sample));
		}
		if (Frame == Last)
		{
			Data.SetArrayField(TEXT("samples"), MoveTemp(Track.Samples));
			Data.SetBoolField(TEXT("complete"), true);
		}
		return true;
	}
}
