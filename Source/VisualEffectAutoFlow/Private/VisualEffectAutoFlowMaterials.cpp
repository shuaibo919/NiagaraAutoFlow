#include "VisualEffectAutoFlowMaterials.h"
#include "VisualEffectAutoFlowMaterialEdit.h"

#include "Dom/JsonObject.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShared.h"
#include "MaterialShaderType.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraSystem.h"
#include "RHI.h"
#include "Shader.h"
#include "VertexFactory.h"

namespace VisualEffectAutoFlowMaterials
{
	static void ReadShaderStats(const UMaterialInterface& Material, FJsonObject& Row)
	{
		// Inspect the same platform as the preview. Missing data on a cold shader map is not a zero-cost shader.
		const FMaterialResource* Resource = Material.GetMaterialResource(GMaxRHIShaderPlatform);
		const FMaterialShaderMap* Map = Resource && Resource->IsGameThreadShaderMapComplete()
			? Resource->GetGameThreadShaderMap() : nullptr;
		Row.SetBoolField(TEXT("shaderMapReady"), Map != nullptr);
		for (const TCHAR* Field : { TEXT("samplers"), TEXT("estimatedPixelTextureSamples"), TEXT("estimatedVertexTextureSamples"),
			TEXT("pixelInstructionsMax"), TEXT("vertexInstructionsMax"), TEXT("niagaraShaderCount") })
		{
			Row.SetField(Field, MakeShared<FJsonValueNull>());
		}
		if (!Map) { return; }

		const int32 Samplers = Resource->GetSamplerUsage();
		if (Samplers >= 0) { Row.SetNumberField(TEXT("samplers"), Samplers); }
		uint32 VS = 0, PS = 0;
		Resource->GetEstimatedNumTextureSamples(VS, PS);
		Row.SetNumberField(TEXT("estimatedPixelTextureSamples"), PS);
		Row.SetNumberField(TEXT("estimatedVertexTextureSamples"), VS);

		// Retain permutations (including vertex factory identity), unlike a shader type name lookup.
		TMap<FShaderId, TShaderRef<FShader>> Shaders;
		Map->GetShaderList(Shaders);
		int32 Count = 0;
		uint32 PixelMax = 0, VertexMax = 0;
		for (const auto& Pair : Shaders)
		{
			if (!Pair.Key.VFType || !FCString::Strstr(Pair.Key.VFType->GetName(), TEXT("Niagara")) || !Pair.Value.IsValid()) { continue; }
			const uint32 Instructions = Pair.Value->GetNumInstructions();
			switch (Pair.Value->GetFrequency())
			{
			case SF_Pixel: PixelMax = FMath::Max(PixelMax, Instructions); ++Count; break;
			case SF_Vertex: VertexMax = FMath::Max(VertexMax, Instructions); ++Count; break;
			default: break;
			}
		}
		Row.SetNumberField(TEXT("niagaraShaderCount"), Count);
		// Some backends strip per-shader editor statistics even when the shader is resident.
		if (PixelMax) { Row.SetNumberField(TEXT("pixelInstructionsMax"), PixelMax); }
		if (VertexMax) { Row.SetNumberField(TEXT("vertexInstructionsMax"), VertexMax); }
	}

	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System, const TArray<FString>* Preview)
	{
		check(IsInGameThread());
		TArray<TSharedPtr<FJsonValue>> Renderers, Materials;
		TSet<const UMaterialInterface*> Seen;
		int32 TranslucentCount = 0;
		for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
		{
			if (!Handle.GetIsEnabled()) { continue; }
			Handle.ForEachEnabledRendererWithIndex([&](const UNiagaraRendererProperties* Renderer, int32 Index)
			{
				TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
				Entry->SetStringField(TEXT("emitter"), Handle.GetName().ToString());
				Entry->SetStringField(TEXT("emitterHandleId"), Handle.GetId().ToString(EGuidFormats::Digits));
				Entry->SetNumberField(TEXT("index"), Index);
				Entry->SetStringField(TEXT("type"), Renderer->GetClass()->GetName());
				Entry->SetBoolField(TEXT("allowedOnCurrentPlatform"), System.IsAllowedByScalability()
					&& Handle.IsAllowedByScalability() && Renderer->GetIsActive());
				TArray<UMaterialInterface*> Slots;
				Renderer->GetUsedMaterials(nullptr, Slots);
				TArray<TSharedPtr<FJsonValue>> Paths;
				for (UMaterialInterface* Material : Slots)
				{
					if (!Material) { Paths.Add(MakeShared<FJsonValueNull>()); continue; }
					Paths.Add(MakeShared<FJsonValueString>(Material->GetPathName()));
					if (Seen.Contains(Material)) { continue; }
					Seen.Add(Material);
					const bool bTranslucent = IsTranslucentBlendMode(*Material);
					if (bTranslucent) { ++TranslucentCount; }
					TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
					Row->SetStringField(TEXT("path"), Material->GetPathName());
					Row->SetStringField(TEXT("blendMode"), StaticEnum<EBlendMode>()->GetNameStringByValue(Material->GetBlendMode()));
					Row->SetBoolField(TEXT("translucent"), bTranslucent);
					Row->SetBoolField(TEXT("twoSided"), Material->IsTwoSided());
					Row->SetStringField(TEXT("shadingModels"), GetShadingModelFieldString(Material->GetShadingModels()));
					ReadShaderStats(*Material, *Row);
					if (Preview)
					{
						const auto Graph = VisualEffectAutoFlowMaterialEdit::Describe(*Material);
						Row->SetObjectField(TEXT("graph"), Graph);
						bool bEditable = false;
						Row->SetBoolField(TEXT("previewAllowed"), Preview->Contains(Material->GetPathName())
							&& Graph->TryGetBoolField(TEXT("editable"), bEditable) && bEditable);
					}
					Materials.Add(MakeShared<FJsonValueObject>(Row));
				}
				Entry->SetArrayField(TEXT("materials"), MoveTemp(Paths));
				Renderers.Add(MakeShared<FJsonValueObject>(Entry));
			});
		}
		TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("scope"), TEXT("Enabled asset renderers before per-instance overrides. Unique materials. Texture samples are compiler estimates. Instruction maxima span resident Niagara vertex factory permutations and passes, not live draw counts or GPU time. Null means unavailable."));
		Result->SetNumberField(TEXT("rendererCount"), Renderers.Num());
		Result->SetNumberField(TEXT("materialCount"), Materials.Num());
		Result->SetNumberField(TEXT("translucentMaterialCount"), TranslucentCount);
		Result->SetArrayField(TEXT("renderers"), MoveTemp(Renderers));
		Result->SetArrayField(TEXT("materials"), MoveTemp(Materials));
		return Result;
	}
}
