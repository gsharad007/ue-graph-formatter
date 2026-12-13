/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "FormatterGraph.h"

class IPositioningStrategy
{
protected:
	FBox2D TotalBound = FBox2D(ForceInit);
	TArray<TArray<FFormatterNode*>> LayeredNodes;

public:
	explicit IPositioningStrategy(TArray<TArray<FFormatterNode*>>& InLayeredNodes)
		: LayeredNodes(InLayeredNodes)
	{
	}

	virtual ~IPositioningStrategy() = default;
	FBox2D GetTotalBound() const { return TotalBound; }

	[[nodiscard]]
	static FFormatterNode* FindFirstNode(const TArray<TArray<FFormatterNode*>>& Layers)
	{
		for (const TArray<FFormatterNode*>& Layer : Layers)
		{
			if (!Layer.IsEmpty()) { return Layer[0]; }
		}
		return nullptr;
	}

	[[nodiscard]]
	static FBox2D ShiftLayersAndBound(const TArray<TArray<FFormatterNode*>>& Layers, const FVector2D& Offset)
	{
		FBox2D Bound(ForceInit);
		for (const TArray<FFormatterNode*>& Layer : Layers)
		{
			for (FFormatterNode* Node : Layer)
			{
				Node->SetPosition(Node->GetPosition() + Offset);
				Bound += FBox2D(Node->GetPosition(), Node->GetPosition() + Node->Size);
			}
		}
		return Bound;
	}
};
