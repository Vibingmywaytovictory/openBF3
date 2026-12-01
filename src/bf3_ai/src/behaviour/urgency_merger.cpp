// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/UrgencyMerger.cpp and RandomSquareMerger.cpp @c47317b
#include "bf3/ai/behaviour/urgency_merger.h"

#include "bf3/ai/main/ai_random.h"

#include <utility>

namespace bf3::ai {

UrgencyMerger::UrgencyMerger(std::vector<UrgencyGenerator *> p_generators) : generators_(std::move(p_generators)) {}

float UrgencyMerger::urgency(Bot *p_bot) {
	return max_generator_ != nullptr ? max_generator_->urgency(p_bot) : 0.0f;
}

float UrgencyMerger::active_urgency(Bot *p_bot) {
	return max_generator_ != nullptr ? max_generator_->active_urgency(p_bot) : 0.0f;
}

float UrgencyMerger::update_active_urgency(Bot *p_bot) {
	float best = 0.0f;
	max_generator_ = nullptr;
	for (UrgencyGenerator *const generator : generators_) {
		const float u = generator != nullptr ? generator->update_active_urgency(p_bot) : 0.0f;
		if (u > best) {
			best = u;
			max_generator_ = generator->chosen_generator();
		}
	}
	return best;
}

bool UrgencyMerger::has_changed_target(Bot *p_bot) {
	bool changed = true;
	for (size_t i = 0; i < generators_.size() && changed; ++i) {
		if (generators_[i] != nullptr) {
			changed = generators_[i]->has_changed_target(p_bot);
		}
	}
	return changed;
}

bool UrgencyMerger::quotient_changed(Bot *p_bot, float p_low, float p_high) {
	bool changed = true;
	for (size_t i = 0; i < generators_.size() && changed; ++i) {
		if (generators_[i] != nullptr) {
			changed = generators_[i]->quotient_changed(p_bot, p_low, p_high);
		}
	}
	return changed;
}

bool UrgencyMerger::has_changed(Bot *p_bot, float p_low, float p_high) {
	bool changed = false;
	for (size_t i = 0; i < generators_.size() && !changed; ++i) {
		if (generators_[i] != nullptr) {
			changed =
					generators_[i]->quotient_changed(p_bot, p_low, p_high) || generators_[i]->has_changed_target(p_bot);
		}
	}
	return changed;
}

UrgencyGenerator *UrgencyMerger::chosen_generator() {
	return max_generator_;
}

void UrgencyMerger::reset(Bot *p_bot) {
	for (UrgencyGenerator *const generator : generators_) {
		if (generator != nullptr) {
			generator->reset(p_bot);
		}
	}
}

int UrgencyMerger::size() const {
	return int(generators_.size());
}

float RandomSquareMerger::update_active_urgency(Bot *p_bot) {
	float total = 0.0f;
	for (UrgencyGenerator *const generator : generators_) {
		if (generator != nullptr) {
			const float u = generator->update_active_urgency(p_bot);
			total = u * u + total;
		}
	}
	float pick = float(random_.next()) * 2.3283064e-10f * total;
	max_generator_ = nullptr;
	size_t index = 0;
	for (; index < generators_.size(); ++index) {
		if (generators_[index] != nullptr) {
			const float active = generators_[index]->active_urgency(p_bot);
			pick = pick - active;
			if (active / total > 0.01f) {
				max_generator_ = generators_[index]->chosen_generator();
			}
		}
		if (pick <= 0.0f && max_generator_ != nullptr) {
			break;
		}
	}
	// STAND-IN: a walk that runs through answers the chosen generator's urgency, or 0 with none, where the pin reads
	// the generator one past the array. Settle: the shipped merger's result when the walk runs through.
	if (index >= generators_.size() || generators_[index] == nullptr) {
		return max_generator_ != nullptr ? max_generator_->active_urgency(p_bot) : 0.0f;
	}
	return generators_[index]->active_urgency(p_bot);
}
}
