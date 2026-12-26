#include "VisualEffectAutoFlowRaster.h"

#include "Components/SceneCaptureComponent2D.h"
#include "Dom/JsonObject.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "ImageUtils.h"
#include "Materials/Material.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "VisualEffectAutoFlowMaterialEdit.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "RenderingThread.h"
#include "TextureResource.h"
#include "UObject/StrongObjectPtr.h"

namespace VisualEffectAutoFlowRaster
{
	TSharedRef<FJsonObject> Measure(USceneCaptureComponent2D& View, UNiagaraSystem& PrivateSystem,
		const TArray<UNiagaraComponent*>& Instances, const FString& Directory, const FString& Side, int32 Tick)
	{
		auto Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("method"), TEXT("AdditiveFragmentCount"));
		Row->SetStringField(TEXT("scope"), TEXT("Single-sample sprite raster coverage after scene depth. Includes fully transparent parts of the triangles. Not PS invocations, shader time or opacity-weighted coverage."));
		Row->SetNumberField(TEXT("tick"), Tick);
		Row->SetBoolField(TEXT("available"), false);
		auto Fail = [&](const FString& Reason) { Row->SetStringField(TEXT("reason"), Reason); return Row; };
		auto* Target = View.TextureTarget.Get();
		if (!Target || Target->GetFormat() != PF_FloatRGBA || Instances.IsEmpty()
			|| PrivateSystem.GetOuter() != GetTransientPackage() || !PrivateSystem.HasAnyFlags(RF_Transient))
		{
			return Fail(TEXT("Requires isolated instances and a linear FP16 capture."));
		}
		const int32 Width = Target->SizeX, Height = Target->SizeY;
		Row->SetNumberField(TEXT("width"), Width);
		Row->SetNumberField(TEXT("height"), Height);

		TArray<UNiagaraSpriteRendererProperties*> Slots;
		TMap<UMaterialInterface*, UMaterial*> Markers;
		TArray<TStrongObjectPtr<UMaterial>> KeepAlive;
		for (const auto& Handle : PrivateSystem.GetEmitterHandles())
		{
			if (!Handle.GetIsEnabled()) { continue; }
			if (!Handle.GetEmitterData()) { return Fail(TEXT("No stateful emitter.")); }
			for (auto* Renderer : Handle.GetEmitterData()->GetRenderers())
			{
				if (!Renderer || !Renderer->GetIsEnabled()) { continue; }
				auto* Slot = Cast<UNiagaraSpriteRendererProperties>(Renderer);
				if (!Slot || !Slot->IsIn(&PrivateSystem) || !Slot->Material || Slot->MICMaterial
					|| Renderer->NeedsMIDsForMaterials() || !Slot->MaterialUserParamBinding.Parameter.GetName().IsNone())
				{
					return Fail(TEXT("Only isolated sprite geometry with fixed materials is supported."));
				}
				if (!Markers.Contains(Slot->Material.Get()))
				{
					FString Error;
					auto* Marker = VisualEffectAutoFlowMaterialEdit::Build(*Slot->Material, FString(), true, Error, GetTransientPackage());
					if (!Marker) { return Fail(Error); }
					KeepAlive.Emplace(Marker);
					Markers.Add(Slot->Material.Get(), Marker);
				}
				Slots.Add(Slot);
			}
		}
		if (Slots.IsEmpty()) { return Fail(TEXT("No active sprite renderer.")); }
		for (auto* C : Instances)
		{
			if (!C || C->GetAsset() != &PrivateSystem || !C->IsRegistered()) { return Fail(TEXT("Unexpected replay component.")); }
		}
		// The final frame is frozen. The private clones and their proxies are discarded after this measurement.
		FlushRenderingCommands();
		for (auto* Slot : Slots) { Slot->Material = Markers.FindChecked(Slot->Material.Get()); }
		for (auto* C : Instances)
		{
			C->MarkRenderStateDirty();
			C->MarkRenderDynamicDataDirty();
		}
		View.GetWorld()->SendAllEndOfFrameUpdates();
		const auto Hidden = View.HiddenComponents;
		const auto Flags = View.ShowFlags;
		ON_SCOPE_EXIT { View.HiddenComponents = Hidden; View.ShowFlags = Flags; };
		View.ShowFlags.SetFog(false);
		View.ShowFlags.SetAtmosphere(false);
		View.ShowFlags.SetAntiAliasing(false);
		View.ShowFlags.SetEyeAdaptation(false);
		View.ShowFlags.SetPostProcessing(false);
		auto Read = [&](bool bBackground, TArray<FLinearColor>& Pixels)
		{
			View.HiddenComponents = Hidden;
			if (bBackground) { for (auto* C : Instances) { View.HiddenComponents.Add(C); } }
			View.CaptureScene();
			FReadSurfaceDataFlags ReadFlags(RCM_MinMax);
			ReadFlags.SetLinearToGamma(false);
			auto* Surface = Target->GameThread_GetRenderTargetResource();
			return Surface && Surface->ReadLinearColorPixels(Pixels, ReadFlags) && Pixels.Num() == Width * Height;
		};
		TArray<FLinearColor> Base, Counted, Check;
		if (!Read(true, Base) || !Read(false, Counted) || !Read(true, Check))
		{
			return Fail(TEXT("Unable to read linear raster count."));
		}

		TArray<FColor> Heat;
		TArray<uint16> Layers;
		Heat.Reserve(Base.Num());
		Layers.Reserve(Base.Num());
		int64 Fragments = 0;
		int32 Peak = 0, Covered = 0, Overlap = 0;
		for (int32 I = 0; I < Base.Num(); ++I)
		{
			const auto D = Counted[I] - Base[I];
			// With additive unit RGB the three recovered integers must agree. Reject rather than
			// silently interpreting a fallback shader, clipped signal, blend or unstable background.
			if (!FMath::IsFinite(D.R) || D.R < -0.25f || D.R > 1024.25f) { return Fail(TEXT("Invalid or saturated FP16 count.")); }
			const int32 N = FMath::RoundToInt(D.R);
			for (int32 Channel = 0; Channel < 3; ++Channel)
			{
				const float Delta = D.Component(Channel);
				const float Drift = Check[I].Component(Channel) - Base[I].Component(Channel);
				if (!FMath::IsFinite(Delta) || !FMath::IsFinite(Drift) || FMath::Abs(Drift) > 0.001f
					|| FMath::Abs(Delta - N) > 0.25f || (N && FMath::Abs(Base[I].Component(Channel)) > 128))
				{
					return Fail(TEXT("Non-integral unit blend or changing background. No exact counts reported."));
				}
			}
			Fragments += N;
			Peak = FMath::Max(Peak, N);
			Covered += N > 0;
			Overlap += N > 1;
			Layers.Add(uint16(N));
			Heat.Add(!N ? FColor::Black : N == 1 ? FColor(35, 120, 220) : N <= 3 ? FColor(22, 195, 160)
				: N <= 7 ? FColor(255, 209, 72) : N <= 15 ? FColor(251, 112, 39) : FColor(226, 39, 81));
		}
		if (!Covered) { return Fail(TEXT("No raster coverage. Check the camera and sprite material.")); }
		const FString Stem = TEXT("raster_") + Side;
		const FString Png = Stem + TEXT(".png"), Raw = Stem + TEXT(".u16le");
		TArrayView<const uint8> Bytes(reinterpret_cast<const uint8*>(Layers.GetData()), Layers.Num() * int32(sizeof(uint16)));
		if (!FImageUtils::SaveImageByExtension(*(Directory / Png), FImageView(Heat.GetData(), Width, Height))
			|| !FFileHelper::SaveArrayToFile(Bytes, *(Directory / Raw))) { return Fail(TEXT("Cannot save coverage images.")); }
		Row->SetStringField(TEXT("heatmapPng"), Png);
		Row->SetStringField(TEXT("countsFile"), Raw);
		Row->SetStringField(TEXT("legend"), TEXT("black 0, blue 1, green 2-3, yellow 4-7, orange 8-15, red 16+"));
		Row->SetNumberField(TEXT("coveredPixels"), Covered);
		Row->SetNumberField(TEXT("fragments"), double(Fragments));
		Row->SetNumberField(TEXT("peakLayers"), Peak);
		Row->SetNumberField(TEXT("meanLayers"), double(Fragments) / Covered);
		Row->SetNumberField(TEXT("overlapRatio"), double(Overlap) / Covered);
		Row->SetNumberField(TEXT("screenLayers"), double(Fragments) / Base.Num());
		Row->SetStringField(TEXT("reason"), TEXT(""));
		Row->SetBoolField(TEXT("available"), true);
		return Row;
	}
}
