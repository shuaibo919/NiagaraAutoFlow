#include "VisualEffectAutoFlowPlan.h"

#include "Dom/JsonObject.h"
#include "VisualEffectAutoFlowHlslRules.h"
#include "VisualEffectAutoFlowGraph.h"
#include "VisualEffectAutoFlowMaterialEdit.h"
#include "Serialization/JsonSerializer.h"

namespace VisualEffectAutoFlowPlan
{
	static bool Text(const FJsonObject& Row, const TCHAR* Key, int32 Limit, FString& Out)
	{
		return Row.HasTypedField<EJson::String>(Key) && Row.TryGetStringField(Key, Out)
			&& Out.Len() <= Limit && !Out.TrimStartAndEnd().IsEmpty();
	}

	bool Parse(const FString& Json, const FString& System, const FString& Revision, TArray<FProposal>& Out, FString& Error)
	{
		Out.Reset();
		TSharedPtr<FJsonObject> Plan;
		const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
		FString Asset, Base;
		double Version;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Plan) || !Plan
			|| !Plan->HasTypedField<EJson::Number>(TEXT("schemaVersion")) || !Plan->TryGetNumberField(TEXT("schemaVersion"), Version)
			|| Version != 1 || !Text(*Plan, TEXT("system"), 4096, Asset) || !Text(*Plan, TEXT("baseRevision"), 128, Base)
			|| !Plan->TryGetArrayField(TEXT("proposals"), Items) || Items->Num() < 2 || Items->Num() > 8)
		{
			Error = TEXT("Expected a schemaVersion 1 plan with system, baseRevision and 2..8 proposals.");
			return false;
		}
		if (!System.Equals(Asset, ESearchCase::CaseSensitive) || !Revision.Equals(Base, ESearchCase::CaseSensitive))
		{
			Error = TEXT("System or revision does not match the plan. Prepare a new context.");
			return false;
		}

		TSet<FString> Ids, Seen;
		TArray<FProposal> Parsed;
		for (const auto& Item : *Items)
		{
			const TSharedPtr<FJsonObject>* Row = nullptr;
			FProposal& Proposal = Parsed.AddDefaulted_GetRef();
			if (!Item || !Item->TryGetObject(Row) || !Text(**Row, TEXT("id"), 64, Proposal.Id)
				|| Ids.Contains(Proposal.Id.ToLower()) || !Text(**Row, TEXT("targetId"), 128, Proposal.TargetId)
				|| !Text(**Row, TEXT("reason"), 1024, Proposal.Reason) || !Text(**Row, TEXT("check"), 1024, Proposal.Check)
				|| (!Proposal.IsGraphOnly() && !Text(**Row, TEXT("hlsl"), 262144, Proposal.Hlsl)))
			{
				Error = FString::Printf(TEXT("Invalid proposal %d. Expected unique id, targetId, reason, check and a body for HLSL targets."), Parsed.Num());
				return false;
			}
			for (const TCHAR C : Proposal.Id)
			{
				if (C > 127 || (!FChar::IsAlnum(C) && C != '_' && C != '-'))
				{
					Error = TEXT("Proposal IDs may contain only ASCII letters, digits, underscore and hyphen.");
					return false;
				}
			}
			Ids.Add(Proposal.Id.ToLower());
			if ((*Row)->HasField(TEXT("parentReviewId")))
			{
				FGuid Parent;
				if (!Text(**Row, TEXT("parentReviewId"), 32, Proposal.ParentReviewId)
					|| !FGuid::ParseExact(Proposal.ParentReviewId, EGuidFormats::Digits, Parent) || !Parent.IsValid())
				{
					Proposal.Error = TEXT("Invalid parentReviewId, expected a saved review GUID.");
					continue;
				}
				Proposal.ParentReviewId = Parent.ToString(EGuidFormats::Digits);
			}
			FString Key;
			FString GraphKey;
			if (Proposal.IsGraphOnly() || (*Row)->HasField(TEXT("niagaraGraph")))
			{
				const TArray<TSharedPtr<FJsonValue>>* Actions = nullptr;
				if ((Proposal.IsGraphOnly() && (*Row)->HasField(TEXT("hlsl")))
					|| !(*Row)->TryGetArrayField(TEXT("niagaraGraph"), Actions)
					|| !VisualEffectAutoFlowGraph::Validate(*Actions, Proposal.Error))
				{
					if (Proposal.Error.IsEmpty()) { Proposal.Error = TEXT("A NiagaraGraph target requires niagaraGraph and no HLSL body."); }
					continue;
				}
				Proposal.Graph = *Actions;
				GraphKey = VisualEffectAutoFlowGraph::Key(Proposal.Graph);
			}
			FString MaterialKey;
			if ((*Row)->HasField(TEXT("material")))
			{
				const TSharedPtr<FJsonObject>* Edit;
				if (!(*Row)->TryGetObjectField(TEXT("material"), Edit)
					|| !Text(**Edit, TEXT("path"), 4096, Proposal.MaterialPath)
					|| (*Edit)->Values.Num() != 2)
				{
					Proposal.Error = TEXT("Expected material.path and one graph or HLSL experiment.");
					continue;
				}
				const TSharedPtr<FJsonObject>* Graph = nullptr;
				if ((*Edit)->TryGetObjectField(TEXT("graph"), Graph))
				{
					if (!VisualEffectAutoFlowMaterialEdit::ValidateGraph(**Graph, Proposal.Error)) { continue; }
					Proposal.MaterialGraph = *Graph;
					FJsonSerializer::Serialize(Graph->ToSharedRef(), TJsonWriterFactory<>::Create(&MaterialKey));
				}
				else if (!Text(**Edit, TEXT("hlsl"), 32768, Proposal.MaterialHlsl)
					|| !VisualEffectAutoFlowHlslRules::ValidateMaterial(Proposal.MaterialHlsl, Proposal.Error)
					|| !VisualEffectAutoFlowHlslRules::TokenKey(Proposal.MaterialHlsl, MaterialKey, Proposal.Error))
				{
					if (Proposal.Error.IsEmpty()) { Proposal.Error = TEXT("Invalid material experiment."); }
					continue;
				}
			}
			if (Proposal.IsGraphOnly() || VisualEffectAutoFlowHlslRules::TokenKey(Proposal.Hlsl, Key, Proposal.Error))
			{
				Key = Proposal.TargetId + TEXT("|") + Key + TEXT("@") + Proposal.MaterialPath + TEXT("@") + MaterialKey + TEXT("|") + GraphKey;
				if (Seen.Contains(Key)) { Proposal.Error = TEXT("Duplicate proposal for this target, ignoring comments and whitespace."); }
				else { Seen.Add(MoveTemp(Key)); }
			}
		}
		Out = MoveTemp(Parsed);
		return true;
	}
}
