#include "bf3/core/level/ladders.h"

#include "bf3/core/level/budget.h"
#include "bf3/core/level/census.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/world.h"
#include "bf3/core/res/havok.h"
#include "bf3/core/res/res_loader.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>

namespace bf3::core::level {

namespace {

Result<bool> has_ladder_component(const EbxResolver &p_db, const PlacedObject &p_object, WorkBudget &r_budget) {
	std::vector<EbxInstance> components;
	BF3_TRY(charged_follow_all(p_db, p_object.entity.data(), "Components", r_budget, components));
	return std::any_of(components.begin(), components.end(),
			[](const EbxInstance &p_component) { return p_component.is_a("LadderComponentData"); });
}

}

Result<std::vector<LadderPlacement>> read_ladders(const LoadedLevel &p_level, const World &p_world) {
	WorkBudget &budget = *p_world.budget;
	BF3_TRY(budget.status());
	const Result<std::vector<CollisionPlacement>> placements = collision_placements(p_level, p_world);
	if (!placements) {
		return error_at("ladders: collision placements", placements.error());
	}
	std::vector<LadderPlacement> out;
	for (const CollisionPlacement &c : *placements) {
		if (c.kind != CollisionPlacement::Kind::Object || c.res.empty() || c.index >= p_world.objects.size()) {
			continue;
		}
		const Result<bool> ladder = has_ladder_component(p_level.db(), p_world.objects[c.index], budget);
		if (!ladder) {
			return ladder.error();
		}
		if (!*ladder) {
			continue;
		}
		if (out.size() >= kMaxLadders) {
			return make_error("ladders: more than " + std::to_string(kMaxLadders) + " ladders");
		}
		Result<res::LoadedHavok> havok = res::load_havok(p_level.mount(), c.res);
		if (!havok) {
			return error_at("ladder res " + c.res, havok.error());
		}
		// INFERRED: the ladder body that carries the ladder property (notes R16-SM-ladder A1) is the object's
		// RBTypeCollision body. Settle: a note on how the ladder property is attached to the Havok body.
		const auto collision = std::find(c.bodies.begin(), c.bodies.end(), std::string_view("RBTypeCollision"));
		const size_t root = collision == c.bodies.end() ? 0 : size_t(collision - c.bodies.begin());
		if (root >= havok->shapes.size()) {
			return make_error("ladder res " + c.res + ": no shape for its collision body");
		}
		LadderPlacement l;
		l.res = c.res;
		l.frame = c.frame;
		constexpr float kInf = std::numeric_limits<float>::infinity();
		l.local_min = { kInf, kInf, kInf };
		l.local_max = { -kInf, -kInf, -kInf };
		for (const res::Tri &t : res::havok_triangles(havok->shapes[root], res::Transform::identity())) {
			for (const Vec3 &v : t.v) {
				for (size_t k = 0; k < 3; ++k) {
					if (!std::isfinite(v[k]) || std::fabs(v[k]) > 1e4f) {
						return make_error("ladder res " + c.res + ": a vertex is out of range");
					}
					l.local_min[k] = std::min(l.local_min[k], v[k]);
					l.local_max[k] = std::max(l.local_max[k], v[k]);
				}
			}
			++l.triangles;
		}
		BF3_TRY(budget.charge(l.triangles));
		if (l.triangles == 0) {
			return make_error("ladder res " + c.res + ": its collision body has no triangles");
		}
		out.push_back(std::move(l));
	}
	return out;
}

}
