#include "VisualEffectAutoFlowVisual.h"

#include "Components/SceneCaptureComponent2D.h"
#include "Dom/JsonObject.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "ImageUtils.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShared.h"
#include "Misc/ScopeExit.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "RHI.h"
#include "TextureResource.h"
#include "UObject/StrongObjectPtr.h"

namespace VisualEffectAutoFlowVisual
{
	static constexpr int32 SceneSize = 512;
	static constexpr float FovDegrees = 36.0f;
	static constexpr float Threshold = 0.001f;
	static constexpr float ReplayRelativeThreshold = 0.005f;
	static constexpr float DiffGain = 4.0f;

	static bool MaterialsReady(const UNiagaraComponent& Component)
	{
		TArray<UMaterialInterface*> Materials;
		Component.GetUsedMaterials(Materials);
		// Check the resolved permutation for the preview RHI, including inherited material resources.
		return !Materials.IsEmpty() && !Materials.ContainsByPredicate([](const UMaterialInterface* Material)
		{
			const FMaterialResource* Resource = Material ? Material->GetMaterialResource(GMaxRHIShaderPlatform) : nullptr;
			return !Resource || !Resource->IsGameThreadShaderMapComplete() || !Resource->GetGameThreadShaderMap();
		});
	}

	static bool ReadTarget(UTextureRenderTarget2D& Target, TArray<FLinearColor>& Pixels)
	{
		FTextureRenderTargetResource* Resource = Target.GameThread_GetRenderTargetResource();
		// No UNorm remapping: fluid depth and both velocity channels are signed, including alpha.
		FReadSurfaceDataFlags Flags(RCM_MinMax);
		Flags.SetLinearToGamma(false);
		return Resource && Resource->ReadLinearColorPixels(Pixels, Flags) && Pixels.Num() == Target.SizeX * Target.SizeY;
	}

	static bool Render(UNiagaraComponent& Component, const FCamera& Camera, TArray<FLinearColor>& Pixels)
	{
		TStrongObjectPtr<UTextureRenderTarget2D> Target(NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient));
		Target->ClearColor = FLinearColor::Black;
		Target->InitCustomFormat(SceneSize, SceneSize, PF_FloatRGBA, true);
		Target->UpdateResourceImmediate(true);
		TStrongObjectPtr<USceneCaptureComponent2D> View(NewObject<USceneCaptureComponent2D>(GetTransientPackage(), NAME_None, RF_Transient));
		View->bCaptureEveryFrame = false;
		View->bCaptureOnMovement = false;
		View->bExcludeFromSceneTextureExtents = true;
		View->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
		View->ShowOnlyComponent(&Component);
		View->CaptureSource = SCS_SceneColorHDRNoAlpha;
		View->TextureTarget = Target.Get();
		View->FOVAngle = FovDegrees;
		View->SetWorldLocationAndRotation(Camera.Location, FRotator(0, 90, 0));
		View->RegisterComponentWithWorld(Component.GetWorld());
		ON_SCOPE_EXIT { View->DestroyComponent(); };
		if (!View->IsRegistered()) { return false; }
		// OnRegister restores the archetype flags. Capture raw scene color, with no temporal history.
		View->ShowFlags.SetEyeAdaptation(false);
		View->ShowFlags.SetPostProcessing(false);
		View->ShowFlags.SetAntiAliasing(false);
		View->ShowFlags.SetAtmosphere(false);
		View->ShowFlags.SetFog(false);
		View->CaptureScene();
		return ReadTarget(*Target, Pixels);
	}

	static bool Visible(const FLinearColor& Value, bool bFluid, bool bReplay)
	{
		if (bReplay) { return FMath::Max3(FMath::Abs(Value.R), FMath::Abs(Value.G), FMath::Abs(Value.B)) > Threshold; }
		return (bFluid ? Value.R : FMath::Max3(Value.R, Value.G, Value.B)) > Threshold;
	}

	static FColor DisplayColor(const FLinearColor& Value, bool bFluid)
	{
		// Constant transfer for both PNGs. Metrics use the original floating-point values.
		auto Map = [](float X) { return FMath::Max(X, 0.0f) / (1.0f + FMath::Max(X, 0.0f)); };
		const float R = Map(Value.R);
		return FLinearColor(R, bFluid ? R : Map(Value.G), bFluid ? R : Map(Value.B), 1).ToFColorSRGB();
	}

	// Per-visible-pixel linear RGB. Soft bins keep a subpixel shift across a cell
	// boundary from looking like a change to the whole distribution.
	struct FSceneDistribution
	{
		static constexpr int32 Side = 8;
		// Replay foreground can darken the world. Keep separate positive and negative
		// histograms so equal-amplitude brightening and darkening cannot cancel.
		double Bins[2 * Side * Side] = {};
		double Colors[6] = {};
		double Energy = 0, MomentX = 0, MomentY = 0;
		bool bSaturated = false;

		void Add(const FLinearColor& Pixel, int32 Index, bool bNegative = false)
		{
			const float Sign = bNegative ? -1.f : 1.f;
			const double R = FMath::Max(Pixel.R * Sign, 0.f);
			const double G = FMath::Max(Pixel.G * Sign, 0.f);
			const double B = FMath::Max(Pixel.B * Sign, 0.f);
			// The scene target stores FP16. Values beyond the finite range can
			// collapse to identical readbacks even when the sources differ.
			bSaturated |= FMath::Max3(R, G, B) >= 65504.0;
			const int32 Channel = bNegative ? 3 : 0;
			Colors[Channel] += R;
			Colors[Channel + 1] += G;
			Colors[Channel + 2] += B;
			const double Weight = 0.2126 * R + 0.7152 * G + 0.0722 * B;
			if (Weight == 0) { return; }
			const double X = (Index % SceneSize + 0.5) / SceneSize;
			const double Y = (Index / SceneSize + 0.5) / SceneSize;
			Energy += Weight;
			MomentX += X * Weight;
			MomentY += Y * Weight;
			const double U = X * (Side - 1), V = Y * (Side - 1);
			const int32 Column = int32(U), Row = int32(V);
			const double Fx = U - Column, Fy = V - Row;
			const int32 Base = Row * Side + Column + (bNegative ? Side * Side : 0);
			Bins[Base] += (1.0 - Fx) * (1.0 - Fy) * Weight;
			Bins[Base + 1] += Fx * (1.0 - Fy) * Weight;
			Bins[Base + Side] += (1.0 - Fx) * Fy * Weight;
			Bins[Base + Side + 1] += Fx * Fy * Weight;
		}

		void Compare(const FSceneDistribution& Other, FJsonObject& Out) const
		{
			double Spatial = 0, Color = 0;
			for (int32 I = 0; I < UE_ARRAY_COUNT(Bins); ++I)
			{
				Spatial += FMath::Abs(Bins[I] / Energy - Other.Bins[I] / Other.Energy);
			}
			double Sum = 0, OtherSum = 0;
			for (int32 I = 0; I < UE_ARRAY_COUNT(Colors); ++I)
			{
				Sum += Colors[I];
				OtherSum += Other.Colors[I];
			}
			for (int32 I = 0; I < UE_ARRAY_COUNT(Colors); ++I)
			{
				Color += FMath::Abs(Colors[I] / Sum - Other.Colors[I] / OtherSum);
			}
			const double Dx = MomentX / Energy - Other.MomentX / Other.Energy;
			const double Dy = MomentY / Energy - Other.MomentY / Other.Energy;
			Out.SetNumberField(TEXT("distributionGridSize"), Side);
			Out.SetNumberField(TEXT("distributionError"), FMath::Min(1.0, Spatial * 0.5));
			Out.SetNumberField(TEXT("colorDelta"), FMath::Min(1.0, Color * 0.5));
			Out.SetNumberField(TEXT("baselineEnergy"), Energy);
			Out.SetNumberField(TEXT("candidateEnergy"), Other.Energy);
			Out.SetNumberField(TEXT("energyDelta"), FMath::Abs(Energy - Other.Energy) / FMath::Max(Energy, Other.Energy));
			Out.SetNumberField(TEXT("centroidShift"), FMath::Sqrt((Dx * Dx + Dy * Dy) * 0.5));
		}
	};

	static bool ComparePixels(const TArray<FLinearColor>& Left, const TArray<FLinearColor>& Right,
		const TArray<FLinearColor>* Background, int32 Width, int32 Height, bool bFluid, bool bReady,
		const FString& OutputDirectory, int32 Tick, FJsonObject& Out, FString& Error);

	bool CapturePair(UNiagaraComponent& A, UNiagaraComponent& B, UTextureRenderTarget2D* FluidA, UTextureRenderTarget2D* FluidB,
		const FString& OutputDirectory, int32 Tick, FJsonObject& Out, FString& Error, FCamera* Camera)
	{
		Error.Reset();
		const bool bFluid = FluidA != nullptr;
		Out.SetNumberField(TEXT("tick"), Tick);
		Out.SetStringField(TEXT("kind"), bFluid ? TEXT("FluidField") : TEXT("SceneColor"));
		Out.SetBoolField(TEXT("valid"), false);
		auto Invalid = [&Out](const TCHAR* Reason) { Out.SetStringField(TEXT("reason"), Reason); return true; };
		auto Fail = [&Error](const TCHAR* Reason) { Error = Reason; return false; };
		if (!IsInGameThread() || GUsingNullRHI || !A.IsRegistered() || !B.IsRegistered() || !A.GetWorld() || !B.GetWorld()
			|| A.GetWorld() == B.GetWorld() || bFluid != (FluidB != nullptr))
		{
			return Fail(TEXT("Visual capture requires two independent rendering preview worlds with matching inputs."));
		}

		int32 Width = SceneSize, Height = SceneSize;
		TArray<FLinearColor> Left, Right;
		bool bReady = true;
		if (bFluid)
		{
			Width = FluidA->SizeX;
			Height = FluidA->SizeY;
			if (FluidA == FluidB || Width != FluidB->SizeX || Height != FluidB->SizeY || Width < 1 || Width > 1024 || Height < 1 || Height > 1024
				|| FluidA->GetFormat() != FluidB->GetFormat() || (FluidA->GetFormat() != PF_FloatRGBA && FluidA->GetFormat() != PF_A32B32G32R32F))
			{
				return Fail(TEXT("Expected matching, separate RGBA floating-point fields up to 1024x1024."));
			}
			Out.SetStringField(TEXT("scope"), TEXT("Simulation field only. PNGs show density. Error includes signed depth and in-plane velocities, before shading or post effects."));
			if (!ReadTarget(*FluidA, Left) || !ReadTarget(*FluidB, Right)) { return Fail(TEXT("Could not read both simulation fields.")); }
		}
		else
		{
			FCamera LocalCamera;
			FCamera& Rig = Camera ? *Camera : LocalCamera;
			const bool bHelix = A.GetAsset() && A.GetAsset()->GetPathName() == TEXT("/Game/Autoflow/Systems/NS_AF_HelixColumn.NS_AF_HelixColumn");
			if (!Rig.bInitialized)
			{
				if (bHelix) { Rig.Location = A.GetComponentLocation() + FVector(0, -1000, 250); }
				else
				{
					// Only the original determines framing. Refitting to B can hide a size or position change.
					const FBoxSphereBounds& Bounds = A.Bounds;
					if (!FMath::IsFinite(Bounds.SphereRadius) || Bounds.SphereRadius <= 0 || Bounds.Origin.ContainsNaN())
					{
						return Invalid(TEXT("No usable baseline bounds for a shared camera."));
					}
					Rig.Location = Bounds.Origin - FVector(0, FMath::Max(50.0, 4.0 * Bounds.SphereRadius), 0);
				}
				Rig.bInitialized = true;
			}
			Out.SetStringField(TEXT("scope"), TEXT("Isolated linear scene color. No background, eye adaptation, post processing or gameplay occlusion."));
			Out.SetStringField(TEXT("framing"), bHelix ? TEXT("HelixColumn") : TEXT("BaselineBounds"));
			Out.SetStringField(TEXT("cameraLocationCm"), Rig.Location.ToString());
			Out.SetNumberField(TEXT("cameraYawDegrees"), 90);
			Out.SetNumberField(TEXT("horizontalFovDegrees"), FovDegrees);
			bReady = MaterialsReady(A) && MaterialsReady(B);
			if (!Render(A, Rig, Left) || !Render(B, Rig, Right)) { return Fail(TEXT("Could not capture both scene colors.")); }
			bReady &= MaterialsReady(A) && MaterialsReady(B);
		}
		return ComparePixels(Left, Right, nullptr, Width, Height, bFluid, bReady, OutputDirectory, Tick, Out, Error);
	}

	bool CompareReplay(const TArray<FLinearColor>& A, const TArray<FLinearColor>& B, const TArray<FLinearColor>& Background,
		const FString& OutputDirectory, int32 Tick, FJsonObject& Out, FString& Error)
	{
		Error.Reset();
		Out.SetNumberField(TEXT("tick"), Tick);
		Out.SetStringField(TEXT("kind"), TEXT("SceneReplay"));
		Out.SetBoolField(TEXT("valid"), false);
		if (A.Num() != SceneSize * SceneSize || B.Num() != A.Num() || Background.Num() != A.Num())
		{
			Error = TEXT("Replay requires three matching 512x512 scene captures.");
			return false;
		}
		Out.SetStringField(TEXT("scope"), TEXT("Full scene PNGs. Metrics and diff use signed foreground changes versus the empty view, with separate bright and dark distributions."));
		Out.SetNumberField(TEXT("relativeVisibilityThreshold"), ReplayRelativeThreshold);
		return ComparePixels(A, B, &Background, SceneSize, SceneSize, false, true, OutputDirectory, Tick, Out, Error);
	}

	static bool ComparePixels(const TArray<FLinearColor>& Left, const TArray<FLinearColor>& Right,
		const TArray<FLinearColor>* Background, int32 Width, int32 Height, bool bFluid, bool bReady,
		const FString& OutputDirectory, int32 Tick, FJsonObject& Out, FString& Error)
	{
		auto Invalid = [&Out](const TCHAR* Reason) { Out.SetStringField(TEXT("reason"), Reason); return true; };
		auto Fail = [&Error](const TCHAR* Reason) { Error = Reason; return false; };
		const bool bReplay = Background != nullptr;
		auto Foreground = [Background](const FLinearColor& Pixel, int32 Index)
		{
			if (!Background) { return Pixel; }
			const FLinearColor& Base = (*Background)[Index];
			const float Reference = FMath::Max3(FMath::Abs(Base.R), FMath::Abs(Base.G), FMath::Abs(Base.B));
			const float Floor = FMath::Max(Threshold, ReplayRelativeThreshold * Reference);
			auto Filter = [Floor](float Delta) { return FMath::Abs(Delta) <= Floor ? 0.f : Delta; };
			return FLinearColor(Filter(Pixel.R - Base.R), Filter(Pixel.G - Base.G), Filter(Pixel.B - Base.B), 0.f);
		};
		Out.SetNumberField(TEXT("width"), Width);
		Out.SetNumberField(TEXT("height"), Height);
		Out.SetNumberField(TEXT("visibilityThreshold"), Threshold);
		Out.SetNumberField(TEXT("diffGain"), DiffGain);
		const int32 Channels = bFluid ? 4 : 3;
		FSceneDistribution SceneA, SceneB;
		double Magnitude[4] = {}, Delta[4] = {}, Peak[4] = {};
		int32 ActiveA = 0, ActiveB = 0;
		int32 BoundaryPixels = 0;
		for (int32 I = 0; I < Left.Num(); ++I)
		{
			if (bReplay)
			{
				for (int32 C = 0; C < 3; ++C)
				{
					if (!FMath::IsFinite((*Background)[I].Component(C))) { return Invalid(TEXT("Non-finite scene background.")); }
				}
			}
			const FLinearColor PixelA = Foreground(Left[I], I), PixelB = Foreground(Right[I], I);
			const bool bA = Visible(PixelA, bFluid, bReplay), bB = Visible(PixelB, bFluid, bReplay);
			ActiveA += bA;
			ActiveB += bB;
			const bool bVisible = bA || bB;
			if (!bFluid && bVisible && (I < Width || I >= Left.Num() - Width || I % Width == 0 || I % Width == Width - 1)) { ++BoundaryPixels; }
			for (int32 C = 0; C < Channels; ++C)
			{
				const double X = PixelA.Component(C), Y = PixelB.Component(C);
				if (!FMath::IsFinite(X) || !FMath::IsFinite(Y)) { return Invalid(TEXT("Readback contains a non-finite value.")); }
				if (!bVisible) { continue; }
				if (bReplay)
				{
					const bool bBaseSaturated = FMath::Abs((*Background)[I].Component(C)) >= 65504.f;
					SceneA.bSaturated |= bBaseSaturated || FMath::Abs(Left[I].Component(C)) >= 65504.f;
					SceneB.bSaturated |= bBaseSaturated || FMath::Abs(Right[I].Component(C)) >= 65504.f;
				}
				const double Scale = FMath::Max(FMath::Abs(X), FMath::Abs(Y));
				Peak[C] = FMath::Max(Peak[C], Scale);
				Magnitude[C] += Scale;
				Delta[C] += FMath::Abs(X - Y);
			}
			if (!bFluid)
			{
				if (bA) { SceneA.Add(PixelA, I); }
				if (bB) { SceneB.Add(PixelB, I); }
				if (bA && bReplay) { SceneA.Add(PixelA, I, true); }
				if (bB && bReplay) { SceneB.Add(PixelB, I, true); }
			}
		}

		double RelativeError = 0;
		TArray<TSharedPtr<FJsonValue>> ChannelErrors;
		for (int32 C = 0; C < Channels; ++C)
		{
			const double Ratio = Magnitude[C] > 0 ? Delta[C] / Magnitude[C] : 0;
			RelativeError = FMath::Max(RelativeError, Ratio);
			ChannelErrors.Add(MakeShared<FJsonValueNumber>(Ratio));
		}
		Out.SetArrayField(TEXT("channelErrors"), ChannelErrors);
		Out.SetNumberField(TEXT("normalizedError"), RelativeError);
		Out.SetNumberField(TEXT("baselineCoverage"), double(ActiveA) / Left.Num());
		Out.SetNumberField(TEXT("candidateCoverage"), double(ActiveB) / Left.Num());
		Out.SetNumberField(TEXT("coverageDelta"), double(FMath::Abs(ActiveA - ActiveB)) / Left.Num());

		TArray<FColor> Before, After, Diff;
		Before.Reserve(Left.Num());
		After.Reserve(Left.Num());
		Diff.Reserve(Left.Num());
		for (int32 I = 0; I < Left.Num(); ++I)
		{
			Before.Add(DisplayColor(Left[I], bFluid));
			After.Add(DisplayColor(Right[I], bFluid));
			double Difference = 0;
			const FLinearColor PixelA = Foreground(Left[I], I), PixelB = Foreground(Right[I], I);
			if (Visible(PixelA, bFluid, bReplay) || Visible(PixelB, bFluid, bReplay))
			{
				for (int32 C = 0; C < Channels; ++C)
				{
					const double D = FMath::Abs(double(PixelA.Component(C)) - PixelB.Component(C));
					if (Peak[C] > 0) { Difference = FMath::Max(Difference, D / Peak[C]); }
				}
			}
			const float Level = float(FMath::Min(1.0, Difference * DiffGain));
			Diff.Add(FLinearColor(Level, Level * Level, 0, 1).ToFColorSRGB());
		}
		auto Save = [&](const TCHAR* Name, const TArray<FColor>& Pixels)
		{
			const FString Filename = FString::Printf(TEXT("%s%s_%04d.png"), bReplay ? TEXT("replay_") : TEXT(""), Name, Tick);
			if (!FImageUtils::SaveImageByExtension(*(OutputDirectory / Filename), FImageView(Pixels.GetData(), Width, Height))) { return false; }
			Out.SetStringField(FString(Name) + TEXT("Png"), Filename);
			return true;
		};
		if (!IFileManager::Get().MakeDirectory(*OutputDirectory, true) || !Save(TEXT("baseline"), Before)
			|| !Save(TEXT("candidate"), After) || !Save(TEXT("diff"), Diff)) { return Fail(TEXT("Could not save keyframe PNGs.")); }

		if (!bReady) { return Invalid(TEXT("Material shaders were incomplete during scene capture.")); }
		if (!ActiveA || !ActiveB) { return Invalid(TEXT("At least one keyframe has no visible foreground.")); }
		if (bReplay) { Out.SetNumberField(TEXT("boundaryPixels"), BoundaryPixels); }
		if (BoundaryPixels > 0) { return Invalid(TEXT("Visible pixels touch the camera boundary. Check clipping manually.")); }
		if (!bFluid)
		{
			if (SceneA.bSaturated || SceneB.bSaturated) { return Invalid(TEXT("Scene color saturated the FP16 render target.")); }
			if (!(SceneA.Energy > 0 && SceneB.Energy > 0)) { return Invalid(TEXT("No positive scene luminance.")); }
			SceneA.Compare(SceneB, Out);
		}
		Out.SetBoolField(TEXT("valid"), true);
		return true;
	}
}
