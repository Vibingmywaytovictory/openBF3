#include "hud_widget_support.h"

#include "bf3/core/ui/hud_icons.h"

// SOURCE: the AS2 classes Widget.Icon3D.* (Icon3D, Icon3DManager, the TeamSupport, Alerts, Mapmarker, Capturepoint and
// Interaction tags and managers) of actionscriptlibrary, ported here; tags come from HudClientState::world_tags.
namespace bf3::core::ui {

namespace {

class Icon3DClass : public HudWidgetController {
public:
	void construct(HudWidgetHost &r_host) override {
		created_ = false;
		r_host.self().stop();
	}

	void frame_script(HudWidgetHost &r_host, const HudFrameScript &p_fs) override {
		if (p_fs.path != r_host.path()) {
			return;
		}
		if (p_fs.calls("createIconComplete")) {
			r_host.self().stop();
		}
		if (p_fs.calls("removeIconComplete")) {
			r_host.self().stop();
			r_host.self().set_visible(false);
			r_host.remove_movie_clip(r_host.self());
		}
	}

	void update(HudWidgetHost &r_host, std::string_view p_key, const As2Value &p_value) override {
		if (p_key == "IsClose") {
			const bool old_snap = !(looking_at_ || close_);
			const bool new_snap = !(looking_at_ || p_value.truthy());
			close_ = p_value.truthy();
			update_snapping(r_host, old_snap, new_snap);
			update_is_close(r_host, close_);
		} else if (p_key == "LookingAt") {
			const bool old_snap = !(looking_at_ || close_);
			const bool new_snap = !(close_ || p_value.truthy());
			looking_at_ = p_value.truthy();
			update_snapping(r_host, old_snap, new_snap);
		} else if (p_key == "Snap") {
			update_snap_data(r_host, p_value);
		} else if (p_key == "Icons") {
			// STAND-IN: the world-tag feed sends Icons as one icon id, wrapped here into the array the AS2's
			// updateIconsData takes (a capture tag's second entry is its order icon). Settle: feed Icons as an array.
			As2Value icons = As2Value::array();
			icons.push(p_value);
			update_icons(r_host, icons);
		} else {
			update_key(r_host, p_key, p_value);
		}
	}

	void create3d_icon(HudWidgetHost &r_host) {
		r_host.self().set_visible(true);
		if (!created_) {
			created_ = true;
			r_host.self().goto_and_play("create");
		}
	}

	virtual void remove_icon(HudWidgetHost &r_host) {
		created_ = false;
		r_host.self().goto_and_play("remove");
	}

	virtual void updated(HudWidgetHost &) {}

	bool created() const { return created_; }

protected:
	virtual void update_snap_data(HudWidgetHost &r_host, const As2Value &p_value) {
		const bool snap = !(looking_at_ || close_);
		update_snapping(r_host, snap, snap);
		snap_ = p_value.truthy();
	}
	virtual void update_snapping(HudWidgetHost &, bool, bool) {}
	virtual void update_is_close(HudWidgetHost &, bool) {}
	virtual void update_icons(HudWidgetHost &, const As2Value &) {}
	virtual void update_key(HudWidgetHost &, std::string_view, const As2Value &) {}

	bool snap_ = false;
	bool looking_at_ = false;
	bool first_update_ = true;
	bool close_ = false;
	bool created_ = false;
};

class SupportIconTagClass final : public Icon3DClass {
public:
	void construct(HudWidgetHost &r_host) override {
		Icon3DClass::construct(r_host);
		r_host.self().set_visible(false);
		r_host.self().stop();
	}

protected:
	void update_icons(HudWidgetHost &r_host, const As2Value &p_icons) override {
		if (p_icons.size() > 0) {
			icon_ = as2_number(p_icons.at(0));
			update_tag(r_host);
		}
	}

	void update_key(HudWidgetHost &r_host, std::string_view p_key, const As2Value &p_value) override {
		if (p_key == "Team") {
			team_ = as2_number(p_value);
			update_tag(r_host);
		}
	}

private:
	void update_tag(HudWidgetHost &r_host) {
		const As2Clip tag = r_host.clip("tag");
		if (std::isfinite(icon_) && icon_ != 0.0) {
			goto_and_stop_number(tag, icon_);
		}
		if (std::isfinite(team_) && team_ != 0.0) {
			goto_and_stop_number(tag.child("icon"), team_);
		}
	}

	double icon_ = 0.0;
	double team_ = 0.0;
};

class MapmarkertagClass final : public Icon3DClass {
public:
	void construct(HudWidgetHost &r_host) override {
		Icon3DClass::construct(r_host);
		const As2Clip tag = r_host.clip("tag");
		r_host.self().set_visible(false);
		for (const char *c : { "label", "txtBg", "txtBgAdd", "iconBg", "iconBgAdd" }) {
			tag.child(c).set_visible(false);
		}
		r_host.self().stop();
	}

protected:
	void update_key(HudWidgetHost &r_host, std::string_view p_key, const As2Value &p_value) override {
		if (p_key == "Label") {
			label_ = p_value.to_string();
			has_label_ = !label_.empty();
			update_tag(r_host);
		} else if (p_key == "Spotted") {
			const bool spotted = as2_int(p_value) != kUiSpottedInfoNone;
			if (spotted_ != spotted) {
				r_host.self().goto_and_play(p_value.truthy() ? "spotted" : "create");
			}
			spotted_ = spotted;
		}
	}

	void update_icons(HudWidgetHost &r_host, const As2Value &p_icons) override {
		const As2Clip tag = r_host.clip("tag");
		if (p_icons.size() > 0) {
			const double n = as2_number(p_icons.at(0));
			goto_and_stop_number(tag.child("icon"), n);
			blue_bg_ = std::find(kUiHudIconsOnRedMarker.begin(), kUiHudIconsOnRedMarker.end(), n) == kUiHudIconsOnRedMarker.end();
			tag.child("iconBg").set_visible(true);
			tag.child("iconBgAdd").set_visible(true);
			if (tag.child("icon").child("icon").exists()) {
				tag.child("icon").child("icon").goto_and_stop(4);
			}
		} else {
			blue_bg_ = true;
			tag.child("iconBg").set_visible(false);
			tag.child("iconBgAdd").set_visible(false);
		}
		update_tag(r_host);
	}

	void update_snapping(HudWidgetHost &r_host, bool p_old, bool p_new) override {
		const As2Clip tag = r_host.clip("tag");
		if (first_update_) {
			if (p_new) {
				tag.goto_and_stop(blue_bg_ ? "hiddenBlue" : "hiddenRed");
			}
			first_update_ = false;
		} else if (p_new != p_old) {
			if (p_new) {
				tag.set_visible(true);
			}
			if (p_new || !has_label_) {
				tag.goto_and_play(blue_bg_ ? "hideBlue" : "hideRed");
			} else {
				tag.goto_and_play(blue_bg_ ? "showBlue" : "showRed");
			}
		}
		snapped_ = p_new;
		update_tag(r_host);
	}

private:
	void update_tag(HudWidgetHost &r_host) {
		const As2Clip tag = r_host.clip("tag");
		const As2Clip label = tag.child("label");
		label.child("nameTxt").set_text(label_);
		label.child("nameTxtBg").set_text(label_);
		for (const char *c : { "label", "txtBg", "txtBgAdd" }) {
			tag.child(c).set_visible(has_label_);
		}
		if (has_label_) {
			label.goto_and_stop(blue_bg_ ? "blue" : "red");
		}
		if (snapped_ || !has_label_) {
			tag.goto_and_stop(blue_bg_ ? "hiddenBlue" : "hiddenRed");
		} else {
			tag.goto_and_play(blue_bg_ ? "showBlue" : "showRed");
		}
	}

	std::string label_;
	bool spotted_ = false;
	bool has_label_ = false;
	bool snapped_ = false;
	bool blue_bg_ = true;
};

class AlerttagClass final : public Icon3DClass {
public:
	void construct(HudWidgetHost &r_host) override {
		Icon3DClass::construct(r_host);
		r_host.self().set_visible(false);
		r_host.self().stop();
	}

protected:
	void update_snap_data(HudWidgetHost &r_host, const As2Value &p_value) override {
		if (snap_ != p_value.truthy()) {
			r_host.clip("grIcon").goto_and_play(p_value.truthy() ? "snapped" : "normal");
		}
		snap_ = p_value.truthy();
	}
};

class CapturepointtagClass final : public Icon3DClass {
public:
	void construct(HudWidgetHost &r_host) override {
		Icon3DClass::construct(r_host);
		r_host.clip("controlIcon").set_visible(false);
		r_host.self().set_visible(false);
		r_host.self().stop();
	}

	void remove_icon(HudWidgetHost &r_host) override {
		created_ = false;
		r_host.self().stop();
		r_host.self().set_visible(false);
		r_host.remove_movie_clip(r_host.self());
	}

	void frame_script(HudWidgetHost &r_host, const HudFrameScript &p_fs) override {
		Icon3DClass::frame_script(r_host, p_fs);
		if (p_fs.path == r_host.path() && p_fs.calls("createIconComplete")) {
			blink_icon(r_host);
		}
	}

protected:
	void update_key(HudWidgetHost &r_host, std::string_view p_key, const As2Value &p_value) override {
		const As2Clip tag = r_host.clip("tag");
		if (p_key == "Label") {
			label_ = p_value.to_string();
			set_pair(tag.child("label").child("nameTextClip"), "nameTxt", "nameTxtBg", label_);
			blink_icon(r_host);
		} else if (p_key == "Name") {
			name_ = p_value.to_string();
			set_pair(tag.child("name").child("nameTextClip"), "nameTxt", "nameTxtBg", name_);
			blink_icon(r_host);
		} else if (p_key == "Blink") {
			should_blink_ = p_value.truthy();
			blink_icon(r_host);
		} else if (p_key == "Distance") {
			distance_ = p_value.to_string();
			set_pair(tag.child("distance").child("nameTextClip"), "nameTxt", "nameTxtBg", distance_);
			blink_icon(r_host);
		} else if (p_key == "Progress") {
			update_progress(r_host, p_value.to_number());
		} else if (p_key == "ProgressingTeam") {
			progressing_team_ = p_value.to_number();
			update_progress(r_host, progress_);
		} else if (p_key == "Team") {
			update_team(r_host, p_value);
		} else if (p_key == "SquadOrders") {
			update_squad_orders(r_host, p_value);
		} else if (p_key == "ControlIcon") {
			update_control_icon(r_host, p_value);
		}
	}

	void update_is_close(HudWidgetHost &r_host, bool) override { update_progress(r_host, progress_); }

	void update_snapping(HudWidgetHost &r_host, bool p_old, bool p_new) override {
		const As2Clip label = r_host.clip("tag").child("label");
		if (first_update_) {
			if (p_new) {
				label.goto_and_stop("hidden");
			}
			first_update_ = false;
		} else if (p_new != p_old) {
			label.goto_and_play(p_new ? "hide" : "show");
		}
	}

	void update_icons(HudWidgetHost &r_host, const As2Value &p_icons) override {
		if (p_icons.size() == 0) {
			return;
		}
		const double first = as2_number(p_icons.at(0));
		const As2Clip tag = r_host.clip("tag");
		goto_and_stop_number(tag.child("iconObjective"), first);
		goto_and_stop_number(r_host.clip("iconAlert").child("icon").child("iconObjective"), first);
		if (first == double(kUiHudIconFriendlyBase) || first == double(kUiHudIconEnemyBase)) {
			tag.child("label").set_y(kBaseLabelY);
		}
		const As2Clip order = r_host.clip("iconOrder");
		if (p_icons.size() > 1) {
			order.set_visible(true);
			goto_and_stop_number(order.child("iconObjective"), as2_number(p_icons.at(1)));
		} else {
			order.set_visible(false);
		}
	}

private:
	static void set_pair(const As2Clip &p_clip, const char *p_text, const char *p_bg, const std::string &p_value) {
		p_clip.child(p_text).set_text(p_value);
		p_clip.child(p_bg).set_text(p_value);
	}

	// SOURCE: Capturepointtag.updateProgressData's places: distance y 27 or 20, label y 45 or 38, controlIcon x 46 or 34.
	void update_progress(HudWidgetHost &r_host, double p_value) {
		progress_ = as2_round(p_value);
		const As2Clip ring = r_host.clip("prgRad").child("progress");
		goto_and_stop_number(ring, std::min(progress_, 100.0));
		const bool hidden = !close_ && (progress_ == 100.0 || progress_ == 0.0);
		ring.set_alpha(hidden ? 0.0f : 100.0f);
		const As2Clip tag = r_host.clip("tag");
		const bool shown = ring.alpha() == 100.0f;
		tag.child("distance").set_y(shown ? 27.0f : 20.0f);
		tag.child("label").set_y(shown ? 45.0f : 38.0f);
		r_host.clip("controlIcon").set_x(shown ? 46.0f : 34.0f);
		const double team = progressing_team_ == 0.0 ? 1.0 : progressing_team_;
		goto_and_stop_number(ring.child("left"), team);
		goto_and_stop_number(ring.child("right"), team);
		goto_and_stop_number(ring.child("blink").child("bg"), team);
	}

	void update_team(HudWidgetHost &r_host, const As2Value &p_team) {
		const As2Clip tag = r_host.clip("tag");
		const double t = p_team.kind == As2Value::Kind::Number ? p_team.number : std::nan("");
		if (t == 1.0 || t == double(kUiTeamStateFriendlyDropped)) {
			tag.goto_and_stop("friendly");
		} else if (t == 2.0 || t == double(kUiTeamStateEnemyDropped)) {
			tag.goto_and_stop("enemy");
		} else if (t == double(kUiTeamStateFriendlyPicked)) {
			tag.goto_and_stop("CTFEnemyPicked");
		} else if (t == double(kUiTeamStateEnemyPicked)) {
			tag.goto_and_stop("CTFFriendlyPicked");
		} else {
			tag.goto_and_stop("neutral");
		}
		set_pair(tag.child("label").child("labelTextClip"), "labelTxt", "labelTxtBg", label_);
		set_pair(tag.child("distance").child("labelTextClip"), "labelTxt", "labelTxtBg", distance_);
		if (!as2_loose_equals(As2Value::of(team_), p_team)) {
			changed_team(r_host);
		}
		team_ = double(as2_int(p_team));
	}

	void changed_team(HudWidgetHost &r_host) const {
		r_host.self().goto_and_play("newTeam");
		goto_and_stop_number(r_host.clip("controlIcon").child("icon"), team_ == 0.0 ? 4.0 : team_);
	}

	void update_squad_orders(HudWidgetHost &r_host, const As2Value &p_value) const {
		const As2Clip orders = r_host.clip("squadOrders");
		const double n = p_value.to_number();
		if (n > 0.0) {
			orders.set_visible(true);
			orders.child("icon").goto_and_stop("SquadleaderBg");
			set_pair(orders.child("txt"), "txt", "txtBg", "x" + As2Value::of(n).to_string());
		} else {
			orders.set_visible(false);
		}
	}

	void update_control_icon(HudWidgetHost &r_host, const As2Value &p_value) const {
		const As2Clip control = r_host.clip("controlIcon");
		if (p_value.to_number() != 0.0) {
			control.set_visible(true);
			goto_and_stop_number(control, p_value.to_number());
			goto_and_stop_number(control.child("icon"), team_ == 0.0 ? 4.0 : team_);
		} else {
			control.set_visible(false);
		}
	}

	void blink_icon(HudWidgetHost &r_host) const {
		const As2Clip alert = r_host.clip("iconAlert");
		alert.set_visible(should_blink_);
		alert.goto_and_play(should_blink_ ? "blink" : "idle");
	}

	static constexpr float kBaseLabelY = 38.0f;
	double team_ = 0.0;
	double progress_ = 0.0;
	double progressing_team_ = 0.0;
	std::string label_;
	std::string name_;
	std::string distance_;
	bool should_blink_ = false;
};

class Icon3DManagerClass : public HudWidgetController, public HudIcon3DManagerApi {
public:
	struct Spec {
		HudTagComponent component = HudTagComponent::Mapmarker;
		std::string_view tag_template;
		std::string_view linkage;
	};
	explicit Icon3DManagerClass(Spec p_spec) :
			spec_(p_spec) {}

	// WHY: Icon3DManager.updateAlignment aligns to Stage.visibleRect, not to the safe rect.
	bool aligns_in_safe_rect() const override { return false; }

	void attach_node(HudWidgetHost &, const HudWidgetNode &p_node) override {
		if (p_node.widget_path_query) {
			query_ = *p_node.widget_path_query;
		}
	}

	void on_clip_load(HudWidgetHost &r_host) override {
		if (!spec_.tag_template.empty()) {
			r_host.clip(spec_.tag_template).set_visible(false);
		}
		r_host.self().set_visible(false);
	}

	void initialize(HudWidgetHost &r_host, const HudWidgetInit &p_init) override {
		const As2Value *key = p_init.value("WidgetPathKey");
		published_key_ = key != nullptr ? key->to_number() : std::nan("");
		published_path_ = "_level0." + r_host.path();
		const As2Value *name = p_init.value("ComponentName");
		component_name_ = name != nullptr ? name->to_string() : std::string();
		r_host.self().set_visible(true);
	}

	void bind(const HudModel &, const HudClientState &, HudData &r_out) const override {
		if (!query_) {
			return;
		}
		r_out.push_back({ "WidgetPathKey", As2Value::of(double(query_->key)) });
		r_out.push_back({ "ComponentName", As2Value::of(query_->category_short_name) });
	}

	void drive(HudWidgetHost &r_host, const HudModel &, const HudClientState &p_client) override {
		std::vector<uint32_t> seen;
		if (p_client.world_tags != nullptr) {
			for (const HudWorldTag &t : p_client.world_tags->tags) {
				if (t.component == spec_.component) {
					seen.push_back(t.id);
					place(r_host, t);
				}
			}
		}
		for (auto it = live_.begin(); it != live_.end();) {
			HudWidgetHost *h = r_host.screen().host(it->second.path);
			Icon3DClass *tag = h != nullptr ? dynamic_cast<Icon3DClass *>(r_host.screen().controller(it->second.path)) : nullptr;
			if (tag == nullptr) {
				it = live_.erase(it);
				continue;
			}
			if (tag->created() && std::find(seen.begin(), seen.end(), it->first) == seen.end()) {
				tag->remove_icon(*h);
			}
			++it;
		}
	}

	HudTagComponent tag_component() const override { return spec_.component; }
	const std::string &published_path() const override { return published_path_; }
	double published_key() const override { return published_key_; }
	const std::string &component_name() const override { return component_name_; }
	std::vector<std::string> tag_paths() const override {
		std::vector<std::string> out;
		for (const auto &[id, l] : live_) {
			out.push_back(l.path);
		}
		return out;
	}

private:
	struct Live {
		std::string path;
		std::map<std::string, As2Value, std::less<>> sent;
	};

	void place(HudWidgetHost &r_host, const HudWorldTag &p_tag) {
		auto it = live_.find(p_tag.id);
		if (it == live_.end()) {
			const As2Clip made = r_host.attach_movie(r_host.self(), spec_.linkage, "tag" + std::to_string(p_tag.id), r_host.self().next_highest_depth());
			if (!made.exists()) {
				return;
			}
			it = live_.emplace(p_tag.id, Live{ made.path(), {} }).first;
		}
		Live &l = it->second;
		HudWidgetHost *h = r_host.screen().host(l.path);
		Icon3DClass *tag = h != nullptr ? dynamic_cast<Icon3DClass *>(r_host.screen().controller(l.path)) : nullptr;
		if (tag == nullptr) {
			return;
		}
		h->self().set_x(p_tag.x - r_host.self().x());
		h->self().set_y(p_tag.y - r_host.self().y());
		h->self().set_xscale(100.0f * p_tag.scale);
		h->self().set_yscale(100.0f * p_tag.scale);
		h->self().set_alpha(100.0f * p_tag.alpha);
		bool pushed = !tag->created();
		if (!tag->created()) {
			tag->create3d_icon(*h);
		}
		for (const HudDataEntry &e : p_tag.data) {
			if (!e.value.defined()) {
				continue;
			}
			auto s = l.sent.find(e.key);
			if (s != l.sent.end() && s->second == e.value) {
				continue;
			}
			l.sent[e.key] = e.value;
			tag->update(*h, e.key, e.value);
			pushed = true;
		}
		if (pushed) {
			tag->updated(*h);
		}
	}

	Spec spec_;
	std::optional<HudDataSource> query_;
	std::string published_path_;
	double published_key_ = std::nan("");
	std::string component_name_;
	std::map<uint32_t, Live> live_;
};

class InteractionManagerClass final : public Icon3DManagerClass {
public:
	InteractionManagerClass() : Icon3DManagerClass(Spec{ HudTagComponent::Interaction, {}, kInteractionLinkage }) {}

	void construct(HudWidgetHost &r_host) override { r_host.self().set_visible(true); }
	void on_clip_load(HudWidgetHost &) override {}

private:
	// INFERRED: the client attaches the movie's Interaction tag for a vehicle target, not StaticInteraction, whose
	// HudBackgroundWidget backs a static interaction. Settle: the tag builder's linkage choice.
	static constexpr std::string_view kInteractionLinkage = "Interaction";
};

class InteractionTagClass final : public Icon3DClass {
public:
	void construct(HudWidgetHost &r_host) override {
		Icon3DClass::construct(r_host);
		first_time_init_ = false;
		show_icon(r_host, false);
		show_button(r_host, false);
		show_progress(r_host, false);
		show_text_left(r_host, false);
		show_text_right(r_host, false);
		show_weapon_image(r_host, false);
		show_progress_text(r_host, false);
		for (const char *c : { "iconBg", "textBg", "textBgAdd" }) {
			r_host.clip(c).child("bg").child("bg").goto_and_stop(2);
		}
		// STAND-IN: a StaticInteraction's HudBackgroundWidget is not initialised and its delayedUpdate background
		// (showStaticBackground) is not ported. Settle: port them with the static interactions.
		is_static_ = r_host.clip("bg").exists();
		platform_ = hud_platform_win32(r_host.client()) ? std::string("win32") : r_host.client().platform;
		r_host.clip("button").goto_and_stop(platform_);
		r_host.self().set_visible(false);
		r_host.self().stop();
	}

	void remove_icon(HudWidgetHost &r_host) override {
		created_ = false;
		const std::pair<bool, const char *> parts[] = { { show_left_text_, "leftTxt" },
			{ show_right_text_, "rightTxt" }, { show_progress_text_, "middleTxt" }, { show_icon_background_, "iconBg" },
			{ show_text_background_, "textBg" }, { show_text_background_, "textBgAdd" } };
		for (const auto &[shown, name] : parts) {
			if (shown) {
				r_host.clip(name).goto_and_play("remove");
			}
		}
		r_host.self().goto_and_play("remove");
	}

	// INFERRED: after it pushes the tag's data the client calls create3dIcon, which shows the tag and runs this tag's
	// update (UIInteractionCompData UpdateType Always). Settle: a note on the interaction tag builder's calls.
	void updated(HudWidgetHost &r_host) override {
		r_host.self().set_visible(true);
		update_button_data(r_host);
		update_tag(r_host);
	}

protected:
	void update_key(HudWidgetHost &r_host, std::string_view p_key, const As2Value &p_value) override {
		if (p_key == "ButtonText") {
			button_text_ = p_value;
			update_button_data(r_host);
		} else if (p_key == "HoldButton") {
			hold_button_ = p_value.truthy();
			update_button_data(r_host);
		} else if (p_key == "Interacting") {
			update_interacting_data(r_host, p_value.to_string());
		} else if (p_key == "Label") {
			update_label_data(r_host, p_value.to_string());
		} else if (p_key == "IsCoop") {
			is_coop_ = p_value.truthy();
		} else if (p_key == "Progress") {
			update_progress_data(r_host, p_value);
		} else if (p_key == "InteractImage") {
			update_interact_image_data(p_value);
		}
	}

	void update_icons(HudWidgetHost &r_host, const As2Value &p_icons) override {
		is_revive_ = false;
		is_repair_ = false;
		is_interact_ = false;
		is_kit_ = false;
		for (size_t i = 0; i < p_icons.size(); ++i) {
			const double icon = as2_number(p_icons.at(i));
			if (icon == kIconRevive) {
				is_revive_ = true;
				goto_and_stop_number(r_host.clip("icon"), icon);
			} else if (icon == kIconRepair) {
				is_repair_ = true;
				goto_and_stop_number(r_host.clip("icon"), icon);
			} else if (icon == kIconInteract) {
				is_interact_ = true;
			} else if (icon == kIconBlank) {
				is_kit_ = true;
			}
		}
	}

	void update_snapping(HudWidgetHost &r_host, bool p_old, bool p_new) override {
		if (first_update_) {
			if (p_new) {
				r_host.self().set_visible(false);
			}
			first_update_ = false;
		} else if (p_new != p_old) {
			is_snapped_ = p_new;
			r_host.self().set_visible(p_new);
			if (is_weapon_pickup_) {
				show_weapon_image(r_host, is_kit_ ? looking_at_ && !is_snapped_ : !p_new && is_weapon_pickup_);
			}
		}
		if (is_static_) {
			center_static_interaction(r_host);
		}
	}

private:
	// SOURCE: the AS2 class fb.Defines: UIHudIcon_Revive 119, UIHudIcon_Repair 120, UIHudIcon_Interact 121 and
	// UIHudIcon_Blank 99.
	static constexpr double kIconRevive = 119.0;
	static constexpr double kIconRepair = 120.0;
	static constexpr double kIconInteract = 121.0;
	static constexpr double kIconBlank = 99.0;

	void update_tag(HudWidgetHost &r_host) {
		first_time_init_ = false;
		if (is_repair_) {
			show_icon(r_host, true);
			show_progress(r_host, in_progress_);
			show_button(r_host, false);
			show_text_left(r_host, false);
			show_text_right(r_host, false);
			show_progress_text(r_host, false);
		} else if (is_revive_) {
			show_icon(r_host, true);
			show_progress(r_host, in_progress_);
			const bool coop_idle = is_coop_ && !in_progress_;
			show_icon(r_host, !coop_idle);
			show_button(r_host, coop_idle);
			show_text_left(r_host, coop_idle);
			show_text_right(r_host, coop_idle);
		} else if (is_interact_) {
			if (in_progress_) {
				show_button(r_host, false);
				show_text_left(r_host, false);
				show_text_right(r_host, false);
				show_progress_text(r_host, false);
			} else {
				show_button(r_host, true);
				show_text_left(r_host, looking_at_);
				show_text_right(r_host, looking_at_);
				show_progress_text(r_host, !has_button_);
			}
			show_icon(r_host, false);
		} else if (is_weapon_pickup_ || is_kit_) {
			update_weapon_name_data(r_host);
			show_button(r_host, true);
			const bool shown = is_kit_ || (looking_at_ && !is_snapped_);
			show_text_left(r_host, shown);
			show_text_right(r_host, shown);
			show_icon(r_host, false);
			show_progress(r_host, false);
			show_weapon_image(r_host, shown);
		} else {
			show_button(r_host, true);
			show_text_left(r_host, looking_at_);
			show_text_right(r_host, looking_at_);
			show_icon(r_host, false);
			show_progress(r_host, false);
			show_progress_text(r_host, !has_button_);
		}
		r_host.clip("weaponImage").set_x(0.0f);
		if (is_weapon_pickup_) {
			tag_width_ = left_text_width_ + right_text_width_ + button_width_ + (middle_text_width_ + 6.0f) + 41.0f;
		} else if (is_static_ && !has_button_) {
			tag_width_ = middle_text_width_ + 42.0f;
		} else {
			tag_width_ = left_text_width_ + right_text_width_ + button_width_ + 41.0f;
		}
		if (is_static_) {
			center_static_interaction(r_host);
		}
	}

	void center_static_interaction(HudWidgetHost &r_host) {
		const float left = left_text_width_ + 41.0f;
		const float x = left - tag_width_ / 2.0f;
		r_host.clip("icon").set_x(x);
		r_host.clip("button").set_x(x);
		r_host.clip("bg").set_x(x + 2.0f);
		r_host.clip("leftTxt").set_x(x);
		r_host.clip("rightTxt").set_x(right_text_pos_ + x);
		r_host.clip("middleTxt").set_x(has_button_ ? x : 0.0f);
		if (is_weapon_pickup_) {
			r_host.clip("weaponImage").set_x(0.0f);
		}
		if (is_static_) {
			r_host.clip("bg").set_x(-((tag_width_ - 10.0f) / 2.0f));
		}
	}

	// WHY: each show method keeps the AS2's order: the clip is animated only when the value changes, and a missing
	// button forces the button, the icon and the side texts off.
	bool show_icon(HudWidgetHost &r_host, bool p_value) {
		r_host.clip("iconBg").set_visible(p_value);
		const bool v = has_button_ && p_value;
		const As2Clip icon = r_host.clip("icon");
		if (v != show_icon_ && icon.exists()) {
			icon.set_visible(v);
			show_icon_ = v;
			show_icon_background_ = v;
			animate(r_host.clip("iconBg"), v, false);
		}
		return v;
	}

	bool show_button(HudWidgetHost &r_host, bool p_value) {
		const bool v = has_button_ && p_value;
		const As2Clip button = r_host.clip("button");
		if (v != show_button_ && button.exists()) {
			button.set_visible(v);
			show_button_ = v;
			show_icon_background_ = v;
			animate(r_host.clip("iconBg"), v, false);
		}
		return v;
	}

	void show_progress(HudWidgetHost &r_host, bool p_value) {
		const As2Clip progress = r_host.clip("progressBar");
		if (p_value != show_progress_ && progress.exists()) {
			progress.set_visible(p_value);
			show_progress_ = p_value;
		}
	}

	void show_weapon_image(HudWidgetHost &r_host, bool p_value) {
		if (p_value != show_weapon_image_) {
			const As2Clip image = r_host.clip("weaponImage");
			image.set_alpha(p_value ? 100.0f : 0.0f);
			image.set_visible(p_value);
			show_weapon_image_ = p_value;
		}
	}

	void show_progress_text(HudWidgetHost &r_host, bool p_value) {
		const As2Clip middle = r_host.clip("middleTxt");
		if (p_value != show_progress_text_ && middle.exists()) {
			animate(middle, p_value, false);
			show_progress_text_ = p_value;
			show_text_background(r_host, p_value);
		}
	}

	void show_text_left(HudWidgetHost &r_host, bool p_value) {
		const bool v = has_button_ && p_value;
		const As2Clip left = r_host.clip("leftTxt");
		if (v != show_left_text_ && left.exists()) {
			animate(left, v, false);
			show_left_text_ = v;
			show_text_background(r_host, v);
		}
	}

	void show_text_right(HudWidgetHost &r_host, bool p_value) {
		const bool v = has_button_ && p_value;
		const As2Clip right = r_host.clip("rightTxt");
		if (v != show_right_text_ && right.exists()) {
			animate(right, v, true);
			show_right_text_ = v;
			show_text_background(r_host, v);
		}
	}

	void show_text_background(HudWidgetHost &r_host, bool p_value) {
		const As2Clip bg = r_host.clip("textBg");
		const As2Clip add = r_host.clip("textBgAdd");
		if (p_value != show_text_background_ && bg.exists() && add.exists()) {
			if (first_time_init_) {
				bg.goto_and_play("removed");
				add.goto_and_play("removed");
			} else {
				bg.goto_and_play(p_value ? "create" : "remove");
				add.goto_and_play(p_value ? "create" : "remove");
			}
			show_text_background_ = p_value;
		}
	}

	// WHY: before the first updateTag a part jumps to its removed frame; showTextRight plays that frame where the
	// other parts stop on it.
	void animate(const As2Clip &p_clip, bool p_value, bool p_play_removed) const {
		if (first_time_init_) {
			if (p_play_removed) {
				p_clip.goto_and_play("removed");
			} else {
				p_clip.goto_and_stop("removed");
			}
		} else {
			p_clip.goto_and_play(p_value ? "create" : "remove");
		}
	}

	void update_label_data(HudWidgetHost &r_host, const std::string &p_label) {
		const As2Clip txt = r_host.clip("rightTxt").child("txt");
		is_coop_ = true;
		txt.child("txt").set_auto_size(true);
		txt.child("txtBg").set_auto_size(true);
		txt.child("txt").set_text(r_host.translate(p_label));
		txt.child("txtBg").set_text(r_host.translate(p_label));
		right_text_width_ = txt.child("txt").text_width();
		txt.child("txtBold").set_x(right_text_width_ + 6.0f);
		txt.child("txtBgBold").set_x(right_text_width_ + 6.0f);
		if (is_weapon_pickup_) {
			update_weapon_name_data(r_host);
		}
	}

	void update_interacting_data(HudWidgetHost &r_host, const std::string &p_label) {
		const As2Clip txt = r_host.clip("middleTxt").child("txt");
		txt.child("txt").set_auto_size(SwfTextAutoSize::Center);
		txt.child("txtBg").set_auto_size(SwfTextAutoSize::Center);
		txt.child("txt").set_text(r_host.translate(p_label));
		txt.child("txtBg").set_text(r_host.translate(p_label));
		middle_text_width_ = txt.child("txt").text_width();
		weapon_name_ = p_label;
	}

	void update_weapon_name_data(HudWidgetHost &r_host) {
		const As2Clip txt = r_host.clip("rightTxt").child("txt");
		txt.child("txtBold").set_auto_size(true);
		txt.child("txtBgBold").set_auto_size(true);
		txt.child("txtBold").set_text(r_host.translate(weapon_name_));
		txt.child("txtBgBold").set_text(r_host.translate(weapon_name_));
	}

	void update_button_data(HudWidgetHost &r_host) {
		const As2Clip icon = r_host.clip("button").child("icon");
		const std::string text = button_text_.defined() ? button_text_.to_string() : std::string();
		const As2Clip left = r_host.clip("leftTxt").child("txt");
		left.child("txt").set_auto_size(SwfTextAutoSize::Right);
		left.child("txtBg").set_auto_size(SwfTextAutoSize::Right);
		const std::string verb = r_host.translate(hold_button_ ? "ID_H_INTERACT_HOLD" : "ID_H_INTERACT_PRESS");
		left.child("txt").set_text(verb);
		left.child("txtBg").set_text(verb);
		left_text_width_ = left.child("txt").text_width();
		has_button_ = button_text_.truthy();
		if (platform_ == "win32" && has_button_) {
			const As2Clip label = icon.child("label");
			label.set_auto_size(true);
			label.set_text(text);
			const As2Clip bg = icon.child("button").child("bg");
			bg.set_width(label.text_width() + bg.x() + 4.0f);
			if (bg.width() < 23.0f) {
				bg.set_width(23.0f);
			}
			const As2Clip side = icon.child("button").child("left");
			const As2Clip right = icon.child("button").child("right");
			right.set_x(side.x() + side.width() + (bg.x() + bg.width()) - 10.0f);
			right_text_pos_ = right.x() + right.width() - 60.0f;
			r_host.clip("rightTxt").set_x(right_text_pos_);
			button_width_ = icon.width();
		} else if (has_button_) {
			icon.goto_and_stop(text);
			button_width_ = icon.width();
		} else {
			update_interacting_data(r_host, r_host.clip("rightTxt").child("txt").child("txt").text());
			button_width_ = 0.0f;
		}
	}

	// STAND-IN: the weapon image (ImageManager's updateImageUrlData and its callback) is not loaded; only the pickup
	// flag is kept. Settle: port ImageManager with the weapon pickup tags.
	void update_interact_image_data(const As2Value &p_path) {
		const std::string path = p_path.defined() ? p_path.to_string() : std::string();
		is_weapon_pickup_ = !path.empty();
	}

	void update_progress_data(HudWidgetHost &r_host, const As2Value &p_value) {
		const double v = as2_round(p_value.to_number());
		in_progress_ = !(v == 100.0 || v == 0.0);
		goto_and_stop_number(r_host.clip("progressBar").child("progress"), v);
	}

	std::string platform_;
	As2Value button_text_;
	std::string weapon_name_;
	bool hold_button_ = false;
	bool is_snapped_ = false;
	bool in_progress_ = false;
	bool is_revive_ = false;
	bool is_repair_ = false;
	bool is_interact_ = false;
	bool is_kit_ = false;
	bool has_button_ = true;
	bool is_static_ = false;
	bool is_coop_ = false;
	bool is_weapon_pickup_ = false;
	float left_text_width_ = 0.0f;
	float right_text_width_ = 0.0f;
	float middle_text_width_ = 0.0f;
	float button_width_ = 0.0f;
	float right_text_pos_ = 0.0f;
	float tag_width_ = 0.0f;
	bool show_icon_ = true;
	bool show_button_ = true;
	bool show_progress_ = true;
	bool show_progress_text_ = true;
	bool show_left_text_ = true;
	bool show_right_text_ = true;
	bool show_weapon_image_ = true;
	bool show_icon_background_ = true;
	bool show_text_background_ = true;
	bool first_time_init_ = true;
};
}

void register_hud_widgets_icon3d(HudWidgetRegistry &r_registry) {
	r_registry.add("Widget.Icon3D.TeamSupport.SupportIconManager", [] { return std::make_unique<Icon3DManagerClass>(Icon3DManagerClass::Spec{ HudTagComponent::TeamSupport, "TeamSupportIcon", "TeamSupportIcon" }); });
	r_registry.add("Widget.Icon3D.TeamSupport.SupportIconTag", [] { return std::make_unique<SupportIconTagClass>(); });
	// STAND-IN: no template is hidden for the alerts, where AlertManager.onClipLoad hides its Alert child. Settle: the
	// alert movie's Alert instance.
	r_registry.add("Widget.Icon3D.Alerts.AlertManager", [] { return std::make_unique<Icon3DManagerClass>(Icon3DManagerClass::Spec{ HudTagComponent::Alert, {}, "Alert" }); });
	r_registry.add("Widget.Icon3D.Alerts.Alerttag", [] { return std::make_unique<AlerttagClass>(); });
	r_registry.add("Widget.Icon3D.Interaction.InteractionManager", [] { return std::make_unique<InteractionManagerClass>(); });
	r_registry.add("Widget.Icon3D.Interaction.InteractionTag", [] { return std::make_unique<InteractionTagClass>(); });
	r_registry.add("Widget.Icon3D.Mapmarker.MapmarkerManager", [] { return std::make_unique<Icon3DManagerClass>(Icon3DManagerClass::Spec{ HudTagComponent::Mapmarker, "Marker", "Marker" }); });
	r_registry.add("Widget.Icon3D.Mapmarker.Mapmarkertag", [] { return std::make_unique<MapmarkertagClass>(); });
	r_registry.add("Widget.Icon3D.Capturepoint.CapturepointManager", [] {
		return std::make_unique<Icon3DManagerClass>(
				Icon3DManagerClass::Spec{ HudTagComponent::Capturepoint, "Flag", "Flag" });
	});
	r_registry.add(
			"Widget.Icon3D.Capturepoint.Capturepointtag", [] { return std::make_unique<CapturepointtagClass>(); });
}

}
