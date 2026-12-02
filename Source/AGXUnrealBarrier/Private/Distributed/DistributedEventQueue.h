// Copyright 2026, Algoryx Simulation AB.

#pragma once

// AGX Dynamics for Unreal includes.
#include "Distributed/DistributedApplicationBarrier.h"

// Standard library includes.
#include <mutex>
#include <utility>
#include <vector>

struct FEventQueue
{
	void Push(FAGXDistributedEvent Event)
	{
		std::lock_guard<std::mutex> Lock(Mutex);
		Events.emplace_back(std::move(Event));
	}

	void Drain(TArray<FAGXDistributedEvent>& OutEvents)
	{
		std::vector<FAGXDistributedEvent> Ready;
		{
			std::lock_guard<std::mutex> Lock(Mutex);
			Ready.swap(Events);
		}
		for (FAGXDistributedEvent& Event : Ready)
			OutEvents.Add(MoveTemp(Event));
	}

	std::mutex Mutex;
	std::vector<FAGXDistributedEvent> Events;
};
