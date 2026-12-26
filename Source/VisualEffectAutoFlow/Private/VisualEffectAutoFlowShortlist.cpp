#include "VisualEffectAutoFlowShortlist.h"

#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace VisualEffectAutoFlowShortlist
{
	static FString Field(const FJsonObject& Object, const TCHAR* Key)
	{
		FString Value;
		Object.TryGetStringField(Key, Value);
		return Value;
	}

	// Treat agent-provided strings as plain text, including table separators and line breaks.
	static FString Plain(const FJsonObject& Object, const TCHAR* Key)
	{
		FString Text;
		for (const TCHAR C : Field(Object, Key))
		{
			if (FChar::IsWhitespace(C)) { Text.AppendChar(TEXT(' ')); }
			else if (C < 128 && !FChar::IsAlnum(C)) { Text += FString::Printf(TEXT("&#%d;"), int32(C)); }
			else { Text.AppendChar(C); }
		}
		return Text.IsEmpty() ? FString(TEXT("—")) : Text;
	}

	static FString Number(const FJsonObject& Object, const TCHAR* Key)
	{
		double Value;
		return Object.HasTypedField<EJson::Number>(Key) && Object.TryGetNumberField(Key, Value) && FMath::IsFinite(Value)
			? FString::Printf(TEXT("%.4f"), Value) : FString(TEXT("—"));
	}

	static FString Link(FString Path, const FString& File)
	{
		if (Path.IsEmpty()) { return {}; }
		FPaths::NormalizeFilename(Path);
		if (Path.StartsWith(TEXT("//"))) { Path = TEXT("file:") + Path; }
		else if (!FPaths::MakePathRelativeTo(Path, *File)) { Path = TEXT("file:///") + Path; }
		FString Url;
		const FTCHARToUTF8 Bytes(*Path);
		for (int32 I = 0; I < Bytes.Length(); ++I)
		{
			const uint8 C = static_cast<uint8>(Bytes.Get()[I]);
			if (C < 128 && (FChar::IsAlnum(C) || FCString::Strchr(TEXT("-._~/:"), C))) { Url.AppendChar(C); }
			else { Url += FString::Printf(TEXT("%%%02X"), uint32(C)); }
		}
		return Url;
	}

	bool Write(const FJsonObject& Manifest, const FString& File)
	{
		const bool bGenerate = Field(Manifest, TEXT("action")) == TEXT("Generate");
		const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
		struct FEntry { const FJsonObject* Row; const FJsonObject* Score; int32 Rank; };
		TArray<FEntry> Entries;
		const FJsonObject Empty;
		if (Manifest.TryGetArrayField(TEXT("candidates"), Items))
		{
			for (const auto& Item : *Items)
			{
				const TSharedPtr<FJsonObject>* Row = nullptr;
				const TSharedPtr<FJsonObject>* Screening = nullptr;
				if (!Item || !Item->TryGetObject(Row) || !*Row) { continue; }
				const FJsonObject* Score = (*Row)->TryGetObjectField(TEXT("screening"), Screening) && *Screening ? Screening->Get() : &Empty;
				bool bKeep = false, bOk = false;
				Score->TryGetBoolField(TEXT("retainForArtist"), bKeep);
				(*Row)->TryGetBoolField(TEXT("ok"), bOk);
				Entries.Add(FEntry{Row->Get(), Score, !bOk ? 2 : bKeep && !bGenerate ? 0 : 1});
			}
		}
		Entries.StableSort([](const FEntry& A, const FEntry& B) { return A.Rank < B.Rank; });
		FString Text = TEXT("# Visual Effect AutoFlow · 美术验收\n\n") + Plain(Manifest, TEXT("system"))
			+ TEXT("\n\n基线版本 ") + Plain(Manifest, TEXT("baseRevision")) + TEXT(" · ") + Plain(Manifest, TEXT("action")) + TEXT("\n\n");
		Text += bGenerate ? TEXT("仅生成候选，尚未评测性能。\n\n")
			: TEXT("优先展示保留方案。每组独立对照原版，节省为正代表耗时降低。仅在同设备、画质、场景和负载下比较同一主指标。模拟收益不等同于整帧收益。\n\n");
		Text += TEXT("非确定性、画面超差或缺图需在实景重复播放，核对密度、节奏和轮廓。潜在收益需复测。最终取舍由 VFX Artist 决定，流程不会自动合入。\n\n");
		if (!Field(Manifest, TEXT("error")).IsEmpty()) { Text += Plain(Manifest, TEXT("error")) + TEXT("\n\n"); }
		Text += TEXT("| 方案 | 主指标 | 原版 P95 ms | 候选 P95 ms | 节省 ms | 性能 | 画面 | 处理 |\n|---|---|---:|---:|---:|---|---|---|\n");
		FString Details;
		for (const FEntry& Entry : Entries)
		{
			const auto& Row = *Entry.Row;
			const auto& Score = *Entry.Score;
			const FString Id = Plain(Row, TEXT("id"));
			const FString Metric = Field(Score, TEXT("primaryMetric"));
			const TCHAR* Label = Metric == TEXT("window.gpuFrameMs") ? TEXT("GPU 模拟") : Metric == TEXT("gtIncludingConcurrentMs") ? TEXT("GT 含并行任务") : TEXT("—");
			const TCHAR* Status = Entry.Rank == 2 ? TEXT("失败") : Entry.Rank == 0 ? TEXT("保留待验收") : bGenerate ? TEXT("待评测") : TEXT("查看详情");
			Text += FString::Printf(TEXT("| %s | %s | %s | %s | %s | %s | %s | %s |\n"), *Id, Label,
				*Number(Score, TEXT("baselineP95Ms")), *Number(Score, TEXT("candidateP95Ms")), *Number(Score, TEXT("savedMs")),
				*Plain(Score, TEXT("performanceStatus")), *Plain(Score, TEXT("visualStatus")), Status);
			Details += TEXT("\n## ") + Id + TEXT("\n\n- 改动理由  ") + Plain(Row, TEXT("reason")) + TEXT("\n- 验收重点  ") + Plain(Row, TEXT("check"));
			const TSharedPtr<FJsonObject>* Experiment = nullptr;
			if (Row.TryGetObjectField(TEXT("materialExperiment"), Experiment))
			{
				Details += TEXT("\n- 材质实验仅供建议。最终版本保留原材质。请在 A/B 报告中单独核对材质收益和画面变化。");
			}
			if (!Field(Row, TEXT("reviewId")).IsEmpty()) { Details += TEXT("\n- Review ID  ") + Plain(Row, TEXT("reviewId")); }
			if (!Field(Row, TEXT("error")).IsEmpty()) { Details += TEXT("\n- 失败原因  ") + Plain(Row, TEXT("error")); }
			if (!Field(Score, TEXT("artistReview")).IsEmpty()) { Details += TEXT("\n- ") + Plain(Score, TEXT("artistReview")); }
			const FString Summary = Link(Field(Row, TEXT("summaryFile")), File);
			if (!Summary.IsEmpty()) { Details += TEXT("\n- [查看本次 A/B 报告和关键帧](") + Summary + TEXT(")"); }
			Details += TEXT("\n");
		}
		Text += Details;
		return FFileHelper::SaveStringToFile(Text, *File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}
}
