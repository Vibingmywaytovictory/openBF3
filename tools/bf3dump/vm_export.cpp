#include "vm_export.h"

#include "bf3/anim/viewmodel_anim.h"
#include "bf3/core/path_guard.h"

#include <cstdio>
#include <filesystem>
#include <string>

namespace bf3dump {

namespace {

using bf3::render::GpuFormat;
using bf3::render::PreparedSurface;
using bf3::render::PreparedTexture;
using bf3::render::ViewmodelPart;
namespace fs = std::filesystem;

struct Closer {
	void operator()(FILE *p_f) const { std::fclose(p_f); }
};
using File = std::unique_ptr<FILE, Closer>;

File open_out(const bf3::core::PathGuard &p_guard, const fs::path &p_path) {
	if (!p_guard.allows_write(p_path)) {
		std::fprintf(stderr, "vm export: refusing to write %s\n", p_path.string().c_str());
		return nullptr;
	}
	FILE *f = nullptr;
	_wfopen_s(&f, p_path.c_str(), L"wb");
	return File(f);
}

template <typename T> void array(FILE *p_f, const char *p_name, const std::vector<T> &p_v) {
	std::fprintf(p_f, ",\"%s\":[", p_name);
	for (size_t i = 0; i < p_v.size(); ++i) {
		std::fprintf(p_f, i ? ",%.9g" : "%.9g", double(p_v[i]));
	}
	std::fputs("]", p_f);
}

void matrix(FILE *p_f, const bf3::anim::Mat34 &p_m) {
	std::fputs("[", p_f);
	for (int r = 0; r < 3; ++r) {
		for (int c = 0; c < 4; ++c) {
			std::fprintf(p_f, r + c ? ",%.9g" : "%.9g", double(p_m.m[size_t(r)][size_t(c)]));
		}
	}
	std::fputs("]", p_f);
}

void part(FILE *p_f, const ViewmodelPart &p_part) {
	std::fprintf(p_f, "\"mesh\":\"%s\",\"materials\":[", p_part.mesh.c_str());
	for (size_t i = 0; i < p_part.materials.slots.size(); ++i) {
		const bf3::render::MaterialSlot &m = p_part.materials.slots[i];
		std::fprintf(p_f, "%s{\"shader\":\"%s\",\"textures\":{", i ? "," : "", m.shader.c_str());
		for (size_t t = 0; t < m.textures.size(); ++t) {
			std::fprintf(p_f, "%s\"%s\":\"%s\"", t ? "," : "", m.textures[t].first.c_str(), m.textures[t].second.c_str());
		}
		std::fputs("}}", p_f);
	}
	std::fputs("],\"surfaces\":[", p_f);
	for (size_t i = 0; i < p_part.prepared.surfaces.size(); ++i) {
		const PreparedSurface &s = p_part.prepared.surfaces[i];
		std::fprintf(p_f, "%s\n{\"subset\":%zu,\"material\":%u,\"name\":\"%s\"", i ? "," : "", s.subset, s.material_index,
				s.material_name.c_str());
		array(p_f, "positions", s.positions);
		array(p_f, "normals", s.normals);
		array(p_f, "tangents", s.tangents);
		array(p_f, "uv0", s.uv0);
		array(p_f, "uv1", s.uv1);
		array(p_f, "uv2", s.uv2);
		array(p_f, "colors", s.colors);
		array(p_f, "bones", s.bones);
		array(p_f, "weights", s.weights);
		array(p_f, "indices", s.indices);
		std::fputs("}", p_f);
	}
	std::fputs("]", p_f);
}

void poses(FILE *p_f, const bf3::render::ViewmodelSet &p_set, const bf3::render::ViewmodelItem &p_item) {
	const std::array<bf3::anim::VmClipRef, bf3::anim::kVmClips> refs = bf3::render::viewmodel_clip_refs(p_item);
	const int32_t cam = p_set.rig.find("CameraJoint");
	std::fputs(",\"poses\":{", p_f);
	for (const bool aimed : { false, true }) {
		bf3::anim::ViewmodelAnimator animator(p_set.rig, refs, bf3::anim::ViewmodelTuning{});
		bf3::anim::LocalPose pose;
		std::vector<bf3::anim::Xform> model;
		bf3::anim::ViewmodelOutput out;
		for (int i = 0; i < 60; ++i) {
			bf3::anim::ViewmodelFrameInput in;
			in.dt = 1.0f / 30.0f;
			in.time_s = double(i) * double(in.dt);
			in.phase = 2;
			in.ads = aimed ? 1.0f : 0.0f;
			animator.step(in, {}, pose, out);
		}
		bf3::anim::model_pose(p_set.rig, pose, model);
		const bf3::anim::Xform eye =
				cam >= 0 ? bf3::anim::xform_inverse(model[size_t(cam)]) : bf3::anim::xform_identity();
		std::fprintf(p_f, "%s\"%s\":[", aimed ? "," : "", aimed ? "zoom" : "hip");
		for (size_t i = 0; i < p_item.binds.size(); ++i) {
			const bf3::anim::SkinBind &b = p_item.binds.binds()[i];
			std::fputs(i ? "," : "", p_f);
			matrix(p_f, bf3::anim::mat_mul(bf3::anim::mat_from_xform(bf3::anim::xform_mul(eye, model[size_t(b.bone)])), b.inverse_bind));
		}
		std::fputs("]", p_f);
	}
	std::fputs("}", p_f);
}

uint32_t four_cc(GpuFormat p_format) {
	const char *cc = p_format == GpuFormat::Bc1 ? "DXT1"
			: p_format == GpuFormat::Bc2		? "DXT3"
			: p_format == GpuFormat::Bc3		? "DXT5"
			: p_format == GpuFormat::Bc4		? "ATI1"
												: "ATI2";
	return uint32_t(uint8_t(cc[0])) | uint32_t(uint8_t(cc[1])) << 8 | uint32_t(uint8_t(cc[2])) << 16 |
			uint32_t(uint8_t(cc[3])) << 24;
}

bool texture(const bf3::core::PathGuard &p_guard, const fs::path &p_dir, const PreparedTexture &p_t) {
	const uint64_t bytes = bf3::render::level_bytes(p_t.format, p_t.width, p_t.height);
	if (!bf3::render::gpu_format_is_block(p_t.format) || p_t.faces != 1 || p_t.data.size() < bytes) {
		std::printf("texture skipped\t%s\t%s\n", p_t.name.c_str(), bf3::render::gpu_format_name(p_t.format));
		return true;
	}
	std::string name = p_t.name;
	for (char &c : name) {
		c = c == '/' ? '.' : c;
	}
	name += "." + std::to_string(int(p_t.role)) + ".dds";
	const File f = open_out(p_guard, p_dir / name);
	if (!f) {
		return false;
	}
	uint32_t head[32] = {};
	head[0] = 0x20534444;
	head[1] = 124;
	head[2] = 0x81007;
	head[3] = p_t.height;
	head[4] = p_t.width;
	head[5] = uint32_t(bytes);
	head[19] = 32;
	head[20] = 4;
	head[21] = four_cc(p_t.format);
	head[27] = 0x1000;
	std::fwrite(head, sizeof(head), 1, f.get());
	std::fwrite(p_t.data.data(), size_t(bytes), 1, f.get());
	std::printf("texture\t%s\t%ux%u\t%s\n", name.c_str(), p_t.width, p_t.height, bf3::render::gpu_format_name(p_t.format));
	return true;
}

}

bool export_viewmodel(const bf3::core::InstallReader &p_reader, const bf3::render::ViewmodelSet &p_set, const std::string &p_dir) {
	const bf3::core::PathGuard guard = p_reader.write_guard();
	const fs::path dir(p_dir);
	if (!guard.allows_write(dir)) {
		std::fprintf(stderr, "vm export: refusing to write %s\n", p_dir.c_str());
		return false;
	}
	fs::create_directories(dir);
	for (const bf3::render::ViewmodelItem &item : p_set.items) {
		const File f = open_out(guard, dir / (item.unlock.substr(item.unlock.rfind('/') + 1) + ".json"));
		if (!f) {
			return false;
		}
		std::fputs("{\"binds\":[", f.get());
		for (size_t i = 0; i < item.binds.size(); ++i) {
			const bf3::anim::SkinBind &b = item.binds.binds()[i];
			std::fprintf(f.get(), "%s{\"name\":\"%s\",\"inverse\":", i ? "," : "", b.name.c_str());
			matrix(f.get(), b.inverse_bind);
			std::fputs("}", f.get());
		}
		std::fputs("],\"weapon\":{", f.get());
		part(f.get(), item.weapon);
		std::fputs("},\"attachments\":[", f.get());
		for (size_t i = 0; i < item.attachments.size(); ++i) {
			const bf3::render::ViewmodelAttachment &a = item.attachments[i];
			const int32_t bone = p_set.weapon_skeleton.find(a.bone);
			std::fprintf(f.get(), "%s\n{\"socket\":\"%s\",\"bone\":\"%s\",\"skinned\":%s,\"hip\":%s,\"zoom\":%s,\"transform\":",
					i ? "," : "", a.socket_unlock.c_str(), a.bone.c_str(), a.skinned ? "true" : "false", a.hip ? "true" : "false",
					a.zoom ? "true" : "false");
			matrix(f.get(), bone < 0 ? a.transform : bf3::anim::mat_mul(p_set.weapon_skeleton.model_pose[size_t(bone)], a.transform));
			std::fputs(",", f.get());
			part(f.get(), a.part);
			std::fputs("}", f.get());
			std::printf("attachment\t%s\t%s\t%s\n", a.socket_unlock.c_str(), a.bone.c_str(), a.part.mesh.c_str());
		}
		std::fputs("]", f.get());
		poses(f.get(), p_set, item);
		std::fputs(",\"arms\":{", f.get());
		part(f.get(), p_set.arms);
		std::fputs("}}\n", f.get());
		std::printf("item\t%s\t%zu vertices\t%zu triangles\n", item.unlock.c_str(), item.weapon.prepared.vertices,
				item.weapon.prepared.triangles);
	}
	for (const PreparedTexture &t : p_set.textures) {
		if (!texture(guard, dir, t)) {
			return false;
		}
	}
	return true;
}

}
