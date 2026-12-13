/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "FormatterGraph.h"
#include "IPositioningStrategy.h"

class FEvenlyPlaceStrategy : public IPositioningStrategy
{
	FFormatterLayoutSettings Settings;

	FBox2D PlaceNodeInLayer(TArray<FFormatterNode*>& Layer, const FBox2D& PreBound) const;

public:
	FEvenlyPlaceStrategy(TArray<TArray<FFormatterNode*>>& InLayeredNodes, const FFormatterLayoutSettings& InSettings);
};
