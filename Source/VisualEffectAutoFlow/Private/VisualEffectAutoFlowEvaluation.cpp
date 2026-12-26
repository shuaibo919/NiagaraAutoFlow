#include "VisualEffectAutoFlowEvaluation.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/SecureHash.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowReviewStore.h"
#include "VisualEffectAutoFlowScreening.h"
#include "VisualEffectAutoFlowToolset_Patches.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"

namespace VisualEffectAutoFlowEvaluation
{
	static FString FileRevision(const FString& Path)
	{
		if (IFileManager::Get().FileSize(*Path) <= 0) { return {}; }
		const auto Hash = FMD5Hash::HashFile(*Path);
		return Hash.IsValid() ? LexToString(Hash) : FString();
	}

	static void AppendReplay(const FJsonObject& Replay, FString& Text, const FString& Prefix = {})
	{
		auto Child = [](const FJsonObject* Parent, const TCHAR* Name) -> const FJsonObject*
		{
			const TSharedPtr<FJsonObject>* Field = nullptr;
			return Parent && Parent->TryGetObjectField(Name, Field) && Field ? Field->Get() : nullptr;
		};
		auto Number = [](const FJsonObject* Row, const TCHAR* Name, int32 Digits = 0, double Scale = 1.0) -> FString
		{
			double Value;
			if (!Row || !Row->HasTypedField<EJson::Number>(Name) || !Row->TryGetNumberField(Name, Value) || !FMath::IsFinite(Value)) { return TEXT("—"); }
			return FString::Printf(TEXT("%.*f"), Digits, Value * Scale);
		};
		auto String = [](const FJsonObject* Row, const TCHAR* Name)
		{
			FString Value;
			if (Row) { Row->TryGetStringField(Name, Value); }
			return Value.Replace(TEXT("\n"), TEXT(" ")).Replace(TEXT("\r"), TEXT(" ")).Replace(TEXT("|"), TEXT("\\|"));
		};
		const FJsonObject* Config = Child(&Replay, TEXT("config"));
		bool bComplete = false;
		Replay.TryGetBoolField(TEXT("complete"), bComplete);
		Text += FString::Printf(TEXT("\n## 场景回放 · %s\n\n%s · %s 个实例 · %s 帧 · 地图版本 %s\n\n"),
			bComplete ? TEXT("采集完成") : TEXT("采集不完整，请复测"), *String(Config, TEXT("map")),
			*Number(Config, TEXT("instances")), *Number(Config, TEXT("frames")), *String(&Replay, TEXT("mapRevision")));
		for (const TCHAR* Key : { TEXT("error"), TEXT("visualError") })
		{
			const FString Issue = String(&Replay, Key);
			if (!Issue.IsEmpty()) { Text += TEXT("- ") + Issue + TEXT("\n"); }
		}
		if (const FJsonObject* Motion = Child(&Replay, TEXT("motion")))
		{
			bool bApplied = false;
			Motion->TryGetBoolField(TEXT("complete"), bApplied);
			Text += FString::Printf(TEXT("动态遮挡物 %s · 已驱动 %s 帧 · %s。原版、候选与背景共用每帧位姿。\n\n"),
				*String(Motion, TEXT("actor")), *Number(Motion, TEXT("appliedFrames")), bApplied ? TEXT("轨迹完整") : TEXT("轨迹不完整"));
		}
		Text += TEXT("\n沿相机轨迹测量场景与特效的 GPU Capture 时间。背景组仅移除本次特效。该时间不等于游戏整帧耗时，请勿与模拟计时相加。\n"
			"\n| 版本 | 样本 | P50 (ms) | P95 (ms) | 可见组 | 覆盖率 (%) | 重叠率 (%) | 平均层数 | 透明材质 / 材质总数 |\n"
			"|---|---:|---:|---:|---:|---:|---:|---:|---|\n");
		FString Notes;
		for (const TCHAR* Side : { TEXT("background"), TEXT("baseline"), TEXT("candidate") })
		{
			const FJsonObject* Row = Child(&Replay, Side);
			const FJsonObject* Time = Child(Row, TEXT("sceneGpuMs"));
			const FJsonObject* Layers = Child(Row, TEXT("overdraw"));
			const FJsonObject* Materials = Child(Row, TEXT("materials"));
			bool bAvailable = false;
			if (!Layers || !Layers->TryGetBoolField(TEXT("available"), bAvailable) || !bAvailable)
			{
				const FString Reason = String(Layers, TEXT("reason"));
				if (!Reason.IsEmpty()) { Notes += FString::Printf(TEXT("- %s · %s\n"), Side, *Reason); }
				Layers = nullptr;
			}
			Text += FString::Printf(TEXT("| %s | %s | %s | %s | %s | %s | %s | %s | %s / %s |\n"), Side,
				*Number(Time, TEXT("n")), *Number(Time, TEXT("p50"), 4), *Number(Time, TEXT("p95"), 4),
				*Number(Layers, TEXT("groups")), *Number(Layers, TEXT("coverage"), 2, 100),
				*Number(Layers, TEXT("overlapRatio"), 2, 100), *Number(Layers, TEXT("meanLayers"), 3),
				*Number(Materials, TEXT("translucentMaterialCount")), *Number(Materials, TEXT("materialCount")));
		}
		Text += TEXT("\n上表覆盖指标取自中间帧，以最多 8 个可见组估算跨组重叠，不含组内叠加。材质数量按资产绑定去重。缺失数据记为 —。\n\n");
		Text += Notes;
		Text += TEXT("\n### GPU 分段与独立 Draw 诊断\n\n各段为图形队列时间窗，透明窗口含相邻工作。Draw 来自额外末帧，受插桩及微秒精度影响，仅供定位。\n\n");
		for (const TCHAR* Side : { TEXT("baseline"), TEXT("candidate"), TEXT("background") })
		{
			const auto* Row = Child(&Replay, Side);
			if (!Row) { continue; }
			Text += FString(TEXT("- ")) + Side + TEXT("  ");
			if (const auto* Segments = Child(Row, TEXT("passGpuMs")))
			{
				for (const auto& Segment : Segments->Values)
				{
					Text += FString(*Segment.Key) + TEXT(" P95 ") + Number(Child(Segments, *Segment.Key), TEXT("p95"), 3) + TEXT(" ms  ");
				}
			}
			else { Text += String(Row, TEXT("passGpuError")); }
			if (const auto* Draw = Child(Row, TEXT("drawGpu")))
			{
				bool bFound = false;
				if (Draw->TryGetBoolField(TEXT("available"), bFound) && bFound)
				{
					Text += TEXT("  Draw ") + Number(Draw, TEXT("drawCount")) + TEXT(" 次，共 ") + Number(Draw, TEXT("totalMs"), 3) + TEXT(" ms");
				}
				else { Text += TEXT("  ") + String(Draw, TEXT("reason")); }
			}
			Text += TEXT("\n");
		}
		auto Raster = [&](const TCHAR* Side) { return Child(Child(&Replay, Side), TEXT("rasterOverdraw")); };
		if (Raster(TEXT("baseline")) || Raster(TEXT("candidate")))
		{
			Text += TEXT("\n### 末帧几何 Overdraw\n\n逐像素统计通过场景深度测试的精灵几何片元，含组内重叠及完全透明区域。片元计数不能换算为像素着色器执行次数。\n\n"
				"| 版本 | 片元数 | 覆盖像素 | 平均层数 | 峰值层数 | 重叠率 (%) | 热图 |\n|---|---:|---:|---:|---:|---:|---|\n");
			for (const TCHAR* Side : { TEXT("baseline"), TEXT("candidate") })
			{
				const FJsonObject* Row = Raster(Side);
				bool bAvailable = false;
				const FString Leaf = FString::Printf(TEXT("raster_%s.png"), Side);
				FString Image = TEXT("—");
				if (!Row || !Row->TryGetBoolField(TEXT("available"), bAvailable) || !bAvailable)
				{
					Image = String(Row, TEXT("reason"));
					if (Image.IsEmpty()) { Image = TEXT("未采集"); }
					Row = nullptr;
				}
				else if (Leaf.Equals(String(Row, TEXT("heatmapPng")), ESearchCase::CaseSensitive))
				{
					Image = FString::Printf(TEXT("![%s](%s)"), Side, *(Prefix + Leaf));
				}
				Text += FString::Printf(TEXT("| %s | %s | %s | %s | %s | %s | %s |\n"), Side, *Number(Row, TEXT("fragments")),
					*Number(Row, TEXT("coveredPixels")), *Number(Row, TEXT("meanLayers"), 3), *Number(Row, TEXT("peakLayers")),
					*Number(Row, TEXT("overlapRatio"), 2, 100), *Image);
			}
			Text += TEXT("\n黑 0 · 蓝 1 · 绿 2–3 · 黄 4–7 · 橙 8–15 · 红 16 层及以上。\n");
		}
		const TArray<TSharedPtr<FJsonValue>>* Samples = nullptr;
		if (!Replay.TryGetArrayField(TEXT("visualSamples"), Samples) || !Samples || Samples->IsEmpty()) { return; }
		Text += TEXT("\n| 回放帧 | 原版 | 候选 | 差异 | 像素 (%) | 覆盖差 (百分点) | 分布 (%) | 能量 (%) | 颜色 (%) | 重心 (%) |\n"
			"|---:|---|---|---|---:|---:|---:|---:|---:|---:|\n");
		for (const auto& Sample : *Samples)
		{
			if (!Sample || Sample->Type != EJson::Object) { continue; }
			const FJsonObject* Item = Sample->AsObject().Get();
			bool bValid = false;
			if (!Item) { continue; }
			Item->TryGetBoolField(TEXT("valid"), bValid);
			Text += TEXT("| ") + Number(Item, TEXT("tick"));
			for (const TCHAR* Key : { TEXT("baselinePng"), TEXT("candidatePng"), TEXT("diffPng") })
			{
				const FString Name = String(Item, Key);
				const bool bLocal = Name.EndsWith(TEXT(".png")) && !Name.Contains(TEXT("/")) && !Name.Contains(TEXT("\\"))
					&& !Name.Contains(TEXT(":")) && !Name.Contains(TEXT(")")) && !Name.Contains(TEXT("("));
				Text += bLocal ? FString::Printf(TEXT(" | ![%s](%s)"), Key, *(Prefix + Name)) : FString(TEXT(" | —"));
			}
			for (const TCHAR* Key : { TEXT("normalizedError"), TEXT("coverageDelta"), TEXT("distributionError"),
				TEXT("energyDelta"), TEXT("colorDelta"), TEXT("centroidShift") })
			{
				Text += TEXT(" | ") + Number(bValid ? Item : nullptr, Key, 3, 100);
			}
			Text += TEXT(" |\n");
		}
	}

	static bool WriteSummary(const FJsonObject& Report, const FString& Directory)
	{
		const auto& Screening = Report.GetObjectField(TEXT("screening"));
		const bool bFluid = Report.GetStringField(TEXT("mode")) == TEXT("GpuStage");
		const bool bGpu = bFluid || Report.GetStringField(TEXT("mode")) == TEXT("GpuParticles");
		FString Text = FString::Printf(TEXT("# %s · 初筛（仅模拟）%s\n\n%s\n\n%s · %s · 画质 %d · 预热 %d 帧 · 采样 %d 帧 · 60 Hz\n\n"),
			*Report.GetStringField(TEXT("systemPath")), *Screening->GetStringField(TEXT("decision")),
			*Report.GetStringField(TEXT("reviewId")), *Report.GetStringField(TEXT("adapter")), *Report.GetStringField(TEXT("rhi")),
			Report.GetIntegerField(TEXT("qualityLevel")), Report.GetIntegerField(TEXT("warmup")), Report.GetIntegerField(TEXT("frames")));
		FString Review;
		if (Screening->TryGetStringField(TEXT("artistReview"), Review)) { Text += TEXT("**") + Review + TEXT("**\n\n"); }
		double Saved, Percent;
		if (Screening->HasTypedField<EJson::Number>(TEXT("savedMs")) && Screening->TryGetNumberField(TEXT("savedMs"), Saved)
			&& Screening->HasTypedField<EJson::Number>(TEXT("savedPercent")) && Screening->TryGetNumberField(TEXT("savedPercent"), Percent))
		{
			Text += FString::Printf(TEXT("%s P95 从 %.4f ms 变为 %.4f ms，%s %.4f ms（%.2f%%）。\n\n"),
				bGpu ? TEXT("GPU 模拟总耗时") : TEXT("GT 含并行任务"), Screening->GetNumberField(TEXT("baselineP95Ms")),
				Screening->GetNumberField(TEXT("candidateP95Ms")), Saved < 0 ? TEXT("增加") : TEXT("节省"), FMath::Abs(Saved), FMath::Abs(Percent));
		}
		if (Screening->HasTypedField<EJson::Number>(TEXT("maxVisualError")) && Screening->HasTypedField<EJson::Number>(TEXT("maxCoverageDelta")))
		{
			Text += FString::Printf(TEXT("关键帧最大归一化误差 %.3f%%，最大覆盖率差 %.3f 个百分点。\n\n"),
				Screening->GetNumberField(TEXT("maxVisualError")) * 100, Screening->GetNumberField(TEXT("maxCoverageDelta")) * 100);
		}
		double Distribution, Energy, Center, Color;
		if (Screening->TryGetNumberField(TEXT("maxDistributionError"), Distribution)
			&& Screening->TryGetNumberField(TEXT("maxEnergyDelta"), Energy)
			&& Screening->TryGetNumberField(TEXT("maxCentroidShift"), Center)
			&& Screening->TryGetNumberField(TEXT("maxColorDelta"), Color))
		{
			Text += FString::Printf(TEXT("各关键帧最大差异为亮度分布 %.2f%%、总亮度 %.2f%%、重心偏移 %.2f%%（相对画幅对角线）、RGB 占比 %.2f%%。随机效果请结合这些指标和连续播放判断。\n\n"),
				Distribution * 100, Energy * 100, Center * 100, Color * 100);
		}
		for (const auto& Reason : Screening->GetArrayField(TEXT("reasons"))) { Text += TEXT("- ") + Reason->AsString() + TEXT("\n"); }
		for (const TCHAR* Field : { TEXT("error"), TEXT("visualError") })
		{
			const FString Reason = Report.GetStringField(Field);
			if (!Reason.IsEmpty()) { Text += TEXT("- ") + Reason + TEXT("\n"); }
		}
		Text += TEXT("\n| 测量项 | 版本 | 样本 | P50 (ms) | P95 (ms) | 峰值 (ms) |\n|---|---|---:|---:|---:|---:|\n");
		auto Metric = [&](const TCHAR* Name, const TCHAR* Key, const TCHAR* Parent = nullptr)
		{
			for (const TCHAR* Side : { TEXT("baseline"), TEXT("candidate") })
			{
				const TSharedPtr<FJsonObject>* Row = nullptr;
				const TSharedPtr<FJsonObject>* Nested = nullptr;
				const TSharedPtr<FJsonObject>* Stats = nullptr;
				if (!Report.TryGetObjectField(Side, Row) || (Parent && !(*Row)->TryGetObjectField(Parent, Nested))
					|| !(*(Parent ? Nested : Row))->TryGetObjectField(Key, Stats) || !(*Stats)->HasField(TEXT("p95"))) { continue; }
				Text += FString::Printf(TEXT("| %s | %s | %d | %.4f | %.4f | %.4f |\n"), Name, Side, (*Stats)->GetIntegerField(TEXT("n")),
					(*Stats)->GetNumberField(TEXT("p50")), (*Stats)->GetNumberField(TEXT("p95")), (*Stats)->GetNumberField(TEXT("peak")));
			}
		};
		if (bGpu)
		{
			bool bStageComparable = true;
			Report.TryGetBoolField(TEXT("stageComparable"), bStageComparable);
			if (bStageComparable) { Metric(TEXT("目标 Stage"), TEXT("gpuFrameMs"), TEXT("stage")); }
			Metric(TEXT("全部匹配派发"), TEXT("gpuFrameMs"), TEXT("window"));
		}
		Metric(TEXT("GT 含并行任务"), TEXT("gtIncludingConcurrentMs"));
		Metric(TEXT("RT"), TEXT("rtMs"));
		Text += bFluid ? TEXT("\n图像来自流体模拟输出场。未测量材质、后处理和最终画面。\n") : TEXT("\n图像来自隔离预览世界的固定机位。\n");
		if (bGpu && !bFluid)
		{
			Text += TEXT("\n主指标只含模拟派发。粒子生成与更新在 GPU 上合并，不能单独归因到某个模块。关键帧在计时窗口之外采集。\n");
		}
		Text += TEXT("\n| 模拟帧 | 原版 | 候选 | 差异 | 归一化误差 |\n|---:|---|---|---|---:|\n");
		for (const auto& Sample : Report.GetArrayField(TEXT("visualSamples")))
		{
			const auto& Item = Sample->AsObject();
			FString A, B, D, Reason;
			const int32 Tick = Item->GetIntegerField(TEXT("tick"));
			if (Item->TryGetStringField(TEXT("baselinePng"), A) && Item->TryGetStringField(TEXT("candidatePng"), B) && Item->TryGetStringField(TEXT("diffPng"), D))
			{
				Text += FString::Printf(TEXT("| %d | ![原版](%s) | ![候选](%s) | ![差异](%s) | %s |\n"), Tick, *A, *B, *D,
					Item->GetBoolField(TEXT("valid")) ? *FString::Printf(TEXT("%.4f"), Item->GetNumberField(TEXT("normalizedError"))) : TEXT("不可判定"));
			}
			else if (Item->TryGetStringField(TEXT("reason"), Reason)) { Text += FString::Printf(TEXT("| %d | %s | — | — | — |\n"), Tick, *Reason); }
		}
		Text += TEXT("\n模拟评测关闭可伸缩性剔除，独立画面仅展示首个实例。\n");
		const TSharedPtr<FJsonObject>* Replay = nullptr;
		if (Report.TryGetObjectField(TEXT("replay"), Replay) && Replay && Replay->IsValid()) { AppendReplay(**Replay, Text); }
		const TSharedPtr<FJsonObject>* Trial = nullptr;
		if (Report.TryGetObjectField(TEXT("materialExperiment"), Trial))
		{
			Text += TEXT("\n## 材质建议 · 仅限诊断\n\n") + (*Trial)->GetStringField(TEXT("path"))
				+ TEXT("\n\n下列原版为保留原材质的 Niagara 交付版本，候选为仅替换材质的临时副本。收益只能作为共享材质优化建议，请和材质负责人核对其他使用场景。\n\n");
			Text += (*Trial)->GetBoolField(TEXT("rolledBack")) ? TEXT("已核对原材质，所有材质改动均已排除。\n") : TEXT("原材质核对失败，请勿采用。\n");
			Text += (*Trial)->GetStringField(TEXT("error"));
			const TSharedPtr<FJsonObject>* TrialReplay = nullptr;
			if ((*Trial)->TryGetObjectField(TEXT("replay"), TrialReplay)) { AppendReplay(**TrialReplay, Text, TEXT("materialProbe/")); }
		}
		const FString ReviewRoot = VisualEffectAutoFlowReviewStore::Directory(Report.GetStringField(TEXT("reviewId")));
		if (!ReviewRoot.IsEmpty() && IFileManager::Get().FileSize(*(ReviewRoot / TEXT("material.json"))) > 0)
		{
			Text += TEXT("\n**局部材质候选**　请核对[材质算法](../../material.json)，检查亮度、透明边缘、动态遮挡和远景闪烁。共享材质保持原样。\n");
		}
		Text += TEXT("\n整帧、战斗负载、内存、事件契约和极限视角仍需 VFX Artist 验收。\n\n[补丁](../../patch.json) · [逐步验证](../../review.json) · [实测数据](comparison.json)\n");
		return FFileHelper::SaveStringToFile(Text, *(Directory / TEXT("summary.md")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	bool Publish(const TSharedRef<FJsonObject>& Report, FString& Error)
	{
		const FString ReviewDir = VisualEffectAutoFlowReviewStore::Directory(Report->GetStringField(TEXT("reviewId")));
		const FString Pair = Report->GetStringField(TEXT("pairId"));
		const FString Folder = ReviewDir / TEXT("Evaluations") / Pair;
		const FString File = Folder / TEXT("comparison.json");
		const FString Staged = ReviewDir / (Pair + TEXT(".tmp"));
		const FString Revision = FileRevision(ReviewDir / TEXT("index.json"));
		Report->SetStringField(TEXT("reviewRevision"), Revision);
		Report->SetStringField(TEXT("comparisonFile"), File);
		Report->SetStringField(TEXT("summaryFile"), Folder / TEXT("summary.md"));
		Report->SetStringField(TEXT("createdUtc"), FDateTime::UtcNow().ToIso8601());
		// Preserve each run, including failed samples. Replace the legacy latest file only after all artifacts exist.
		if (ReviewDir.IsEmpty() || Revision.IsEmpty() || !VisualEffectAutoFlowReports::WriteJson(File, Report)
			|| !WriteSummary(*Report, Folder) || IFileManager::Get().Copy(*Staged, *File) != COPY_OK
			|| !IFileManager::Get().Move(*(ReviewDir / TEXT("comparison.json")), *Staged, true))
		{
			Error = TEXT("Could not publish A/B report in ") + Folder;
			return false;
		}
		return true;
	}

	TSharedPtr<FJsonObject> Latest(const FString& ReviewId, FString& OutDirectory)
	{
		OutDirectory.Reset();
		const FString Root = VisualEffectAutoFlowReviewStore::Directory(ReviewId);
		const FString File = Root / TEXT("comparison.json");
		FString Json, Id, Pair, Revision;
		FGuid Guid;
		TSharedPtr<FJsonObject> Report;
		if (Root.IsEmpty() || !FFileHelper::LoadFileToString(Json, *File)
			|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Report) || !Report
			|| !Report->TryGetStringField(TEXT("reviewId"), Id) || Id != ReviewId
			|| !Report->TryGetStringField(TEXT("pairId"), Pair) || Pair.Len() != 32 || !FGuid::ParseExact(Pair, EGuidFormats::Digits, Guid)
			|| !Report->TryGetStringField(TEXT("reviewRevision"), Revision) || Revision.IsEmpty()
			|| Revision != FileRevision(Root / TEXT("index.json")) || !Report->HasTypedField<EJson::Object>(TEXT("screening"))) { return {}; }
		const FString Folder = Root / TEXT("Evaluations") / Pair;
		if (FileRevision(File) != FileRevision(Folder / TEXT("comparison.json"))) { return {}; }
		// Both the panel and API read this verified copy. Keep the archive and latest file byte-identical.
		VisualEffectAutoFlowScreening::RefreshLegacy(*Report);
		OutDirectory = Folder;
		return Report;
	}
}

FString UVisualEffectAutoFlowToolset_Patches::GetCandidateEvaluation(UNiagaraSystem* System, const FString& ReviewId)
{
	if (!ValidateSystem(System)) { return {}; }
	FString Folder, Patch, Bound, Issue, Json;
	const auto Report = VisualEffectAutoFlowEvaluation::Latest(ReviewId, Folder);
	if (!Report || !VisualEffectAutoFlowReviewStore::Read(ReviewId, Patch, Issue) || !FVisualEffectAutoFlowPatch::Bind(*System, Patch, Bound, Issue)
		|| !FJsonSerializer::Serialize(Report.ToSharedRef(), TJsonWriterFactory<>::Create(&Json)))
	{
		Error(Issue.IsEmpty() ? TEXT("No matching evaluation. Call EvaluateCandidate first.") : Issue);
		return {};
	}
	return Json;
}
