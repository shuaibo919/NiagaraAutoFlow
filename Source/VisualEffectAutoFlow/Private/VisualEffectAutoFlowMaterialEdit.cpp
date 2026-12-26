#include "VisualEffectAutoFlowMaterialEdit.h"
#include "VisualEffectAutoFlowMaterialGraph.h"

#include "Dom/JsonObject.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionSubstrate.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "RHI.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

namespace VisualEffectAutoFlowMaterialEdit
{
	static bool Reject(FString& Error, const TCHAR* Message)
	{
		Error = Message;
		return false;
	}

	static bool Supported(UMaterialInterface& Source, FString& Error)
	{
		UMaterial* Material = Cast<UMaterial>(&Source);
		const auto* Data = Material ? Material->GetEditorOnlyData() : nullptr;
		if (!Data || Material->MaterialDomain != MD_Surface || !Material->GetShadingModels().HasOnlyShadingModel(MSM_Unlit)
			|| (Source.GetBlendMode() != BLEND_Additive && Source.GetBlendMode() != BLEND_Translucent))
		{
			return Reject(Error, TEXT("Requires a direct unlit additive or translucent surface material."));
		}
		if (Material->bUseMaterialAttributes || Data->MaterialAttributes.IsConnected()
			|| Data->WorldPositionOffset.IsConnected() || Data->PixelDepthOffset.IsConnected() || Data->Displacement.IsConnected()
			|| Data->Refraction.IsConnected() || Data->OpacityMask.IsConnected()
			|| (Data->FrontMaterial.IsConnected() && !Cast<UMaterialExpressionSubstrateShadingModels>(Data->FrontMaterial.Expression)))
		{
			return Reject(Error, TEXT("Material needs geometry, depth, refraction, attributes or a custom Substrate graph."));
		}
		for (const auto& UV : Data->CustomizedUVs)
		{
			if (UV.IsConnected()) { return Reject(Error, TEXT("Customized vertex UVs require an explicit vertex contract.")); }
		}
		return true;
	}

	static TSharedRef<FJsonObject> Link(const FExpressionInput& Input, const TMap<UMaterialExpression*, int32>& Ids)
	{
		auto Edge = MakeShared<FJsonObject>();
		if (const int32* Index = Ids.Find(Input.Expression))
		{
			Edge->SetNumberField(TEXT("node"), *Index);
			Edge->SetNumberField(TEXT("output"), Input.OutputIndex);
			if (Input.Mask)
			{
				FString Mask;
				if (Input.MaskR) { Mask += TEXT("r"); }
				if (Input.MaskG) { Mask += TEXT("g"); }
				if (Input.MaskB) { Mask += TEXT("b"); }
				if (Input.MaskA) { Mask += TEXT("a"); }
				Edge->SetStringField(TEXT("swizzle"), Mask);
			}
		}
		return Edge;
	}

	TSharedRef<FJsonObject> Describe(UMaterialInterface& Source)
	{
		check(IsInGameThread());
		auto Graph = MakeShared<FJsonObject>();
		FString Error;
		Graph->SetStringField(TEXT("source"), Source.GetPathName());
		Graph->SetStringField(TEXT("blendMode"), StaticEnum<EBlendMode>()->GetNameStringByValue(Source.GetBlendMode()));
		Graph->SetBoolField(TEXT("twoSided"), Source.IsTwoSided());
		Graph->SetBoolField(TEXT("editable"), Supported(Source, Error));
		Graph->SetStringField(TEXT("reason"), Error);
		Graph->SetStringField(TEXT("contract"), TEXT("Replace emissive and opacity. Read float2 UV and float4 ParticleColor. Assign float4 OutColor (linear RGB, opacity)."));
		Graph->SetObjectField(TEXT("graphExperiment"), VisualEffectAutoFlowMaterialGraph::Contract());
		const UMaterial* Material = Cast<UMaterial>(&Source);
		const auto* Data = Material ? Material->GetEditorOnlyData() : nullptr;
		if (!Data) { return Graph; }
		TMap<UMaterialExpression*, int32> Ids;
		const auto Expressions = Material->GetExpressions();
		for (int32 I = 0; I < Expressions.Num(); ++I)
		{
			if (Expressions[I]) { Ids.Add(Expressions[I], I); }
		}
		TArray<TSharedPtr<FJsonValue>> Nodes;
		for (UMaterialExpression* Expr : Expressions)
		{
			if (!Expr) { continue; }
			auto Node = MakeShared<FJsonObject>();
			Node->SetNumberField(TEXT("id"), Ids.FindChecked(Expr));
			Node->SetStringField(TEXT("type"), Expr->GetClass()->GetName());
			TArray<TSharedPtr<FJsonValue>> Pins;
			for (int32 Index = 0; ; ++Index)
			{
				const auto* Input = Expr->GetInput(Index);
				if (!Input) { break; }
				auto Pin = Link(*Input, Ids);
				Pin->SetStringField(TEXT("name"), Expr->GetInputName(Index).ToString());
				Pins.Add(MakeShared<FJsonValueObject>(Pin));
			}
			Node->SetArrayField(TEXT("inputs"), MoveTemp(Pins));
			TArray<TSharedPtr<FJsonValue>> Ports;
			for (const FExpressionOutput& Port : Expr->GetOutputs())
			{
				auto Pin = MakeShared<FJsonObject>();
				Pin->SetNumberField(TEXT("output"), Ports.Num());
				if (!Port.OutputName.IsNone()) { Pin->SetStringField(TEXT("name"), Port.OutputName.ToString()); }
				if (Port.Mask)
				{
					FString Mask;
					if (Port.MaskR) { Mask += TEXT("r"); }
					if (Port.MaskG) { Mask += TEXT("g"); }
					if (Port.MaskB) { Mask += TEXT("b"); }
					if (Port.MaskA) { Mask += TEXT("a"); }
					Pin->SetStringField(TEXT("swizzle"), Mask);
				}
				Ports.Add(MakeShared<FJsonValueObject>(Pin));
			}
			Node->SetArrayField(TEXT("ports"), MoveTemp(Ports));
			auto Values = MakeShared<FJsonObject>();
			// Only numeric node settings and parameter names. Never export arbitrary object internals.
			for (TFieldIterator<FProperty> It(Expr->GetClass()); It; ++It)
			{
				FProperty* Property = *It;
				if (Property->GetOwnerClass() == UMaterialExpression::StaticClass() || !Property->HasAnyPropertyFlags(CPF_Edit)) { continue; }
				const auto* Struct = CastField<FStructProperty>(Property);
				if (Property->IsA<FNumericProperty>() || Property->IsA<FBoolProperty>() || Property->IsA<FEnumProperty>()
					|| Property->IsA<FNameProperty>() || (Struct && Struct->Struct == TBaseStructure<FLinearColor>::Get()))
				{
					FString Text;
					Property->ExportText_InContainer(0, Text, Expr, nullptr, Expr, PPF_None);
					Values->SetStringField(Property->GetName(), Text);
				}
			}
			if (const auto* Custom = Cast<UMaterialExpressionCustom>(Expr)) { Values->SetStringField(TEXT("code"), Custom->Code); }
			Node->SetObjectField(TEXT("settings"), Values);
			Nodes.Add(MakeShared<FJsonValueObject>(Node));
		}
		Graph->SetArrayField(TEXT("nodes"), MoveTemp(Nodes));
		auto Outputs = MakeShared<FJsonObject>();
		const auto* Legacy = Cast<UMaterialExpressionSubstrateShadingModels>(Data->FrontMaterial.Expression);
		Outputs->SetObjectField(TEXT("emissive"), Link(Legacy ? Legacy->EmissiveColor : static_cast<const FExpressionInput&>(Data->EmissiveColor), Ids));
		Outputs->SetObjectField(TEXT("opacity"), Link(Legacy ? Legacy->Opacity : static_cast<const FExpressionInput&>(Data->Opacity), Ids));
		Graph->SetObjectField(TEXT("outputs"), Outputs);
		return Graph;
	}

	static FString Code(const FString& Hlsl)
	{
		return TEXT("float4 OutColor = 0;\n") + Hlsl + TEXT("\nreturn OutColor;");
	}

	static bool Compiled(UMaterial& Material, FString& Error)
	{
		if (GUsingNullRHI || !GDynamicRHI) { return Reject(Error, TEXT("Material validation requires a rendering RHI.")); }
		Material.EnsureIsComplete();
		auto* Resource = Material.GetMaterialResource(GMaxRHIShaderPlatform);
		if (!Resource) { return Reject(Error, TEXT("Missing material resource for this shader platform.")); }
		if (!Resource->GetCompileErrors().IsEmpty())
		{
			Error = FString::Join(Resource->GetCompileErrors(), TEXT("\n")).Left(4096);
			return false;
		}
		if (!Resource->GetGameThreadShaderMap() || !Resource->IsGameThreadShaderMapComplete())
		{
			return Reject(Error, TEXT("Incomplete material shader map. Fallback shaders are not valid candidates."));
		}
		return true;
	}

	// ParticleColor is not a MinimalAPI class in some engine branches. Look it up by its reflected name.
	static UClass* ParticleClass()
	{
		return FindObject<UClass>(nullptr, TEXT("/Script/Engine.MaterialExpressionParticleColor"));
	}

	UMaterial* BuildGraph(UMaterialInterface& Source, const FJsonObject& Graph, FString& Error, UObject* Outer)
	{
		check(IsInGameThread());
		if (!Supported(Source, Error) || !ValidateGraph(Graph, Error)) { return nullptr; }
		if (!Outer || (Outer->GetPackage() != GetTransientPackage() && Outer->GetPackage() == Source.GetPackage()))
		{
			Error = TEXT("Material experiments require a separate temporary outer.");
			return nullptr;
		}
		UMaterial* Original = CastChecked<UMaterial>(&Source);
		const FName Name = MakeUniqueObjectName(Outer, UMaterial::StaticClass(), TEXT("AF_GraphExperiment"));
		TStrongObjectPtr<UMaterial> Copy(DuplicateObject<UMaterial>(Original, Outer, Name));
		if (!Copy.IsValid() || !Copy->GetEditorOnlyData() || Copy->GetEditorOnlyData() == Original->GetEditorOnlyData())
		{
			Error = TEXT("Cannot isolate the material experiment.");
			return nullptr;
		}
		Copy->ClearFlags(RF_Public | RF_Standalone);
		Copy->SetFlags(RF_Transient);
		const auto Originals = Original->GetExpressions();
		const auto Clones = Copy->GetExpressions();
		if (Originals.Num() != Clones.Num()) { Error = TEXT("Material expression count changed during duplication."); return nullptr; }
		for (int32 I = 0; I < Originals.Num(); ++I)
		{
			// The index in the source snapshot is the stable ID within this experiment.
			if (!Originals[I] && !Clones[I]) { continue; }
			if (!Originals[I] || !Clones[I] || !Clones[I]->IsIn(Copy.Get()) || Originals[I]->GetClass() != Clones[I]->GetClass()
				|| Originals[I]->GetFName() != Clones[I]->GetFName())
			{
				Error = FString::Printf(TEXT("Source expression %d could not be mapped to its private copy."), I);
				return nullptr;
			}
		}
		Copy->SetUsageByFlag(MATUSAGE_NiagaraSprites, true);
		if (!VisualEffectAutoFlowMaterialGraph::Rewrite(*Copy, Graph, Error)) { return nullptr; }
		Copy->PreEditChange(nullptr);
		Copy->PostEditChange();
		return Compiled(*Copy, Error) ? Copy.Get() : nullptr;
	}

	bool Verify(UMaterialInterface& Candidate, const FString& Hlsl, FString& Error)
	{
		check(IsInGameThread());
		if (!Supported(Candidate, Error)) { return false; }
		auto& Material = *CastChecked<UMaterial>(&Candidate);
		const auto* Data = Material.GetEditorOnlyData();
		const auto* Legacy = Cast<UMaterialExpressionSubstrateShadingModels>(Data->FrontMaterial.Expression);
		const auto* RGB = Cast<UMaterialExpressionComponentMask>(Legacy ? Legacy->EmissiveColor.Expression : Data->EmissiveColor.Expression);
		const auto* Alpha = Cast<UMaterialExpressionComponentMask>(Legacy ? Legacy->Opacity.Expression : Data->Opacity.Expression);
		const auto* Custom = RGB ? Cast<UMaterialExpressionCustom>(RGB->Input.Expression) : nullptr;
		if (!Custom || !Alpha || Alpha->Input.Expression != Custom || !RGB->R || !RGB->G || !RGB->B || RGB->A
			|| Alpha->R || Alpha->G || Alpha->B || !Alpha->A || Custom->OutputType != CMOT_Float4
			|| !Custom->Code.Equals(Code(Hlsl), ESearchCase::CaseSensitive) || Custom->Inputs.Num() != 2
			|| !Custom->AdditionalDefines.IsEmpty() || !Custom->AdditionalOutputs.IsEmpty() || !Custom->IncludeFilePaths.IsEmpty()
			|| !Material.GetUsageByFlag(MATUSAGE_NiagaraSprites))
		{
			return Reject(Error, TEXT("Material candidate outputs or custom code differ from the submitted algorithm."));
		}
		const auto& UV = Custom->Inputs[0];
		const auto& Particle = Custom->Inputs[1];
		const auto* TexCoord = Cast<UMaterialExpressionTextureCoordinate>(UV.Input.Expression);
		if (UV.InputName != TEXT("UV") || !TexCoord || TexCoord->CoordinateIndex != 0 || TexCoord->UTiling != 1 || TexCoord->VTiling != 1
			|| Particle.InputName != TEXT("ParticleColor") || !Particle.Input.Expression
			|| Particle.Input.Expression->GetClass() != ParticleClass() || Particle.Input.OutputIndex != 5)
		{
			return Reject(Error, TEXT("Unexpected material input bindings."));
		}
		return Compiled(Material, Error);
	}

	UMaterial* Build(UMaterialInterface& Source, const FString& Hlsl, bool bCountCoverage, FString& Error, UObject* Outer)
	{
		check(IsInGameThread());
		if (!Supported(Source, Error)) { return nullptr; }
		if (!Outer || !ParticleClass() || (!bCountCoverage && Hlsl.TrimStartAndEnd().IsEmpty()))
		{
			Error = TEXT("Missing candidate outer, particle color expression, or algorithm.");
			return nullptr;
		}

		const FName Name = MakeUniqueObjectName(Outer, UMaterial::StaticClass(), FName(bCountCoverage ? TEXT("AF_Coverage") : TEXT("AF_Algorithm")));
		TStrongObjectPtr<UMaterial> Copy(DuplicateObject<UMaterial>(CastChecked<UMaterial>(&Source), Outer, Name));
		if (!Copy.IsValid() || !Copy->GetEditorOnlyData() || Copy->GetEditorOnlyData() == CastChecked<UMaterial>(&Source)->GetEditorOnlyData())
		{
			Error = TEXT("Could not isolate material graph from its source.");
			return nullptr;
		}
		auto& Material = *Copy;
		Material.ClearFlags(RF_Public | RF_Standalone | RF_Transient);
		if (Outer == GetTransientPackage()) { Material.SetFlags(RF_Transient); }
		auto& Data = *Material.GetEditorOnlyData();
		// Preserve an existing engine-generated Substrate shading-model adapter. Disconnect all
		// legacy graph links before building a new graph owned exclusively by the copy.
		auto* Legacy = Cast<UMaterialExpressionSubstrateShadingModels>(Data.FrontMaterial.Expression);
		Material.GetExpressionCollection().Empty();
		for (int32 Index = 0; Index < MP_MAX; ++Index)
		{
			if (auto* Input = Material.GetExpressionInputForProperty(EMaterialProperty(Index))) { *Input = FExpressionInput(); }
		}
		Data.EmissiveColor = FColorMaterialInput();
		Data.Opacity = FScalarMaterialInput();
		if (Legacy)
		{
			for (FExpressionInputIterator It(Legacy); It; ++It) { *It.Input = FExpressionInput(); }
			Material.GetExpressionCollection().AddExpression(Legacy);
			Data.FrontMaterial.Connect(0, Legacy);
		}

		Material.SetUsageByFlag(MATUSAGE_NiagaraSprites, true);
		Material.SetShadingModel(MSM_Unlit);
		if (bCountCoverage)
		{
			Material.BlendMode = BLEND_Additive;
			Material.TranslucencyPass = MTP_AfterDOF;
			Material.bUseTranslucencyVertexFog = false;
			Material.bApplyCloudFogging = false;
			Material.bComputeFogPerPixel = false;
			Material.RefractionMethod = RM_None;
		}
		auto Add = [&](UClass* Type, int32 X, int32 Y)
		{
			auto* Node = NewObject<UMaterialExpression>(&Material, Type, NAME_None, RF_Transactional);
			Material.GetExpressionCollection().AddExpression(Node);
			Node->Material = &Material;
			Node->MaterialExpressionEditorX = X;
			Node->MaterialExpressionEditorY = Y;
			Node->UpdateMaterialExpressionGuid(true, false);
			return Node;
		};

		auto* UV = Add(UMaterialExpressionTextureCoordinate::StaticClass(), -1100, -150);
		auto* Particle = Add(ParticleClass(), -1100, 100);
		auto* Custom = CastChecked<UMaterialExpressionCustom>(Add(UMaterialExpressionCustom::StaticClass(), -820, 0));
		const FString Body = bCountCoverage ? FString(TEXT("OutColor = float4(1, 1, 1, 1);")) : Hlsl;
		Custom->Description = bCountCoverage ? TEXT("AutoFlow sprite coverage") : TEXT("AutoFlow sprite algorithm");
		Custom->Code = Code(Body);
		Custom->OutputType = CMOT_Float4;
		Custom->Inputs.SetNum(2);
		Custom->Inputs[0].InputName = TEXT("UV");
		Custom->Inputs[0].Input.Connect(0, UV);
		Custom->Inputs[1].InputName = TEXT("ParticleColor");
		if (!Particle->GetOutput(5)) { Error = TEXT("ParticleColor has no RGBA output."); return nullptr; }
		Custom->Inputs[1].Input.Connect(5, Particle);

		// Explicit component masks survive graph rebuilds and legacy-to-Substrate conversion.
		auto MakeMask = [&](bool bRGB)
		{
			auto* Mask = CastChecked<UMaterialExpressionComponentMask>(Add(UMaterialExpressionComponentMask::StaticClass(), -420, bRGB ? -100 : 100));
			Mask->R = bRGB;
			Mask->G = bRGB;
			Mask->B = bRGB;
			Mask->A = !bRGB;
			Mask->Input.Connect(0, Custom);
			return Mask;
		};
		auto* RGB = MakeMask(true);
		auto* Alpha = MakeMask(false);
		if (Legacy)
		{
			Legacy->EmissiveColor.Connect(0, RGB);
			Legacy->Opacity.Connect(0, Alpha);
		}
		else { Data.EmissiveColor.Connect(0, RGB); }
		Data.Opacity.Connect(0, Alpha);

		Material.PreEditChange(nullptr);
		Material.PostEditChange();
		return Verify(Material, Body, Error) ? Copy.Get() : nullptr;
	}
}
