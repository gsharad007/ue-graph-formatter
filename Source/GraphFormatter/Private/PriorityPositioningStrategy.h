/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "FormatterGraph.h"
#include "IPositioningStrategy.h"

class FPriorityPositioningStrategy : public IPositioningStrategy
{
public:
	FPriorityPositioningStrategy(TArray<TArray<FFormatterNode*>>& InLayeredNodes, const FFormatterLayoutSettings& Settings);
};
