#include "BandicamCapture.hpp"

#include <cstring>

namespace BandicamCapture {
namespace {
constexpr const char *SceneKey = "recorder.sceneUuid";
constexpr const char *ItemKey = "recorder.itemId";
constexpr const char *SourceKey = "recorder.sourceUuid";
constexpr const char *RoleKey = "recorder.role";

const char *SceneUuid(obs_scene_t *scene)
{
	return obs_source_get_uuid(obs_scene_get_source(scene));
}

const char *RoleName(Role role)
{
	return role == Role::Webcam ? "webcam" : "primary";
}

// A copied scene, a copied scene item, or a reference to the same input in
// another scene must not inherit recorder privileges.
bool Owns(obs_scene_t *scene, obs_sceneitem_t *item, Role role)
{
	OBSDataAutoRelease data = obs_sceneitem_get_private_settings(item);
	return std::strcmp(obs_data_get_string(data, RoleKey), RoleName(role)) == 0 &&
	       std::strcmp(obs_data_get_string(data, SceneKey), SceneUuid(scene)) == 0 &&
	       obs_data_get_int(data, ItemKey) == obs_sceneitem_get_id(item) &&
	       std::strcmp(obs_data_get_string(data, SourceKey), obs_source_get_uuid(obs_sceneitem_get_source(item))) ==
		       0;
}

void Mark(obs_scene_t *scene, obs_sceneitem_t *item, Role role)
{
	OBSDataAutoRelease data = obs_sceneitem_get_private_settings(item);
	obs_data_set_string(data, SceneKey, SceneUuid(scene));
	obs_data_set_string(data, RoleKey, RoleName(role));
	obs_data_set_int(data, ItemKey, obs_sceneitem_get_id(item));
	obs_data_set_string(data, SourceKey, obs_source_get_uuid(obs_sceneitem_get_source(item)));
}

bool IsNested(obs_scene_t *scene)
{
	struct Context {
		obs_source_t *target;
		bool found = false;
	} state{obs_scene_get_source(scene)};

	obs_enum_scenes(
		[](void *data, obs_source_t *source) {
			auto &ctx = *static_cast<Context *>(data);
			if (source != ctx.target) {
				obs_source_enum_full_tree(
					source,
					[](obs_source_t *, obs_source_t *child, void *param) {
						auto &search = *static_cast<Context *>(param);
						if (child == search.target) {
							search.found = true;
						}
					},
					data);
			}
			return !ctx.found;
		},
		&state);
	return state.found;
}

bool Empty(obs_scene_t *scene)
{
	bool empty = true;
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *, void *data) {
			*static_cast<bool *>(data) = false;
			return false;
		},
		&empty);
	return empty;
}

template<class Fn> bool Atomic(obs_scene_t *scene, Fn fn)
{
	struct Task {
		Fn &run;
		bool success = false;
	} task{fn};
	obs_enter_graphics();
	obs_scene_atomic_update(
		scene,
		[](void *param, obs_scene_t *) {
			auto &job = *static_cast<Task *>(param);
			job.success = job.run();
		},
		&task);
	obs_leave_graphics();
	return task.success;
}

OBSSourceAutoRelease Load(obs_data_t *saved, const std::string &uuid)
{
	if (!saved || uuid != obs_data_get_string(saved, "uuid")) {
		return nullptr;
	}
	OBSSourceAutoRelease source = obs_load_source(saved);
	if (!source || uuid != obs_source_get_uuid(source)) {
		if (source) {
			obs_source_remove(source);
		}
		return nullptr;
	}
	obs_source_load2(source);
	return source;
}
} // namespace

std::string UniqueName(const char *base)
{
	std::string name = base;
	for (uint32_t suffix = 2;; ++suffix) {
		OBSSourceAutoRelease existing = obs_get_source_by_name(name.c_str());
		if (!existing) {
			return name;
		}
		name = std::string(base) + " (" + std::to_string(suffix) + ")";
	}
}

bool IsRecorderScene(obs_scene_t *scene)
{
	if (!scene || obs_source_removed(obs_scene_get_source(scene))) {
		return false;
	}
	OBSDataAutoRelease data = obs_source_get_private_settings(obs_scene_get_source(scene));
	return std::strcmp(obs_data_get_string(data, SceneKey), SceneUuid(scene)) == 0;
}

OBSSceneItem Find(obs_scene_t *scene, Role role)
{
	if (!IsRecorderScene(scene)) {
		return nullptr;
	}

	struct Context {
		Role role;
		OBSSceneItem found;
	} state{role, nullptr};
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *parent, obs_sceneitem_t *item, void *data) {
			auto &ctx = *static_cast<Context *>(data);
			if (!Owns(parent, item, ctx.role)) {
				return true;
			}
			ctx.found = item;
			return false;
		},
		&state);
	return state.found;
}

bool Edit::Snapshot::Matches(obs_sceneitem_t *item) const
{
	return item ? itemId == obs_sceneitem_get_id(item) &&
			       uuid == obs_source_get_uuid(obs_sceneitem_get_source(item))
		    : uuid.empty();
}

bool Edit::Snapshot::Save(obs_sceneitem_t *item)
{
	if (!item) {
		return true;
	}
	auto *source = obs_sceneitem_get_source(item);
	uuid = obs_source_get_uuid(source);
	itemId = obs_sceneitem_get_id(item);
	OBSDataAutoRelease data = obs_data_create();
	OBSDataAutoRelease saved = obs_save_source(source);
	OBSDataArrayAutoRelease items = obs_data_array_create();
	obs_sceneitem_save(item, items);
	obs_data_set_obj(data, "source", saved);
	obs_data_set_array(data, "items", items);
	obs_data_set_int(data, "order", obs_sceneitem_get_order_position(item));
	// Freeze now: obs_save_source may still reference live settings.
	const char *payload = obs_data_get_json(data);
	if (!saved || !payload || obs_data_array_count(items) != 1) {
		return false;
	}
	json = payload;
	return true;
}

bool Edit::Snapshot::Restore(obs_scene_t *scene, obs_sceneitem_t *current, Role role) const
{
	if (uuid.empty()) {
		if (current) {
			obs_sceneitem_remove(current);
		}
		return true;
	}

	OBSDataAutoRelease data = obs_data_create_from_json(json.c_str());
	OBSDataArrayAutoRelease items = obs_data_get_array(data, "items");
	OBSDataAutoRelease itemData = obs_data_array_item(items, 0);
	if (!itemData || uuid != obs_data_get_string(itemData, "source_uuid") ||
	    itemId != obs_data_get_int(itemData, "id")) {
		return false;
	}

	// Visibility is item-local. Never reset a shared camera device's settings.
	if (Matches(current)) {
		const bool visible = obs_data_get_bool(itemData, "visible");
		return obs_sceneitem_visible(current) == visible || obs_sceneitem_set_visible(current, visible);
	}

	if (obs_scene_find_sceneitem_by_id(scene, itemId)) {
		return false;
	}
	OBSSourceAutoRelease source = obs_get_source_by_uuid(uuid.c_str());
	if (!source) {
		OBSDataAutoRelease saved = obs_data_get_obj(data, "source");
		source = Load(saved, uuid);
	}
	if (!source || obs_source_removed(source)) {
		return false;
	}

	// Resolve by UUID first. obs_sceneitems_add would otherwise fall back to
	// a possibly unrelated source with the old name.
	return Atomic(scene, [&] {
		obs_sceneitems_add(scene, items);
		auto *added = obs_scene_find_sceneitem_by_id(scene, itemId);
		if (!added || !Matches(added) || !Owns(scene, added, role)) {
			if (added) {
				obs_sceneitem_remove(added);
			}
			return false;
		}
		if (current) {
			obs_sceneitem_remove(current);
		}
		obs_sceneitem_set_order_position(added, static_cast<int>(obs_data_get_int(data, "order")));
		return true;
	});
}

bool Edit::Replace(obs_scene_t *scene, Role kind, obs_source_t *candidate, const Configure &configure,
		   const Activate &activate)
{
	if (!scene || obs_source_removed(obs_scene_get_source(scene)) || !sceneId.empty() ||
	    (candidate && obs_source_removed(candidate))) {
		return false;
	}

	role = kind;
	OBSSceneAutoRelease created;
	if (!IsRecorderScene(scene)) {
		if (!candidate) {
			return false;
		}
		previousId = SceneUuid(scene);
		created = obs_scene_create(UniqueName("Recorder").c_str());
		if (!created) {
			return false;
		}
		scene = created;
		OBSDataAutoRelease data = obs_source_get_private_settings(obs_scene_get_source(scene));
		obs_data_set_string(data, SceneKey, SceneUuid(scene));
	} else if (IsNested(scene)) {
		return false;
	}

	sceneId = SceneUuid(scene);
	OBSSceneItem old = Find(scene, role);
	const bool committed = Atomic(scene, [&] {
		if ((old && obs_sceneitem_locked(old)) || !before.Save(old)) {
			return false;
		}
		if (!candidate) {
			if (!old) {
				return false;
			}
			obs_sceneitem_remove(old);
			return true;
		}

		auto *added = obs_scene_add(scene, candidate);
		if (!added) {
			return false;
		}
		Mark(scene, added, role);
		if (configure) {
			configure(added);
		}

		if (old) {
			obs_sceneitem_set_order_position(added, obs_sceneitem_get_order_position(old));
		} else if (role == Role::Primary) {
			obs_sceneitem_set_order(added, OBS_ORDER_MOVE_BOTTOM);
		}
		if (!after.Save(added)) {
			obs_sceneitem_remove(added);
			return false;
		}
		if (old) {
			obs_sceneitem_remove(old);
		}
		return true;
	});

	if (created) {
		if (committed) {
			activate(scene);
		} else {
			obs_source_remove(obs_scene_get_source(scene));
		}
	}
	return committed;
}

bool Edit::ToggleWebcam(obs_scene_t *scene)
{
	role = Role::Webcam;
	OBSSceneItem item = Find(scene, role);
	if (!item || obs_sceneitem_locked(item) || !sceneId.empty() || IsNested(scene) || !before.Save(item)) {
		return false;
	}
	sceneId = SceneUuid(scene);
	const bool visible = obs_sceneitem_visible(item);
	if (!obs_sceneitem_set_visible(item, !visible)) {
		return false;
	}
	if (after.Save(item)) {
		return true;
	}
	obs_sceneitem_set_visible(item, visible);
	return false;
}

bool Edit::Replay(bool redo, const Activate &activate)
{
	OBSSourceAutoRelease owner = obs_get_source_by_uuid(sceneId.c_str());
	const bool recreate = !owner && redo && !emptyScene.empty();
	if (recreate) {
		OBSDataAutoRelease data = obs_data_create_from_json(emptyScene.c_str());
		owner = Load(data, sceneId);
	}
	auto *scene = owner ? obs_scene_from_source(owner) : nullptr;
	if (!IsRecorderScene(scene) || IsNested(scene)) {
		return false;
	}

	const auto &from = redo ? before : after;
	const auto &to = redo ? after : before;
	OBSSceneItem current = Find(scene, role);
	if ((current && obs_sceneitem_locked(current)) || !from.Matches(current) || !to.Restore(scene, current, role)) {
		if (recreate) {
			obs_source_remove(owner);
		}
		return false;
	}

	if (!previousId.empty() && !redo) {
		OBSSourceAutoRelease previous = obs_get_source_by_uuid(previousId.c_str());
		auto *prior = previous ? obs_scene_from_source(previous) : nullptr;
		if (prior && !obs_source_removed(previous)) {
			activate(prior);
			// Snapshot only an empty scene, after all newer edits have
			// unwound, retaining libobs' highest allocated item ID.
			if (Empty(scene) && !obs_source_filter_count(owner)) {
				OBSDataAutoRelease saved = obs_save_source(owner);
				if (const char *json = obs_data_get_json(saved)) {
					emptyScene = json;
					obs_source_remove(owner);
				}
			}
			return true;
		}
	}
	activate(scene);
	return true;
}
} // namespace BandicamCapture
