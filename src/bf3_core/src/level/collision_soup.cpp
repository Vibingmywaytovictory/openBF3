#include "bf3/core/level/collision_soup.h"

#include "soup_terrain_internal.h"

#include "bf3/core/res/res_loader.h"
#include "bf3/core/res/terrain.h"
#include "bf3/core/thread_pool.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/core/util/text.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <unordered_map>

namespace bf3::core::level {

namespace {

using res::Shape;
using res::ShapeType;
using res::Transform;
using res::TrianglesSubpart;

constexpr uint32_t kMaxLeafDepth = 64;
constexpr double kMaxCoordinate = 1e7;
constexpr int64_t kTileMm3 = int64_t(64) * 1000 * 3;

void set_stage(SoupProgress *p_progress, int p_stage, size_t p_total) {
	if (p_progress != nullptr) {
		p_progress->done = 0;
		p_progress->total = p_total;
		p_progress->stage = p_stage;
	}
}

void tick(SoupProgress *p_progress) {
	if (p_progress != nullptr) {
		p_progress->done.fetch_add(1, std::memory_order_relaxed);
	}
}

struct LeafRef {
	const Shape *shape = nullptr;
	const TrianglesSubpart *triangles = nullptr;
	Transform frame;
	std::optional<uint32_t> subpart;
	uint32_t first_part = 0;
};

void leaves(const Shape &p_shape, const Transform &p_frame, std::optional<std::pair<uint32_t, uint32_t>> p_subpart, uint32_t p_depth,
		std::vector<LeafRef> &r_out) {
	if (p_depth > kMaxLeafDepth) {
		return;
	}
	const auto leaf = [&](const Shape *p_leaf, const TrianglesSubpart *p_triangles) {
		LeafRef r;
		r.shape = p_leaf;
		r.triangles = p_triangles;
		r.frame = p_frame;
		if (p_subpart) {
			r.subpart = p_subpart->first;
			r.first_part = p_subpart->second;
		}
		r_out.push_back(r);
	};
	switch (p_shape.type) {
		case ShapeType::MoppBvTree:
		case ShapeType::List:
			for (const Shape &child : p_shape.children) {
				leaves(child, p_frame, p_subpart, p_depth + 1, r_out);
			}
			break;
		case ShapeType::ConvexTranslate:
			for (const Shape &child : p_shape.children) {
				leaves(child, p_frame.then_inner(Transform::from_translation(p_shape.translation)), p_subpart, p_depth + 1, r_out);
			}
			break;
		case ShapeType::ConvexTransform:
			for (const Shape &child : p_shape.children) {
				leaves(child, p_frame.then_inner(p_shape.transform), p_subpart, p_depth + 1, r_out);
			}
			break;
		case ShapeType::ExtendedMesh:
			if (p_shape.extended) {
				const std::vector<res::ShapesSubpart> &parts = p_shape.extended->shape_subparts;
				for (size_t index = 0; index < parts.size(); ++index) {
					const Transform placed = p_frame.then_inner(parts[index].transform());
					for (const Shape &child : parts[index].children) {
						leaves(child, placed, std::make_pair(uint32_t(index), parts[index].user_data), p_depth + 1, r_out);
					}
				}
				for (const TrianglesSubpart &part : p_shape.extended->triangle_subparts) {
					leaf(nullptr, &part);
				}
			}
			break;
		case ShapeType::Unsupported:
			break;
		default:
			leaf(&p_shape, nullptr);
			break;
	}
}

struct RawTri {
	std::array<res::Vec3, 3> v{};
	uint32_t material = 0;
	uint32_t part = 0;
};

void leaf_triangles(const LeafRef &p_leaf, const res::HavokPhysicsData &p_havok, std::vector<RawTri> &r_out) {
	r_out.clear();
	const std::vector<uint32_t> &flags = p_havok.material_flags_and_indices;
	const auto material = [&](uint32_t p_index) { return p_index < flags.size() ? flags[p_index] : 0u; };
	if (p_leaf.triangles != nullptr) {
		const TrianglesSubpart &subpart = *p_leaf.triangles;
		const Transform placed = p_leaf.frame.then_inner(subpart.transform);
		for (size_t index = 0; index < subpart.triangles.size(); ++index) {
			const std::array<uint32_t, 3> &t = subpart.triangles[index];
			if (t[0] < subpart.vertices.size() && t[1] < subpart.vertices.size() && t[2] < subpart.vertices.size()) {
				RawTri raw;
				for (int k = 0; k < 3; ++k) {
					raw.v[k] = placed.transform_point(subpart.vertices[t[k]]);
				}
				raw.material = material(index < subpart.materials.size() ? subpart.materials[index] : 0u);
				r_out.push_back(raw);
			}
		}
		return;
	}
	const Shape &shape = *p_leaf.shape;
	const std::vector<res::Tri> tris = res::havok_triangles(shape, p_leaf.frame);
	if (shape.type == ShapeType::CompressedMesh) {
		for (const res::Tri &t : tris) {
			r_out.push_back(RawTri{ t.v, material(t.material), t.part });
		}
		return;
	}
	switch (shape.type) {
		case ShapeType::Box:
		case ShapeType::Sphere:
		case ShapeType::Capsule:
		case ShapeType::Cylinder:
		case ShapeType::ConvexVertices:
			break;
		default:
			return;
	}
	// INFERRED: a convex shape's user data holds its part in bits 0-7 and its material slot in bits 8-15; a slot past
	// the flags table is looked up by part. Settle: a research/ format fact on Havok shape user data.
	const uint32_t user_data = shape.user_data;
	const uint32_t part = user_data & 0xFF;
	const uint32_t local = (user_data >> 8) & 0xFF;
	uint32_t index = local;
	if (local >= flags.size()) {
		const uint64_t slot = uint64_t(p_leaf.first_part) + part;
		index = slot < p_havok.material_indices.size() ? uint32_t(p_havok.material_indices[size_t(slot)]) : 0u;
	}
	const uint32_t value = material(index);
	for (const res::Tri &t : tris) {
		r_out.push_back(RawTri{ t.v, value, part });
	}
}

struct Owner {
	const std::vector<bool> *intact = nullptr;
	std::string_view name;
	uint8_t flags = 0;
	uint32_t object = kNoSoupObject;
};

bool intact(const Owner &p_owner, uint32_t p_part) {
	return p_owner.intact == nullptr || p_part >= p_owner.intact->size() || (*p_owner.intact)[p_part];
}

// STAND-IN: an owner whose name contains "invisible" or "collisionmesh" is collision the player does not see.
// Settle: a data field that marks invisible collision.
bool invisible_name(std::string_view p_name) {
	const std::string lower = to_lower_ascii(p_name);
	return lower.find("invisible") != std::string::npos || lower.find("collisionmesh") != std::string::npos;
}

uint8_t surface_of(const SurfaceMaterials &p_materials, uint32_t p_value, std::string_view p_name) {
	uint8_t s = 0;
	if (p_materials.lookup(p_value, s) == SurfaceMaterials::Lookup::Surface) {
		return s;
	}
	// STAND-IN: an unnamed grid row takes the owner name's class; solid foliage is bark and anything else concrete.
	// Settle: a surface class field in the data.
	const std::optional<uint8_t> named = classify_surface(p_name);
	if (named && *named == surface::kFoliage && (p_value & kMaterialSeeThrough) == 0) {
		return surface::kBark;
	}
	return named.value_or(surface::kConcrete);
}

uint8_t body_kind(std::string_view p_name) {
	if (p_name == "RBTypeRaycast") {
		return uint8_t(CollisionBody::Raycast);
	}
	if (p_name == "RBTypeCharacter") {
		return uint8_t(CollisionBody::Character);
	}
	return uint8_t(CollisionBody::Collision);
}

struct Job {
	const res::HavokPhysicsData *havok = nullptr;
	const std::vector<Shape> *shapes = nullptr;
	Transform frame;
	std::vector<uint8_t> bodies;
	Owner owner;
	const std::unordered_map<uint32_t, Owner> *members = nullptr;
};

constexpr size_t kLeavesPerPiece = 64;

struct LeafItem {
	uint8_t body = 0;
	LeafRef leaf;
};

struct Piece {
	uint32_t placement = 0;
	size_t first = 0;
	size_t count = 0;
	std::vector<SoupTriangle> triangles;
	size_t destroyed = 0;
	size_t degenerate = 0;
	size_t nonfinite = 0;
};

void collect_items(const Job &p_job, std::vector<LeafItem> &r_items) {
	std::vector<LeafRef> refs;
	for (size_t root = 0; root < p_job.shapes->size(); ++root) {
		const uint8_t body = root < p_job.bodies.size() ? p_job.bodies[root] : uint8_t(CollisionBody::Collision);
		refs.clear();
		leaves((*p_job.shapes)[root], p_job.frame, std::nullopt, 0, refs);
		for (const LeafRef &leaf : refs) {
			r_items.push_back(LeafItem{ body, leaf });
		}
	}
}

void build_piece(const Job &p_job, const std::vector<LeafItem> &p_items, const SurfaceMaterials &p_materials, Piece &r_piece) {
	static const Owner kNobody;
	std::vector<RawTri> raws;
	for (size_t i = r_piece.first; i < r_piece.first + r_piece.count; ++i) {
		const LeafItem &item = p_items[i];
		const Owner *owner = &p_job.owner;
		if (p_job.members != nullptr) {
			owner = &kNobody;
			if (item.leaf.subpart) {
				const auto it = p_job.members->find(*item.leaf.subpart);
				if (it != p_job.members->end()) {
					owner = &it->second;
				}
			}
		}
		leaf_triangles(item.leaf, *p_job.havok, raws);
		for (const RawTri &raw : raws) {
			if (!intact(*owner, raw.part)) {
				++r_piece.destroyed;
				continue;
			}
			std::array<int64_t, 9> q{};
			if (!soup_quantise(raw.v, q)) {
				++r_piece.nonfinite;
				continue;
			}
			if (soup_degenerate(q)) {
				++r_piece.degenerate;
				continue;
			}
			SoupTriangle t;
			t.v = raw.v;
			t.material = raw.material;
			t.placement = r_piece.placement;
			t.object = owner->object;
			t.surface = surface_of(p_materials, raw.material, owner->name);
			t.body = item.body;
			t.flags = uint8_t(((raw.material & kMaterialSeeThrough) != 0 ? kSoupSeeThrough : 0) | owner->flags);
			r_piece.triangles.push_back(t);
		}
	}
}

struct Built {
	std::vector<SoupTriangle> triangles;
	std::vector<std::array<int32_t, 2>> tiles;
	std::vector<uint64_t> hashes;
	size_t destroyed = 0;
	size_t degenerate = 0;
	size_t nonfinite = 0;
	uint64_t hash = kFnvOffset;
};

void finish_placement(std::vector<Piece *> &p_pieces, Built &r_built) {
	size_t count = 0;
	for (const Piece *piece : p_pieces) {
		count += piece->triangles.size();
	}
	r_built.triangles.reserve(count);
	r_built.tiles.reserve(count);
	r_built.hashes.reserve(count);
	for (Piece *piece : p_pieces) {
		r_built.destroyed += piece->destroyed;
		r_built.degenerate += piece->degenerate;
		r_built.nonfinite += piece->nonfinite;
		for (const SoupTriangle &t : piece->triangles) {
			std::array<int64_t, 9> q{};
			soup_quantise(t.v, q);
			uint64_t h = kFnvOffset;
			soup_hash_bytes(h, q, t.material, t.surface, t.body, t.flags);
			soup_hash_bytes(r_built.hash, q, t.material, t.surface, t.body, t.flags);
			r_built.triangles.push_back(t);
			r_built.tiles.push_back(soup_tile_of(q));
			r_built.hashes.push_back(h);
		}
		piece->triangles = std::vector<SoupTriangle>();
	}
}

// STAND-IN: only physics parts of HealthStateIndex 0 (the intact state) collide; no state ever changes (no destruction).
// Settle: build destruction from PhysicsPartInfos.
Status owner_states(const EbxInstance &p_entity, WorkBudget &r_budget, std::map<std::pair<const EbxPartition *, uint32_t>, std::vector<bool>> &r_cache,
		const std::vector<bool> *&r_states) {
	const auto key = std::make_pair(&p_entity.partition(), p_entity.index());
	auto it = r_cache.find(key);
	if (it == r_cache.end()) {
		std::vector<bool> states;
		BF3_TRY(r_budget.charge(array_length(p_entity.data(), "PhysicsPartInfos")));
		if (const std::optional<EbxValue> infos = p_entity.get("PhysicsPartInfos")) {
			const OptionalEbxArray array = infos->as_array();
			if (array) {
				for (const EbxValue info : *array) {
					const std::optional<EbxValue> state = info.get("HealthStateIndex");
					const std::optional<int64_t> index = state ? state->as_i64() : std::nullopt;
					states.push_back(!index || *index == 0);
				}
			}
		}
		it = r_cache.emplace(key, std::move(states)).first;
	}
	r_states = &it->second;
	return Status::success();
}

constexpr size_t kMaxTerrainSide = res::kMaxGridSide;

bool terrain_grid(const LevelMount &p_mount, const std::string &p_asset, float p_spacing, unsigned p_threads, uint8_t &r_depth, res::HeightGrid &r_grid,
		std::string &r_error, std::vector<SoupSource> &r_sources) {
	r_sources.push_back({ SoupSource::Kind::Res, asset_key(p_asset), {} });
	const Result<std::pair<ResInfo, std::vector<uint8_t>>> terrain = p_mount.read_res(p_asset);
	if (!terrain) {
		r_error = "res " + p_asset + ": " + terrain.error().message;
		return false;
	}
	std::string tree_name;
	res::ResError e = res::terrain_streaming_tree_name(terrain->second, tree_name);
	if (!e.ok()) {
		r_error = "res " + p_asset + ": " + e.message();
		return false;
	}
	r_sources.push_back({ SoupSource::Kind::Res, asset_key(tree_name), {} });
	const Result<std::pair<ResInfo, std::vector<uint8_t>>> tree_bytes = p_mount.read_res(tree_name);
	if (!tree_bytes) {
		r_error = "res " + tree_name + ": " + tree_bytes.error().message;
		return false;
	}
	res::TerrainStreamingTree tree;
	e = res::TerrainStreamingTree::parse(tree_bytes->second, tree);
	if (!e.ok()) {
		r_error = "res " + tree_name + ": " + e.message();
		return false;
	}
	if (!tree.heightfield) {
		r_error = "res " + tree_name + ": streaming tree without a heightfield";
		return false;
	}
	const res::HeightfieldTree &heightfield = *tree.heightfield;
	if (heightfield.nodes.empty()) {
		r_error = "res " + tree_name + ": empty heightfield tree";
		return false;
	}
	const res::HeightfieldNode &root = heightfield.nodes.front();
	const size_t cells = heightfield.interior_cells();
	const float span = std::fmax(root.bounds_max[0] - root.bounds_min[0], root.bounds_max[2] - root.bounds_min[2]);
	const uint8_t max_level = heightfield.max_level();
	uint8_t depth = 0;
	while (depth < max_level && span / float(cells << depth) > p_spacing * 1.001f && (cells << (depth + 1)) < kMaxTerrainSide) {
		++depth;
	}

	std::vector<res::ChunkId> wanted;
	for (const res::TerrainStreamingNode &node : tree.streaming_nodes) {
		if (node.id.level <= depth) {
			wanted.push_back(node.lod0_chunk);
			r_sources.push_back({ SoupSource::Kind::Chunk, {}, Guid::from_bytes(node.lod0_chunk.bytes.data()) });
		}
	}
	std::vector<std::optional<std::vector<uint8_t>>> chunks(wanted.size());
	parallel_for(
			wanted.size(),
			[&](size_t p_index) {
				Result<std::vector<uint8_t>> chunk = p_mount.read_chunk(Guid::from_bytes(wanted[p_index].bytes.data()));
				if (chunk) {
					chunks[p_index] = std::move(*chunk);
				}
			},
			p_threads);
	const auto fetch = [&](const res::ChunkId &p_id) -> std::optional<std::vector<uint8_t>> {
		for (size_t i = 0; i < wanted.size(); ++i) {
			if (wanted[i] == p_id) {
				return chunks[i];
			}
		}
		r_sources.push_back({ SoupSource::Kind::Chunk, {}, Guid::from_bytes(p_id.bytes.data()) });
		Result<std::vector<uint8_t>> chunk = p_mount.read_chunk(Guid::from_bytes(p_id.bytes.data()));
		if (!chunk) {
			return std::nullopt;
		}
		return std::move(*chunk);
	};
	e = tree.height_grid(depth, fetch, r_grid);
	if (!e.ok()) {
		r_error = "res " + tree_name + ": " + e.message();
		return false;
	}
	r_depth = depth;
	return true;
}

void include_point(CollisionSoup &r_soup, bool &r_any, const res::Vec3 &p_p) {
	if (!r_any) {
		r_soup.min = p_p;
		r_soup.max = p_p;
		r_any = true;
		return;
	}
	for (int k = 0; k < 3; ++k) {
		r_soup.min[k] = std::min(r_soup.min[k], p_p[k]);
		r_soup.max[k] = std::max(r_soup.max[k], p_p[k]);
	}
}

}

std::string_view soup_stage_name(int p_stage) {
	switch (p_stage) {
		case SoupProgress::Mount:
			return "mounting the level";
		case SoupProgress::Traverse:
			return "traversing";
		case SoupProgress::Placements:
			return "collision placements";
		case SoupProgress::Materials:
			return "material grid";
		case SoupProgress::Decode:
			return "decoding Havok res";
		case SoupProgress::Triangles:
			return "building triangles";
		case SoupProgress::Terrain:
			return "terrain";
		case SoupProgress::Tiles:
			return "tiling";
		case SoupProgress::Done:
			return "done";
		default:
			return "?";
	}
}

bool soup_quantise(const std::array<res::Vec3, 3> &p_v, std::array<int64_t, 9> &r_q) {
	for (size_t k = 0; k < 9; ++k) {
		const double c = double(p_v[k / 3][k % 3]);
		if (!std::isfinite(c) || std::fabs(c) > kMaxCoordinate) {
			return false;
		}
		r_q[k] = int64_t(std::round(c * 1000.0));
	}
	return true;
}

bool soup_degenerate(const std::array<int64_t, 9> &p_q) {
	const auto same = [&](int p_a, int p_b) { return p_q[p_a * 3] == p_q[p_b * 3] && p_q[p_a * 3 + 1] == p_q[p_b * 3 + 1] && p_q[p_a * 3 + 2] == p_q[p_b * 3 + 2]; };
	return same(0, 1) || same(1, 2) || same(0, 2);
}

void soup_hash_bytes(uint64_t &r_hash, const std::array<int64_t, 9> &p_q, uint32_t p_material, uint8_t p_surface, uint8_t p_body, uint8_t p_flags) {
	const auto mix = [&](uint8_t p_byte) {
		r_hash ^= p_byte;
		r_hash *= 0x00000100000001B3ull;
	};
	for (int64_t v : p_q) {
		const uint64_t u = uint64_t(v);
		for (int b = 0; b < 8; ++b) {
			mix(uint8_t(u >> (8 * b)));
		}
	}
	for (int b = 0; b < 4; ++b) {
		mix(uint8_t(p_material >> (8 * b)));
	}
	mix(p_surface);
	mix(p_body);
	mix(p_flags);
}

std::array<int32_t, 2> soup_tile_of(const std::array<int64_t, 9> &p_q) {
	const auto floor_div = [](int64_t p_a, int64_t p_b) {
		int64_t d = p_a / p_b;
		if ((p_a % p_b) != 0 && p_a < 0) {
			--d;
		}
		return int32_t(d);
	};
	return { floor_div(p_q[0] + p_q[3] + p_q[6], kTileMm3), floor_div(p_q[2] + p_q[5] + p_q[8], kTileMm3) };
}

SoupShapeResult soup_shape_triangles(const res::HavokPhysicsData &p_havok, const std::vector<res::Shape> &p_roots, const res::Transform &p_frame,
		const std::vector<uint8_t> &p_bodies, const SurfaceMaterials &p_materials, std::string_view p_owner_name) {
	Job job;
	job.havok = &p_havok;
	job.shapes = &p_roots;
	job.frame = p_frame;
	job.bodies = p_bodies;
	job.owner.name = p_owner_name;
	job.owner.flags = invisible_name(p_owner_name) ? kSoupInvisible : 0;
	std::vector<LeafItem> items;
	collect_items(job, items);
	Piece piece;
	piece.count = items.size();
	build_piece(job, items, p_materials, piece);
	std::vector<Piece *> pieces{ &piece };
	Built built;
	finish_placement(pieces, built);
	SoupShapeResult out;
	out.triangles = std::move(built.triangles);
	out.tiles = std::move(built.tiles);
	out.destroyed = built.destroyed;
	out.degenerate = built.degenerate;
	out.nonfinite = built.nonfinite;
	out.hash = built.hash;
	for (uint64_t h : built.hashes) {
		out.sum += h;
	}
	return out;
}

Result<CollisionSoup> build_collision_soup(const LoadedLevel &p_level, const World &p_world, const SoupOptions &p_options) {
	const EbxResolver &db = p_level.db();
	const LevelMount &mount = p_level.mount();
	WorkBudget &budget = *p_world.budget;
	SoupProgress *progress = p_options.progress;
	CollisionSoup soup;
	auto clock = std::chrono::steady_clock::now();

	set_stage(progress, SoupProgress::Placements, 0);
	Result<std::vector<CollisionPlacement>> placements = collision_placements(p_level, p_world);
	if (!placements) {
		return placements.error();
	}
	set_stage(progress, SoupProgress::Materials, 0);
	Result<SurfaceMaterials> materials = SurfaceMaterials::read(db, p_level.root(), budget);
	if (!materials) {
		return materials.error();
	}
	soup.material_pairs = materials->pair_count();
	soup.resolved_pairs = materials->resolved_pairs();

	std::map<std::pair<const EbxPartition *, uint32_t>, std::vector<bool>> states;
	const auto owner_of = [&](const PlacedObject &p_object, size_t p_index, Owner &r_owner) -> Status {
		BF3_TRY(owner_states(p_object.entity, budget, states, r_owner.intact));
		// WHY: a tree's triangles name it, so a hit or contact on them finds the tree and a break can drop them.
		if (p_object.mesh && p_object.mesh->entity_type == MeshEntityType::VegetationTree) {
			r_owner.object = uint32_t(p_index);
		}
		if (p_object.mesh) {
			const Result<std::string_view> name = p_object.mesh->name(budget);
			if (!name) {
				return name.error();
			}
			r_owner.name = *name;
			r_owner.flags = invisible_name(*name) ? kSoupInvisible : 0;
		}
		return Status::success();
	};

	std::map<uint32_t, std::unordered_map<uint32_t, Owner>> members;
	for (const CollisionPlacement &c : *placements) {
		if (c.kind == CollisionPlacement::Kind::Group) {
			members[c.index];
		}
	}
	for (size_t at = 0; at < p_world.objects.size(); ++at) {
		const PlacedObject &object = p_world.objects[at];
		if (!object.group || !object.group->havok_subpart) {
			continue;
		}
		const auto it = members.find(object.group->group);
		if (it == members.end()) {
			continue;
		}
		Owner owner;
		BF3_TRY(owner_of(object, at, owner));
		it->second[*object.group->havok_subpart] = owner;
	}

	const auto add_partition_source = [&](const EbxInstance &p_instance) {
		if (const std::optional<std::string_view> name = db.name_of(p_instance.partition().guid())) {
			soup.sources.push_back({ SoupSource::Kind::Ebx, std::string(*name), {} });
		}
	};
	add_partition_source(p_level.root());
	for (const CollisionPlacement &c : *placements) {
		if (c.kind == CollisionPlacement::Kind::Group) {
			add_partition_source(p_world.groups[c.index].entity);
		} else {
			const PlacedObject &object = p_world.objects[c.index];
			add_partition_source(object.entity);
			if (object.reference) {
				add_partition_source(*object.reference);
			}
		}
		if (!c.res.empty()) {
			soup.sources.push_back({ SoupSource::Kind::Res, asset_key(c.res), {} });
		}
	}

	soup.placements.resize(placements->size());
	std::vector<Job> jobs(placements->size());
	std::vector<std::string> object_res;
	std::unordered_map<std::string, size_t> res_slot;
	std::vector<size_t> job_res(placements->size(), SIZE_MAX);
	std::vector<std::shared_ptr<const res::HavokPhysicsData>> group_havok(placements->size());
	for (size_t i = 0; i < placements->size(); ++i) {
		const CollisionPlacement &c = (*placements)[i];
		SoupPlacement &out = soup.placements[i];
		out.kind = c.kind;
		out.index = c.index;
		out.res = c.res;
		Job &job = jobs[i];
		job.frame = c.frame;
		if (c.kind == CollisionPlacement::Kind::Group) {
			const StaticModelGroup &group = p_world.groups[c.index];
			if (!group.havok) {
				out.state = SoupPlacement::State::Missing;
				out.error = "the traversal kept no Havok data for the group";
				continue;
			}
			group_havok[i] = group.havok;
			job.havok = group.havok.get();
			job.members = &members[c.index];
			continue;
		}
		const PlacedObject &object = p_world.objects[c.index];
		if (c.res.empty()) {
			out.state = SoupPlacement::State::NoRes;
			continue;
		}
		const Result<bool> hidden = starts_hidden(p_world, object, gameplay::LogicSide::Server);
		if (!hidden) {
			return hidden.error();
		}
		if (*hidden) {
			out.state = SoupPlacement::State::Hidden;
			continue;
		}
		BF3_TRY(owner_of(object, c.index, job.owner));
		for (std::string_view body : c.bodies) {
			job.bodies.push_back(body_kind(body));
		}
		BF3_TRY(charge_text(budget, c.res));
		const auto [it, fresh] = res_slot.emplace(c.res, object_res.size());
		if (fresh) {
			object_res.push_back(c.res);
		}
		job_res[i] = it->second;
	}
	soup.seconds_placements = seconds_since(clock);

	clock = std::chrono::steady_clock::now();
	std::vector<size_t> group_jobs;
	for (size_t i = 0; i < jobs.size(); ++i) {
		if (group_havok[i]) {
			group_jobs.push_back(i);
		}
	}
	set_stage(progress, SoupProgress::Decode, object_res.size() + group_jobs.size());
	std::vector<std::optional<Result<res::LoadedHavok>>> loaded(object_res.size());
	std::vector<std::vector<Shape>> group_shapes(group_jobs.size());
	std::vector<res::ResError> group_errors(group_jobs.size());
	parallel_for(
			object_res.size() + group_jobs.size(),
			[&](size_t p_index) {
				if (p_index < group_jobs.size()) {

					group_errors[p_index] = group_havok[group_jobs[p_index]]->shapes(group_shapes[p_index]);
				} else {
					const size_t r = p_index - group_jobs.size();
					loaded[r].emplace(res::load_havok(mount, object_res[r]));
				}
				tick(progress);
			},
			p_options.threads);
	for (size_t g = 0; g < group_jobs.size(); ++g) {
		const size_t i = group_jobs[g];
		if (!group_errors[g].ok()) {
			soup.placements[i].state = SoupPlacement::State::Missing;
			soup.placements[i].error = "res " + soup.placements[i].res + ": " + group_errors[g].message();
			jobs[i].havok = nullptr;
			continue;
		}
		jobs[i].shapes = &group_shapes[g];
		++soup.res_decoded;
	}
	for (const std::optional<Result<res::LoadedHavok>> &r : loaded) {
		soup.res_decoded += (r && *r) ? 1 : 0;
	}
	for (size_t i = 0; i < jobs.size(); ++i) {
		if (job_res[i] == SIZE_MAX) {
			continue;
		}
		const Result<res::LoadedHavok> &r = *loaded[job_res[i]];
		if (!r) {
			soup.placements[i].state = SoupPlacement::State::Missing;
			soup.placements[i].error = r.error().message;
			continue;
		}
		jobs[i].havok = &r->data;
		jobs[i].shapes = &r->shapes;
	}
	soup.seconds_decode = seconds_since(clock);

	clock = std::chrono::steady_clock::now();
	std::vector<std::vector<LeafItem>> items(jobs.size());
	std::vector<Piece> pieces;
	for (size_t i = 0; i < jobs.size(); ++i) {
		const Job &job = jobs[i];
		if (job.havok == nullptr || job.shapes == nullptr || soup.placements[i].state != SoupPlacement::State::Built) {
			continue;
		}
		collect_items(job, items[i]);
		for (size_t first = 0; first < items[i].size(); first += kLeavesPerPiece) {
			Piece piece;
			piece.placement = uint32_t(i);
			piece.first = first;
			piece.count = std::min(kLeavesPerPiece, items[i].size() - first);
			pieces.push_back(std::move(piece));
		}
	}
	set_stage(progress, SoupProgress::Triangles, pieces.size());
	std::atomic<size_t> total{ 0 };
	std::atomic<bool> over{ false };
	parallel_for(
			pieces.size(),
			[&](size_t p_index) {
				Piece &piece = pieces[p_index];
				if (!over.load(std::memory_order_relaxed)) {
					build_piece(jobs[piece.placement], items[piece.placement], *materials, piece);
					if (total.fetch_add(piece.triangles.size()) + piece.triangles.size() > kMaxSoupTriangles) {
						over = true;
						piece.triangles = std::vector<SoupTriangle>();
					}
				}
				tick(progress);
			},
			p_options.threads);
	if (over) {
		return make_error("collision soup: more than " + std::to_string(kMaxSoupTriangles) + " triangles");
	}
	items = std::vector<std::vector<LeafItem>>();
	std::vector<std::vector<Piece *>> by_placement(jobs.size());
	for (Piece &piece : pieces) {
		by_placement[piece.placement].push_back(&piece);
	}
	std::vector<Built> built(jobs.size());
	parallel_for(
			jobs.size(), [&](size_t p_index) { finish_placement(by_placement[p_index], built[p_index]); }, p_options.threads);
	pieces = std::vector<Piece>();
	soup.seconds_triangles = seconds_since(clock);

	clock = std::chrono::steady_clock::now();
	std::map<std::pair<int32_t, int32_t>, size_t> tile_counts;
	for (size_t i = 0; i < jobs.size(); ++i) {
		SoupPlacement &p = soup.placements[i];
		const Built &b = built[i];
		switch (p.state) {
			case SoupPlacement::State::Built:
				++soup.built;
				break;
			case SoupPlacement::State::Hidden:
				++soup.hidden;
				break;
			case SoupPlacement::State::Missing:
				++soup.missing;
				break;
			case SoupPlacement::State::NoRes:
				++soup.no_res;
				break;
		}
		if (p.state != SoupPlacement::State::Built) {
			continue;
		}
		p.triangles = b.triangles.size();
		p.destroyed = b.destroyed;
		p.degenerate = b.degenerate;
		p.nonfinite = b.nonfinite;
		p.hash = b.hash;
		soup.triangles += p.triangles;
		soup.destroyed += p.destroyed;
		soup.degenerate += p.degenerate;
		soup.nonfinite += p.nonfinite;
		for (const std::array<int32_t, 2> &tile : b.tiles) {
			++tile_counts[{ tile[0], tile[1] }];
		}
	}

	set_stage(progress, SoupProgress::Terrain, 0);
	if (p_options.terrain) {
		size_t terrain_objects = 0;
		for (size_t at = 0; at < p_world.objects.size(); ++at) {
			const PlacedObject &object = p_world.objects[at];
			if (object.kind != ObjectKind::Terrain) {
				continue;
			}
			if (++terrain_objects > kMaxSoupTerrains) {
				return make_error("collision soup: more than " + std::to_string(kMaxSoupTerrains) + " terrain objects");
			}
			SoupTerrain terrain;
			terrain.object = uint32_t(at);
			const std::optional<EbxInstance> asset = db.follow(object.entity.data(), "TerrainAsset");
			std::optional<std::string_view> name;
			if (asset) {
				const Result<std::optional<std::string_view>> charged = charged_str(asset->data(), "Name", budget);
				if (!charged) {
					return charged.error();
				}
				name = *charged;
			}
			if (!name) {
				terrain.state = SoupTerrain::State::NoRes;
				soup.terrains.push_back(std::move(terrain));
				continue;
			}
			BF3_TRY(charge_text(budget, *name));
			terrain.asset = std::string(*name);
			auto grid = std::make_shared<res::HeightGrid>();
			add_partition_source(object.entity);
			add_partition_source(*asset);
			if (!terrain_grid(mount, terrain.asset, p_options.terrain_spacing, p_options.threads, terrain.depth, *grid, terrain.error, soup.sources)) {
				terrain.state = SoupTerrain::State::Missing;
				soup.terrains.push_back(std::move(terrain));
				continue;
			}
			if (grid->heights.size() != grid->width * grid->height || grid->holes.size() != grid->width * grid->height) {
				terrain.state = SoupTerrain::State::Missing;
				terrain.error = "res " + terrain.asset + ": the height grid's arrays do not match its size";
				soup.terrains.push_back(std::move(terrain));
				continue;
			}
			terrain.side = grid->width;
			terrain.holes = size_t(std::count(grid->holes.begin(), grid->holes.end(), uint8_t(1)));
			const LevelTransform &t = object.transform;
			const float factor = t.scale / 1.0f;
			Transform frame;
			for (int k = 0; k < 3; ++k) {
				frame.right[k] = t.right[k] * factor;
				frame.up[k] = t.up[k] * factor;
				frame.forward[k] = t.forward[k] * factor;
			}
			frame.trans = t.trans;
			soup_terrain_census(*grid, p_options.threads, terrain.cells, terrain.open);
			terrain.frame = frame;
			terrain.grid = std::move(grid);
			soup.terrain_triangles += 2 * (terrain.cells - terrain.open);
			soup.terrains.push_back(std::move(terrain));
		}
	}
	soup.seconds_terrain = seconds_since(clock);

	clock = std::chrono::steady_clock::now();
	set_stage(progress, SoupProgress::Tiles, built.size());
	std::map<std::pair<int32_t, int32_t>, size_t> tile_index;
	soup.tiles.reserve(tile_counts.size());
	for (const auto &[key, count] : tile_counts) {
		tile_index[key] = soup.tiles.size();
		SoupTile tile;
		tile.x = key.first;
		tile.z = key.second;
		tile.triangles.reserve(count);
		soup.tiles.push_back(std::move(tile));
	}
	bool any = false;
	for (size_t i = 0; i < built.size(); ++i) {
		Built &b = built[i];
		for (size_t t = 0; t < b.triangles.size(); ++t) {
			SoupTile &tile = soup.tiles[tile_index[{ b.tiles[t][0], b.tiles[t][1] }]];
			const SoupTriangle &tri = b.triangles[t];
			for (const res::Vec3 &p : tri.v) {
				if (tile.triangles.empty() && &p == &tri.v[0]) {
					tile.min = p;
					tile.max = p;
				}
				for (int k = 0; k < 3; ++k) {
					tile.min[k] = std::min(tile.min[k], p[k]);
					tile.max[k] = std::max(tile.max[k], p[k]);
				}
				include_point(soup, any, p);
			}
			tile.triangles.push_back(tri);
			tile.sum += b.hashes[t];
			soup.sum += b.hashes[t];
			soup.surfaces[tri.surface & 31]++;
			soup.bodies[std::min<size_t>(tri.body, kCollisionBodyCount - 1)]++;
		}
		b = Built();
		tick(progress);
	}
	soup.seconds_tiles = seconds_since(clock);

	std::erase_if(soup.sources, [](const SoupSource &p_s) { return p_s.kind == SoupSource::Kind::Chunk && p_s.id.is_zero(); });
	std::sort(soup.sources.begin(), soup.sources.end());
	soup.sources.erase(std::unique(soup.sources.begin(), soup.sources.end()), soup.sources.end());
	set_stage(progress, SoupProgress::Done, 0);
	return soup;
}

Result<LevelCollision> load_level_collision(std::shared_ptr<const Install> p_install, std::string_view p_level_id, std::string_view p_mode,
		const SoupOptions &p_options) {
	LevelCollision out;
	SoupProgress *progress = p_options.progress;
	set_stage(progress, SoupProgress::Mount, 0);
	auto clock = std::chrono::steady_clock::now();
	LoadOptions load;
	load.threads = p_options.threads;
	Result<std::unique_ptr<LoadedLevel>> level = load_level(std::move(p_install), p_level_id, p_mode, load);
	if (!level) {
		return level.error();
	}
	out.level = std::move(*level);
	out.seconds_load = seconds_since(clock);
	clock = std::chrono::steady_clock::now();
	set_stage(progress, SoupProgress::Traverse, 0);
	Result<std::unique_ptr<World>> world = World::traverse(*out.level);
	if (!world) {
		return world.error();
	}
	out.world = std::move(*world);
	out.seconds_traverse = seconds_since(clock);
	for (const PlacedObject &object : out.world->objects) {
		if (object.kind == ObjectKind::AlternateSpawn) {
			out.spawns.push_back(object.transform);
		}
	}
	clock = std::chrono::steady_clock::now();
	Result<CollisionSoup> soup = build_collision_soup(*out.level, *out.world, p_options);
	if (!soup) {
		return soup.error();
	}
	out.soup = std::move(*soup);
	out.seconds_soup = seconds_since(clock);
	return out;
}

}
