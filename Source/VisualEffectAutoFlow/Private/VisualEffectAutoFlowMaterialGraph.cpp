#include "VisualEffectAutoFlowMaterialGraph.h"

#include "Dom/JsonObject.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant2Vector.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionConstant4Vector.h"
#include "Materials/MaterialExpressionSubstrate.h"
#include "VisualEffectAutoFlowMaterialEdit.h"

namespace VisualEffectAutoFlowMaterialGraph
{
	// Only these engine expressions may be instantiated. Neither names of classes nor
	// editable UObject properties are taken from the request.
	struct FOp
	{
		const TCHAR* Name;
		const TCHAR* ClassSuffix;
		int32 Inputs;
	};
	static constexpr FOp Ops[] = {
		{TEXT("constant"), nullptr, 0}, {TEXT("uv"), TEXT("TextureCoordinate"), 0},
		{TEXT("particleColor"), TEXT("ParticleColor"), 0}, {TEXT("add"), TEXT("Add"), 2},
		{TEXT("subtract"), TEXT("Subtract"), 2}, {TEXT("multiply"), TEXT("Multiply"), 2},
		{TEXT("divide"), TEXT("Divide"), 2}, {TEXT("dot"), TEXT("DotProduct"), 2},
		{TEXT("append"), TEXT("AppendVector"), 2}, {TEXT("min"), TEXT("Min"), 2},
		{TEXT("max"), TEXT("Max"), 2}, {TEXT("power"), TEXT("Power"), 2},
		{TEXT("lerp"), TEXT("LinearInterpolate"), 3}, {TEXT("saturate"), TEXT("Saturate"), 1},
		{TEXT("oneMinus"), TEXT("OneMinus"), 1}, {TEXT("abs"), TEXT("Abs"), 1},
		{TEXT("sqrt"), TEXT("SquareRoot"), 1}, {TEXT("normalize"), TEXT("Normalize"), 1},
		{TEXT("mask"), TEXT("ComponentMask"), 1}
	};
	static constexpr int32 MaxNodes = 64;

	TSharedRef<FJsonObject> Contract()
	{
		auto Result = MakeShared<FJsonObject>();
		auto Arity = MakeShared<FJsonObject>();
		for (const auto& Op : Ops) { Arity->SetNumberField(Op.Name, Op.Inputs); }
		Result->SetObjectField(TEXT("inputCounts"), Arity);
		Result->SetNumberField(TEXT("maxNewNodes"), MaxNodes);
		Result->SetStringField(TEXT("syntax"), TEXT("graph = {nodes:[{id,op,inputs:[link,...]}],outputs:{emissive:link,opacity:link}}. "
			"link = {node,output?}. node is a source expression index or an earlier string id. output defaults to 0. "
			"Use id [A-Za-z_][A-Za-z0-9_]{0,47}. constant uses value (number or 2-4 numbers), mask uses channels (ordered subset of rgba). "
			"Inputs follow operation order. Omit inputs for zero-input nodes. Material changes are temporary experiments only."));
		return Result;
	}

	static bool IsName(const FString& Id)
	{
		if (Id.IsEmpty() || Id.Len() > 48 || FChar::IsDigit(Id[0])) { return false; }
		for (const TCHAR C : Id)
		{
			if (C > 127 || (C != '_' && !FChar::IsAlnum(C))) { return false; }
		}
		return true;
	}

	static bool IsIndex(const TSharedPtr<FJsonValue>& V, int32& Out)
	{
		if (!V || V->Type != EJson::Number) { return false; }
		const double N = V->AsNumber();
		if (!FMath::IsFinite(N) || N < 0 || N > MAX_int32 || static_cast<int32>(N) != N) { return false; }
		Out = static_cast<int32>(N);
		return true;
	}

	static bool Constant(const TSharedPtr<FJsonValue>& Value, TArray<float>& Out)
	{
		auto Read = [&Out](const TSharedPtr<FJsonValue>& V)
		{
			if (!V || V->Type != EJson::Number || !FMath::IsFinite(V->AsNumber()) || FMath::Abs(V->AsNumber()) > 1.e6) { return false; }
			Out.Add(static_cast<float>(V->AsNumber()));
			return true;
		};
		const TArray<TSharedPtr<FJsonValue>>* Values;
		if (!Value || !Value->TryGetArray(Values)) { return Read(Value); }
		if (Values->Num() < 2 || Values->Num() > 4) { return false; }
		for (const auto& Part : *Values) { if (!Read(Part)) { return false; } }
		return true;
	}

	static UClass* ExpressionClass(const FOp& Op, int32 Width)
	{
		switch (Width)
		{
			case 1: return UMaterialExpressionConstant::StaticClass();
			case 2: return UMaterialExpressionConstant2Vector::StaticClass();
			case 3: return UMaterialExpressionConstant3Vector::StaticClass();
			case 4: return UMaterialExpressionConstant4Vector::StaticClass();
			default: return FindObject<UClass>(nullptr, *FString::Printf(TEXT("/Script/Engine.MaterialExpression%s"), Op.ClassSuffix));
		}
	}

	// One parser for both syntax-only validation and building on a disposable copy.
	// A fresh name becomes addressable only after wiring all inputs, so new nodes form a DAG.
	struct FBuilder
	{
		UMaterial* Copy;
		FString& Error;
		TMap<FString, UMaterialExpression*> Named;
		int32 OriginalCount;
		FString Context = TEXT("graph");

		FBuilder(UMaterial* InCopy, FString& InError)
			: Copy(InCopy), Error(InError), OriginalCount(Copy ? Copy->GetExpressions().Num() : 0) {}

		bool Fail(const TCHAR* Reason)
		{
			Error = FString::Printf(TEXT("Material %s: %s"), *Context, Reason);
			return false;
		}

		bool Connect(const TSharedPtr<FJsonValue>& Value, FExpressionInput* Pin)
		{
			const TSharedPtr<FJsonObject>* Edge;
			if (!Value || !Value->TryGetObject(Edge)) { return Fail(TEXT("Expected a link with node and optional output.")); }
			const auto& Fields = (*Edge)->Values;
			const auto Node = Fields.FindRef(TEXT("node"));
			int32 Port = 0, Index;
			const bool bOutput = Fields.Contains(TEXT("output"));
			if (!Node || Fields.Num() != 1 + int32(bOutput) || (bOutput && !IsIndex(Fields.FindRef(TEXT("output")), Port)))
			{
				return Fail(TEXT("Only node and optional unsigned output index are allowed on links."));
			}
			UMaterialExpression* From = nullptr;
			if (IsIndex(Node, Index))
			{
				if (Copy && Index < OriginalCount) { From = Copy->GetExpressions()[Index]; }
			}
			else if (Node->Type == EJson::String && Named.Contains(Node->AsString())) { From = Named.FindRef(Node->AsString()); }
			else { return Fail(TEXT("Use a source expression index or an earlier node id.")); }
			if (!Copy) { return true; }
			if (!Pin || !From || !From->GetOutput(Port) || !IsFloatNumericType(From->GetOutputValueType(Port))
				|| From->IsResultMaterialAttributes(Port) || From->IsResultSubstrateMaterial(Port))
			{
				return Fail(TEXT("Missing input, source expression or numeric output pin."));
			}
			Pin->Connect(Port, From);
			return (Pin->Expression == From && Pin->OutputIndex == Port) || Fail(TEXT("Failed to connect output pin."));
		}

		bool Add(const FJsonObject& Obj)
		{
			FString Id, OpName, Channels;
			if (!Obj.HasTypedField<EJson::String>(TEXT("id")) || !Obj.TryGetStringField(TEXT("id"), Id) || !IsName(Id) || Named.Contains(Id)
				|| !Obj.HasTypedField<EJson::String>(TEXT("op")) || !Obj.TryGetStringField(TEXT("op"), OpName))
			{
				return Fail(TEXT("Expected unique ASCII identifier and op."));
			}
			Context = TEXT("node ") + Id;
			const FOp* Op = nullptr;
			for (const auto& Spec : Ops)
			{
				if (OpName.Equals(Spec.Name, ESearchCase::CaseSensitive)) { Op = &Spec; break; }
			}
			if (!Op) { return Fail(TEXT("Unknown graph operation.")); }
			const TArray<TSharedPtr<FJsonValue>>* Inputs = nullptr;
			if ((Obj.HasField(TEXT("inputs")) && !Obj.TryGetArrayField(TEXT("inputs"), Inputs)) || (Inputs ? Inputs->Num() : 0) != Op->Inputs)
			{
				return Fail(TEXT("Wrong number of inputs."));
			}
			const bool bConstant = OpName == TEXT("constant");
			const bool bMask = OpName == TEXT("mask");
			TArray<float> Components;
			if (bConstant && !Constant(Obj.Values.FindRef(TEXT("value")), Components)) { return Fail(TEXT("Expected bounded scalar or vector constant.")); }
			if (bMask)
			{
				if (!Obj.HasTypedField<EJson::String>(TEXT("channels")) || !Obj.TryGetStringField(TEXT("channels"), Channels) || Channels.IsEmpty())
				{
					return Fail(TEXT("Missing mask channels."));
				}
				FString Ordered;
				for (const TCHAR C : FString(TEXT("rgba"))) { if (Channels.Contains(FString::Chr(C), ESearchCase::CaseSensitive)) { Ordered.AppendChar(C); } }
				if (!Channels.Equals(Ordered, ESearchCase::CaseSensitive)) { return Fail(TEXT("Mask channels must be an ordered subset of rgba.")); }
			}
			if (Obj.Values.Num() != 2 + int32(Inputs != nullptr) + int32(bConstant || bMask)) { return Fail(TEXT("Unexpected graph node fields.")); }
			UMaterialExpression* Expr = nullptr;
			if (Copy)
			{
				UClass* Type = ExpressionClass(*Op, Components.Num());
				if (!Type || !Type->IsChildOf(UMaterialExpression::StaticClass())) { return Fail(TEXT("Material expression unavailable on this engine.")); }
				Expr = NewObject<UMaterialExpression>(Copy, Type, NAME_None, RF_Transient);
				Expr->Material = Copy;
				Expr->UpdateMaterialExpressionGuid(true, false);
				Copy->GetExpressionCollection().AddExpression(Expr);
				if (auto* Mask = Cast<UMaterialExpressionComponentMask>(Expr))
				{
					Mask->R = Channels.Contains(TEXT("r")); Mask->G = Channels.Contains(TEXT("g"));
					Mask->B = Channels.Contains(TEXT("b")); Mask->A = Channels.Contains(TEXT("a"));
				}
				if (Components.Num() == 1) { CastChecked<UMaterialExpressionConstant>(Expr)->R = Components[0]; }
				if (Components.Num() == 2)
				{
					auto* V = CastChecked<UMaterialExpressionConstant2Vector>(Expr);
					V->R = Components[0]; V->G = Components[1];
				}
				if (Components.Num() == 3) { CastChecked<UMaterialExpressionConstant3Vector>(Expr)->Constant = FLinearColor(Components[0], Components[1], Components[2]); }
				if (Components.Num() == 4) { CastChecked<UMaterialExpressionConstant4Vector>(Expr)->Constant = FLinearColor(Components[0], Components[1], Components[2], Components[3]); }
			}
			for (int32 I = 0; I < Op->Inputs; ++I)
			{
				if (!Connect((*Inputs)[I], Expr ? Expr->GetInput(I) : nullptr)) { return false; }
			}
			Named.Add(Id, Expr);
			return true;
		}

		bool Read(const FJsonObject& Graph)
		{
			const TArray<TSharedPtr<FJsonValue>>* Nodes;
			const TSharedPtr<FJsonObject>* Outputs;
			if (Graph.Values.Num() != 2 || !Graph.TryGetArrayField(TEXT("nodes"), Nodes) || Nodes->Num() > MaxNodes
				|| !Graph.TryGetObjectField(TEXT("outputs"), Outputs) || (*Outputs)->Values.Num() != 2)
			{
				return Fail(TEXT("Expected at most 64 new nodes and emissive/opacity outputs."));
			}
			for (const auto& Item : *Nodes)
			{
				Context = FString::Printf(TEXT("node %d"), Named.Num());
				const TSharedPtr<FJsonObject>* Row;
				if (!Item || !Item->TryGetObject(Row)) { return Fail(TEXT("Expected node object.")); }
				if (!Add(**Row)) { return false; }
			}
			FExpressionInput Color, Alpha;
			Context = TEXT("emissive");
			if (!Connect((*Outputs)->TryGetField(Context), &Color)) { return false; }
			Context = TEXT("opacity");
			if (!Connect((*Outputs)->TryGetField(Context), &Alpha)) { return false; }
			if (!Copy) { return true; }
			auto& Data = *Copy->GetEditorOnlyData();
			auto* Legacy = Cast<UMaterialExpressionSubstrateShadingModels>(Data.FrontMaterial.Expression);
			if (Legacy)
			{
				if (!Legacy->IsIn(Copy)) { return Fail(TEXT("Substrate adapter is not isolated.")); }
				Legacy->EmissiveColor = Color;
				Legacy->Opacity = Alpha;
			}
			else
			{
				Data.EmissiveColor = FColorMaterialInput();
				Data.EmissiveColor.Connect(Color.OutputIndex, Color.Expression);
			}
			Data.Opacity = FScalarMaterialInput();
			Data.Opacity.Connect(Alpha.OutputIndex, Alpha.Expression);
			return true;
		}
	};

	bool Rewrite(UMaterial& Copy, const FJsonObject& Graph, FString& Error)
	{
		check(Copy.HasAnyFlags(RF_Transient));
		return FBuilder(&Copy, Error).Read(Graph);
	}
}

bool VisualEffectAutoFlowMaterialEdit::ValidateGraph(const FJsonObject& Graph, FString& Error)
{
	return VisualEffectAutoFlowMaterialGraph::FBuilder(nullptr, Error).Read(Graph);
}
