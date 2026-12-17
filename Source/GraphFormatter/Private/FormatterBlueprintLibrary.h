// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "Kismet/BlueprintFunctionLibrary.h"
#include "FormatterGraph.h"
#include "FormatterBlueprintLibrary.generated.h"

USTRUCT(BlueprintType, Category = "Graph Formatter")
struct FGraphFormatterSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Graph Formatter")
	int32 HorizontalSpacing = 100;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Graph Formatter")
	int32 VerticalSpacing = 80;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Graph Formatter")
	int32 MaxOrderingIterations = 10;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Graph Formatter")
	EGraphFormatterPositioningAlgorithm PositioningAlgorithm =
		EGraphFormatterPositioningAlgorithm::EFastAndSimpleMethodMedian;
};

UCLASS(BlueprintType, Category = "Graph Formatter")
class UFormatterPin : public UObject
{
	GENERATED_BODY()

public:
	[[nodiscard]]
	const FFormatterPin* GetPin() const
	{ return Pin; }

private:
	friend class UGraphLayoutLibrary;

	FFormatterPin* Pin = nullptr;
};

UCLASS(BlueprintType, Category = "Graph Formatter")
class UFormatterNode : public UObject
{
	GENERATED_BODY()

public:
	[[nodiscard]]
	const FFormatterNode* GetNode() const
	{ return Node; }

	UPROPERTY()
	TArray<TObjectPtr<UFormatterPin>> PinWrappers;

private:
	friend class UGraphLayoutLibrary;

	FFormatterNode* Node = nullptr;
};

UCLASS(BlueprintType, Category = "Graph Formatter")
class UFormatterGraph : public UObject
{
	GENERATED_BODY()

public:
	virtual void BeginDestroy() override;

	[[nodiscard]]
	const FFormatterGraph* GetGraph() const
	{ return Graph.Get(); }

	FFormatterGraphConfig Config;

	UPROPERTY()
	TArray<TObjectPtr<UFormatterNode>> NodeWrappers;

private:
	friend class UGraphLayoutLibrary;

	TUniquePtr<FFormatterGraph> Graph;
};

UCLASS(BlueprintType, Category = "Graph Formatter")
class UGraphLayoutLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "Graph Formatter")
	static UFormatterGraph* CreateGraph(EFormatterLayoutDirection InLayoutDirection);

	UFUNCTION(BlueprintCallable, Category = "Graph Formatter")
	static void DestroyGraph(UFormatterGraph* Graph);

	UFUNCTION(BlueprintCallable, Category = "Graph Formatter")
	static UFormatterNode* AddNode(UFormatterGraph* Graph, FVector2D Position, FVector2D Size, UFormatterGraph* SubGraph = nullptr);

	UFUNCTION(BlueprintCallable, Category = "Graph Formatter")
	static UFormatterPin* AddPin(UFormatterNode* Node, FVector2D Offset, EFormatterPinDirection Direction);

	UFUNCTION(BlueprintCallable, Category = "Graph Formatter")
	static void Connect(UFormatterPin* From, UFormatterPin* To);

	UFUNCTION(BlueprintCallable, Category = "Graph Formatter")
	static void ApplySettings(UFormatterGraph* Graph, const FGraphFormatterSettings& Settings);

	UFUNCTION(BlueprintCallable, Category = "Graph Formatter")
	static void Format(UFormatterGraph* Graph);

	UFUNCTION(BlueprintCallable, Category = "Graph Formatter")
	static FBox2D GetTotalBound(UFormatterGraph* Graph);

	UFUNCTION(BlueprintCallable, Category = "Graph Formatter")
	static void ShiftBy(UFormatterGraph* Graph, FVector2D Offset);

	UFUNCTION(BlueprintCallable, Category = "Graph Formatter")
	static TMap<UFormatterNode*, FBox2D> GetBoundMap(UFormatterGraph* Graph);

private:
	[[nodiscard]]
	static FFormatterNode* FindLiveNode(const UFormatterNode* Node);
	[[nodiscard]]
	static FFormatterPin* FindLivePin(const UFormatterPin* Pin);
	static void FormatWrapped(UFormatterGraph& Graph);
};
