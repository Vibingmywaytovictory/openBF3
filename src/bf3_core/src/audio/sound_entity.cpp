#include "bf3/core/audio/sound_entity.h"

#include <optional>

namespace bf3::core::audio {

namespace {

std::optional<uint32_t> event_hash(const EbxResolver &p_db, const EbxInstance &p_owner, std::string_view p_field) {
	const std::optional<EbxInstance> ev = p_db.follow(p_owner.data(), p_field);
	if (!ev) {
		return 0u;
	}
	const std::optional<EbxValue> h = ev->get("NameHash");
	if (!h) {
		return std::nullopt;
	}
	const std::optional<int64_t> v = h->as_i64();
	if (!v) {
		return std::nullopt;
	}
	return static_cast<uint32_t>(*v);
}

}

Result<SoundPatchInfo> read_sound_patch_info(const EbxResolver &p_db, const EbxInstance &p_patch) {
	if (!p_patch.is_a("SoundPatchAsset")) {
		return make_error(std::string("sound patch: primary is ") + std::string(p_patch.type_name()) + ", not a SoundPatchAsset");
	}
	SoundPatchInfo out;
	out.name = std::string(p_db.name_of(p_patch.partition().guid()).value_or(""));
	const EbxStruct d = p_patch.data();
	if (const std::optional<EbxValue> v = d.get("IsLooping")) {
		out.looping = v->as_bool().value_or(false);
	}
	if (const std::optional<EbxValue> v = d.get("IsPersistent")) {
		out.persistent = v->as_bool().value_or(false);
	}
	if (const std::optional<EbxValue> v = d.get("Loudness")) {
		out.loudness_db = v->as_f32().value_or(0.0f);
	}
	const std::optional<uint32_t> start = event_hash(p_db, p_patch, "DefaultStartEvent");
	const std::optional<uint32_t> stop = event_hash(p_db, p_patch, "DefaultStopEvent");
	if (!start || !stop) {
		return make_error(out.name + ": a default event is not an AudioGraphEvent");
	}
	out.default_start_event = *start;
	out.default_stop_event = *stop;
	const std::optional<EbxInstance> graph = p_db.follow(d, "Graph");
	if (graph) {
		for (const EbxInstance &p : p_db.follow_all(graph->data(), "PublicParameters")) {
			if (const std::optional<EbxValue> h = p.get("NameHash")) {
				if (const std::optional<int64_t> v = h->as_i64()) {
					out.public_parameters.push_back(static_cast<uint32_t>(*v));
				}
			}
		}
	}
	return out;
}

Result<SoundEntityAsset> read_sound_entity_asset(const EbxResolver &p_db, const EbxInstance &p_sound) {
	SoundEntityAsset out;
	out.valid = true;
	if (p_sound.is_a("SoundPatchAsset")) {
		out.is_patch = true;
		core::Result<SoundPatchInfo> info = read_sound_patch_info(p_db, p_sound);
		if (!info) {
			return info.error();
		}
		out.patch = std::move(*info);
		return out;
	}
	// INFERRED: the non-patch wrapper (SoundEntitySound) carries start/stop event names and an Assets list; no
	// shipped MP SoundEntityData uses it. Settle: a dump of a wrapper instance's fields.
	const std::string name(p_db.name_of(p_sound.partition().guid()).value_or(""));
	out.patch.name = name;
	if (const std::optional<EbxValue> v = p_sound.get("IsLooping")) {
		out.patch.looping = v->as_bool().value_or(false);
	}
	const std::optional<uint32_t> start = event_hash(p_db, p_sound, "DefaultStartEvent");
	const std::optional<uint32_t> stop = event_hash(p_db, p_sound, "DefaultStopEvent");
	out.patch.default_start_event = start.value_or(0u);
	out.patch.default_stop_event = stop.value_or(0u);
	for (const EbxInstance &a : p_db.follow_all(p_sound.data(), "Assets")) {
		SoundEntityElement e;
		e.name = std::string(p_db.name_of(a.partition().guid()).value_or(""));
		if (a.is_a("SoundPatchAsset")) {
			const core::Result<SoundPatchInfo> info = read_sound_patch_info(p_db, a);
			if (info) {
				e.start_event = info->default_start_event;
				e.stop_event = info->default_stop_event;
			}
		}
		out.elements.push_back(std::move(e));
	}
	return out;
}

}
