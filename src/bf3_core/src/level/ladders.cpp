#include "bf3/core/level/ladders.h"

#include "bf3/core/level/budget.h"
#include "bf3/core/level/census.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/world.h"
#include "bf3/core/res/havok.h"
#include "bf3/core/res/res_loader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace bf3::core::level {

namespace {

Result<bool> has_ladder_component(const EbxResolver &p_db, const PlacedObject &p_object, WorkBudget &r_budget) {
	std::vector<EbxInstance> components;
	BF3_TRY(charged_follow_all(p_db, p_object.entity.data(), "Components", r_budget, components));
	return std::any_of(components.begin(), components.end(),
			[](const EbxInstance &p_component) { return p_component.is_a("LadderComponentData"); });
}

// WHY: a ladder whose res does not decode or whose collision body has no triangles is skipped, as the collision
// soup skips such a placement, so one bad object does not fail the level.
std::optional<std::pair<std::array<Vec3, 2>, size_t>> local_box(
		const LoadedLevel &p_level, const std::string &p_res, size_t p_root, WorkBudget &r_budget) {
	Result<res::LoadedHavok> havok = res::load_havok(p_level.mount(), p_res);
	if (!havok || p_root >= havok->shapes.size()) {
		return std::nullopt;
	}
	constexpr float kInf = std::numeric_limits<float>::infinity();
	std::array<Vec3, 2> box{ Vec3{ kInf, kInf, kInf }, Vec3{ -kInf, -kInf, -kInf } };
	size_t triangles = 0;
	for (const res::Tri &t : res::havok_triangles(havok->shapes[p_root], res::Transform::identity())) {
		for (const Vec3 &v : t.v) {
			for (size_t k = 0; k < 3; ++k) {
				if (!std::isfinite(v[k]) || std::fabs(v[k]) > 1e4f) {
					return std::nullopt;
				}
				box[0][k] = std::min(box[0][k], v[k]);
				box[1][k] = std::max(box[1][k], v[k]);
			}
		}
		++triangles;
	}
	if (!r_budget.charge(triangles).ok() || triangles == 0) {
		return std::nullopt;
	}
	return std::make_pair(box, triangles);
}
}

Result<LadderRead> read_ladders(const LoadedLevel &p_level, const World &p_world) {
	WorkBudget &budget = *p_world.budget;
	BF3_TRY(budget.status());
	const Result<std::vector<CollisionPlacement>> placements = collision_placements(p_level, p_world);
	if (!placements) {
		return error_at("ladders: collision placements", placements.error());
	}
	LadderRead out;
	std::map<std::string, std::optional<std::pair<std::array<Vec3, 2>, size_t>>> boxes;
	for (const CollisionPlacement &c : *placements) {
		if (c.kind != CollisionPlacement::Kind::Object || c.res.empty() || c.index >= p_world.objects.size()) {
			continue;
		}
		const PlacedObject &object = p_world.objects[c.index];
		const Result<bool> ladder = has_ladder_component(p_level.db(), object, budget);
		if (!ladder) {
			return ladder.error();
		}
		if (!*ladder) {
			continue;
		}
		const Result<bool> hidden = starts_hidden(p_world, object, gameplay::LogicSide::Server);
		if (!hidden) {
			return hidden.error();
		}
		if (*hidden) {
			++out.hidden;
			continue;
		}
		if (out.ladders.size() >= kMaxLadders) {
			return make_error("ladders: more than " + std::to_string(kMaxLadders) + " ladders");
		}
		// INFERRED: the ladder body that carries the ladder property (notes R16-SM-ladder A1) is the object's
		// RBTypeCollision body. Settle: a note on how the ladder property is attached to the Havok body.
		const auto collision = std::find(c.bodies.begin(), c.bodies.end(), std::string_view("RBTypeCollision"));
		const size_t root = collision == c.bodies.end() ? 0 : size_t(collision - c.bodies.begin());
		const std::string key = c.res + "#" + std::to_string(root);
		auto found = boxes.find(key);
		if (found == boxes.end()) {
			found = boxes.emplace(key, local_box(p_level, c.res, root, budget)).first;
		}
		if (!found->second) {
			++out.unbuilt;
			continue;
		}
		LadderPlacement l;
		l.res = c.res;
		l.frame = c.frame;
		l.local_min = found->second->first[0];
		l.local_max = found->second->first[1];
		l.triangles = found->second->second;
		out.ladders.push_back(std::move(l));
	}
	return out;
}
}
