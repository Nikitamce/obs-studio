#pragma once

#include <obs.hpp>

#include <functional>
#include <string>

namespace BandicamCapture {
enum class Role { Primary, Webcam };

std::string UniqueName(const char *base);
bool IsRecorderScene(obs_scene_t *scene);
OBSSceneItem Find(obs_scene_t *scene, Role role);

// Transactions run on the GUI thread. Do not retain source references on the
// undo stack: cameras and game hooks must shut down when an input is removed.
class Edit {
public:
	using Activate = std::function<void(obs_scene_t *)>;
	using Configure = std::function<void(obs_sceneitem_t *)>;

	// Pass a newly created, unshared input. Null means remove. The configure
	// callback sets the new item's transform/crop inside the atomic update.
	bool Replace(obs_scene_t *scene, Role role, obs_source_t *candidate, const Configure &configure,
		     const Activate &activate);
	bool ToggleWebcam(obs_scene_t *scene);
	bool Replay(bool redo, const Activate &activate);

private:
	struct Snapshot {
		std::string uuid;
		int64_t itemId = 0;
		std::string json;

		bool Matches(obs_sceneitem_t *item) const;
		bool Save(obs_sceneitem_t *item);
		bool Restore(obs_scene_t *scene, obs_sceneitem_t *current, Role role) const;
	};

	Role role = Role::Primary;
	std::string sceneId;
	std::string previousId;
	std::string emptyScene;
	Snapshot before;
	Snapshot after;
};
} // namespace BandicamCapture
