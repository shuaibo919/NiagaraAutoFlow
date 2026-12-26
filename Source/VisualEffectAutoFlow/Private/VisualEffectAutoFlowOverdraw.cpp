#include "VisualEffectAutoFlowOverdraw.h"

#include "Components/SceneCaptureComponent2D.h"
#include "Dom/JsonObject.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Misc/ScopeExit.h"
#include "NiagaraComponent.h"
#include "TextureResource.h"

namespace VisualEffectAutoFlowOverdraw
{
	static constexpr int32 MaxGroups = 8;
	static constexpr float AbsoluteThreshold = 0.001f;
	static constexpr float RelativeThreshold = 0.005f;

	static bool Changed(const FLinearColor& Pixel, const FLinearColor& Base)
	{
		const float Reference = FMath::Max3(FMath::Abs(Base.R), FMath::Abs(Base.G), FMath::Abs(Base.B));
		const float Delta = FMath::Max3(FMath::Abs(Pixel.R - Base.R), FMath::Abs(Pixel.G - Base.G), FMath::Abs(Pixel.B - Base.B));
		return Delta > FMath::Max(AbsoluteThreshold, RelativeThreshold * Reference);
	}

	TSharedRef<FJsonObject> Measure(USceneCaptureComponent2D& Capture, const TArray<UNiagaraComponent*>& Components)
	{
		auto Result = MakeShared<FJsonObject>();
		const int32 Groups = FMath::Min(MaxGroups, Components.Num());
		Result->SetBoolField(TEXT("available"), false);
		Result->SetStringField(TEXT("method"), TEXT("VisibleGroupOverlap"));
		Result->SetStringField(TEXT("scope"), TEXT("Visible RGB changes by interleaved instance group. Excludes within-group overlap. Not fragment counts or GPU time."));
		Result->SetNumberField(TEXT("groups"), Groups);
		Result->SetNumberField(TEXT("instances"), Components.Num());
		auto Fail = [&](const TCHAR* Why)
		{
			Result->SetStringField(TEXT("reason"), Why);
			return Result;
		};
		if (Groups < 2) { return Fail(TEXT("At least two instances are required for cross-group overlap.")); }
		UTextureRenderTarget2D* Target = Capture.TextureTarget;
		if (!IsValid(Target) || !Capture.IsRegistered() || !Capture.IsVisible() || Capture.bRenderInMainRenderer
			|| Capture.CompositeMode != SCCM_Overwrite || Capture.PrimitiveRenderMode == ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList
			|| (Capture.CaptureSource != SCS_SceneColorHDR && Capture.CaptureSource != SCS_SceneColorHDRNoAlpha))
		{
			return Fail(TEXT("Requires a registered scene-color capture including the map with overwrite enabled."));
		}
		TSet<UNiagaraComponent*> Unique;
		for (UNiagaraComponent* Component : Components)
		{
			if (!IsValid(Component) || !Component->IsRegistered() || Component->GetWorld() != Capture.GetWorld() || Unique.Contains(Component))
			{
				return Fail(TEXT("Expected distinct registered instances in the capture world."));
			}
			Unique.Add(Component);
		}

		const auto OriginalHidden = Capture.HiddenComponents;
		const FEngineShowFlags OriginalFlags = Capture.ShowFlags;
		ON_SCOPE_EXIT
		{
			Capture.HiddenComponents = OriginalHidden;
			Capture.ShowFlags = OriginalFlags;
			Capture.CaptureScene();
		};
		Capture.ShowFlags.SetEyeAdaptation(false);
		Capture.ShowFlags.SetAntiAliasing(false);
		Capture.ShowFlags.SetPostProcessing(false);
		const int32 Pixels = Target->SizeX * Target->SizeY;
		Result->SetNumberField(TEXT("width"), Target->SizeX);
		Result->SetNumberField(TEXT("height"), Target->SizeY);
		Result->SetNumberField(TEXT("absoluteThreshold"), AbsoluteThreshold);
		Result->SetNumberField(TEXT("relativeThreshold"), RelativeThreshold);

		// Keep all original exclusions, map depth, lights and camera. No world ticks between masks.
		auto ReadGroup = [&](int32 Group, TArray<FLinearColor>& Out)
		{
			Capture.HiddenComponents = OriginalHidden;
			for (int32 Index = 0; Index < Components.Num(); ++Index)
			{
				if (Index % Groups != Group) { Capture.HiddenComponents.Emplace(Components[Index]); }
			}
			Capture.CaptureScene();
			FTextureRenderTargetResource* Resource = Target->GameThread_GetRenderTargetResource();
			FReadSurfaceDataFlags Flags(RCM_MinMax);
			Flags.SetLinearToGamma(false);
			return Resource && Resource->ReadLinearColorPixels(Out, Flags) && Out.Num() == Pixels
				&& !Out.ContainsByPredicate([](const FLinearColor& C)
				{
					return !FMath::IsFinite(C.R) || !FMath::IsFinite(C.G) || !FMath::IsFinite(C.B);
				});
		};

		TArray<FLinearColor> Background, Sample;
		if (!ReadGroup(INDEX_NONE, Background)) { return Fail(TEXT("Invalid background readback.")); }
		TArray<uint8> Layers;
		Layers.SetNumZeroed(Pixels);
		for (int32 Group = 0; Group < Groups; ++Group)
		{
			if (!ReadGroup(Group, Sample)) { return Fail(TEXT("Invalid group readback.")); }
			for (int32 I = 0; I < Pixels; ++I)
			{
				if (Changed(Sample[I], Background[I])) { ++Layers[I]; }
			}
		}

		// Exclude pixels that also changed between the two background-only controls.
		if (!ReadGroup(INDEX_NONE, Sample)) { return Fail(TEXT("Invalid background control readback.")); }
		int32 Unstable = 0, Covered = 0, Overlap = 0;
		int64 Total = 0;
		for (int32 I = 0; I < Pixels; ++I)
		{
			if (Changed(Sample[I], Background[I])) { ++Unstable; continue; }
			Covered += Layers[I] > 0;
			Overlap += Layers[I] > 1;
			Total += Layers[I];
		}
		if (Pixels <= 0) { return Fail(TEXT("Empty capture.")); }
		Result->SetNumberField(TEXT("backgroundUnstableRatio"), double(Unstable) / Pixels);
		if (!Covered) { return Fail(TEXT("No stable visible group coverage above threshold.")); }
		Result->SetBoolField(TEXT("available"), true);
		Result->SetNumberField(TEXT("coverage"), double(Covered) / Pixels);
		Result->SetNumberField(TEXT("overlapRatio"), double(Overlap) / Covered);
		Result->SetNumberField(TEXT("meanLayers"), double(Total) / Covered);
		Result->SetNumberField(TEXT("screenLayerRatio"), double(Total) / Pixels);
		return Result;
	}
}
